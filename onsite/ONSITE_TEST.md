# ONSITE_TEST.md：现场测试步骤（给操作员）

设备：`192.168.1.138`，telnet 23 端口，root 无密码。操作员电脑当前是 Windows，IP `192.168.1.236`，需要装好 Python 3。

## 本版（1.1.0）与上一轮的不同

上一轮报告的 4 个 P0 都已修改，现场请重点确认：

1. **30ms 真正生效**（P0-1）：02 修改后 `Line` 约 **1013**，`MaxLineT` 约 **1015**。上一轮是 675 行（20ms）。aetuner 打印的 `RESULT: OK exp_max=30060 (AE limit 30000, measured …)` 中，measured 应约为 29988。
2. **单次写入和恢复不再被 robcat 改回**（P0-2）：`--once` 和 `--once --restore` 写入后会持续校验 3 秒，所以每次调用要多花 3 秒以上。日志里如果出现 `robcat reverted the write N time(s)`，说明竞争确实发生了，并且已经处理。02 和 03 恢复后，都会**再等 10 秒复查**一次路线。
3. **基线不再被污染**（P0-3）：测试目录里多了 `aetuner.state`（tmpfs）。如果目录里有上一轮留下的 `aetuner.orig`，fetch.sh 会把它改名为 `aetuner.orig.from_1.0.0`，不再使用。
4. **lo 不需要启用**（P0-4）：脚本通过本机套接字 `/mnt/ram/aetuner_test/aetuner.sock` 调用 API。**不要**手动 `ifconfig lo up`。电脑上用 curl 或浏览器访问 `http://192.168.1.138:8899/` 仍然可以。

## 0. 先读这几条（安全规则）

- **所有命令都写在脚本里**，在 telnet 里只敲 `sh xx.sh` 这种短命令。不要把带引号的长命令行粘贴进 telnet（之前就因为引号丢失，误启动了第二个 robcat）。用 `tools/tn.py` 发命令时也一样：每次只发一条短命令。
- 测试包**不会**执行 robcat，也不会执行任何未知程序。除了 `/xparam/customized/wd` 之外**不写 /xparam**。**只有 04 会写 /app**，其余步骤的文件都放在 `/mnt/ram/aetuner_test/`（tmpfs，重启就清空）。
- 每一步都会打印 `RESULT: PASS`、`RESULT: FAIL <原因>` 或 `RESULT: NEED_REVIEW <原因>`，日志保存在 `/mnt/ram/aetuner_test/<步骤>.log`。
- **只要出现 FAIL，就停在那一步**，执行 `sh collect.sh`，把结果发回（见第 7 节），不要继续下一步。
- 每一步都会自动检查三项“健康状态”：robcat 的 PID 没变、554 端口在监听、ISP 中断计数在增长。任何一项不满足，脚本会自动恢复参数，然后以 FAIL 退出。
- 观察画面：在电脑上用 VLC 打开 `rtsp://admin:Ulucu888@192.168.1.138:554/0`，全程开着。测试暗场景时，用手或盒子**遮住镜头**。

## 1. 传文件

在电脑上，进入发布包的根目录（能看到 `bin/`、`conf/`、`onsite/`、`MD5SUMS.device`），执行：

```
python -m http.server 8765
```

在设备上（telnet），依次输入：

```
mkdir -p /mnt/ram/aetuner_test
cd /mnt/ram/aetuner_test
wget http://192.168.1.236:8765/onsite/fetch.sh
sh fetch.sh 192.168.1.236
```

**预期**：每个文件都显示 `ok`，最后一行是 `RESULT: PASS all files verified`。出现 `BAD` 说明下载不完整，重新执行 `sh fetch.sh 192.168.1.236`。

下面所有步骤都在 `/mnt/ram/aetuner_test` 目录下执行。

## 2. 步骤 01：只读探针（约 10 秒）

```
sh 01_probe.sh
```

这一步做什么：执行 `echo n > /xparam/customized/wd`（测试期间禁止 wd.sh 重启设备），然后运行 `aeprobe`。aeprobe 只调用 Get 和 Query，并以只读方式映射 VirtReg，**不写任何参数**。

**通过条件**：最后一行是 `RESULT: PASS`。日志中的 `CHECK` 行应该全部是 `PASS`，其中包括：

- MPI 的 Get、RouteEx、Query 返回码都是 `0x0`；
- `ISP_EXPOSURE_ATTR_S: MPI == raw VirtReg decode`：这是在**设备上**做的 ABI 交叉验证；
- `route_ex node count 5`，`proc route nodes 5 == route_ex`；
- `antiflicker enabled at 50 Hz`；
- `proc MaxAgT 31744 == AGainRange.Max 31744`；
- `ISP interrupt count increasing`。

`proc "AnFlick" column … == enAEMode` 这一项现在只是 `WARN` 级别：/proc 里叫 AnFlick 的那一列显示的其实是 AE 模式（ABI_CHECK §10），上一轮它报了 FAIL。另外请记下这一行：`INFO antiflicker shutter limit: ExpTimeRange.Max 10000 us -> AE limit 10000 us …`。

**中止条件**：出现任何 `CHECK FAIL`、aeprobe 崩溃（没有打印 `PROBE:` 行），或者健康检查失败。此时**停止**，执行 `sh collect.sh` 并把结果发回。

请留意这一行，它告诉开发者 IntTime 的单位：`INFO route IntTime unit: ...`。

## 3. 步骤 02：单次修改再恢复（约 30 秒，需要遮住镜头）

先**遮住镜头**，等 5 秒让画面变暗，然后执行：

```
sh 02_once.sh
```

这一步做什么：`aetuner --once` 请求快门上限 40000µs。抗闪开启时，它实际写入 30060µs（3 个 10ms 再加 2 行余量），同时写入自动路线，并校验 3 秒不被改回；等 5 秒后记录 proc；再执行 `aetuner --once --restore` 恢复出厂值（同样校验 3 秒）；3 秒后记录一次，10 秒后再复查一次。

**判断方法**：看日志里的 `before`、`after apply`、`after restore`、`restore +13 s` 四组 `Again/Dgain/IspDg/SysGain/Iso/Line`：

- 修改后 `Line` 应该从 **337** 升到 **约 1013**（29988µs），`MaxLineT` 约 **1015**。抗闪开启时上限就是 30ms，这是 AE 库的规则，原因见 README 第 6 节。同时 `SysGain` 应该明显下降，约为原来的 1/3；
- aetuner 的输出中不应出现 `WARNING: shutter limit not reached`；
- 恢复后**以及 13 秒后**，route 都应该是出厂的 5 个节点：`1:1024…;1:16384…;337:16384…;337:16384:16384…;337:16384:16384:4096;`，`MaxLineT` 回到 338；
- 最后一行是 `RESULT: PASS`。如果显示 `NEED_REVIEW scene too bright`，说明没有遮住镜头，遮好后重新执行。

然后测试关闭抗闪的情况（应该能达到 40ms）：

```
sh 02_once.sh af0
```

**预期**：`Line` 从 337 升到 **约 1349**，`MaxLineT` 约 1351，SysGain 约为原来的 1/4（上一轮这一项已经 PASS）。此时请观察 VLC 画面是否出现横向滚动的条纹（灯光频闪）。如果有，在结果里注明。

**中止条件**：`RESULT: FAIL`，或者 VLC 画面卡住、断流。

## 4. 步骤 03：常驻进程测试（约 10 分钟，前半段请遮住镜头）

```
sh 03_daemon.sh
```

想缩短时间可以执行 `sh 03_daemon.sh 5`，单位是分钟，最少 3 分钟。

这一步做什么：在前台启动常驻进程。它只使用 `/mnt/ram` 下的文件，不写 NAND。脚本会依次执行：

| 阶段 | 内容 |
|---|---|
| A | 启动并完成首次写入；6 秒后检查快门上限是否真正生效（`exp_limit_ok=1`） |
| B | 调用每个 API；非法参数应被拒绝；把快门上限依次改为 20ms、40ms |
| C | 模拟 robcat 改回参数：用第二个进程以 `hold_ms=0` 写回一次出厂值（和 robcat 的单次改回一样），常驻进程应在约 1 秒内重新写入 |
| D | 慢快门 60 秒 |
| — | `/api/restore`：等后台守护结束（`guard=0`），记录路线，10 秒后再复查一次；然后 `/api/enable?on=1` |
| E | 每 30 秒记录一次状态，同时记录 aetuner 的内存占用 VmRSS |
| F | 发送 SIGTERM（退出恢复会校验 3 秒），确认参数恢复，13 秒后再复查一次 |

**判断方法**：

- 每 30 秒一行 `status:`，其中 `enforcing=1`，`range_max` 等于目标值（40ms 请求对应 30060）；紧跟的一行 `AE limit expected=30000 measured=29988 ok=1`；
- C 阶段打印 `revert detected (a -> b) and re-applied`；
- D 阶段（遮住镜头）的 `fps` 应该**低于 25**，例如 12.5。VLC 画面会变卡，属于正常现象。日志里的 `ae_report` 也会显示 proc 的 fps；
- `/api/restore` 之后、10 秒后，以及 F 阶段退出后、13 秒后，route 都是出厂值；
- E 阶段的 `VmRSS` 应该保持稳定，不能持续上涨；
- 最后一行是 `RESULT: PASS`。显示 `NEED_REVIEW` 时，请把日志发回。

你也可以在电脑浏览器打开 `http://192.168.1.138:8899/`，看实时状态页。

**中止条件**：脚本打印 `ABORT`，或者 VLC 断流超过 10 秒。脚本会自动发送 SIGTERM 恢复参数。如果 telnet 断开了，重新连上后执行 `sh 99_rollback.sh`。

## 5. 步骤 04：安装开机自启（会写 /app）

前面 01 到 03 都是 PASS，并且开发者确认过之后，才执行这一步：

```
sh 04_install.sh
```

这一步做什么：

- 备份 `/app/scripts/app_start.sh` 为 `app_start.sh.orig`；
- 安装 `/app/bin/aetuner` 和 `/app/config/aetuner.conf`；
- 把测试时拍下的 robcat 快照复制到 `/app/config/aetuner.orig`；
- 在 `$ROBCAT &` 之后插入下面这一段：

```
# aetuner: exposure override (skipped when /app/config/aetuner.disable exists)
if [ -x /app/bin/aetuner ] && [ ! -f /app/config/aetuner.disable ]; then
    ( sleep 30; /app/bin/aetuner -c /app/config/aetuner.conf >/mnt/ram/aetuner.boot.log 2>&1 ) &
fi
# aetuner: end
```

aetuner 的运行日志写在 `/mnt/ram/aetuner.log`，大小限制 256KB，超过后自动轮转。`aetuner.boot.log` 只记录启动阶段的异常。

**预期**：`RESULT: PASS installed`，打印出的 app_start.sh 片段与上面一致。然后执行 `reboot`。

**重启后的验收**（规格第 8 节）：

1. 开机约 1 分钟后，执行 `pidof aetuner` 能看到进程；执行 `cat /mnt/ram/aetuner.log`，能看到 `ISP ready`、`snapshot`、`target` 这几行；
2. 遮住镜头后，`cat /proc/umap/isp` 里的 `Line` 约为 1013（如果在配置里关了抗闪，则约为 1349）；`/app/bin/aetuner --http GET /api/status` 里 `exp_limit_ok` 为 1；
3. `curl http://192.168.1.138:8899/api/status` 能正常返回，也可以直接用浏览器打开。设备本机用 `/app/bin/aetuner --http GET /api/status`（走 `/mnt/ram/aetuner.sock`，不需要 lo）；
4. 用 `curl -X POST http://192.168.1.138:8899/api/restore` 恢复出厂，再用 `curl -X POST "http://192.168.1.138:8899/api/enable?on=1"` 重新接管，两次都能看到参数变化；
5. 执行 `touch /app/config/aetuner.disable` 后重启，aetuner 不应启动；执行 `rm /app/config/aetuner.disable` 后再重启，它又会启动；
6. 连续运行 24 小时后，再执行一次 `sh collect.sh`，检查 robcat 没有重启（PID 和 uptime 一致）、`overwrite_count` 合理、内存稳定。

## 6. 回滚与应急

| 情况 | 操作 |
|---|---|
| 想马上恢复原厂效果 | `curl -X POST http://192.168.1.138:8899/api/restore`，或者执行 `killall aetuner`（退出时会自动恢复） |
| 彻底停用 | 执行 `touch /app/config/aetuner.disable` 后 `reboot`；或者执行 `sh 99_rollback.sh` |
| 完全卸载、回到出厂状态 | `sh 99_rollback.sh`：停止 aetuner，恢复 app_start.sh，删除安装的文件，执行 `echo y > /xparam/customized/wd` |
| 设备反复重启 | 开机后 telnet 很快就能连上，而 aetuner 要延迟 30 秒才启动。在这段时间里执行 `touch /app/config/aetuner.disable`，然后再执行 `sh 99_rollback.sh`。注意 /mnt/ram 重启后会清空，需要先用 fetch.sh 重新下载测试包 |
| 测试结束后不安装 | 执行 `echo y > /xparam/customized/wd`（重启后 wd.sh 也会自动写回 y） |

本测试**不涉及刷写 flash**。

## 7. 结果回传

在设备上执行：

```
sh collect.sh
```

它会生成 `/mnt/ram/aetuner_test.tar`，内容包括所有步骤的日志、proc（1.6.0 起另有 `/proc/umap/vpss`）、media-mem、dmesg 尾部和 ps 输出。

在电脑上（tools 目录），执行：

```
python recv.py 9000 result.tar
```

然后在设备上执行：

```
nc 192.168.1.236 9000 < /mnt/ram/aetuner_test.tar
```

把 `result.tar` 交给开发者。请同时附上 VLC 画面的观察结果：是否出现过断流、频闪条纹，以及走动的人是否有拖影。

## 8. 开发者可能额外请你执行的只读命令

- `sh /mnt/ram/aetuner_test/vreg_dump.sh`（附件 tools 里的脚本，只读导出 VirtReg）：分别在遮住和不遮镜头的情况下各执行一次；
- `./aeprobe` 单独执行（只读，随时可以执行）。
- `cat /proc/umap/vpss`（只读）：1.6.0 的 3DNR 开关是否生效，看 `VPSS GRP ATTR` 和 `VPSS NR PARAM` 两节的 `NrEn`（Y 开 / N 关），与 `aetuner --http GET /api/nr3d` 的 `on` 对照。
