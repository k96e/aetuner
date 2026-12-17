# SLOW_SHUTTER.md：慢快门的帧长由什么决定，为什么手动长曝光达不到设定值

适用设备：优络 F3-T-S / UD-6231FWA-E（Hi3516AV200 + IMX385，SDK Hi3519V101 V1.0.4.0，robcat v3.6.8NF），aetuner 1.6.0（问题）/ 1.6.1（修复，§8）。

结论：

- 慢快门（`ae_mode=slowshutter`）下，`slow_gain_threshold`（`u32GainThreshold`）是计算帧长的**除数**：帧长上限（行）= E / 阈值，E 是 AE 内部的总曝光量。快门不能超过一帧，所以改阈值就会改变实际快门（§1）。
- 这条限制对**手动曝光同样有效**。而且 `exp_op=manual` 时，E 冻结在从 auto 切到 manual 那一刻的值，不随 `me_exp_us`、`me_again` 或画面亮度变化（§2）。
- 因此同一组手动参数能达到多长的快门，取决于切换时画面有多亮。2026-12-17 现场设 1.94 s，实际只有 132 ms（§3）。
- 帧长的下限是 `ExpTimeRange.Min`（`exp_min_us`），手动快门本身也被限制在 `ExpTimeRange` 之内（§8.1）。把 `exp_min_us` 设成手动快门时间，帧长就与 E 无关。2026-12-17 现场用这个办法在 E / 阈值只有 103 行时拿到了 1.9 s（§8.2）。
- **1.6.1 已修复**：慢快门手动快门时，aetuner 自动把 `exp_min_us` 设成手动快门时间、把阈值设成系统增益上限，离开手动后写回 robcat 的值（§8.3）。
- §4 的做法和 §5 的 `bManualExpValue` 方案不再需要，保留作背景。

证据：`re/evidence/dis_libhiae_AeCalcSlowFrameRate.txt`（反汇编）、`re/evidence/slow_gain_device_2026-12-17.txt`（现场日志和 `/proc`）。现场只做了读取，日志里的配置改动都是用户自己操作的。

## 1. 帧长怎么算

`lib_hiae.so` 的 `AeCalcSlowFrameRate`（0x14f0c），线性模式，整理成伪代码：

```c
base = 25fps 一帧的行数;
if (enAEMode != 0 /* 固定帧率 */ || exp_max_lines <= base - 2)
    frame = base;
else {
    thr = clamp(u32GainThreshold, SysGainMin, SysGainMax);
    E   = bManualExpValue ? (u64)u32ExpValue << 4
                          : E * 增量 / 增量单位;          /* 增量来自亮度误差 */
    L   = clamp(E / thr, exp_min_lines, exp_max_lines);   /* 整数除法 */
    frame = L >= base - 2 ? L + 2 : base;
}
return min(frame, 帧长上限);
```

| 量 | 说明 |
|---|---|
| E | 行数 × 总增益，增益以 1024 为 1 倍。即 `/proc/umap/isp` 里 AE INFO 的 `Exp` 列 |
| `exp_min/max_lines` | `stExpTimeRange` 换算成行，慢快门时上限来自 `slow_exp_max_us` |
| 行时间 | 500000 / 16890 ≈ 29.60 µs |
| 传感器极限 | 积分时间最长 65533 行 ≈ 1.94 s |

注意：`/api/status` 的 `exposure`（SDK 的 `u32Exposure`）**不是**这里的 E。现场它等于实际行数 × 增益 / 16（4464 × 31744 / 16 = 8856576），不能用来推算帧长。

自动曝光时这个算法是合理的：E / 阈值正好是“增益等于阈值时所需的快门”，所以画面变暗时，增益先加到阈值附近，然后降帧、延长快门，快门到顶后才继续加增益。

## 2. 手动模式下 E 被冻结

`enOpType` 对应 V+0x056 的 bit0。

1. `AeExtRegsRead`（0x55bc 起）发现 `enOpType` 由 auto 变为 manual 时，把当时的 E 存一份（上下文 +0x3c0 → +0x430）。
2. 之后 `AeExposureRun`（0xc0c4、0xc40c）每次运行，只要处于 manual，就用这份副本覆盖 E，并把增量设为 1 倍。
3. `AeCalcSlowFrameRate` 照常用这个 E 除以阈值来定帧长。手动快门再被限制在这一帧之内。

所以手动模式下：

```
实际快门 ≈ min(me_exp_us, max(25fps 一帧, 冻结的 E / 阈值))
```

要点：

- 进入 manual 后再改 `me_exp_us`、`me_again` 或等待画面变暗，都不会更新 E。回到 auto 再切到 manual 才会重新保存。
- manual 下仍为 `auto` 的增益分量，也是按冻结的 E 分配的，不会跟着亮度变。现场 17:44:40：快门 17792 µs（601 行）、Again 31 倍，AE 给出的 DGain × ISPDGain = 1.157 倍；由 E ≈ 21540 × 1024 推算为 1.156 倍。

## 3. 现场数据（2026-12-17）

设置：`exp_op=manual`，`me_exp_us=2000000`（截断为 1939994），`me_again=31744`，`antiflicker_en=0`，`slow_exp_max_us=2000000`。期间没有离开 manual，`/proc/umap/isp` 读到 E = 39726510。

| 时间 | 阈值 | E / 阈值（行） | 实测（行） | 实际快门 |
|---|---|---|---|---|
| 17:46:52 | 32768 | 1212，不足一帧 | 1349 | 39935 µs |
| 17:47:04 | 9841 | 4036 | 4036 | 119479 µs |
| 17:48:13 | 1198080 | 33，不足一帧 | 1349 | 39935 µs |
| 17:48:35 | 21709 | 1829 | 1829 | 54144 µs |
| 17:48:47 | 2499 | 15896 | 15896 | 470574 µs |
| 17:48:57 | 5591 | 7105 | 7105 | 210332 µs |
| 17:49:04 | 13210 | 3007 | 3007 | 89017 µs |
| 17:49:09 | 8899 | 4464 | 4464 | 132149 µs |

所有行数都与公式一致。支持“E 已冻结”的现象：

- 读 `/proc` 时 AE 的亮度误差是 −49（偏亮），自动曝光本应减小 E，但增量 `Incrmnt` 为 256（1 倍）。之后 15 秒的采样里快门一直是 132149 µs。
- 17:43 那次手动时段里，阈值 1024 对应 637655 µs（21540 行），即 E ≈ 2206 万。17:45 回到 auto 再切回 manual 之后，E 变成 3973 万。同样的阈值，两次能达到的快门不同。

## 4. 不改程序时的做法（1.6.0；1.6.1 起不需要，见 §8）

1. 设 `slow_gain_threshold=1024`（允许的最小值）。
2. 从 `/proc/umap/isp` 读 `Exp`，算快门上限：`Exp / 1024 × 29.60 µs`。2026-12-17 的 E 对应 38795 行，约 1.15 s（按公式推算，没有实测）。
3. 如果不够，先设 `exp_op=auto`，在暗场景或盖住镜头等 AE 稳定，再切回 `manual`。切换前 `Exp` 至少要达到：

| 目标快门 | 行数 | 阈值 1024 时需要的 E |
|---|---|---|
| 0.5 s | 16890 | 17295360 |
| 1.0 s | 33780 | 34590720 |
| 1.5 s | 50670 | 51886080 |
| 1.94 s（极限） | 65533 | 67105792 |

4. 用 `/api/status` 的 `manual_ok` 和 `exp_time_us` 确认结果。

缺点：aetuner 或相机重启后，E 会按当时的画面重新确定，结果可能不同。

## 5. 另一种修复：直接指定 E（未采用，见 §8.4）

SDK 的 `stAuto.bManualExpValue`（偏移 140，V+0x000 bit0）和 `u32ExpValue`（偏移 144，V+0x1c8）可以指定 E。反汇编里 `AeCalcSlowFrameRate` 和 `AeExposureProcess` 都检查这个开关，打开时 E = `u32ExpValue << 4`，不用冻结的副本。现场读到的值是 0 / 65535，即没有启用。

### 5.1 取值

```
L            = min(ceil(me_exp_us × L500 / 500000) + 2, 65533)     # +2 行余量
gain_th      = 1024
u32ExpValue  = L × 1024 / 16 = L × 64                              # 极限时为 4194112
```

阈值固定为 1024 有两个好处：除得尽；E = L × 1024 不超过 L × Again，所以 `me_dgain`、`me_ispdgain` 为 `auto` 时应保持 1 倍，不会被额外放大。

### 5.2 启用条件

同时满足以下条件才写，否则保持基线值：

- 目标 `ae_mode` 为 slowshutter，且由 aetuner 控制（`cfg->ae_mode` 不是 keep）；
- `exp_op` 为 manual，`me_exp_us` 是数字；
- `me_exp` 超过 25fps 一帧。

**离开 manual 时必须把 `bManualExpValue` 写回基线（0）**，否则自动曝光会被固定的 E 锁住。restore、退出、`enable=0` 也一样。

待定：`me_again=auto` 时，指定 E 会让 Again 变成约 1 倍，而现在是按冻结的 E 分配。建议只在 `me_again` 也是数字时启用，否则在 `note` 里说明。

### 5.3 要改的地方

| 文件 | 改动 |
|---|---|
| `src/ae_logic.h` | 新增 `TF_EXPVAL_EN = 1u << 28`、`TF_EXPVAL = 1u << 29`；`TF_NBITS` 改为 30，`TF_ALL` 相应改为 `(1u << 30) - 1`；`ae_target_t` 加两个字段 |
| `src/ae_logic.c` `ae_build_target` | 现在第 271 行设置 `gain_th`，第 337 行起处理手动曝光。在手动部分按 5.2 设置两个新字段，并把 `gain_th` 改为 1024；`note` 写明阈值被覆盖 |
| `src/ae_logic.c` 字段表（约第 428 行起）、`ae_field_get`、`ae_field_set` | 加两个字段。比对、历史、恢复都依赖这张表 |
| `src/be_vreg.c` | 写 V+0x1c8 和 V+0x000 bit0（其余位保持）。先写数值，再写开关。寄存器名 `VR_EXPVALUE`、`VR_MANUAL_EXPVAL_EN` 已有 |
| `src/be_mock.c`（约第 355 行） | 见 5.4 |
| `src/aetuner.c` `check_manual`（第 1121 行） | 慢快门下没达到时，提示“受 E / gain_threshold 限制” |

mpi 后端走 `SetExposureAttr`，两个字段已在结构体里，`ae_validate_exp` 也已有对应校验（`u32ExpValue` 不能为 0）。状态文件的写入历史按字段保存，要确认 1.6.0 的旧状态文件仍能读入。

### 5.4 测试为什么没发现

`be_mock.c` 在慢快门手动模式下只按传感器极限 65533 行截断，没有模拟 E / 阈值，所以 `qemu_integration.py` 里 1.5 s 的手动曝光能通过，真机却不行。修复前应先让 mock 模拟 §1 和 §2：auto → manual 时保存 E，并用 E / 阈值限制帧长。这样旧代码应当测试失败，新代码通过。

### 5.5 现场验收

都用 `persist=0`，完成后恢复原配置：

1. 在**明亮**画面下直接切到手动 1.5 s、Again 31744，`manual_ok` 应为 1，`exp_time_us` 约 1500000，`/proc/umap/isp` 的 `Exp` 约为行数 × 1024。
2. 不离开 manual，依次改为 0.5 s、1.94 s，快门应跟着变。
3. `me_dgain=auto` 时 DGain 保持 1024。
4. 切回 `exp_op=auto`：`bManualExpValue` 回到 0，遮挡镜头时曝光会变化。
5. `POST /api/restore` 和正常退出后，两个字段都回到基线。
6. 连续运行 10 分钟，`overwrite_count` 没有因这两个字段增加。

## 6. 顺带要改的文档和预设（1.6.0 时的建议；1.6.1 的处理见 §8.3）

| 位置 | 问题 |
|---|---|
| `src/webui.html:247` 星空预设 | 没有设置 `slow_gain_threshold`，沿用默认 32768。改完要 `make webui` 重新生成 `webui.h` |
| `src/webui.html:194` 说明文字 | “总增益超过它才开始降帧”不完整，应说明它还决定帧长，且对手动曝光有效 |
| `README.md:117` 起、`conf/aetuner.conf:15` 起、`API.md` §7 的星空示例 | 同样缺少 `slow_gain_threshold=1024` |
| `README.md`、`API.md` 的 `slow_gain_threshold` 条目 | 补充 §1 的公式，并链接本文 |

即使不做 §5，也建议先给这些预设补上 `slow_gain_threshold=1024`。这能放宽上限，但不保证达到 1.5 s，仍取决于切换时的 E。

## 7. 确定程度

| 内容 | 依据 |
|---|---|
| 帧长 = E / 阈值 | 反汇编 + 8 组现场数据，行数完全一致 |
| 手动模式冻结 E | 反汇编 + 现场现象一致 |
| §4 的快门上限 | 由公式推算，未实测 |
| §5 指定 E 的效果 | 只有反汇编依据，**未在设备上验证** |
| 帧长下限 = `exp_min`，手动快门限制在 `ExpTimeRange` 内（§8.1） | 反汇编 + 现场 1 组（§8.2），行数一致 |
| 1.6.1 的自动设定和写回（§8.3） | qemu 测试（mock 按 §1、§2、§8.1 模拟），**设备上未验证** |
| WDR 模式 | 没有分析，本机为线性模式 |

## 8. ExpTimeRange.Min：帧长的下限（1.6.1 的修复）

### 8.1 反汇编

§1 的伪代码里 `L = clamp(E / thr, exp_min_lines, exp_max_lines)` 的下限就是 `ExpTimeRange.Min`，§1 当时没有注意到它也能控制帧长：

| 位置（`lib_hiae.so`） | 内容 |
|---|---|
| `AeExtRegsRead` 0x4b48–0x4bcc | 读 V+0x14（`stExpTimeRange.u32Min`），按 `(µs × L500 + 250000) / 500000` 换算成行，存到上下文 +0x46c。V+0x10（`u32Max`）同样换算后存到 +0x468 |
| `AeCalcSlowFrameRate` 0x15020–0x15028 | `AeBoundariesCheck(E / thr, [+0x46c], [+0x468])`，即帧长的下限和上限 |
| `AeExtRegsRead` 0x5814–0x58b0 | 手动快门 V+0x5c 用同一个公式换算成行（+0x42c），所以 µs 相同时行数也相同 |
| `AeExposureProcess` 0x16bf0 → 0x17ba4 | 手动快门的行数再用 `AeBoundariesCheck` 限制在 [+0x46c, +0x468] 之内。是否限制由 V+0x056 的 bit12 决定，`AeExtRegsDefault` 0x35c4 把它置 1，`SetExposureAttr` 不写这一位 |
| `AeExposureRun` 0xc40c / 0xc10c | manual 时每帧先用冻结的 E 覆盖 +0x3c0，再调 `AeCalcSlowFrameRate`；+0x430（冻结的副本）只有 `AeExtRegsRead` 0x61dc 一处写入 |

所以慢快门手动曝光的实际快门是：

```
min(clamp(me_exp, exp_min, exp_max), clamp(冻结的 E / 阈值, exp_min, exp_max))
```

`exp_min = me_exp` 时第二项不小于 `me_exp`，快门就等于 `me_exp`，与 E、阈值和切换时机都无关。阈值再设大，E / 阈值很小，帧长就正好是 `me_exp` 加 2 行，帧率不会被无谓地拉低（1.6.0 的 17:44:40：17.8 ms 的快门只有 1.56 fps）。

另外：SDK 自己的 `AeProProcess`（0xbeb0）用的也是“钉住 `ExpTimeRange` 的 min 和 max + `bManualExpValue`”这一套。

### 8.2 现场验证（2026-12-17，aetuner 1.6.0，只改配置）

```
ae_mode=slowshutter antiflicker_en=0 slow_exp_max_us=1940000 exp_max_us=1940000
slow_gain_threshold=1015808 exp_min_us=1900000
exp_op=manual me_exp_us=1900000 me_again=1024 me_dgain=1024 me_ispdgain=1024 persist=0
```

`exp_max_us=1940000` 只是为了通过配置检查（1.6.0 要求 `exp_min_us` < `exp_max_us`，慢快门下也查）。结果：

| 来源 | 读数 |
|---|---|
| `/api/status` | `exp_time_us` 1900000，`lines` 64182，`fps` 0.52，`again` / `dgain` 1024，`manual_ok` 1 |
| `/proc/umap/isp` | `Line` 64182，`MaxLine` 64182，`Exp` 104598196，`GainTh` 1015808 |

E / 阈值 = 104598196 / 1015808 = 103 行，只靠它帧长会停在 25 fps。64182 行只能来自 `exp_min`。

注意：1.6.0 里用 `exp_min_us=keep` 撤销会失败。`keep` 表示不再写，设备上的 1.9 s 留着，回到固定帧率后 Max < Min，aetuner 拒绝写入（"invariant check failed"）。要写回具体值（robcat 的值见 `GET /api/orig`，本机为 30）。

### 8.3 1.6.1 的实现

| 位置 | 改动 |
|---|---|
| `src/ae_logic.c` `ae_build_target_ex` | 慢快门（目标 `ae_mode` 为 slowshutter，或 keep 且 robcat 为慢快门）、`exp_op=manual`、手动快门是数字时：`exp_min` = min(`me_exp`, `exp_max`)，`gain_threshold` = 系统增益上限（`sysgain_max` 的目标值）。配置里的 `exp_min_us`、`slow_gain_threshold` 此时不用，`note` 里说明 |
| 同上 | 新参数 `touched`（aetuner 本次启动或上次恢复以来写过的字段）。`exp_min` / `gain_threshold` 写过、而配置现在是 keep 时，写回 robcat 的值。所以离开手动、回到固定帧率、`ae_mode=keep` 都不会留下 1.9 s 的下限或过大的阈值 |
| `src/aetuner.c` | 用 `touched_mask` 调 `ae_build_target_ex`（重建目标和 `POST /api/config` 的预检）。启动时被纠正的字段（kill -9 后设备上还是 aetuner 的值）计入 `touched_mask`，退出和恢复时写回。`check_manual` 的提示改为“frame = max(E / gain_threshold, exp_min)” |
| `src/be_mock.c` | 按 §1、§2、§8.1 模拟：auto → manual 时冻结 E（取场景需要的曝光量），帧长 = clamp(E / 阈值, min, max) + 2，手动快门限制在 `ExpTimeRange` 和帧内（行数按 AE 的四舍五入）。模拟的 robcat SetDayParam 改为 Get → 改 → Set，MPI 校验不过（Max 10000 < Min）就整个不生效，和真机一致 |
| `tests/unittest.c`、`tests/qemu_integration.py` | 覆盖：1.5 s 手动、不离开手动改成 0.5 s、20 ms 时保持 25 fps、回到 auto 后 `exp_min` 回到 30 且阈值回到 32768、再切回手动。旧的 `ae_logic.c` / `aetuner.c` 配新 mock，1.5 s 的用例会失败 |
| `src/webui.html` | `exp_min_us`、`slow_gain_threshold` 在慢快门手动时显示由 aetuner 设定的说明，实际值与设定值不同时不再标红 |

`/api/effective` 读的是设备上的值，所以慢快门手动时 `exp_min_us` 等于手动快门时间，`slow_gain_threshold` 等于系统增益上限。星空预设不需要再加 `slow_gain_threshold` 或 `exp_min_us`。

### 8.4 为什么不用 §5 的 `bManualExpValue`

两者都只有反汇编依据，但 `exp_min` 已经在设备上验证过（§8.2）。它用的是已有的配置字段，不加新字段、不写新寄存器、状态文件格式不变，恢复路径也是现成的。`bManualExpValue` 如果在 aetuner 被 kill -9 后留在 1，自动曝光会被固定的 E 锁住；`exp_min` 留下的值则会在下次启动时按状态文件纠正并写回。

§5 能顺带让 manual 下仍为 auto 的增益分量不再按冻结的 E 分配。1.6.1 没有处理这一点：`me_dgain`、`me_ispdgain` 为 `auto` 时，它们仍按切换时的 E 分配（§2）。星空预设把它们设成 1024，不受影响。

### 8.5 待现场确认

- 1.6.1 在设备上的完整流程：直接设星空预设（不手动改 `exp_min_us`）、明亮画面下切到手动、不离开手动改时长、切回 auto 后 `exp_min_us` 回到 30。
- robcat 的 SetDayParam（`ExpTimeRange.Max=10000`）在 `exp_min` 很大时会被 MPI 拒绝。这只是让 robcat 那次 Set 不生效，和 aetuner 本来就会把它改回来的效果相同，但还没有在设备上观察到这条路径。
