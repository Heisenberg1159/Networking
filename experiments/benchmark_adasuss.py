"""Multi-scenario benchmark comparing CUBIC, SIGCOMM'24 SUSS, and AdaSUSS."""

import argparse
from contextlib import ExitStack
import csv
import errno
import json
import os
from pathlib import Path
import re
import select
import signal
import socket
import socketserver
from statistics import median
import subprocess
import sys
import time
import uuid


# (suss, suss_ada, suss_rwnd_inflate)
VARIANTS = {
    "cubic": (0, 0, 0),
    "suss_orig": (1, 0, 0),
    "suss_orig_inf": (1, 0, 1),
    "adasuss": (1, 1, 0),
}

STOP_REASONS = {
    0: "", 1: "train", 2: "delay", 3: "ecn", 4: "loss",
    5: "first_flight", 6: "close", 7: "slow_start", 8: "bdp",
}

SERVER = "198.18.10.2"
RIVAL = "198.18.20.2"
CLIENT = "198.18.40.2"
CHUNKS = (14_000, 6_000)
PAUSE_RTTS = (1.35, 1.30)

SCENARIOS = {
    "joined_100m_100ms": dict(rate=100, rtt=100, queue=3000, size=2_000_000, pattern="joined", rival=False, offloads="on", rmem=2_097_152, slow_rcv=False),
    "split_100m_100ms": dict(rate=100, rtt=100, queue=3000, size=2_000_000, pattern="split", rival=False, offloads="on", rmem=2_097_152, slow_rcv=False),
    "chunked_100m_100ms": dict(rate=100, rtt=100, queue=3000, size=2_000_000, pattern="chunked", rival=False, offloads="on", rmem=2_097_152, slow_rcv=False),
    "low_rtt_100m_5ms": dict(rate=100, rtt=5, queue=3000, size=1_000_000, pattern="joined", rival=False, offloads="on", rmem=2_097_152, slow_rcv=False),
    "queued_q32_off": dict(rate=50, rtt=100, queue=32, size=2_000_000, pattern="joined", rival=True, offloads="off", rmem=2_097_152, slow_rcv=False),
    "queued_q32_on": dict(rate=50, rtt=100, queue=32, size=2_000_000, pattern="joined", rival=True, offloads="on", rmem=2_097_152, slow_rcv=False),
    "constrained_rcv": dict(rate=50, rtt=100, queue=3000, size=1_000_000, pattern="joined", rival=False, offloads="on", rmem=65_536, slow_rcv=True),
}

CSV_FIELDS = (
    "run_id", "kernel", "scenario", "trial", "variant", "fct_s",
    "retrans", "queue_drops", "rcv_drops", "competing_mbit_s",
    "competing_rtt_ms", "competing_retrans", "pacing_events",
    "stop_reason",
)


def run(*args):
    return subprocess.check_output(args, text=True).strip()


def inside(ns, *args):
    return run("ip", "netns", "exec", ns, *args)


def stop_process(proc):
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
    if proc.stdout is not None:
        proc.stdout.close()


def setup_topology(stack, cfg, prefix):
    sender, delay, shaper, client, rival = (prefix + r for r in "sdhcr")
    nodes = [sender, delay, shaper, client] + ([rival] if cfg["rival"] else [])
    for ns in nodes:
        run("ip", "netns", "add", ns)
        stack.callback(run, "ip", "netns", "del", ns)
        inside(ns, "ip", "link", "set", "lo", "up")

    links = [(sender, "s", delay, "ds", 10), (shaper, "hd", delay, "dh", 30),
             (client, "c", shaper, "hc", 40)]
    if cfg["rival"]:
        links.append((rival, "r", delay, "dr", 20))
    for left, lif, right, rif, sub in links:
        inside(left, "ip", "link", "add", lif, "type", "veth", "peer", "name", rif)
        inside(left, "ip", "link", "set", rif, "netns", right)
        for ns, dev, host in ((left, lif, 2), (right, rif, 1)):
            inside(ns, "ip", "addr", "add", f"198.18.{sub}.{host}/30", "dev", dev)
            inside(ns, "ethtool", "-K", dev, "tso", cfg["offloads"], "gso", cfg["offloads"], "gro", cfg["offloads"])
            inside(ns, "ip", "link", "set", dev, "up")

    for ns, sub in [(sender, 10), (client, 40)] + ([(rival, 20)] if cfg["rival"] else []):
        inside(ns, "ip", "route", "add", "default", "via", f"198.18.{sub}.1")
        cc = "reno" if ns == client else "cubic"
        inside(ns, "sysctl", "-qw", f"net.ipv4.tcp_congestion_control={cc}",
               "net.ipv4.tcp_no_metrics_save=1", "net.ipv4.tcp_ecn=0")
        if ns == client:
            rmem = cfg["rmem"]
            if cfg["slow_rcv"]:
                inside(ns, "sysctl", "-qw", f"net.ipv4.tcp_rmem=4096 {rmem} {rmem}",
                       "net.ipv4.tcp_moderate_rcvbuf=0")
            else:
                inside(ns, "sysctl", "-qw", f"net.ipv4.tcp_rmem=4096 {rmem} {max(6291456, rmem)}")

    for ns in (delay, shaper):
        inside(ns, "sysctl", "-qw", "net.ipv4.ip_forward=1")
    inside(delay, "ip", "route", "add", "198.18.40.0/30", "via", "198.18.30.2")
    for sub in ([10, 20] if cfg["rival"] else [10]):
        inside(shaper, "ip", "route", "add", f"198.18.{sub}.0/30", "via", "198.18.30.1")

    for iface in ("dh", "ds", "dr") if cfg["rival"] else ("dh", "ds"):
        inside(delay, "tc", "qdisc", "replace", "dev", iface, "root", "netem",
               "delay", f"{cfg['rtt'] / 2:g}ms", "limit", "10000")
    inside(shaper, "tc", "qdisc", "replace", "dev", "hc", "root", "netem",
           "rate", f"{cfg['rate']:g}mbit", "limit", str(cfg["queue"]))
    return sender, client, shaper, (rival if cfg["rival"] else "")


def serve(address, port, size, pattern, rtt_ms):
    payload = bytes(size) if port == 80 else bytes(1024 * 1024)
    header = (b"HTTP/1.0 200 OK\r\nConnection: close\r\n"
              + (f"Content-Length: {size}\r\n".encode() if port == 80 else b"")
              + b"\r\n")

    class Handler(socketserver.StreamRequestHandler):
        def handle(self):
            if not self.rfile.readline():
                return
            while self.rfile.readline() not in (b"\r\n", b""):
                pass
            self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            try:
                if port != 80:
                    self.connection.sendall(header)
                    while True:
                        self.connection.sendall(payload)
                elif pattern == "split":
                    self.connection.sendall(header)
                    self.connection.sendall(payload)
                elif pattern == "chunked":
                    offset = 0
                    for chunk, pause in zip(CHUNKS, PAUSE_RTTS):
                        self.connection.sendall((header if not offset else b"") + payload[offset:offset + chunk])
                        offset += chunk
                        time.sleep(pause * rtt_ms / 1000.0)
                    self.connection.sendall(memoryview(payload)[offset:])
                else:
                    self.connection.sendall(header + payload)
            except (BrokenPipeError, ConnectionResetError):
                pass

    class Server(socketserver.TCPServer):
        allow_reuse_address = True

    with Server((address, port), Handler) as srv:
        srv.serve_forever()


def client_get(address, port, size, timeout, slow_rcv=False):
    started = time.monotonic()
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.settimeout(timeout)
    if slow_rcv and port == 80:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 32768)
    with sock:
        sock.connect((address, port))
        peer = sock.getsockname()[1]
        sock.sendall(b"GET / HTTP/1.0\r\nHost: test\r\n\r\n")
        with sock.makefile("rb") as reply:
            if reply.readline().strip() != b"HTTP/1.0 200 OK":
                raise RuntimeError("bad HTTP status")
            for line in iter(reply.readline, b"\r\n"):
                pass
            if port != 80:
                reply.read(1)
                print("ready", flush=True)
                while reply.read(65536):
                    pass
                return
            remaining = size
            while remaining:
                chunk = reply.read(min(remaining, 8192 if slow_rcv else 65536))
                if not chunk:
                    raise RuntimeError(f"short read: {remaining} left")
                remaining -= len(chunk)
                if slow_rcv:
                    time.sleep(0.002)
    print(json.dumps({"fct_s": time.monotonic() - started, "peer": peer}), flush=True)


def snmp_val(ns, path, prefix, key):
    lines = [l.split() for l in inside(ns, "cat", path).splitlines() if l.startswith(prefix)]
    if len(lines) < 2 or key not in lines[0]:
        return 0
    return int(lines[1][lines[0].index(key)])


def queue_drops(shaper):
    m = re.search(r"\bdropped (\d+)", inside(shaper, "tc", "-s", "qdisc", "show", "dev", "hc"))
    return int(m[1]) if m else 0


def rival_sample(ns):
    text = inside(ns, "ss", "-Htin", "state", "established", "sport", "=", ":8080")
    rtt = re.search(r"\brtt:([\d.]+)/", text)
    acked = re.search(r"\bbytes_acked:(\d+)", text)
    return (float(rtt[1]), int(acked[1])) if (rtt and acked) else (None, None)


def drain_kmsg(fd, out):
    while True:
        try:
            rec = os.read(fd, 65536)
        except BlockingIOError:
            return
        except OSError as e:
            if e.errno != errno.EPIPE:
                raise
            continue
        if b"SUSSmsg " in rec and (b"execution_start" in rec or b"round_stats" in rec):
            out.append(rec.decode("utf-8", errors="replace"))


def parse_logs(records, peer):
    flow = None
    msg_id = None
    for rec in records:
        m = re.search(r"\bSUSSmsg id=(\d+) execution_start (.*)", rec)
        if m:
            kv = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)\b", m[2])}
            if kv.get("sport") == 80 and kv.get("peer") == peer:
                flow, msg_id = kv.get("flow"), int(m[1])
    if flow is None:
        return 0, ""
    paced = 0
    stop = ""
    for rec in records:
        m = re.search(r"\bSUSSmsg id=(\d+) round_stats (.*)", rec)
        if m and int(m[1]) == msg_id:
            kv = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)\b", m[2])}
            if kv.get("flow") == flow:
                paced += kv.get("paced", 0)
                if kv.get("stop"):
                    stop = STOP_REASONS.get(kv["stop"], str(kv["stop"]))
    return paced, stop


def spawn(stack, ns, *args, stdout=None):
    p = subprocess.Popen(["ip", "netns", "exec", ns, sys.executable, str(Path(__file__).resolve()), *map(str, args)],
                         stdout=stdout, text=True)
    stack.callback(stop_process, p)
    return p


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--trials", type=int, default=4)
    parser.add_argument("--scenarios", nargs="+", choices=tuple(SCENARIOS), default=list(SCENARIOS))
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()

    knobs = Path("/sys/module/tcp_cubic/parameters")
    run_id = uuid.uuid4().hex[:8]
    rows = []

    with ExitStack() as stack:
        params = {}
        for k in ("suss", "suss_ada", "suss_rwnd_inflate", "suss_max"):
            p = knobs / k
            stack.callback(p.write_text, p.read_text())
            params[k] = p
        params["suss_max"].write_text("3\n")
        fd = os.open("/dev/kmsg", os.O_RDONLY | os.O_NONBLOCK)
        stack.callback(os.close, fd)
        out = stack.enter_context(args.output.open("w", newline="", encoding="utf-8"))
        writer = csv.DictWriter(out, fieldnames=CSV_FIELDS)
        writer.writeheader()

        for sc_name in args.scenarios:
            cfg = SCENARIOS[sc_name]
            vlist = ["cubic", "suss_orig_inf", "adasuss"] if sc_name == "constrained_rcv" else ["cubic", "suss_orig", "adasuss"]
            with ExitStack() as net:
                sender, client, shaper, rival = setup_topology(net, cfg, f"ad{run_id[:5]}")
                srv = spawn(net, sender, "--serve", SERVER, 80, cfg["size"], cfg["pattern"], cfg["rtt"])
                for _ in range(50):
                    if inside(sender, "ss", "-Hlt", "sport", "=", ":80"):
                        break
                    time.sleep(0.05)
                if rival:
                    spawn(net, rival, "--serve", RIVAL, 8080, cfg["size"], "joined", cfg["rtt"])
                    for _ in range(50):
                        if inside(rival, "ss", "-Hlt", "sport", "=", ":8080"):
                            break
                        time.sleep(0.05)

                for t in range(args.trials):
                    order = vlist[t % len(vlist):] + vlist[:t % len(vlist)]
                    for vname in order:
                        s, ada, inf = VARIANTS[vname]
                        params["suss"].write_text(f"{s}\n")
                        params["suss_ada"].write_text(f"{ada}\n")
                        params["suss_rwnd_inflate"].write_text(f"{inf}\n")

                        with ExitStack() as trial_stack:
                            rtts = []
                            r_retrans = r_mbit = ""
                            if rival:
                                bg = spawn(trial_stack, client, "--client", RIVAL, 8080, 0, 30, 0, stdout=subprocess.PIPE)
                                select.select([bg.stdout], [], [], 10)
                                bg.stdout.readline()
                                time.sleep(5 * cfg["rtt"] / 1000.0)
                                r_ret0 = snmp_val(rival, "/proc/net/snmp", "Tcp:", "RetransSegs")
                                rtt0, b0 = rival_sample(rival)
                                if rtt0 is not None:
                                    rtts.append(rtt0)

                            ret0 = snmp_val(sender, "/proc/net/snmp", "Tcp:", "RetransSegs")
                            drop0 = queue_drops(shaper)
                            rcv_drop0 = (snmp_val(client, "/proc/net/netstat", "TcpExt:", "TCPRcvQDrop")
                                         + snmp_val(client, "/proc/net/netstat", "TcpExt:", "PruneCalled")
                                         + snmp_val(client, "/proc/net/netstat", "TcpExt:", "RcvPruned"))
                            os.lseek(fd, 0, os.SEEK_END)
                            records = []
                            t0 = time.monotonic()
                            dl = spawn(trial_stack, client, "--client", SERVER, 80, cfg["size"], 30, int(cfg["slow_rcv"]), stdout=subprocess.PIPE)
                            next_s = 0
                            while dl.poll() is None:
                                drain_kmsg(fd, records)
                                if rival and time.monotonic() >= next_s:
                                    rtt_s, _ = rival_sample(rival)
                                    if rtt_s is not None:
                                        rtts.append(rtt_s)
                                    next_s = time.monotonic() + 0.05
                                time.sleep(0.01)
                            elapsed = time.monotonic() - t0
                            info = json.loads(dl.stdout.read().strip())
                            if rival:
                                rtt1, b1 = rival_sample(rival)
                                if rtt1 is not None:
                                    rtts.append(rtt1)
                                r_retrans = snmp_val(rival, "/proc/net/snmp", "Tcp:", "RetransSegs") - r_ret0
                                if b0 is not None and b1 is not None and elapsed > 0:
                                    r_mbit = round((b1 - b0) * 8.0 / elapsed / 1e6, 3)

                            time.sleep(max(0.05, cfg["rtt"] / 1000.0 + 0.02))
                            drain_kmsg(fd, records)
                            paced, stop = parse_logs(records, info["peer"])
                            row = dict(
                                run_id=run_id, kernel=os.uname().release, scenario=sc_name,
                                trial=t + 1, variant=vname, fct_s=round(info["fct_s"], 4),
                                retrans=snmp_val(sender, "/proc/net/snmp", "Tcp:", "RetransSegs") - ret0,
                                queue_drops=queue_drops(shaper) - drop0,
                                rcv_drops=(snmp_val(client, "/proc/net/netstat", "TcpExt:", "TCPRcvQDrop")
                                           + snmp_val(client, "/proc/net/netstat", "TcpExt:", "PruneCalled")
                                           + snmp_val(client, "/proc/net/netstat", "TcpExt:", "RcvPruned")) - rcv_drop0,
                                competing_mbit_s=r_mbit,
                                competing_rtt_ms=round(median(rtts), 2) if rtts else "",
                                competing_retrans=r_retrans,
                                pacing_events=paced, stop_reason=stop,
                            )
                            writer.writerow(row)
                            out.flush()
                            rows.append(row)
                            print(f"{sc_name:20s} t={t+1} {vname:14s} FCT={row['fct_s']:.3f}s retrans={row['retrans']} drops={row['queue_drops']} rcv_drop={row['rcv_drops']} stop={stop}", flush=True)

    # Print markdown summary per scenario
    print("\n=== SUMMARY ===")
    for sc_name in args.scenarios:
        sc_rows = [r for r in rows if r["scenario"] == sc_name]
        vlist = ["cubic", "suss_orig_inf", "adasuss"] if sc_name == "constrained_rcv" else ["cubic", "suss_orig", "adasuss"]
        print(f"\n## {sc_name}")
        print("| Variant | FCT (s) | Retrans | Q-Drops | Rcv-Drops | Rival RTT (ms) | Rival Retrans | Rival Mb/s | Pacing | Stops |")
        print("|---|---:|---:|---:|---:|---:|---:|---:|---:|---|")
        for v in vlist:
            vr = [r for r in sc_rows if r["variant"] == v]
            if not vr:
                continue
            r_rtt = [r["competing_rtt_ms"] for r in vr if r["competing_rtt_ms"] != ""]
            r_ret = [r["competing_retrans"] for r in vr if r["competing_retrans"] != ""]
            r_mb = [r["competing_mbit_s"] for r in vr if r["competing_mbit_s"] != ""]
            stops = ",".join(sorted({r["stop_reason"] for r in vr if r["stop_reason"]})) or "-"
            print(f"| {v} | {median(r['fct_s'] for r in vr):.3f} | {median(r['retrans'] for r in vr):.1f} | "
                  f"{median(r['queue_drops'] for r in vr):.1f} | {median(r['rcv_drops'] for r in vr):.1f} | "
                  f"{(f'{median(r_rtt):.1f}' if r_rtt else '-')} | {(f'{median(r_ret):.1f}' if r_ret else '-')} | "
                  f"{(f'{median(r_mb):.2f}' if r_mb else '-')} | {median(r['pacing_events'] for r in vr):.1f} | {stops} |")


if __name__ == "__main__":
    if len(sys.argv) == 7 and sys.argv[1] == "--serve":
        serve(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), sys.argv[5], float(sys.argv[6]))
    elif len(sys.argv) == 7 and sys.argv[1] == "--client":
        client_get(sys.argv[2], int(sys.argv[3]), int(sys.argv[4]), float(sys.argv[5]), bool(int(sys.argv[6])))
    else:
        main()
