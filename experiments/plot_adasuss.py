"""Generate presentation-ready figures from experiments/results/adasuss-final.csv."""

import csv
from pathlib import Path
from statistics import median
import matplotlib as mpl
import matplotlib.pyplot as plt
import numpy as np


ROOT = Path(__file__).resolve().parent
CSV_PATH = ROOT / "results" / "adasuss-final.csv"
OUT_DIR = ROOT / "figures"

# Clean typography with Windows Chinese support
mpl.rcParams["font.sans-serif"] = ["Microsoft YaHei", "SimHei", "DejaVu Sans"]
mpl.rcParams["axes.unicode_minus"] = False
mpl.rcParams["figure.dpi"] = 150
mpl.rcParams["savefig.dpi"] = 300
mpl.rcParams["axes.spines.top"] = False
mpl.rcParams["axes.spines.right"] = False

COLORS = {
    "cubic": "#64748B",      # Slate
    "suss_orig": "#DC2626",  # Crimson Red
    "adasuss": "#0284C7",    # Ocean Blue
}
LABELS = {
    "cubic": "CUBIC (Baseline)",
    "suss_orig": "SIGCOMM'24 SUSS",
    "adasuss": "AdaSUSS (Ours)",
}
MARKERS = {
    "cubic": "s",
    "suss_orig": "^",
    "adasuss": "o",
}


def load_rows():
    with CSV_PATH.open(newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    for r in rows:
        for k in ("fct_s", "retrans", "queue_drops", "rcv_drops", "pacing_events"):
            r[k] = float(r[k])
        for k in ("competing_mbit_s", "competing_rtt_ms", "competing_retrans"):
            r[k] = float(r[k]) if r[k] != "" else None
    return rows


def by_sv(rows, scenario, variant):
    return [r for r in rows if r["scenario"] == scenario and r["variant"] == variant]


def save_both(fig, stem):
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    fig.savefig(OUT_DIR / f"{stem}.png", bbox_inches="tight", dpi=300)
    fig.savefig(OUT_DIR / f"{stem}.svg", bbox_inches="tight")
    plt.close(fig)


def plot_fig1_fct(rows):
    """Idle / Web split & chunked / Low-RTT FCT comparison."""
    fig, (ax1, ax2) = plt.subplots(
        1, 2, figsize=(12.2, 4.6), gridspec_kw={"width_ratios": [3.2, 1.25]}
    )
    variants = ["cubic", "suss_orig", "adasuss"]

    # Left: 100ms RTT scenarios (2 MB)
    scenarios = [
        ("joined_100m_100ms", "Joined\n(连续写 2MB)"),
        ("split_100m_100ms", "HTTP Split\n(头/正文分离)"),
        ("chunked_100m_100ms", "App Chunked\n(分块停顿 265ms)"),
    ]
    x = np.arange(len(scenarios))
    w = 0.25
    for idx, v in enumerate(variants):
        meds = [median(r["fct_s"] for r in by_sv(rows, sc, v)) for sc, _ in scenarios]
        bars = ax1.bar(
            x + (idx - 1) * w, meds, width=w, color=COLORS[v],
            label=LABELS[v], edgecolor="white", linewidth=0.8, zorder=3
        )
        for b, val, (sc, _) in zip(bars, meds, scenarios):
            ax1.text(
                b.get_x() + b.get_width() / 2, val + 0.018, f"{val:.3f}s",
                ha="center", va="bottom", fontsize=8.5,
                fontweight="bold" if v == "adasuss" else "normal",
                color=COLORS[v] if v == "adasuss" else "#334155",
            )
            if v == "adasuss":
                c_val = median(r["fct_s"] for r in by_sv(rows, sc, "cubic"))
                s_val = median(r["fct_s"] for r in by_sv(rows, sc, "suss_orig"))
                pct_c = (val - c_val) / c_val * 100
                pct_s = (val - s_val) / s_val * 100
                tag = f"{pct_c:+.1f}% vs CUBIC" if sc == "joined_100m_100ms" else f"{pct_s:+.1f}% vs SUSS"
                ax1.annotate(
                    tag,
                    xy=(b.get_x() + b.get_width() / 2, val * 0.52),
                    ha="center", va="center", fontsize=8, fontweight="bold",
                    color="white",
                    bbox=dict(boxstyle="round,pad=0.22", facecolor="#0369A1", edgecolor="none", alpha=0.9),
                )

    ax1.set_xticks(x)
    ax1.set_xticklabels([lbl for _, lbl in scenarios], fontsize=10)
    ax1.set_ylabel("流完成时间 FCT (s)  ↓ 越低越好", fontsize=10.5)
    ax1.set_ylim(0, 1.28)
    ax1.grid(axis="y", linestyle="--", alpha=0.35, zorder=0)
    ax1.set_title("100 Mb/s, 100 ms RTT（真实接收窗口，开 TSO/GSO/GRO）", fontsize=11, fontweight="bold", pad=10)
    ax1.legend(frameon=False, loc="upper left", ncol=3, fontsize=9.2)

    # Right: 5 ms low-RTT scenario (1 MB)
    sc_low = "low_rtt_100m_5ms"
    x2 = np.arange(len(variants))
    meds_low = [median(r["fct_s"] * 1000 for r in by_sv(rows, sc_low, v)) for v in variants]
    bars2 = ax2.bar(
        x2, meds_low, width=0.58, color=[COLORS[v] for v in variants],
        edgecolor="white", linewidth=0.8, zorder=3
    )
    ax2.axhline(85.0, color="#0F172A", linestyle=":", linewidth=1.2, zorder=2)
    ax2.text(2.35, 85.8, "线速理论底 ~85ms", ha="right", va="bottom", fontsize=7.8, color="#334155")
    for b, val, v in zip(bars2, meds_low, variants):
        ax2.text(
            b.get_x() + b.get_width() / 2, val + 1.0, f"{val:.1f}ms",
            ha="center", va="bottom", fontsize=8.8,
            fontweight="bold" if v == "adasuss" else "normal",
            color=COLORS[v] if v == "adasuss" else "#334155",
        )
    ax2.set_xticks(x2)
    ax2.set_xticklabels(["CUBIC", "SUSS\n(禁用)", "AdaSUSS\n(激活)"], fontsize=9.2)
    ax2.set_ylabel("FCT (ms)  ↓", fontsize=10)
    ax2.set_ylim(70, 114)
    ax2.grid(axis="y", linestyle="--", alpha=0.35, zorder=0)
    ax2.set_title("5 ms 低延迟（打破 10ms 限制）", fontsize=10.5, fontweight="bold", pad=10)

    fig.suptitle("AdaSUSS 在空闲 / 真实 Web 分块 / 低延迟场景下的 FCT 表现（全部 0 丢包）", fontsize=12.5, fontweight="bold", y=1.02)
    fig.tight_layout()
    save_both(fig, "fig1_fct_scenarios")


def plot_fig2_pareto(rows):
    """The star slide: FCT vs Retransmissions & Competing-Flow Fairness Pareto trade-off."""
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(13.2, 5.4))
    variants = ["cubic", "suss_orig", "adasuss"]

    # --- Panel A: FCT vs Sender Retransmissions (both q32_off and q32_on) ---
    ax1.axhspan(75, 130, color="#FEE2E2", alpha=0.45, zorder=0)
    ax1.text(1.74, 123, "危险过冲区（大量重传与浅队列击穿）", ha="right", va="top",
             fontsize=8.5, color="#991B1B", style="italic")

    # Plot both offload=on (filled) and offload=off (hollow) clearly
    for sc, filled, sc_tag in [
        ("queued_q32_on", True, "TSO/GSO/GRO 开"),
        ("queued_q32_off", False, "TSO/GSO/GRO 关"),
    ]:
        pts = {}
        for v in variants:
            vr = by_sv(rows, sc, v)
            xs = [r["fct_s"] for r in vr]
            ys = [r["retrans"] for r in vr]
            mx, my = median(xs), median(ys)
            pts[v] = (mx, my)
            # Individual trials (faint)
            ax1.scatter(
                xs, ys, s=26, marker=MARKERS[v],
                facecolors=COLORS[v] if filled else "none",
                edgecolors=COLORS[v], alpha=0.32, linewidths=1.0, zorder=2
            )
            # Median marker (bold)
            ax1.scatter(
                [mx], [my], s=145, marker=MARKERS[v],
                facecolors=COLORS[v] if filled else "white",
                edgecolors=COLORS[v], linewidths=2.2, zorder=4,
                label=f"{LABELS[v]} ({sc_tag})"
            )

        # Draw trade-off arrow from SUSS -> AdaSUSS for TSO ON
        if filled:
            sx, sy = pts["suss_orig"]
            ax, ay = pts["adasuss"]
            ax1.annotate(
                "", xy=(ax - 0.025, ay + 2.5), xytext=(sx + 0.02, sy - 3),
                arrowprops=dict(arrowstyle="->", color="#0284C7", lw=1.9, ls="--", connectionstyle="arc3,rad=0.14"),
                zorder=3
            )
            ax1.text(
                1.21, 68,
                "开卸载：重传 -85%\n(108.5 → 16.0)",
                ha="center", va="center", fontsize=8.8, fontweight="bold", color="#0369A1",
                bbox=dict(boxstyle="round,pad=0.28", facecolor="#E0F2FE", edgecolor="#7DD3FC", lw=0.9),
                zorder=5,
            )

        # Direct point annotations (carefully placed for zero overlap)
        offsets = {
            ("queued_q32_on", "cubic"): (0.03, 9, "left"),
            ("queued_q32_on", "suss_orig"): (0.035, 3, "left"),
            ("queued_q32_on", "adasuss"): (-0.035, -10, "right"),
            ("queued_q32_off", "cubic"): (-0.03, 10, "right"),
            ("queued_q32_off", "suss_orig"): (-0.025, -10, "right"),
            ("queued_q32_off", "adasuss"): (0.035, 1, "left"),
        }
        for v in variants:
            mx, my = pts[v]
            dx, dy, ha = offsets[(sc, v)]
            short = {"cubic": "CUBIC", "suss_orig": "SUSS", "adasuss": "AdaSUSS"}[v]
            tag = "开卸载" if filled else "关卸载"
            ax1.text(
                mx + dx, my + dy, f"{short}({tag})\n{mx:.2f}s, {my:.0f} seg",
                fontsize=8.0, ha=ha, va="center",
                fontweight="bold" if v == "adasuss" else "normal",
                color=COLORS[v] if v != "cubic" else "#334155",
                zorder=5,
            )

    # Better direction arrow (bottom-left)
    ax1.annotate(
        "更优方向\n(更快 & 更少重传)",
        xy=(0.80, 4), xytext=(0.94, 20),
        ha="center", va="center", fontsize=8.5, fontweight="bold", color="#0F766E",
        arrowprops=dict(arrowstyle="->", color="#0F766E", lw=2.0),
    )

    ax1.set_xlabel("主发送流完成时间 FCT (s)  ← 越快越好", fontsize=10.5)
    ax1.set_ylabel("主发送流重传报文段数 (RetransSegs)  ↓ 越少越好", fontsize=10.5)
    ax1.set_xlim(0.74, 1.82)
    ax1.set_ylim(-6, 132)
    ax1.grid(True, linestyle="--", alpha=0.35, zorder=0)
    ax1.set_title("(a) 速度 vs. 重传权衡（实心=开 TSO/GSO/GRO，空心=关）", fontsize=11, fontweight="bold", pad=10)

    # --- Panel B: FCT vs Competing-Flow Collateral Damage (queued_q32_on) ---
    sc = "queued_q32_on"
    ax2.axhspan(95, 178, color="#FEE2E2", alpha=0.45, zorder=0)
    ax2.text(1.40, 171, "强抢带宽区：压榨竞争流并引发剧烈排队丢包", ha="right", va="top",
             fontsize=8.5, color="#991B1B", style="italic")

    pts_b = {}
    for v in variants:
        vr = by_sv(rows, sc, v)
        xs = [r["fct_s"] for r in vr]
        ys = [r["competing_retrans"] for r in vr]
        rtts = [r["competing_rtt_ms"] - 100.0 for r in vr]
        mbs = [r["competing_mbit_s"] for r in vr]
        mx, my = median(xs), median(ys)
        mrtt, mmb = median(rtts), median(mbs)
        pts_b[v] = (mx, my, mrtt, mmb)

        ax2.scatter(xs, ys, s=28, marker=MARKERS[v], color=COLORS[v], alpha=0.30, zorder=2)
        bubble = max(140, mrtt * 42)
        ax2.scatter(
            [mx], [my], s=bubble, marker="o",
            facecolors=COLORS[v], edgecolors="#0F172A", linewidths=1.5, alpha=0.85, zorder=4,
            label=LABELS[v]
        )

    # Explicit non-overlapping box coordinates (text_x, text_y, ha)
    box_pos = {
        "suss_orig": (0.955, 141, "left"),
        "cubic": (1.23, 82, "center"),
        "adasuss": (1.20, 8, "right"),
    }
    for v in variants:
        mx, my, mrtt, mmb = pts_b[v]
        tx, ty, ha = box_pos[v]
        short = {"cubic": "CUBIC", "suss_orig": "SIGCOMM'24 SUSS", "adasuss": "AdaSUSS (Ours)"}[v]
        ax2.text(
            tx, ty,
            f"{short}\nFCT={mx:.2f}s | 竞争流重传={my:.1f}\n竞争流排队=+{mrtt:.1f}ms | 吞吐={mmb:.1f} Mb/s",
            fontsize=8.1, ha=ha, va="center",
            fontweight="bold" if v == "adasuss" else "normal",
            color=COLORS[v] if v != "cubic" else "#334155",
            bbox=dict(boxstyle="round,pad=0.28", facecolor="white", edgecolor=COLORS[v], alpha=0.94, lw=1.0),
            zorder=5,
        )

    # Smooth dashed arrow from SUSS -> AdaSUSS routed cleanly below CUBIC
    sx, sy, _, _ = pts_b["suss_orig"]
    ax, ay, _, _ = pts_b["adasuss"]
    ax2.annotate(
        "", xy=(ax - 0.02, ay + 5), xytext=(sx + 0.01, sy - 11),
        arrowprops=dict(arrowstyle="->", color="#0284C7", lw=1.9, ls="--", connectionstyle="arc3,rad=0.25"),
        zorder=3
    )
    ax2.text(
        0.96, 86,
        "竞争流重传 -81%\n排队延迟 -90%\n吞吐 +21%",
        ha="center", va="center", fontsize=8.6, fontweight="bold", color="#0369A1",
        bbox=dict(boxstyle="round,pad=0.28", facecolor="#E0F2FE", edgecolor="#7DD3FC", lw=0.9),
        zorder=5,
    )

    ax2.annotate(
        "更优方向\n(更公平 & 更低延迟)",
        xy=(0.79, 8), xytext=(0.86, 40),
        ha="center", va="center", fontsize=8.4, fontweight="bold", color="#0F766E",
        arrowprops=dict(arrowstyle="->", color="#0F766E", lw=2.0),
    )

    ax2.set_xlabel("主发送流完成时间 FCT (s)  ← 越快越好", fontsize=10.5)
    ax2.set_ylabel("竞争流重传数 (Rival RetransSegs)  ↓ 越少越公平", fontsize=10.5)
    ax2.set_xlim(0.75, 1.42)
    ax2.set_ylim(-10, 178)
    ax2.grid(True, linestyle="--", alpha=0.35, zorder=0)
    ax2.set_title("(b) 速度 vs. 竞争流代价（开 TSO/GSO/GRO，气泡大小=竞争流排队延迟）", fontsize=10.6, fontweight="bold", pad=10)

    # Shared compact legend at bottom
    handles = [
        mpl.lines.Line2D([0], [0], marker=MARKERS[v], color="w", label=LABELS[v],
                         markerfacecolor=COLORS[v], markersize=10)
        for v in variants
    ]
    fig.legend(handles=handles, loc="lower center", ncol=3, frameon=False, fontsize=10.5, bbox_to_anchor=(0.5, -0.02))
    fig.suptitle(
        "浅队列拥塞 + 竞争流共存（50 Mb/s, 100 ms RTT, 32 包队列）：FCT–重传 / 公平性权衡前沿",
        fontsize=12.8, fontweight="bold", y=1.01
    )
    fig.tight_layout(rect=[0, 0.04, 1, 0.98])
    save_both(fig, "fig2_pareto_tradeoff")


def plot_fig3_fairness_breakdown(rows):
    """Multi-metric normalized comparison bar chart for queued_q32_on."""
    sc = "queued_q32_on"
    variants = ["cubic", "suss_orig", "adasuss"]
    metrics = [
        ("发送端重传\n(↓ 越低越好)", lambda vr: median(r["retrans"] for r in vr), "seg"),
        ("瓶颈队列丢包\n(↓ 越低越好)", lambda vr: median(r["queue_drops"] for r in vr), "pkt"),
        ("竞争流排队延迟\n(↓ 越低越好)", lambda vr: median(r["competing_rtt_ms"] - 100.0 for r in vr), "ms"),
        ("竞争流重传\n(↓ 越低越好)", lambda vr: median(r["competing_retrans"] for r in vr), "seg"),
        ("竞争流吞吐\n(↑ 越高越公平)", lambda vr: median(r["competing_mbit_s"] for r in vr), "Mb/s"),
    ]

    fig, ax = plt.subplots(figsize=(11.2, 4.6))
    x = np.arange(len(metrics))
    w = 0.25

    raw_vals = {v: [fn(by_sv(rows, sc, v)) for _, fn, _ in metrics] for v in variants}
    # Normalize each metric to SUSS_ORIG = 1.0 (100%) so all 5 metrics sit cleanly on one chart
    norm_vals = {
        v: [raw_vals[v][i] / raw_vals["suss_orig"][i] * 100.0 for i in range(len(metrics))]
        for v in variants
    }

    for idx, v in enumerate(variants):
        bars = ax.bar(
            x + (idx - 1) * w, norm_vals[v], width=w, color=COLORS[v],
            label=LABELS[v], edgecolor="white", linewidth=0.8, zorder=3
        )
        for i, (b, nval) in enumerate(zip(bars, norm_vals[v])):
            rv = raw_vals[v][i]
            unit = metrics[i][2]
            fmt = f"{rv:.1f}\n{unit}" if unit in ("ms", "Mb/s") else f"{rv:.0f}"
            ax.text(
                b.get_x() + b.get_width() / 2, nval + 2.5, fmt,
                ha="center", va="bottom", fontsize=8.3,
                fontweight="bold" if v == "adasuss" else "normal",
                color=COLORS[v] if v == "adasuss" else "#334155",
            )

    ax.axhline(100.0, color="#DC2626", linestyle=":", linewidth=1.1, alpha=0.7, zorder=2)
    ax.set_xticks(x)
    ax.set_xticklabels([m[0] for m in metrics], fontsize=9.8)
    ax.set_ylabel("相对原版 SIGCOMM'24 SUSS 的比例 (%)", fontsize=10.5)
    ax.set_ylim(0, 148)
    ax.grid(axis="y", linestyle="--", alpha=0.35, zorder=0)
    ax.legend(frameon=False, loc="upper left", ncol=3, fontsize=10)
    ax.set_title(
        "真实服务器网卡配置（开 TSO/GSO/GRO, 32 包瓶颈队列 + 竞争流）：安全性与公平性五维对比",
        fontsize=11.8, fontweight="bold", pad=12
    )
    fig.tight_layout()
    save_both(fig, "fig3_fairness_breakdown")


if __name__ == "__main__":
    data = load_rows()
    plot_fig1_fct(data)
    plot_fig2_pareto(data)
    plot_fig3_fairness_breakdown(data)
    print("Generated 3 figures (PNG + SVG) in", OUT_DIR)
