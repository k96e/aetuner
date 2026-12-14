# IMX385 HCG 只读确认（现场包）

## 背景（一句话）

传感器寄存器 0x3009 的 bit4 决定 IMX385 用低转换增益（LCG）还是高转换增益（HCG）。离线分析认为驱动只用 LCG，0x3009 应为 0x02。这次只在设备上**读**这个寄存器和几项相关信息，确认离线结论成立，**什么都不改**。分析留到日志发回后再做。

## 安全规则

- 只运行 `sh hcg_probe.sh`。不要运行 `i2cdetect`、`i2cset`、`i2c_write`、`himm`，也不要手动做任何 i2c 写操作。
- 包里的文件全部放在 `/mnt/ram/aetuner_test`（内存盘，重启后清空），不写 /app 或 /xparam，不重启任何进程。
- `snspeek` 只读：每次读取都是一次 I2C 组合读（发寄存器地址，再读回数据）。
- 脚本会自动检查 robcat 的 PID、554 端口、ISP 中断计数，任何一项异常都会以 FAIL 退出。**出现 FAIL 就停下**，不要重试，直接回传。
- 在 telnet 里只敲短命令，不要粘贴长命令行。

## 步骤

下文假定设备 IP 是 192.168.1.138，电脑 IP 是 192.168.1.236，请按实际情况替换。

**1. 传文件。** 在电脑上解压本包，进入解压后的目录（能看到 `bin/`、`onsite/`、`MD5SUMS.device`），执行：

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

最后一行应为 `RESULT: PASS all files verified`。

**2. 白天模式下运行。** 画面为彩色、红外灯不亮时，最好对着静止的场景，执行：

```
sh hcg_probe.sh
```

约 10 秒结束，最后一行是 `RESULT: PASS`、`RESULT: NEED_REVIEW …` 或 `RESULT: FAIL …`。然后把这次的结果改名保存：

```
mv hcg_probe.log hcg_probe_day.log
mv hcg_snspeek.txt hcg_snspeek_day.txt
```

**3. 夜间模式下再运行一次。** 等画面变成黑白、红外灯亮（可以遮住光敏或在暗处等待），然后执行：

```
sh hcg_probe.sh
```

**4. 回传。** 先在电脑上执行：

```
python tools/recv.py 9000 result.tar
```

再在设备上执行：

```
sh collect.sh
nc 192.168.1.236 9000 < /mnt/ram/aetuner_test.tar
```

把 `result.tar` 发回即可。

## 现场快速判断

| 看到的结果 | 处理 |
|---|---|
| `RESULT-HCG: reg3009=0x02 LCG (HCG off)`，并且 `RESULT: PASS` | 符合预期，回传 |
| `RESULT: NEED_REVIEW …` | 能读到传感器，但有某项和预期不同，回传即可 |
| `RESULT: FAIL …`，或画面出现异常 | 停下，不要重试，回传 |
| 日志里有 `md5 … differs` | 回传时请把设备上的 `/app/lib/libsns_imx385.so` 一起发回 |

## 包内文件

| 文件 | 用途 |
|---|---|
| `bin/snspeek` | 只读读取传感器寄存器（ARM / uClibc，只依赖 libc） |
| `onsite/hcg_probe.sh` | 现场脚本：检查驱动库、列出 I2C 信息、用 snspeek 读 5 次、和 /proc 交叉核对 |
| `onsite/common.sh` | 脚本公用函数（健康检查、日志） |
| `onsite/fetch.sh` | 下载并校验 md5 |
| `onsite/collect.sh` | 打包日志 |
| `MD5SUMS.device` | 下载清单 |
| `tools/recv.py` | 电脑端接收回传文件 |
| `tools/tn.py` | 可选：从电脑发送单条 telnet 命令 |
