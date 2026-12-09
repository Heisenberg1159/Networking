# AdaSUSS: BDP-Guided Soft-Landing Extension to SUSS (Linux 5.19.10)

> **Upstream Source Repository / 原始代码仓库**：本项目基于 SIGCOMM 2024 论文 *SUSS: Improving TCP Performance by Speeding Up Slow-Start* 的官方开源仓库 [SUSSdeveloper/SUSSprg](https://github.com/SUSSdeveloper/SUSSprg)（基线提交 `66427c3`）进行改进与扩展。

## AdaSUSS 改进摘要

针对原版 SUSS 在真实 Web 分块写、低延迟链路、浅队列+竞争流+网卡卸载（TSO/GSO/GRO）以及通告窗口合规性四个维度的结构性缺陷，我们在 `sourceCode/linux-5.19.10/suss/` 中实现了 **AdaSUSS**（通过 `/sys/module/tcp_cubic/parameters/suss_ada=1` 一键切换，同时保留原版 SUSS 作为对照基线）：

1. **闭环带宽与 BDP 估计**：结合实际连续发送区间 ACK 离散率与内核 `delivery_rate` 样本（下行 3:1 快跟踪），打破原版 `RTT > 10 ms` 限制（支持 `RTT >= 0.5 ms`）。
2. **连续自适应增益 + BDP 软着陆**：以 $W_{\text{next}} = \min(0.85 \cdot \widehat{\text{BDP}}, 4 \cdot \text{flight})$ 替代原版“非 2 即 4”离散暴冲；触达目标 BDP 或轮中排队抬升（1.5–4.0 ms）时平稳交接给 CUBIC CA。
3. **慢启动全程平滑 EDT Pacing**：消除原版“蓝包突发 + 25 ms 空等 + 红包突发”的割裂，天然适配 TSO/GSO/GRO。
4. **执行感知重试 + 严格遵守真实 `rwnd`**：`app_limited`/分块停顿标记样本不足并自动恢复，强制关闭原版 `tcp_input.c:3578` 窗口伪造放大，并支持 `suss=2` 全端口启用。

### 核心实验结果与图表

完整实验脚本、单元测试与原始数据见 [experiments/README.md](./experiments/README.md)、[experiments/benchmark_adasuss.py](./experiments/benchmark_adasuss.py)、[experiments/plot_adasuss.py](./experiments/plot_adasuss.py) 与 [experiments/results/adasuss-final.csv](./experiments/results/adasuss-final.csv)。

![FCT Comparison](./experiments/figures/fig1_fct_scenarios.png)

![FCT vs Retransmissions and Competing-Flow Fairness](./experiments/figures/fig2_pareto_tradeoff.png)

---

# Original SUSS README

# SUSS: Improving TCP Performance by Speeding Up Slow Start


## Table of Contents
1. [Overview](#overview)
2. [List of Modifications in the Linux Source Code](#list-of-modifications-in-the-linux-source-code)
3. [Installation Guide](#installation-guide)
4. [Working with SUSS](#working-with-suss)
5. [Contact Us](#contact-us)
6. [References](#references)

### Overview
Welcome to SUSS (Speeding Up Slow Start), an open-source project aimed at tackling the issue of bandwidth under-utilization during the TCP slow-start phase. Our lightweight sender-side add-on, compatible with CUBIC [1] and implemented in Linux kernel 5.19.10, focuses on reducing flow completion time (FCT), a vital performance metric for the Internet end-users [2].
With SUSS, users simply need to apply the changes to the Linux kernel's source code and recompile it for seamless integration. This README provides an installation guide and excerpts from our paper, _SUSS: Improving TCP Performance by Speeding Up Slow-Start_, published in SIGCOMM 2024. For a comprehensive understanding of SUSS, including its theoretical foundation and performance evaluation, please refer to the [paper](./SUSS_SIGCOMM2024.pdf).
We value community contributions and will share the contributing guidelines shortly. Join us in optimizing TCP connections for faster, more efficient data transfer.


### List of Modifications in the Linux Source Code
SUSS introduces multiple modifications to the Linux TCP source code. <b>We also added lines of code for logging and performance tracking, which can be removed in the final product.</b> The original Linux files can be found in the `sourceCode/linux-VER/orig` directory, while the altered versions are stored in the `sourceCode/linux-VER/suss` directory within the project.
These changes are as follows:

- a) In the file `tcp.h`, SUSS defines a set of global variables within the `struct tcp_sock`.
- b) The slow-start mechanism of CUBIC has been altered by SUSS in the file `tcp_cubic.c`.
- c) SUSS has made a small modification to the file `tcp_output.c` to enable data transmission during the pacing period.
- d) In the file `tcp_input.c`, which deals with incoming acknowledgments (ACKs), SUSS adds a few lines of code.
- e) To assign a random ID for each test, a few lines of code have been added to the file `tcp_cong.c`.

You can identify SUSS's specific modifications in the Linux source code by searching for the "`/* suss`" comments in the files located in the `sourceCode/linux-VER/suss` directory.


### Installation Guide
SUSS is currently implemented in Linux kernel 5.19.10 and 6.8.4. We recommend using a Debian-based Linux distribution: we have been using Ubuntu. Since SUSS is a server-side approach, no changes need to be applied at the client side.
The simple installation process involves the following steps:
1. Prepare a Linux server. We recommend Ubuntu Server 24.04 LTS; you can download the ISO file from [here](https://old-releases.ubuntu.com/releases/24.04/ubuntu-24.04-live-server-amd64.iso).

2. Update the local package index and install necessary build tools:
   <pre>
   sudo apt-get update
   sudo apt-get install -y build-essential libncurses-dev libssl-dev make gcc gawk flex  \
			   openssl dkms libelf-dev libudev-dev  libpci-dev libiberty-dev \
			   bison autoconf llvm zstd dwarves bc
   </pre>

3. Install the Linux source package from the repository, then navigate to the source directory and extract the files.
   <pre>
   sudo apt-get install linux-source-6.8.0=6.8.0-51.52
   cd /usr/src
   sudo tar -xvf linux-source-6.8.0.tar.bz2
   </pre>

4. Copy the current kernel configuration file from the boot directory to the extracted directory, renaming it as `.config`. This step ensures that the existing kernel settings are preserved and used as a baseline for further configuration. 
   <pre>
   cd /usr/src/linux-source-6.8.0/
   sudo cp /boot/config-$(uname -r) .config
   sudo make oldconfig
   </pre>

5. Open the `.config` file located at `/usr/src/linux-source-6.8.0` with a text editor and find keys of `CONFIG_SYSTEM_TRUSTED_KEYS` and `CONFIG_SYSTEM_REVOCATION_KEYS` and empty their values.


6. Prior to compiling the kernel, download the `sourceCode` directory from the project and replace the corresponding files with the modified ones. In this example, run:
   <pre>
   sudo cp  sourceCode/linux-6.8/suss/tcp_cubic.c   /usr/src/linux-source-6.8.0/net/ipv4/tcp_cubic.c
   sudo cp  sourceCode/linux-6.8/suss/tcp_input.c   /usr/src/linux-source-6.8.0/net/ipv4/tcp_input.c
   sudo cp  sourceCode/linux-6.8/suss/tcp_output.c  /usr/src/linux-source-6.8.0/net/ipv4/tcp_output.c
   sudo cp  sourceCode/linux-6.8/suss/tcp_cong.c    /usr/src/linux-source-6.8.0/net/ipv4/tcp_cong.c
   sudo cp  sourceCode/linux-6.8/suss/tcp.h         /usr/src/linux-source-6.8.0/include/linux/tcp.h
   </pre>
      
7. Compile the kernel:
   <pre>
   cd /usr/src/linux-source-6.8.0/
   sudo make -j $(nproc)
   </pre>
   <br>The compilation process may take some time, depending on your system's hardware.

8. After successful compilation, install the new kernel using:
   <pre>
   sudo make modules_install -j $(nproc)
   sudo make install
   </pre>
   <br>This will install the kernel image, kernel modules, and update the bootloader configuration.

9. Update GRUB Configuration:
   <pre>
   sudo update-grub
   </pre>

10. After the installation and GRUB configuration update, reboot your system to use the newly compiled kernel:
   <pre>
   sudo reboot
   </pre>
If the server fails to boot with the new kernel, enter the BIOS settings and disable the Secure Boot option.

11. To verify a successful installation, confirm that `suss` appears in the output of:
   <pre>
   ls /sys/module/tcp_cubic/parameters
   </pre>
Please note that the value of the module parameter `suss` indicates whether SUSS is enabled (`1`) or disabled (`0`).

### Working with SUSS
Please see [usageGuide](./usageGuide).

### Contact Us
For questions, feedback, or issues related to this project, feel free to reach out to **Mahdi Arghavani** via email: ma.arghavani[at]yahoo.com

### References
1. S. Ha, I. Rhee, and L. Xu, “CUBIC: a new TCP-friendly high-speed TCP variant,” ACM SIGOPS operating systems review, vol. 42, no. 5, pp. 64–74, 2008.
2. N. Dukkipati and N. McKeown, “Why Flow-Completion Time is the Right Metric for Congestion Control,” ACM SIGCOMM Computer Communication Review, vol. 36, no. 1, pp. 59–63, 2006.

