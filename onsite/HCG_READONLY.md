# HCG_READONLY.md：设备上的只读确认（IMX385 转换增益 / 寄存器 0x3009）

这份文档可以单独阅读，不需要先看其他文档。它说明为什么要做这次确认、离线已经查清了什么、设备上要做哪几件事，以及结果怎么判读。**整个过程只读**：不改传感器、ISP、/app、/xparam，也不重启任何进程。

设备：优络 F3-T-S / UD-6231FWA-E，Hi3516AV200（SDK Hi3519V101 V1.0.4.0），传感器 Sony IMX385，主程序 robcat v3.6.8NF。telnet 23 端口，root 无密码。下文假定设备 IP 是 `192.168.1.138`，操作员电脑 IP 是 `192.168.1.236`；如果不同，请替换。

## 1. 背景：为什么要确认

IMX385 有两档像素转换增益：LCG（低）和 HCG（高），由寄存器 **0x3009 的 bit4（FDG_SEL）** 选择。HCG 大约把转换增益提高到 2 倍，在夜间、高增益下能降低读出噪声。它不会让传感器多收光，白天反而会让高光提前饱和。

海思的 IMX385 驱动（`libsns_imx385.so`）只用 LCG。AE 库和 MPI 都没有切换转换增益的接口，要启用 HCG，只能由第二个进程直接通过 I2C 写这个寄存器。在写之前，必须先在真机上把下面几件事确认清楚，这就是本次只读确认的目的。

## 2. 离线已经查清的事实

分析对象是从设备导出的 `libsns_imx385.so`（md5 `eabc7d5365b646836bcba7155c19b87c`，未 strip）。反汇编证据见 `re/evidence/libsns_imx385_hcg.txt`。

| 项目 | 结论 | 依据 |
|---|---|---|
| 总线和地址 | **`/dev/i2c-0`**，7 位地址 **0x1a**（8 位写法 0x34）；寄存器地址 2 字节，数据 1 字节 | `g_aunImx385BusInfo[0] = 0`；`imx385_i2c_init` 里 `ioctl(fd, I2C_SLAVE_FORCE, 0x1a)`；`imx385_addr_byte = 2`，`imx385_data_byte = 1` |
| 驱动是否读传感器 | **从不读**，`imx385_read_register` 是空函数，直接返回 0 | 反汇编 §1 |
| 0x3009 的初值 | 初始化时写入 **0x02**：FRSEL = 2，**FDG_SEL = 0（LCG）** | `imx385_linear_1080p30_init`，共 56 次写入，第 4 次是 0x3009（§4） |
| 谁会写 0x3009 | 只有传感器初始化函数会写。`imx385_init` 总是调用 1080p30 线性模式的初始化 | §3、§5 |
| 每帧同步写的寄存器 | 只有 6 个：0x3020/0x3021（SHS1，快门）、0x3014/0x3015（增益）、0x3018/0x3019（VMAX，帧长）。**0x3009 不在其中**，所以 AE 运行、慢快门降帧都不会把它改回去 | `cmos_get_sns_regs_info`（§6） |
| 增益表 | 模拟增益 0–29.8 dB（0.1 dB 一档，上限 31744 = /proc 的 MaxAgT），传感器数字增益最多 42 dB；增益寄存器 = 模拟档 + 数字档，上限 720 | `cmos_again_calc_table`、`cmos_dgain_calc_table`、`cmos_gains_update`（§7） |
| 快门换算 | 线性模式下 SHS1 = VMAX − 1 − 曝光行数 | `cmos_inttime_update`（§8） |
| 其他初值 | 0x3000 = 0x00（退出待机），0x3002 = 0x00（主模式启动），0x3005 = 0x01（12 bit），0x300a/0x300b = 0xf0/0x00（黑电平），0x3044 = 0xe1，HMAX（0x301b/0x301c）= 4400 | §4 |

推论：把 0x3009 改成 0x12（保留 FRSEL = 2，置 bit4）之后，只有**传感器重新初始化**时才会被改回。重新初始化发生在 robcat 重启、ISP 重新初始化或图像模式切换时。日夜切换只调用 AE 的 MPI，不会重新初始化传感器。

## 3. 这次要在设备上确认的问题

| 编号 | 问题 | 怎么确认 |
|---|---|---|
| Q1 | 设备上的 `libsns_imx385.so` 和离线分析的是不是同一个文件，robcat 是否真的加载了它 | md5，以及 `/proc/<robcat>/maps` |
| Q2 | 传感器是否在 `/dev/i2c-0`、地址 0x1a 上，能否从第二个进程读到 | snspeek 读黑电平 0x300a = 0xf0 |
| Q3 | 0x3009 的现值是不是 0x02（LCG），并且稳定不变 | snspeek 连续读 5 次 |
| Q4 | 读到的实时寄存器和 ISP 的 /proc 是否一致（确认读到的确实是正在工作的那颗传感器） | 增益寄存器 ≈ /proc 的 Again×Dgain；VMAX−1−SHS1 = /proc 的 Line |
| Q5 | I2C 适配器是否支持 `I2C_RDWR`（组合读）；设备上有哪些 i2c 工具 | snspeek 的结果；脚本列出工具（**只列出，不运行**） |
| Q6 | 白天和夜间（红外）模式下 0x3009 是否都保持 0x02 | 两种模式下各跑一次 |

## 4. 安全说明（务必先读）

**snspeek 做什么**：每次读取都是**一次** `ioctl(I2C_RDWR)`，包含两条消息：先发 2 个字节的寄存器地址，再用重复起始条件读 N 个字节。发出去的地址字节只移动传感器内部的读指针，**程序里没有任何向传感器发送数据字节的代码**。它不调用 `I2C_SLAVE` 或 `I2C_SLAVE_FORCE`，不对设备节点 `write()`，不链接任何海思库（只依赖 libc），不调用 MPI，不访问 `/dev/mem`。如果适配器不支持 `I2C_RDWR`，程序直接退出，**不会**改用其他读法。

**残留风险（低）**：I2C 总线是共用的，ISP 内核驱动每帧都会在这条总线上写快门和增益。正常情况下，内核的 I2C 适配器锁会让两边排队。如果海思的 ISP 驱动绕过这把锁直接操作控制器，两边的传输可能撞在一起，后果是某一帧的增益或快门写错（画面闪一下），或者 snspeek 读到错值。后一种情况会被"5 次读取必须一致"这项检查发现。snspeek 每次采样只读 3 个短块（12、15、1 字节），一共采样 5 次，最后再原样转储一次 0x3000–0x302f（48 字节）和 0x3044，总线占用很少。

**禁止事项**：

- **不要运行 `i2cdetect`**。它会对整条总线上的地址做探测写，可能打扰传感器。
- 不要运行 `i2cset`、`i2c_write`、`himm` 的写操作，也不要运行带 `w` 数据字节的 `i2ctransfer`。
- 在 telnet 里只敲短命令（`sh hcg_probe.sh`），不要粘贴带引号的长命令行。

**中止条件**：脚本会自动检查三项：robcat 的 PID 没变、554 端口在监听、ISP 中断计数在增长。任何一项不满足，脚本会以 FAIL 退出。此时**不要重试**，按第 8 节收集日志发回。

## 5. 准备文件

单独发给现场的精简包可以用 `sh tools/mk_hcg_pack.sh` 生成（`dist/hcg_check.zip`，只含本流程需要的文件，附简短说明 `onsite/hcg_pack_README.md`）。也可以用完整发布包，做法如下。

需要的文件：`bin/snspeek`、`onsite/hcg_probe.sh`、`onsite/common.sh`。它们已经列在 `MD5SUMS.device` 里，用现有的 fetch 流程下载即可。

在操作员电脑上，进入发布包的根目录（能看到 `bin/`、`onsite/`、`MD5SUMS.device`），执行：

```
python -m http.server 8765
```

在设备上（telnet）执行：

```
mkdir -p /mnt/ram/aetuner_test
cd /mnt/ram/aetuner_test
wget http://192.168.1.236:8765/onsite/fetch.sh
sh fetch.sh 192.168.1.236
```

**预期**：每个文件都显示 `ok`，最后一行是 `RESULT: PASS all files verified`。

所有文件都放在 `/mnt/ram/aetuner_test`（tmpfs，重启后清空）。`fetch.sh` 也会下载 aetuner 的其他测试文件，但本流程不会运行它们。

## 6. 步骤

### 步骤 A：白天模式下运行（约 10 秒）

确认画面处于白天模式（彩色，红外灯不亮），然后执行：

```
cd /mnt/ram/aetuner_test
sh hcg_probe.sh
```

脚本依次执行以下操作，全部只读：

1. 找到 `libsns_imx385.so`，计算 md5，并确认 robcat 已加载它（Q1）；
2. 列出 `/dev/i2c*`、适配器名称、robcat 打开的 i2c 文件描述符，列出已安装的 i2c 工具（只列出，不运行），并截取 dmesg 里与 i2c/传感器相关的行（Q5）；
3. 记录 /proc/umap/isp，做一次健康检查；
4. 运行 `snspeek -b 0 -n 5 -i 200 0x3000:0x30 0x3044:1`：读 5 次，每次间隔 200ms，另外原样转储 0x3000–0x302f 和 0x3044（Q2、Q3）；
5. 再记录一次 /proc，再做一次健康检查；
6. 把寄存器和 /proc 交叉核对（Q4），打印 `RESULT-HCG:` 行和最终的 `RESULT:` 行。

日志保存在 `/mnt/ram/aetuner_test/hcg_probe.log`，snspeek 的完整输出在 `hcg_snspeek.txt`。

**判读时尽量让画面静止**（例如对着墙或者遮住镜头）。如果 AE 正在调整，增益和快门的交叉核对可能差几档，结果会是 NEED_REVIEW，但这不代表有问题。

### 步骤 B：夜间模式下再运行一次（Q6）

等设备进入夜间模式（黑白画面，红外灯亮。可以用手遮住光敏电阻或在暗处等待），先把上一次的日志改名，再运行：

```
cd /mnt/ram/aetuner_test
mv hcg_probe.log hcg_probe_day.log
mv hcg_snspeek.txt hcg_snspeek_day.txt
sh hcg_probe.sh
```

两次的 `RESULT-HCG:` 行都应该是 `reg3009=0x02 LCG (HCG off)`。

### 步骤 C（可选）：用设备自带工具交叉验证

只有当步骤 A 列出了 `i2ctransfer` 时才做这一步，并且**只允许**下面这种只读形式：

```
i2ctransfer -y 0 w2@0x1a 0x30 0x09 r1
```

这条命令的意思是：写 2 个字节的地址 0x3009，然后读 1 个字节。预期输出 `0x02`。其他形式（`w3`、`i2cset` 等）都不要用。没有 `i2ctransfer` 就跳过这一步；海思的 `i2c_read` 参数格式没有核实过，也不要用。

## 7. 结果判读

脚本最后一行的含义：

| 结果 | 含义 | 下一步 |
|---|---|---|
| `RESULT: PASS` | Q1–Q4 全部符合离线分析：驱动库一致，`/dev/i2c-0` 上 0x1a 可读，0x3009 = 0x02 且稳定，实时寄存器和 /proc 一致 | 把日志发回。可以进入下一阶段（写 0x3009 的 A/B 实测，另行编写） |
| `RESULT: NEED_REVIEW <原因>` | 能读到传感器，但有某项和预期不同，原因列在后面 | 把日志发回，由开发者判断 |
| `RESULT: FAIL <原因>` | 读不到传感器、身份检查失败（黑电平不是 0xf0，说明总线或地址不对，或者读到了错值），或者健康检查失败 | **停下**，不要重试，把日志发回 |

snspeek 输出（`hcg_snspeek.txt`）的关键行：

| 行 | 预期 | 说明 |
|---|---|---|
| `SAMPLE n: 3000=00 3002=00 3005=01 3007=00 3009=02 300a=f0 300b=00 3044=e1 \| GAIN=… VMAX=… HMAX=4400 SHS1=… -> lines=…` | 5 行，前半部分完全相同 | GAIN、VMAX、SHS1 随 AE 变化，可以不同 |
| `CHECK PASS black level …` | PASS | 这是身份检查：总线、地址、芯片都对 |
| `CHECK PASS 0x3000 STANDBY = 0x00` | PASS | 传感器正在出图 |
| `CHECK … 0x3009 = 0x02` | PASS | WARN 表示 0x3009 被其他程序改过，或者驱动版本不同 |
| `CHECK PASS 0x3009/0x300a identical in all 5 readable sample(s)` | PASS | FAIL 说明读取不可靠（可能和 ISP 的写入撞车） |
| `HCG: reg3009=0x02 FDG_SEL(bit4)=0 FRSEL(bits1:0)=2 -> LCG (HCG off)` | 如左 | Q3 的答案 |
| `SNSPEEK: OK (10 checks, 0 fatal)` | OK | 退出码：0 OK，1 身份检查失败，2 读不到或适配器不支持 `I2C_RDWR` |
| `SNSPEEK: ERROR adapter refused I2C_RDWR` | 不应出现 | 出现时记下来。下一阶段要换读法（需要另行评估），本阶段到此为止 |

`hcg_probe.log` 里还要看这几行：

- `library: /app/lib/libsns_imx385.so md5 …` 和 `md5 matches the analysed copy`（Q1）；如果 md5 不同，离线结论不能直接用，需要把设备上的这个文件发回；
- `robcat maps: …libsns_imx385.so`（Q1）；
- `/dev/i2c-0`、适配器名称，以及 `robcat holds /dev/i2c-0`（如果有这一行）（Q2、Q5）；
- `GAIN register … expected ~…` 后面的 `gain matches`，以及 `shutter matches`（Q4）；
- 列出的 i2c 工具（Q5）。

## 8. 回传

```
cd /mnt/ram/aetuner_test
sh collect.sh
```

在电脑上执行 `python tools/recv.py 9000 result.tar`，然后在设备上执行 `nc 192.168.1.236 9000 < /mnt/ram/aetuner_test.tar`。

包里会包含 `hcg_*.log`、`hcg_*.txt`、`hcg_isp_before.txt`、`hcg_isp_after.txt`，以及当时的 /proc 和 dmesg。如果步骤 B 也做了，`hcg_probe_day.log` 和 `hcg_snspeek_day.txt` 会一起打包（collect.sh 会收集目录下所有的 .log 和 .txt）。

如果 md5 和离线分析的不一致，请把设备上的 `libsns_imx385.so` 单独发回。

## 9. 附：离线测试

`sh tests/onsite_flow.sh . devroot 1` 会在宿主机上用 qemu 运行 `hcg_probe.sh`。它用模拟的寄存器文件（`tests/snspeek_regs.txt`，按驱动初值和 `tests/proc_umap_isp.txt` 编写）代替 `/dev/i2c-0`，验证脚本流程、交叉核对和结果判断。黑电平错误的情况用 `tests/snspeek_regs_badid.txt` 测试，结果应为 FAIL。在 qemu 里还核对过：snspeek 对 i2c 设备只发出 `ioctl 0x707`（`I2C_RDWR`），适配器拒绝时以退出码 2 停止。
