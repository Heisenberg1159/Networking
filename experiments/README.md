# AdaSUSS：闭环 BDP 瞄准与软着陆慢启动实验

> 原始上游仓库：[https://github.com/SUSSdeveloper/SUSSprg](https://github.com/SUSSdeveloper/SUSSprg)（SIGCOMM 2024 SUSS）  
> 详细技术报告（面向队友与 AI Agent 快速上手）：[技术报告.md](./技术报告.md)

基于 Linux 5.19.10（发送端 CUBIC，接收端 Reno），在同一内核中提供 3 组可一键切换的对照模式（`/sys/module/tcp_cubic/parameters/`）：

| 参数 | 含义 |
|---|---|
| `suss` | `0` = 原生 CUBIC；`1` = 仅端口 80 启用 SUSS/AdaSUSS；`2` = 全端口启用 |
| `suss_ada` | `0` = SIGCOMM'24 原版 SUSS；`1` = **AdaSUSS**（闭环 BDP 瞄准 + 连续自适应增益 + 全程平滑 EDT Pacing + 软着陆） |
| `suss_rwnd_inflate` | 原版 SUSS 的通告窗口放大开关（AdaSUSS 强制为 `0`，严格遵守对端真实 `rwnd`） |
| `suss_max` | 最大等效 4x 跳跃额度（默认 `3`） |

## 复现方式（WSL Ubuntu / Linux 5.19.10）

```bash
cd /mnt/e/CODE/SUSSprg
uname -r
sudo python3 experiments/benchmark_adasuss.py --trials 4 \
    --output experiments/results/adasuss-final.csv
python3 -m unittest experiments/test_adasuss_harness.py -v
```

## 实测结果汇总（[adasuss-final.csv](results/adasuss-final.csv)）

除 `constrained_rcv` 额外对比原论文窗口放大模式外，所有对照均统一 `suss_rwnd_inflate=0` 遵守真实接收窗口。

### 1. 空闲与分块/低延迟场景（全部 0 重传、0 丢包，开启 TSO/GSO/GRO）

| 场景 | `CUBIC` FCT | 原版 `SUSS` FCT | **`AdaSUSS` FCT** | 相对 `CUBIC` / 原版 `SUSS` |
|---|---:|---:|---:|---|
| `joined_100m_100ms`（100 Mb/s, 100 ms, 2 MB） | 0.918 s | 0.694 s | **0.695 s** | **-24.3%** / 持平（+1 ms） |
| `split_100m_100ms`（HTTP 头/正文分离写） | 0.926 s | 0.925 s *(失效)* | **0.741 s** | **-20.0% / -19.9%** |
| `chunked_100m_100ms`（应用分块停顿 265 ms） | 1.083 s | 1.083 s *(失效)* | **0.907 s** | **-16.3% / -16.3%**（纯传输 **-21.5%**） |
| `low_rtt_100m_5ms`（100 Mb/s, **5 ms RTT**, 1 MB） | 0.103 s | 0.103 s *(禁用)* | **0.100 s** | 打破 10 ms 限制，启动开销降 **~17%** |

### 2. 浅队列拥塞 + 竞争流共存（50 Mb/s, 100 ms RTT, 32 包瓶颈队列 + 并发 CUBIC）

| 场景 | Variant | FCT (s) | 发送端重传 | 瓶颈丢包 | 竞争流 RTT | 竞争流重传 | 竞争流吞吐 |
|---|---|---:|---:|---:|---:|---:|---:|
| `queued_q32_off`（关卸载） | `CUBIC` | 1.726 | 42.0 | 42.0 | 101.0 ms | 0.0 | 13.79 Mb/s |
| `queued_q32_off` | 原版 `SUSS` | 0.958 | 50.5 | 52.5 | 101.0 ms | 1.5 | 12.49 Mb/s |
| `queued_q32_off` | **`AdaSUSS`** | **1.341** | **13.0 (-74%)** | **13.0 (-75%)** | **100.9 ms** | **0.0** | **13.86 Mb/s** |
| `queued_q32_on`（开 TSO/GSO/GRO） | `CUBIC` | 1.230 | 30.0 | 42.5 | 102.2 ms | 55.0 | 20.34 Mb/s |
| `queued_q32_on` | 原版 `SUSS` | 0.882 | 108.5 | 102.5 | 110.8 ms | 143.5 | 16.39 Mb/s |
| `queued_q32_on` | **`AdaSUSS`** | **1.245** | **16.0 (-85%)** | **16.0 (-84%)** | **101.1 ms (排队 -90%)** | **27.5 (-81%)** | **19.83 Mb/s (+21%)** |
