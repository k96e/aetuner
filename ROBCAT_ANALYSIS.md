# ROBCAT_ANALYSIS.md：robcat 何时改写曝光参数

分析对象：`/app/bin/robcat`，固件 v3.6.8NF，4.2MB，非 PIC 的 EXEC，只有 `.dynsym`，没有静态符号表。

定位方法：

- MPI 函数：用归一化指令序列做签名匹配（见 `ABI_CHECK.md` §7），得到 `SetExposureAttr = 0x39b700`、`GetExposureAttr = 0x39c320`、`SetAERouteAttrEx = 0x39de18`、`GetAERouteAttrEx = 0x39e1ec`、`QueryExposureInfo = 0x39c92c`。
- 调用者：找出所有 `bl <地址>`，再通过 movw/movt 引用的字符串（`__FUNCTION__`、日志文本）识别所在函数。

所有地址和原始片段见 `re/evidence/robcat_callers.txt` 和 `robcat_annotated_excerpts.txt`。

## 1. 总表

| # | robcat 内的位置 | 何时触发 | 调用 | 改写的字段 | 对 aetuner 的影响 |
|---|---|---|---|---|---|
| 1 | `ISP_Init` 后（0x19d6c，`media.c` 的 ISP 线程初始化） | **开机一次** | Get → Set | `stAntiflicker = {bEnable=1, u8Frequency=50, enMode=1(AUTO)}`（`1a4e8`），打印 “`HI_MPI_ISP_SetExposureAttr stAntiflicker success!`” | 发生在 aetuner 启动之前（aetuner 有 30s 延迟，还要等 ISP 就绪，再等 settle） |
| 2 | **`Sony385_SetDayParam`**（0x21274，传感器操作表 +8） | 开机（`media_sys_init`，日模式时）+ **每次切换到白天** | Get Exp、Get RouteEx → Set Exp → Set RouteEx | **`stExpTimeRange.u32Max = 10000`**、`bAERouteExValid = 1`、`u8Speed = 64`、`u8MaxHistOffset = 16`、`u8Compensation = 68`、au8Weight（memcpy 255 字节）；**RouteEx 写死 5 个节点**：`30:1024:1024:1024; 30:16384:1024:1024; 10000:16384:1024:1024; 10000:16384:16384:1024; 10000:16384:16384:4096`（`21c6c..21d08`，另外两个未启用的节点是 `40000:16384:16384:1024` 和 `40000:16384:20013:2048`） | **这就是问题根源**。每次日夜切换回白天都会覆盖我们的上限和路线，由轮询机制在 1 个周期（1 秒）内重写 |
| 3 | `Sony385_SetNightParam`（0x21e54，操作表 +4） | 切换到夜间（开机时如果是夜模式也会调用） | Get → Set | `enAEStrategyMode = 0`、`stSysGainRange.u32Max = 445888`、`u32GainThreshold = 1459904`、`u8Speed = 64`、`stISPDGainRange.u32Max = 1024`、`u16EVBias = 900`、`u16HistRatioSlope = 128`、`u8MaxHistOffset = 128`、`u8Compensation = 39` | **不动快门范围和路线**。它会改 SysGain 上限和 ISPDGain 上限，这两项在 aetuner 受控字段里，所以会被重写。夜间如果想保留 robcat 的值，把 `sysgain_max` 和 `ispdgain_max` 设成 `keep` |
| 4 | **`Sony385_ISO_SetGrpParam`**（0x1f95c，由线程 0x20dd4 执行 `for(;;){f(); usleep(40000);}`） | **周期执行，约每 40ms 一次**，只在白天模式（`[0x438da0] != 2`）且某个开关打开时才 Get | Query → Get → Set（ISO 档位变化时 Set，20ms 后可能再 Set 一次） | 按 ISO 查表改：**`u8Compensation`**、**`u16EVBias`**（ISO ≤ 9999 时为 1400，否则为 1024）、`enAEStrategyMode`、`u8MaxHistOffset`、`u16HistRatioSlope`（`206cc..2086c`）。同一函数还按档位写 VPSS 3DNR 强度（`HI_MPI_VPSS_SetGrpNRSParam`，NRS V3，见 `VPSS_3DNR.md`），以及 DRC、去雾、YUV 锐化、Gamma（字符串证据） | 采用 Get→改→Set，**会把我们的快门范围原样带回去**。但它的 Get 和 Set 之间间隔若干毫秒，如果 aetuner 正好在这段时间里 Set，就会被它用旧值覆盖，轮询会兜底。这也说明 compensation 和 ev_bias **必须默认 keep**，否则会和它每 40ms 抢一次写 |
| 5 | 人脸跟踪曝光（0x578e0，由 `fs_handle_faces` 调用，位于 0x559e8） | 检测到人脸、画面过亮、或连续 N 帧没有人脸时 | Get → Set | `u16EVBias`、`u8Compensation`（日志 “Target(%d) => (%d)”）、`u8Speed`、`u16BlackSpeedBias` | 同上，属于非受控字段，aetuner 不干预 |
| 6 | `media_set_antiflicker`（0x1cc88） | 本地或云端配置 “antiflicker” 命令（`EIPC_CMD_REQ_ANTIFLICKER`） | Get → Set | `stAntiflicker.*` | aetuner 默认控制 `antiflicker_en` 和 `freq`。用户在 App 上改抗闪后会被 aetuner 改回，如果希望由 App 决定，把这两项设成 `keep` |
| 7 | `media_set_ae_attr`（0x1dd68） | 云端或 Web 的曝光设置（JSON 命令处理函数位于 0x41ed8，调用点 0x428c8） | Get → Set | 手动模式：`enOpType = MANUAL`，`stManual` 的曝光时间和增益；自动模式：**`stExpTimeRange.u32Max/u32Min`** 取自参数 | 会覆盖快门范围，由轮询重写。在手动模式下 aetuner 的范围不起作用，enOpType 不在受控字段里 |
| 8 | `Sony385_SetFaceExpMode`（0x2212c，操作表 +20） | 开机后调用 `(1)`；云端“抓拍区域”设置（`fs_update_facectrl`） | 无 MPI 调用 | 只设置全局标志 `0x4294fc`，供 ISO 线程和人脸曝光逻辑使用 | 无 |
| 9 | `media_get_exp_info`（0x1de70）、`media_get_antiflicker` 等 | 云端查询 | 只读 | — | 无 |

只有 `Sony385_SetDayParam` 一处调用了 `SetAERouteAttrEx`。全文件对 `0x39de18` 的调用只有 `0x21d0c` 一处。

## 2. 日夜切换的触发链

```
f_1c578(mode)  "day/night switch"（mode 变化时记录切换时间；参数每次调用都会写）
   mode==0 → sensor_ops[+8]  Sony385_SetDayParam
   mode!=0 → sensor_ops[+4]  Sony385_SetNightParam
   随后执行 f_1a8c0(mode)（set_night_vision：只改饱和度，夜间手动 0 即黑白，白天自动；不碰 IR-CUT）
调用者：
   media_sys_init（0x1d26c）           开机按 [0x438af8] 的状态选择 Day+FaceExpMode(1) 或 Night（直接调用，不经 f_1c578）
   prph_thread 的任务入口（0x18a74，"===== DAY MODE ====="）  开机执行一次：IR-CUT 切白天、IR 灯关、f_1c578(0)，然后线程结束
   do_robcat_cmd 的 "SET_IR_SWITCH"（0x2b9e4）  exipc 命令，先切 IR-CUT 和 IR 灯（0x18210、0x1818c），再调 f_1c578
```

本机没有光敏器件，也没有自动日夜判断；App / 云端的 `set_ircut_req` 只保存配置（回调指针 0x437d54 运行时为 NULL）。所以开机后 SetDayParam 只会因 `SET_IR_SWITCH` 再次执行。IR-CUT 的硬件和手动切换见 `IRCUT.md`。

没有找到“定时周期性调用 SetDayParam”的路径。所以快门上限被改回只会发生在：开机、日夜切换、云端曝光或抗闪设置这几种情况。周期运行的 ISO 线程不会主动改快门上限。

## 3. 对设计的结论

1. **轮询比对 + 重写**是唯一可行的办法：MPI 是静态链接进 robcat 的，LD_PRELOAD 拦截不了。默认 `watch_interval_ms=1000`，每次只做一次 Get（几百次 32 位读），开销可以忽略。
2. **只比对受控字段**。compensation、ev_bias、speed、strategy 被 robcat 的 ISO 线程和人脸逻辑**持续改动**，默认都是 `keep`。如果强行控制，会每秒和 robcat 抢写一次。
3. **恢复基线跟随 robcat 的最新值**：轮询发现 robcat 写入了新值（例如夜间的 SysGain 上限 445888），会把它记为“robcat 当前值”，退出恢复时写回这个值，而不是开机时的值。1.0.0 用“等于当前目标或上次写入值就不学习”来防止把自己的值当成 robcat 的值，但 robcat 的旧副本 Set 会写回 aetuner **更早**写过的值，这道保护挡不住（§4）。1.1.0 改为记录本次开机 aetuner 写过的**所有**值（tmpfs `state_file`），只学习从未写过的值；启动时也用这份历史识别并纠正被污染的现场值。
4. **抗闪**：robcat 设置的是 `enMode=1`（AUTO），aetuner 默认 `antiflicker_mode=keep`。AE 库先把快门上限取整到整行，再向下取整到 10ms 的整数倍（`AeCalcAntiflicker2`，lib_hiae `0x130ec`，规则见 ABI_CHECK §9）。25fps 时一帧约 1351 行，而传感器最多只能曝光 1349 行，所以**抗闪开启时实际上限只能到 30ms**。`ae_af_quantize()` 写入 30060µs（3 个周期加 2 行余量，AE 实际用 29988µs），并在 `/api/status` 的 `target.note` 里说明原因；1.0.0 写入正好 30000µs，被取整成了 19982µs。要拿到 40ms，需要 `antiflicker_en=0` 或 `ae_mode=slowshutter`。
5. **慢快门**：`libsns_imx385.so`（就是 robcat NEEDED 的那个文件，md5 一致）的 `cmos_slow_framerate_set`（0xf20）有真实实现：线性模式下把 VMAX 写成 `min(参数, 0xFFFF)`，最大积分时间设为 VMAX−2。所以 `enAEMode=SLOW_SHUTTER` 配合 `u32GainThreshold`，可以让 AE 自己降帧，**不需要**也**不应该**调用 SetPubAttr。现场测试 `03_daemon.sh` 的 D 段会验证。

## 4. stale-struct Set 竞争（1.0.0 现场证实）

robcat 的 ISO 线程（§1 第 4 行）执行 `Get → 按 ISO 档位改几个字段 → Set`。它 Set 的是**整个**结构体，包括它在 Get 时读到的快门范围、增益范围和抗闪设置。如果 aetuner 的写入正好落在它的 Get 和 Set 之间，robcat 的 Set 会把 aetuner 的写入整体覆盖成旧值。aetuner 的写入会让 ISO 大幅变化，ISO 档位随之改变，正好触发 robcat 立即 Set，所以这种竞争很常见，并不罕见。

现场证据（`TEST_REPORT_1.0.0.md` 问题 2，`logs/collect/`）：

| 时间 | 事件 | 结果 |
|---|---|---|
| 02 第一次写入后 5 秒内 | 曝光参数被改回，路线没有被改回 | Line 一直停在 337 |
| diag2 22:15:43 | 恢复操作报告 OK | — |
| 22:16:07 | 读回：曝光参数是**我们早先写入的值**（40ms、抗闪关闭），路线是出厂的 | 混合状态。robcat 的副本是在恢复之前 Get 的 |
| 03 的 C 阶段 | 模拟改回 1 秒后，又出现一次来源不明的改回 | — |
| 03 启动 | 把上面的混合状态当成了 robcat 基线 | 退出时写入 `antiflicker_en 1->0` |

只有 `SetExposureAttr` 会被这样覆盖。`SetAERouteAttrEx` 只在 `Sony385_SetDayParam` 里调用（§1 第 2 行），所以路线不受 ISO 线程影响，这和“曝光被改回、路线没被改回”的现象一致。

1.1.0 的对策：

1. 每次 Set 之后，在 `hold_ms`（3 秒）内每 200ms 回读一次，被改回就重写，直到连续 `hold_ms` 一致（最长 `hold_max_ms`，15 秒）。这适用于 `--once`、`--once --restore`、SIGTERM 退出恢复；常驻进程里的 `/api/restore` 和 `enable=0` 在主循环里异步守护。
2. 恢复时，robcat 自己会动态修改的字段（comp、EVBias、strategy、slope、max hist offset）只写一次，不做保持校验，避免和 ISO 线程来回抢写。
3. 写入历史（tmpfs）：robcat 用旧副本写回的“aetuner 早先的值”，不会被学成 robcat 的值；下次启动时，现场值里的这些值会被纠正成基线值。
4. mock 后端用 `mock_race=N` 复现这种竞争：每次 Set 时先保存 Set 之前的状态，下一个 tick 再把它写回。qemu 集成测试覆盖了 `--once`、`--once --restore`、`/api/restore`、退出恢复和学习保护。

## 5. ISO 线程的查找表（解释“打开后画面变暗”）

`Sony385_ISO_SetGrpParam`（0x1f95c）在入口处把 `.rodata` 0x3c0a3c 开始的约 0x2f0 字节常量表拷贝到栈上（`vldr/ldrd [r3, #...]`，r3 = 0x3c0a3c）。表的组织方式是**每档一个值，共 10 档**。档位由 Query 的 ISO 与下面的阈值表比较得出：

| 档位 | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 |
|---|---|---|---|---|---|---|---|---|---|---|
| ISO 上界（0x3c0a64） | 400 | 800 | 1580 | 3000 | 5080 | 8000 | 19680 | 26280 | 44280 | 250000 |

紧跟其后有 20 多张 10 项的表，例如 `180,180,180,200,200,220,230,211,220,238`、`56,72,100,50,88,90,100,90,110,120`、`160,160,160,160,144,128,112,96,80,64`、`128,128,128,128,156,188,200,255,255,255`、`2,2,8,8,8,16,16,16,32,32`，最后是 255 字节、值全为 1 的权重表。完整的十进制转储见 `re/evidence/robcat_iso_tables.txt`。

**1.6.0 补注**：2026-12-15 现场读到的 VPSS 3DNR 强度（NRS V3）和这些表的第 4 档（当时 ISO 3100）逐项一致：`0x3c0a8c`/`0x3c0ab4` → `sf0_bright`/`sf0_dark`，`0x3c0adc` → `sf1_*`，`0x3c0b04`（或 `0x3c0cbc`）→ `sfk_*`，`0x3c0b2c` → `tf1_md_thresh`，`0x3c0b54` → `tf1_still`/`tf2_still`，`0x3c0ce4` → `csf_strength`/`ctf_range`，`0x3c0d0c` → `ctf_strength`。所以这些表大部分不是 AE 参数，而是 3DNR 强度（对照表见 `VPSS_3DNR.md` §2）。其余几行还没核对。按档位写入的字段有 `u8Compensation`、`u16HistRatioSlope`、`u8MaxHistOffset`、`enAEStrategyMode`；`u16EVBias` 则按 ISO ≤ 9999 取 1400，否则取 1024（0x206d0）。**每张表对应哪个字段，离线没有完全解出来**（取值时经过栈上偏移和插值，0x206cc..0x2086c），所以下面只引用现场实测：

| 场景 | ISO | `u8Compensation` | 平均亮度 |
|---|---|---|---|
| 出厂 10ms，暗场景 | 约 7470 | 29 | 127 |
| 1.0.0 写入后（实际 20ms） | 约 1570–1590 | 52 / 60 来回切换 | 106（约 −17%） |

结论：快门放长以后 ISO 下降，robcat 跳到低 ISO 档，按表**提高了** compensation 的目标值。由于 AE 的目标亮度同时还受 HistRatioSlope 和 MaxHistOffset 影响，最终画面反而变暗、高光更不容易过曝。这是 robcat 的调校，不是 aetuner 的错误。

如果需要补偿亮度：

- **首选不动**。这是 robcat 针对低 ISO 的调校，高光表现更好。
- 可以把 `hist_ratio_slope` 或 `max_hist_offset` 设成固定值（1.1.0 新增的可选键，默认 keep）。它们由 ISO 线程按档位写入，aetuner 会在每次档位变化后重写，相当于每次档位变化抢一次写。档位只在 ISO 跨越阈值时才变化，频率远低于 40ms，代价可以接受，但请先在现场观察 `overwrite_count` 的增长速度。
- `compensation` 和 `ev_bias` 同时还被人脸跟踪逻辑修改（§1 第 5 行），**不建议**控制。
