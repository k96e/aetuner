# aetuner：IMX385 曝光覆盖程序（方案 A）

适用设备：优络 F3-T-S / UD-6231FWA-E（Hi3516AV200，SDK Hi3519V101 V1.0.4.0，robcat v3.6.8NF）。

aetuner 是一个常驻进程。它通过设备上的海思 MPI 库，从 robcat 之外的第二个进程调用 `HI_MPI_ISP_Get/SetExposureAttr` 和 `Get/SetAERouteAttrEx`：放宽快门上限（10ms 放到 30 或 40ms，慢快门下可到 80ms），改用“快门优先”的曝光路线，并持续盯住 robcat，一旦 robcat 把参数改回去就重新写入。

1.2.0 起还可以手动曝光（慢快门下最长约 1.94 s，即传感器的 65533 行），并控制 2D 降噪、动态坏点校正和锐化，用于星空监视（见第 0a 节）。

1.3.0 新增传感器 HCG（高转换增益）的手动开关：经 I2C 直接写 IMX385 的 0x3009 bit4，写后回读确认（见第 0b 节）。

1.4.0 改版了内置网页（每项显示设定值和设备上的实际值，只提交改动过的项，参数联动提示），并新增 `GET /api/effective`（见第 0c 节）。

1.5.0 新增 IR-CUT 滤光片的手动开关：写 GPIO7_7 切换白天 / 夜间，网页多了“IR-CUT 滤光片”一栏（见第 0d 节和 [IRCUT.md](IRCUT.md)）。

1.6.0 新增机内 3D 降噪（VPSS 3DNR）的手动开关：经 `/dev/vpss` 改 VPSS 组 0 的 `bNrEn`，写后回读确认，网页多了“3D 降噪”一栏（见第 0e 节和 [VPSS_3DNR.md](VPSS_3DNR.md)）。

1.6.1 修复慢快门下手动长曝光达不到设定值的问题（1.6.0 现场设 1.94 s 只有 132 ms）：aetuner 自动把 `exp_min_us` 设成手动快门时间，帧长就不再取决于切换到手动那一刻的画面亮度（见第 0g 节和 [SLOW_SHUTTER.md](SLOW_SHUTTER.md)）。

1.6.2 修复一个崩溃：HTTP 参数不带 `=`（如 `GET /api/status?x`）时 aetuner 段错误退出，发生在 token 检查之前。这样的参数现在按空值处理。其他行为不变，1.6.1 的配置直接可用。同时发布的 aegrab 1.3.1 修复 JPEG 编码中途内存不足时的重复释放和泄漏（GRAB.md 第 0 节）。

**交付内容**：`bin/` 下 4 个 ARM uClibc 二进制（含单帧抓取工具 `aegrab`）、现场测试包 `onsite/`、离线 ABI 校验 `ABI_CHECK.md`、robcat 分析 `ROBCAT_ANALYSIS.md`、源码、测试和工具链脚本。

## 0g. 1.6.1 相对 1.6.0 的改动（慢快门手动曝光）

慢快门下，AE 把帧长定为 clamp(E ÷ `u32GainThreshold`, `ExpTimeRange.Min`, `ExpTimeRange.Max`) + 2 行，手动快门不能超过一帧。手动模式下 E 冻结在从 auto 切到 manual 那一刻的值，所以 1.6.0 里同一组手动参数能到多长，取决于切换时画面多亮、阈值多大（SLOW_SHUTTER.md §1–§3）。`ExpTimeRange.Min` 是帧长的下限，2026-12-17 现场只改配置就拿到了 1.9 s（§8.2）。

| 项目 | 1.6.1 |
|---|---|
| 自动设定 | 慢快门 + `exp_op=manual` + `me_exp_us` 为数字时，目标里 `exp_min` = min(`me_exp_us`, 慢快门上限)，`gain_threshold` = 系统增益上限。帧长 = 手动快门 + 2 行：长快门能达到，短快门（一帧以内）保持 25 fps。配置里的 `exp_min_us`、`slow_gain_threshold` 此时不用，`target.note` 里说明 |
| 写回 | 离开手动（`exp_op=auto`、`me_exp_us=auto`、改回固定帧率等）后，如果配置是 `keep`，这两项写回 robcat 的值（本机 `exp_min` 为 30 µs）。kill -9 后重启，设备上残留的值按状态文件纠正并写回 |
| 配置 | 没有新键，1.6.0 的配置直接可用。星空预设不需要加 `slow_gain_threshold` 或 `exp_min_us` |
| API | `/api/effective` 读设备上的值：慢快门手动时 `exp_min_us` 等于手动快门时间，`slow_gain_threshold` 等于系统增益上限。`manual_msg` 在慢快门下达不到时提示 `frame = max(E / gain_threshold, exp_min)` |
| 网页 | 这两项在慢快门手动时显示由 aetuner 设定的说明，不再把与设定值不同的实际值标红 |
| mock | 按 lib_hiae 模拟冻结的 E 和帧长（SLOW_SHUTTER.md §8.3）。旧代码配新 mock，1.5 s 手动用例会失败 |
| 不变的地方 | 手动模式下仍为 `auto` 的增益分量，照旧按冻结的 E 分配（SLOW_SHUTTER.md §2、§8.4）；星空预设把它们设成 1024 |

## 0f. 单帧抓取工具 aegrab（独立程序，1.3.0）

`bin/aegrab` 从 robcat 正在运行的视频通路里取一帧写成文件，与 aetuner 分开运行，不碰曝光。详细说明见 [GRAB.md](GRAB.md)。raw 和 yuv 都已上机实测通过：dump 帧在 VI 通道 19（SDK 头文件的宏算出的是 18，与这个固件不符），RGGB、12 bit 拼包、NV21 都已用实拍数据核对（GRAB.md 第 0 节）。

| 命令 | 取什么 | 输出 |
|---|---|---|
| `aegrab raw -o /mnt/usb/f.raw` | VI Bayer dump（ISP 之前），VI 通道 19 | 1920×1080 uint16 小端，12 bit 值，RGGB，没有减黑电平（实测约 240） |
| `aegrab yuv -o /mnt/usb/f.nv21` | VPSS 组 0 通道 3（ISP 之后，与视频相同） | 1920×1080 NV21 |
| `aegrab dng -o /mnt/usb/f.dng [--compress]` | 同 raw | 1.2.0：通用 DNG（Lightroom、darktable、RawTherapee、LibRaw 都能打开），带黑电平 / 白电平、RGGB、ISP 当时的白平衡和 CCM、ISO、曝光时间；`--compress` 为无损 JPEG（实测 4.15 MB → 2.70 MB，像素逐位相同）。`--from f.raw` 可把已有的 raw 文件离线转成 DNG（GRAB.md 第 9 节） |
| `aegrab jpeg -o /mnt/usb/f.jpg [--quality 80] [--scale 2]` | 同 yuv | 1.3.0：JPEG（基线、4:2:0、JFIF），libjpeg-turbo 静态链接（Neon），NV21 直接作为 YCbCr 送进编码器，不经 RGB。`--scale 2` 输出 960×540，`--range limited` 把视频电平展开到 0～255，`--from f.nv21` 离线转换（GRAB.md 第 10 节） |
| `aegrab --restore` | — | 撤销被 kill -9 的 raw 抓取留下的 VI dump 状态 |
| `aegrab serve -p 8898` | 常驻，HTTP 接口：`GET /api/raw`、`GET /api/yuv`、`GET /api/dng?compress=1`、`GET /api/jpeg?scale=2&max_age_ms=500` 每次抓一帧 | 帧数据直接在响应体里，宽高 / pts 在 `X-Frame-*` 响应头里（GRAB.md 第 8 节）。`/api/jpeg` 返回 `image/jpeg`，可以直接放进 `<img>`，适合串行轮询做预览（GRAB.md 第 10.4 节） |

只取请求之后的新帧（按 pts 丢掉队列里的旧帧），raw 默认再丢 1 帧。yuv 不改任何配置。raw 期间临时打开 VI dump，借用公共池 0 的一块缓冲，结束、出错或收到信号时都会恢复；原值先写进 `/mnt/ram/aegrab.state`，kill -9 后下次运行或 `--restore` 时恢复。帧结构体在设备上是 184 字节，比 SDK 头文件少 8 字节，所以不直接用头文件，而是带保护区读取，读到的字段不合理就停止（GRAB.md 第 5 节）。

aegrab 没有改 aetuner、aeprobe、aetuner-mock 的源码（只把 `util.c` 的日志前缀改成编译期宏，展开结果不变），`bin/` 下这三个文件与 1.6.0 逐字节相同（1.6.1 起这三个文件随 aetuner 更新，`bin/aegrab` 不变）。1.1.0 的 HTTP 服务是 aegrab 自己的（`src/grab_srv.c`），没有动 aetuner 的 `http.c`，这三个文件仍与 1.6.0 逐字节相同。1.2.0 的 DNG 写入在新文件 `src/grab_dng.c` 里，只编进 aegrab，这三个文件仍与 1.6.0 逐字节相同。1.3.0 的 JPEG 在新文件 `src/grab_jpeg.c` 里，libjpeg-turbo 只静态链接进 aegrab（设备上不需要新增任何库），aetuner、aeprobe、aetuner-mock 与 1.6.1 逐字节相同。libjpeg-turbo 的许可证（IJG + BSD）见 `licenses/libjpeg-turbo/`：bin/aegrab 部分基于 Independent JPEG Group 的工作。

## 0e. 1.6.0 相对 1.5.0 的改动（VPSS 3DNR 开关）

3D 降噪（时域 + 空域）在 VPSS 组 0 里做，和 ISP 的 2D 降噪（`nr_enable` / `nr_thresh`）无关。robcat 建组时打开（`bNrEn = 1`），之后只在 ISO 线程里按档位写降噪强度（`SetGrpNRSParam`），不再动开关；2026-12-15 现场确认运行中可以关掉、出帧正常、能再打开（VPSS_3DNR.md §4）。曝光、ISP、HCG、IR-CUT 的逻辑没有改动，1.5.0 的配置可以直接用（没有 `nr3d` 键即 `keep`）。

| 项目 | 1.6.0 |
|---|---|
| 配置 | `nr3d` = `keep`（默认，只读不写）/ `off` / `on`；`nr3d_check_s`（默认 5 秒，`nr3d` 不是 `keep` 时定期检查，0 = 不定期检查）。和其他键一样走 `POST /api/config`、配置文件、`--set`；`enable=0` 时不生效 |
| 写入 | 与设备 libmpi.so 相同的 ioctl：`open("/dev/vpss")`，绑定组 0，`GetGrpAttr`（96 字节）→ 只改字节偏移 20 的 `bNrEn` → `SetGrpAttr` → 再 `GetGrpAttr`，其余 23 个字必须和写入的一致。值没变就不写。不链接 libmpi 的 VPSS 函数 |
| 保护 | 每次读都检查结构体像不像这个视频组（宽高、像素格式、布尔值、NR 属性），不像就停用开关、不写；ioctl 带 256 字节保护区。`make abicheck` 在编译期核对 SDK 头文件的 `VPSS_GRP_ATTR_S` 大小、13 个字段偏移和 ioctl 里的大小 |
| 检查 | `nr3d` 不是 `keep` 时每 `nr3d_check_s` 秒读一次，被改回（例如 robcat 重新建组）就重写，计入 `overwrites`。`/api/status`（网页每秒一次）、`/api/effective`、`/api/nr3d` 也各读一次 |
| 恢复 | 与 HCG / IR-CUT 相同：`nr3d=keep`、`enable=0`、`POST /api/restore`、`POST /api/enable?on=0`、SIGTERM（`restore_on_exit=1`）会把 aetuner 关掉的 3DNR 打开。是否由 aetuner 关闭记录在 tmpfs 状态文件（`vpss.nr3d_off=1`），kill -9 后在同一次开机内重启也能打开；`--once --restore` 同样。`--once --set nr3d=off` 退出后保持关闭 |
| 故障隔离 | 没有 `/dev/vpss`、结构体不像预期、连续 3 次读或写失败（驱动错误码会被翻译，如 `HI_ERR_VPSS 0xa0078009 (NOT_PERM)`）只停用 3DNR 开关，曝光接管照常；`/api/status` 的 `nr3d.avail=0`、`nr3d.error` 说明原因，`POST /api/enable?on=1` 会重新尝试。`--once` 时没生效为 `RESULT: PARTIAL`、退出码 1 |
| API | `/api/status` 新增 `nr3d` 对象：`mode`、`wanted`（1 开 / 0 关 / -1 不管）、`avail`、`on`（最近一次读到的 `bNrEn`）、`state`、`set_by_aetuner`、`grp`、`max_w`、`max_h`、`ref_frames`、`sets`、`overwrites`、`reads`、`read_ts`、`check_s`、`io`、`error`。`/api/effective` 的 `nr3d` 为 `on` / `off`。`GET /api/nr3d` 读一次（另给出 96 字节的 24 个字 `attr`；只读，切换用 `POST /api/config`，停用时 503）。`POST /api/config` 的回复多了 `nr3d_applied` 和 `nr3d` |
| 网页 | 新增“3D 降噪（VPSS 3DNR）”一栏：保持 / 关闭 / 开启，右侧显示实际状态，下方状态行显示 `bNrEn`、组尺寸、参考帧数、切换次数、被改回次数和读取时间；“星空起点”预设填入 `关闭`，“日常默认”填回保持；停止接管时一并打开 |
| 不做的事 | 不改降噪强度（NRS / NRX，robcat 按 ISO 写），只管开关；只管组 0（本机唯一的组） |
| 后端 | 三种后端都用同一个开关；mock 后端模拟 `/dev/vpss`（存进共享状态文件），`AETUNER_MOCK_NR3D_FAIL=open|get|set`、`AETUNER_MOCK_NR3D_LAYOUT=bad`、`AETUNER_MOCK_NR3D_STUCK=1`、`AETUNER_MOCK_NR3D_RECREATE_S=n` |
| 其他 | `onsite/collect.sh` 多收集一份 `/proc/umap/vpss`。ROBCAT_ANALYSIS §5 补注：robcat 的 ISO 表大部分是 3DNR 强度 |

关掉后噪点明显增多，但没有时域降噪的拖影和涂抹；VPSS 每帧处理时间只少约 0.5 ms，帧率不变。

## 0d. 1.5.0 相对 1.4.0 的改动（IR-CUT 手动开关）

IR-CUT 由 GPIO7_7 单脚电平控制：1 = 白天（滤光片挡上），0 = 夜间（滤光片移开）。robcat 开机切到白天一次之后不再写这个引脚，App / 云端的日夜设置也不会执行（IRCUT.md §2）。所以这里只做手动开关：切换写一次，不回读、不轮询，状态在读状态时顺便读。曝光、ISP、HCG 的逻辑没有改动，1.4.0 的配置可以直接用（没有 `ircut` 键即 `keep`）。

| 项目 | 1.5.0 |
|---|---|
| 配置 | `ircut` = `keep`（默认，不切换）/ `day` / `night`。和其他键一样走 `POST /api/config`、配置文件、`--set`；`enable=0` 时不生效 |
| 写入 | 与 robcat 相同：mmap `/dev/mem` 的 GPIO7 页，写 PL061 掩码数据地址 `0x12147200`（只影响 bit7，不读改写，同组其他引脚不受影响）。值没变就不写。**写后不回读**，也没有定期检查 |
| 读取 | 只在被问到时读一次 GPIO7 数据 `0x121473fc` 和方向 `0x12147400`：`GET /api/status`（网页每秒一次）、`GET /api/effective`、`GET /api/ircut`。第一次访问时检查方向寄存器 bit7 = 1（输出），不是输出就认为不是这块板子，停用开关、不写 |
| 恢复 | 与 HCG 相同：`ircut=keep`、`enable=0`、`POST /api/restore`、`POST /api/enable?on=0`、SIGTERM（`restore_on_exit=1`）会把 aetuner 切到的夜间切回白天。是否由 aetuner 切换记录在 tmpfs 状态文件（`gpio.ircut_night=1`），kill -9 后在同一次开机内重启也能切回；`--once --restore` 同样会切回。`--once --set ircut=night` 退出后保持夜间 |
| 故障隔离 | `/dev/mem` 打不开或引脚不是输出只停用 IR-CUT 开关，曝光接管照常；`/api/status` 的 `ircut.avail=0`、`ircut.error` 说明原因，`POST /api/enable?on=1` 会重新尝试。`--once` 时没生效为 `RESULT: PARTIAL`、退出码 1 |
| API | `/api/status` 新增 `ircut` 对象：`mode`、`wanted`（1 夜 / 0 日 / -1 不管）、`avail`、`night`（1 / 0 / -1 未知）、`data_hex`、`dir_hex`、`set_by_aetuner`、`sets`、`reads`、`read_ts`、`io`、`error`。`/api/effective` 的 `ircut` 为 `day` / `night`。`GET /api/ircut` 读一次引脚（只读，切换用 `POST /api/config`，停用时 503）。`POST /api/config` 的回复多了 `ircut_applied` 和 `ircut` |
| 网页 | 新增“IR-CUT 滤光片”一栏，与 HCG 一栏相同：保持 / 白天 / 夜间三选一，右侧显示实际状态，下方状态行显示 GPIO7_7 的电平、切换次数和读取时间；通过底部“应用 / 应用并保存”生效；“日常默认”预设把它设回保持；停止接管时一并切回白天 |
| 限制 | **只动滤光片**：ISP 仍是白天参数，饱和度仍是自动，夜间画面会偏红紫（近红外进入 R 通道）。本机没有受控的红外补光灯 |
| 后端 | mpi / vreg 后端用真实的 `/dev/mem`；mock 后端用模拟的 GPIO7（存进共享状态文件），`AETUNER_MOCK_IRCUT_DIR=<值>` 设方向寄存器，`AETUNER_MOCK_IRCUT_FAIL=1` 模拟 `/dev/mem` 打不开 |

## 0c. 1.4.0 相对 1.3.0 的改动（网页改版和 `GET /api/effective`）

曝光、ISP、HCG 的控制逻辑没有改动；配置文件格式和已有接口不变，1.3.0 的配置可以直接用。

| 项目 | 1.4.0 |
|---|---|
| 新接口 | `GET /api/effective`：按配置键给出设备上**实际生效**的值，单位与配置一致（µs、1024 = 1×、枚举名、`auto`）。AE 键现读 `GetExposureAttr` / `GetAERouteAttrEx`；ISP 键对每个未停用的模块做一次带保护的 Get（与 `/api/isp` 相同）；`hcg` 只在 `hcg≠keep` 时现读 0x3009，`keep` 时不访问 I2C，给最近一次读到的值或 null；`enable` = 是否正在接管；其余键给守护进程正在用的值，其中需重启才生效的键给启动时的值，改过而未重启的键列在 `restart_pending`。null 表示当前读不到（原因在 `source`），或在当前 `ae_mode` 下不使用（`exp_max_us` 与 `slow_exp_max_us` / `slow_gain_threshold` 只有一边有值）。`route_mode` 无法读回，`route` 给出生效的 RouteEx（`t:ag:dg:idg;...`，无效时为空串）。`http_token` 不输出 |
| 网页 | 每项旁边显示“实际”值，与设定不同时标橙；保持 / 自动 / 设定三态切换，快门按 ms、增益按倍数输入，快门和增益用对数滑块；**只提交改动过的键**，`keep` 不会再被滑块默认值覆盖；底部操作栏显示未应用的项，可撤销；应用结果显示 `applied` / `saved` / `hcg_applied` / `restart_required` 和 `note`；临时应用后提示未保存 |
| 网页：参数联动 | 按曝光模式淡化不用的上限；抗闪取整和“固定帧率下不超过一帧”的就地提示；`exp_op` 不是手动时提示 `me_*` 不生效；手动快门超过一帧 / 传感器极限 / 慢快门上限时提示；锐化强度“自动”和数值混用、自定义路线未填时拦下，不发请求 |
| 网页：其他 | 访问令牌在遇到 401 时弹窗输入，保存在浏览器；顶部状态标签（接管中 / 未接管 / 正在恢复 / 接管暂停 / ABI 熔断 / 离线）；“星空起点”“日常默认”预设（只填表单）；“停止接管并恢复 robcat 原值”需确认，可选同时保存；高级设置（AE 细项、守护进程参数、需重启的参数）；页面在后台时暂停轮询，断线自动退避；手机布局；深色模式 |
| 源码 | 网页源文件改为 `src/webui.html`，`make webui` 生成 `src/webui.h`（两者都提交，编译不需要 python）。`make native-test` / `make test` 先检查 `webui.h` 是否与 html 一致。网页约 36 KB（原 9 KB），二进制相应变大 |
| 测试 | 见第 8c 节 |

## 0b. 1.3.0 相对 1.2.0 的改动（传感器 HCG）

IMX385 的 0x3009 = FRSEL[1:0] | FDG_SEL（bit4，1 = HCG）。libsns_imx385.so 只在传感器初始化序列里写一次 0x02（LCG），每帧同步列表只有 SHS1 / GAIN / VMAX，没有 0x3009（`re/evidence/libsns_imx385_hcg.txt`）。现场已验证 `i2c_write 0 0x34 0x3009 0x12 2 1` 能让画面产生可见变化。

| 项目 | 1.3.0 |
|---|---|
| 配置 | `hcg` = `keep`（默认，完全不访问 I2C）/ `1`（HCG）/ `0`（LCG）。纯手动，没有按增益自动切换。`hcg_check_s`（默认 0）、`hcg_i2c_bus`（0）、`hcg_i2c_addr`（0x1a，7 位地址，即 8 位的 0x34；后两项改了要重启） |
| 写入方式 | 与厂商 `i2c_write` 和驱动 `imx385_write_register` 相同：打开 `/dev/i2c-0`，`ioctl(I2C_SLAVE_FORCE, 0x1a)`，`write` 3 字节 `{0x30, 0x09, 值}`。写入值 = 驱动值的其他位不变，只改 bit4（0x02 ↔ 0x12） |
| 回读 | 与厂商 `i2c_read` 相同：一次 `ioctl(I2C_RDWR)`，先写 2 字节地址，重复起始后读 **1 字节**。从不做多字节读（snspeek 的 12～48 字节读曾导致设备重启）。每次写之后立刻回读；首次读到的值只接受 0x02 / 0x12，其他值（别的帧率模式、总线或地址不对、读出垃圾）直接停用该功能，**一次也不写** |
| 周期检查 | 没有发现其他路径改写 0x3009，所以默认（`hcg_check_s=0`）只在自己写之后回读，平时不碰 I2C。设成 n 则每 n 秒读一次，发现被改回（例如 robcat 重启导致传感器重新初始化）就重写并计入 `overwrites` |
| 恢复 | `hcg=keep`、`enable=0`、`POST /api/restore`、`POST /api/enable?on=0`、SIGTERM（`restore_on_exit=1`）都会把 aetuner 打开的 HCG 关回 0x02。是否由 aetuner 打开记录在 tmpfs 状态文件（`sns.hcg_on=1`），kill -9 后在同一次开机内重启也能关回；`--once --restore` 同样会关。`--once --set hcg=1` 与其他 `--once` 写入一样，退出后保持 |
| 故障隔离 | I2C 连续 3 次失败、回读不一致或值不合法只停用 HCG 开关，曝光接管照常；`/api/status` 的 `hcg.avail=0`、`hcg.error` 说明原因，`POST /api/enable?on=1` 会重新尝试。`--once` 时 HCG 没生效为 `RESULT: PARTIAL`、退出码 1 |
| API | `/api/status` 新增 `hcg` 对象：`mode`、`wanted`（1/0/-1 不管）、`avail`、`reg` / `reg_hex`（最近一次读到的值）、`on`、`set_by_aetuner`、`sets`、`overwrites`、`reads`、`read_ts`、`error`（不额外读 I2C）。`GET /api/hcg` 现读一次 0x3009。`POST /api/config` 的回复多了 `hcg_applied` 和 `hcg`。网页多了“传感器 HCG”一栏 |
| 后端 | mpi / vreg 后端用真实的 `/dev/i2c-N`；mock 后端用模拟寄存器（HCG 打开时 Query 的场景所需增益减半，仅用于测试，不代表真实倍数） |

**上机前先做一次只读确认**：`i2c_read 0 0x34 0x3009 0x3009 2 1` 应输出 `0x3009: 0x2`。aetuner 的回读和这条命令走同一条内核路径（单字节 I2C_RDWR）；这条命令能正常返回，才说明单字节读在这台设备上安全。然后用 `aetuner --once --set hcg=1` 试一次，日志里应有 `HCG on (once): 0x3009 0x02 -> 0x12, read back ok`。

**总线占用**：ISP 在中断里经 `hi_sensor_i2c` 写每帧的曝光和增益，总线被占用时它重试 6 次后放弃这一帧的写入（不打印）。aetuner 每次切换只做 读、写、读 3 次很短的传输，`hcg_check_s` 默认关闭；最坏情况是某一帧的曝光更新推迟一帧。

## 0a. 1.2.0 相对 1.1.0 的改动（星空监视）

| 项目 | 1.1.0 | 1.2.0 |
|---|---|---|
| 长曝光上限 | 配置上限 1 s，网页滑块 0.2 s | `exp_min_us` / `exp_max_us` / `slow_exp_max_us` 最大 2000000。目标生成时按传感器极限 **65533 行**（VMAX 0xFFFF − 2，imx385_cmos.c）截断：L500=16890 时为 **1939994µs ≈ 1.94 s**，`note` 里写明截断。网页滑块到 2 s。`/api/status` 新增 `sensor_max_exp_us` |
| 手动曝光 | 无（只能限制 AE 的范围） | 新键 `exp_op`（enOpType）、`me_exp_us`、`me_again`、`me_dgain`、`me_ispdgain`（stManual）。数字 = 该分量手动并写入数值；`auto` = 该分量交给 AE；`keep` = 不动。mpi 后端走 `SetExposureAttr`（只改这些字段）；vreg 后端按 lib_hiae 的布局写 V+0x05c..0x068 和 V+0x056 的位 0/3/9/10/11 |
| 手动曝光核对 | — | 每 5 秒用 Query 的 `u32ExpTime` / `u32AGain` 和目标比较（快门容差 2 行或 1%，增益 3%），`/api/status` 的 `manual_ok`、`manual_msg`；固定帧率下手动快门超过一帧会在 `note` 和 `manual_msg` 里提示改用 `ae_mode=slowshutter` |
| 降噪 / 坏点 / 锐化 | 无 | 新键 `nr_enable`、`nr_thresh`（HI_MPI_ISP_SetNRAttr）、`dpc_dynamic`（SetDPAttr 的动态坏点校正，静态坏点表不动）、`sharpen_enable`、`sharpen_texture`、`sharpen_edge`（SetYuvSharpenAttr）、`bayer_sharpen_enable`（SetBayerSharpenAttr）。与曝光相同：Get → 只改受控字段 → 复刻 Set 的校验 → Set → 读回；按 `isp_watch_interval_ms`（3 s）轮询，robcat 改回就重写，并记入基线和写入历史（状态文件里的 `isp.bl.*` / `isp.hist.*`），退出和 restore 时写回 robcat 的值 |
| ISP 结构体的保护 | — | 这 4 个结构体的偏移已对照设备 `/app/lib/libisp.so` 的反汇编逐项核对（44 项，`src/isp_abi_expect.h`，ABI_CHECK §11）。运行时仍有保护，以防别的固件版本：函数用 `dlsym` 在运行时查找（缺符号只停用该模块）；每次 Get 都读进带 1024 字节保护区的缓冲区，**写过界、受控字段没被写到（首次两种填充探测）、或读回的值连它自己的 Set 都不接受**，就停用该模块并在 `/api/status` 的 `isp.<模块>.error` 里说明。模块故障不影响曝光接管，也不计入连续失败次数；`POST /api/enable?on=1` 会重新尝试 |
| 其他 | | `GET /api/isp`（只读，各模块完整结构体）；`/api/orig` 含 ISP 基线；`--once` 的结果多了 `MANUAL:` / `ISP:` 行，有模块没生效时为 `RESULT: PARTIAL`、退出码 1；`make native-test`（宿主机 gcc，不需要 ARM 工具链和 rootfs） |

`bin/` 下是用 [BUILD.md](BUILD.md) 的工具链编出的二进制（编译所需的设备库在 `devroot/`）。传感器 HCG（0x3009 bit4）在 1.3.0 加入，见第 0b 节。

星空推荐起点（`conf/aetuner.conf` 开头也有）：

```
ae_mode=slowshutter
antiflicker_en=0
slow_exp_max_us=1940000
exp_op=manual
me_exp_us=1500000        # 先 0.5–1.5 s 试，看 manual_ok 和画面
me_again=31744           # 传感器模拟增益上限（约 30 dB）
me_dgain=1024
me_ispdgain=1024
dpc_dynamic=0            # 动态坏点校正会把单像素的暗星当坏点去掉
nr_thresh=8              # 2D 降噪调弱，保留暗星
sharpen_texture=0
sharpen_edge=0
nr3d=off                 # 1.6.0：关掉 VPSS 3D 降噪（空域滤波会抹掉单像素的暗星）
```

1.6.1 起不需要再设 `slow_gain_threshold` 或 `exp_min_us`：慢快门手动快门时 aetuner 会自动设定（第 0g 节）。

## 0. 1.1.0 相对 1.0.0 的改动（对应 `TEST_REPORT_1.0.0.md`）

| 报告编号 | 现场现象 | 根因 | 1.1.0 的处理 |
|---|---|---|---|
| P0-1 | `exp_max=30000` 加抗闪，实际只用到 19982µs（675 行） | AE 库先把上限**向下取整到整行**（30000µs → 1013 行），再按 `k = floor(行数·f/L500)` 向下取整到半周期。1013 行比 3 个 10ms（1013.4 行）少一点，于是 k=2 | 写入 **k×10ms + 2 行**，按 Query 的 `u32LinesPer500ms`（设备上是 16890）换算：40000 → **30060**µs → 1015 行 → AE 实际用 29988µs。启动或改参约 4 秒后用 Query 的实际路线**核对生效值**，`/api/status` 的 `exp_limit_ok`、`effective_exp_max_us` 显示结果，不符时写 WARN 日志。custom 路线里正好落在整周期上的节点会在 `note` 里警告 |
| P0-2 | `--once`、restore、退出时的单次写入被 robcat 改回 | robcat 的 ISO 线程先 Get，aetuner 再 Set，robcat 最后把旧副本 Set 回去（stale-struct Set） | 所有“最后一次写入”（`--once`、`--once --restore`、SIGTERM 退出恢复）都改成**写入后持续校验**：每 200ms 读一次，被改回就重写，连续 `hold_ms`（3 秒）一致才算成功，最长 `hold_max_ms`（15 秒）。常驻进程里的 `/api/restore` 和 `enable=0` 在主循环里异步守护（HTTP 不阻塞），`/api/status` 的 `guard_active` 显示进度。每次 Set 后 `hold_ms` 内轮询间隔降到 200ms |
| P0-3 | 被污染的现场值被当成了 robcat 基线；`antiflicker 0` 一直没被“学”回来 | 1.0.0 启动时直接拿现场值做基线，学习 robcat 新值时也只和上一次写入比较 | 新增 tmpfs 状态文件 `state_file`（`/mnt/ram/aetuner.state`，本次开机有效），保存**基线**和 aetuner **写过的所有值**。启动时，现场值如果是 aetuner 写过的、又和基线不同，就用基线（没有状态文件时用 `orig_file`）纠正，并写日志。运行中只学习 aetuner 从未写过的值。`--once --restore` 优先用状态文件里的基线 |
| P0-4 | 设备上 `lo` 没有启用，`aetuner --http` 卡住 | 客户端只连 127.0.0.1，且没有超时 | 常驻进程额外监听 AF_UNIX 控制套接字 `ctl_socket`（`/mnt/ram/aetuner.sock`），`--http` 优先走它；连不上时依次尝试 `http_bind`、已启用网卡的地址、lo（仅当 lo 已启用），每次连接 2 秒超时。**脚本不会去启用 lo** |
| 次要 | aeprobe 的 “proc AnFlick == bEnable” 失败 | /proc 里标题为 AnFlick 的那一列实际打印的是 `enAEMode` | 改为与 `enAEMode` 比较，且只记 WARN。aeprobe 编译时加 `-DAE_MPI_READONLY`，二进制里**不引用任何 Set 符号**（`readelf --dyn-syms` 可验证） |
| 次要 | 打开后画面变暗 | robcat ISO 线程按 ISO 档位调 `u8Compensation`、`u16HistRatioSlope`、`u8MaxHistOffset`（ROBCAT_ANALYSIS §5） | 文档说明；新增可选键 `hist_ratio_slope`、`max_hist_offset`（默认 keep） |

## 1. 快速上手

| 二进制 | 用途 |
|---|---|
| `bin/aetuner` | 正式版。包含 mpi、vreg、mock 三种后端，默认使用 mpi |
| `bin/aeprobe` | 只读探针：只调用 Get 和 Query，用只读方式映射 VirtReg，并交叉比对 MPI、VirtReg 和 /proc 三方数据 |
| `bin/aetuner-mock` | 只包含 mock 后端，不链接任何海思库（NEEDED 只有 libc.so.0），用于 qemu 测试和现场演练 |

上设备的步骤见 **`onsite/ONSITE_TEST.md`**，顺序是 fetch → 01 → 02 → 03 → 04；出问题时执行 99 回滚。

```sh
aetuner [-c /app/config/aetuner.conf] [-p 8899] [--backend mpi|vreg|mock] [--once [--restore]] [--dry-run]
        [--set key=value]... [--no-wait] [-l logfile] [-v] [--print-config] [--http METHOD PATH [BODY]]
```

退出码：0 成功；1 运行时错误（Set 失败或回读不一致）；2 后端或 ISP 不可用；3 配置错误；4 ABI 自检失败；5 已经有实例在运行。

## 2. 工作流程（规格 5.1）

1. 解析参数和配置。配置文件不存在时使用默认值。用 `fcntl` 锁住 `/mnt/ram/aetuner.lock`，保证单实例。
2. 打开后端（mpi 后端会先检查 `/dev/isp_dev` 和 `/dev/mem`），然后**等待 ISP 就绪**：`/proc/umap/isp` 的 IntCnt 在增长，并且 Get 能成功，最多等 `isp_ready_timeout_s`（120 秒）。
3. 常驻模式下再等 `settle_delay_s`（10 秒）。
4. **基线**：Get 读取 ExposureAttr、AERouteAttrEx 和 AERouteAttr，做 ABI 自检（必须通过 MPI 的全部校验，数值也要合理）。然后读取 tmpfs 状态文件 `state_file`（基线 + aetuner 本次开机写过的值）和 `orig_file`：现场值里凡是 aetuner 写过、又与参考基线（优先状态文件，否则 `orig_file`）不同的字段，都换回参考值（P0-3）。没有历史记录时沿用 1.0.0 的判断：现场值恰好等于目标值，就用 `orig_file`。`orig_file` 不存在时写入解析后的基线，**已存在时不覆盖**。
5. 生成目标，然后按 **Get → 只改受控字段 → 预检 → 记入历史 → Set → 回读校验** 的顺序写入。先写路线，再写 ExposureAttr，这样 `bAERouteExValid=1` 时一定指向我们的路线。
6. 每 `watch_interval_ms` 毫秒执行一次 Get 并比对**受控字段**；每次 Set 之后的 `hold_ms` 内改为每 200ms 一次。不一致就重写，`overwrite_count` 加 1，日志里记下“robcat 改成了什么”；只有 aetuner **从未写过**的值才会被记为 robcat 的新基线。连续失败 5 次后暂停接管，可以用 `POST /api/enable?on=1` 恢复。
7. 收到 SIGTERM 或 SIGINT 时，如果 `restore_on_exit=1`，把**我们改过的字段**写回 robcat 的值，并保持校验 `hold_ms`，被 robcat 的旧副本改回就重写，然后退出。**不调用任何 Exit 函数**。SIGHUP 会重新读取配置。
8. 抗闪开启时，应用约 4 秒后用 Query 的实际路线核对 AE 真正用到的快门上限（`exp_limit_ok`）。

## 3. 受控参数（配置文件和 API 共用）

完整注释见 `conf/aetuner.conf`。`keep` 表示不碰 robcat 的值。

| 键 | 对应字段 | 默认值 | 说明 |
|---|---|---|---|
| `enable` | — | 1 | 0 表示写回快照并停止接管 |
| `exp_min_us` / `exp_max_us` | `stExpTimeRange.u32Min/Max`（µs） | keep / 40000 | 抗闪开启时取 k 个 1/(2f) 再加 2 行（40000 → 30060，AE 实际 29988）；固定帧率时还要小于一帧（见第 6 节） |
| `again_max` / `dgain_max` / `ispdgain_max` | `st{A,D,ISPD}GainRange.u32Max` | 31744 / 4096 / 2048 | 1024 表示 1 倍 |
| `sysgain_max` | `stSysGainRange.u32Max` | auto | auto 取三项上限的乘积 |
| `ae_mode` | `enAEMode` | fixfps | `slowshutter` 时快门上限取 `slow_exp_max_us`（80000），`u32GainThreshold` 取 `slow_gain_threshold`（32768） |
| `antiflicker_en` / `_freq` / `_mode` | `stAntiflicker.*` | 1 / 50 / **keep** | robcat 用的是 `enMode=1`（AUTO），规格写的默认值是 normal。为了只做必要的改动，这里保持原值 |
| `compensation` / `ev_bias` / `speed` / `tolerance` / `strategy` | `u8Compensation` 等 | keep | **robcat 会以 40ms 周期动态调整 compensation 和 ev_bias**，不建议控制 |
| `hist_ratio_slope` / `max_hist_offset` | `u16HistRatioSlope` / `u8MaxHistOffset` | keep | robcat 按 ISO 档位修改（ROBCAT_ANALYSIS §5）。恢复时只写一次，不做保持校验 |
| `hold_ms` / `hold_max_ms` | — | 3000 / 15000 | 写入后持续校验的时长和上限（P0-2）。`hold_ms=0` 只写一次就退出，03 用它模拟 robcat 的单次改回 |
| `state_file` | — | `/mnt/ram/aetuner.state` | 本次开机的基线和写入历史（P0-3），只写 tmpfs |
| `ctl_socket` | — | `/mnt/ram/aetuner.sock` | 本机控制套接字，lo 未启用时 `--http` 也能用（P0-4）；留空表示不监听 |
| `mock_race` | — | 0 | 仅 mock：接下来 N 次 Set 会被模拟的 robcat 旧副本改回 |
| `route_mode` | — | auto | `auto`：快门优先的 5 节点路线；`sdk`：`bAERouteExValid=0`；`custom`：配合 `route=t:ag:dg:idg;...`；`keep`：不动路线 |
| `watch_interval_ms` / `settle_delay_s` / `restore_on_exit` | — | 1000 / 10 / 1 | |
| `http_port` / `http_token` / `http_bind` | — | 8899 / 空 / 0.0.0.0 | 设置了 token 后，所有 `/api/*` 请求都要带 `token=` 参数或 `X-Token` 请求头 |
| `orig_file` / `log_file` | — | `/app/config/aetuner.orig` / 空 | 安装版的 log_file 是 `/mnt/ram/aetuner.log`，大小限制 256KB，超过后轮转到 `.1` |
| `fps_cap` | — | 1 | 固定帧率加抗闪时，把上限收敛到一帧之内 |
| `exp_op` | `enOpType` | keep | `auto` / `manual`。manual 时 `me_*` 里为数字的分量使用手动值 |
| `me_exp_us` | `stManual.enExpTimeOpType` + `u32ExpTime`（µs） | keep | 1..2000000，超过 65533 行按传感器极限截断。固定帧率下最多一帧（25fps 约 39.9ms），更长要 `ae_mode=slowshutter` |
| `me_again` / `me_dgain` / `me_ispdgain` | `stManual.en*OpType` + `u32AGain/DGain/ISPDGain` | keep | 1024 = 1 倍；`auto` = 该分量由 AE 决定。IMX385 Again 上限 31744 |
| `nr_enable` / `nr_thresh` | `ISP_NR_ATTR_S.bEnable` / `enOpType` + `stManual.u8Thresh` | keep | `nr_thresh` 数字 = 手动强度 0–255；`auto` = 按 ISO 的自动表 |
| `dpc_dynamic` | `ISP_DP_ATTR_S.stDynamicAttr.bEnable` | keep | 动态坏点校正；静态坏点表（标定的热像素）原样写回，不改 |
| `sharpen_enable` / `sharpen_texture` / `sharpen_edge` | `ISP_YUV_SHARPEN_ATTR_S.bEnable` / `enOpType` + `stManual.u8TextureSt/u8EdgeSt` | keep | 两个强度任一为数字 → 手动；都为 `auto` → 自动；`auto` 和数字不能混用。robcat 白天的 ISO 线程会改写 YUV 锐化，restore 时这些字段只写一次 |
| `bayer_sharpen_enable` | `ISP_BAYER_SHARPEN_ATTR_S.bEnable` | keep | |
| `isp_watch_interval_ms` | — | 3000 | 上面 ISP 模块的轮询周期（DP 结构体 32KB，比曝光的 Get 重） |

自动路线（`ae_route_auto`）如下。连续两个相同的节点会合并，光圈字段照抄 robcat 路线的值。

```
node0: exp_min,      1x,        1x,        1x
node1: exp_max_eff,  1x,        1x,        1x
node2: exp_max_eff,  again_max, 1x,        1x
node3: exp_max_eff,  again_max, dgain_max, 1x
node4: exp_max_eff,  again_max, dgain_max, ispdgain_max
```

每次 Set 之前都会完整复刻 `SetExposureAttr` 和 `ISP_RouteExCheck` 的校验规则（见 ABI_CHECK §5），不合规的目标会被拒绝（API 返回 400）。

## 4. HTTP API（端口 8899，返回 JSON，带 `Access-Control-Allow-Origin: *`）

完整的接口参考（请求格式、鉴权、每个接口的返回示例和字段说明、错误码、全部配置键）见 [API.md](API.md)。下表是速查。

| 方法与路径 | 作用 |
|---|---|
| `GET /` | 内嵌单页：实时状态每秒刷新；每项显示设定值和实际值，只提交改动过的键；“应用 / 应用并保存 / 撤销”、预设、停止接管 / 重新接管 |
| `GET /api/effective` | 按配置键给出实际生效的值（配置单位），以及 `source`（各部分的读取结果）、`restart_pending`、`route_ex_valid`。会现读 AE 和 ISP 模块，不适合每秒轮询（网页 10 秒一次）。详见第 0c 节 |
| `GET /api/status` | 调用 Query：`exp_time_us`、`lines`、`again`、`dgain`、`ispdgain`、`sysgain`（1024 表示 1 倍）、`sysgain_x`、`iso`、`ave_lum`、`hist_error`、`exposure_is_max`、`fps`、`lines_per_500ms`；另外有 `range_max_us`（写入的上限）、`exp_eff_us`（按 AE 取整规则算出的实际上限）、`effective_exp_max_us`（Query 实际路线里的最大快门）、`exp_limit_ok`（1 一致，0 不一致，-1 尚未核对）、`exp_limit_msg`、`guard_active`、`hold_rewrites`、`enforcing`、`overwrite_count`、`last_overwrite_ts`、`last_overwrite`、`uptime_s`、`backend`、`set_count`、`set_fail`、`target`（含 `note`，例如抗闪取整的说明） |
| `GET /api/config` | 当前配置、目标、目标错误信息 |
| `POST /api/config` | 部分更新：先校验（包括目标生成和 MPI 等效校验）再立即应用；`persist=0` 表示只应用不保存。非法参数返回 400，不做任何改动 |
| `GET /api/raw` | Get 回来的完整结构体（Exp、RouteEx、Route、Query） |
| `GET /api/orig` | robcat 快照（当前恢复基线） |
| `POST /api/restore` | 写回快照，并设置 `enable=0`；`persist=1` 时同时保存配置。之后在后台守护 `hold_ms`，`guard_active` 变成 0 表示稳定 |
| `POST /api/enable?on=1` | 重新开始接管（`on=0` 等同于 restore）；同时重新尝试被停用的 ISP 模块 |
| `GET /api/hcg` | 1.3.0：单字节读一次传感器 0x3009，返回 `hcg` 对象（字段见第 0b 节）。只读；切换用 `POST /api/config` 的 `hcg=0|1|keep`。HCG 开关被停用时返回 503 |
| `GET /api/ircut` | 1.5.0：读一次 GPIO7（IR-CUT 引脚），返回 `ircut` 对象（字段见第 0d 节）。只读；切换用 `POST /api/config` 的 `ircut=day|night|keep`。开关被停用时返回 503 |
| `GET /api/nr3d` | 1.6.0：读一次 VPSS 组 0 的属性，返回 `nr3d` 对象（字段见第 0e 节）和 `attr`（24 个字）。只读；切换用 `POST /api/config` 的 `nr3d=off|on|keep`。开关被停用时返回 503 |
| `GET /api/isp` | 1.2.0：NR / DP / YUV 锐化 / Bayer 锐化的完整结构体（带保护区的 Get，只读）。`/api/status` 里另有 `op_type`、`manual`（当前 stManual）、`manual_ok`、`manual_msg`、`sensor_max_exp_us`、`isp`（每个模块的 `avail` 1 可用 / 0 停用 / -1 未用、`sets`、`overwrites`、`error`、`live`，以及 `baseline`） |

```sh
curl http://192.168.1.138:8899/api/status
curl -X POST http://192.168.1.138:8899/api/config -d 'exp_max_us=40000&antiflicker_en=0&persist=0'
curl -X POST http://192.168.1.138:8899/api/restore
/app/bin/aetuner --http GET /api/status        # 设备本机调用，走 /mnt/ram/aetuner.sock，不依赖 lo、wget、curl
```

## 5. 后端

| 后端 | 实现 | 用途 |
|---|---|---|
| `mpi`（默认） | 只调用 7 个允许的函数（`src/be_mpi.c`）。离线证明了它们在别的进程里可用，调用闭包里没有任何 Init/Exit（ABI_CHECK §3、§4） | 主方案 |
| `vreg` | 用和 libisp 相同的 `ioctl(VREG_DRV_GETADDR)` 查 VirtReg 物理地址，并与 `/proc/media-mem` 中的 `VirtReg0/1` **交叉核对，必须一致**；然后 mmap `/dev/mem`（`O_SYNC`、`MAP_SHARED`）。**只写值有变化的受控字段**，编码方式和写入顺序与 MPI 相同（路线：清更新标志 → 写入 → 置标志）。不碰 ISP 硬件寄存器（权重表） | MPI 不可用时的备选。aeprobe 的只读模式也用它交叉校验 MPI |
| `mock` | 内存模拟，初始值取自设备快照。`tick()` 模拟 robcat：每 `mock_revert_s` 秒执行一次 SetDayParam；每 3 秒改一次 comp 和 EVBias，模拟 ISO 线程；`mock_race=N` 时模拟 N 次 stale-struct Set。Query 按设备的取整规则（L500=16890，先取整行再取整半周期，fixfps 最多 VMAX−2 行）模拟 AE 结果，能复现 1.0.0 现场的 19982µs。环境变量 `AETUNER_MOCK_STATE=<文件>` 可让多个进程共享同一个模拟 ISP（仅测试用）。1.2.0：Query 按手动值给出结果（固定帧率限一帧，慢快门可到 65533 行并降帧）；模拟 4 个 ISP 模块，SetDayParam 会把锐化和动态坏点改回；`AETUNER_MOCK_ISP_ABI=<模块>` 模拟结构体比头文件大，`AETUNER_MOCK_ISP_NOSYS=<模块>` 模拟缺符号。1.3.0：模拟传感器寄存器 0x3009（存进共享状态文件），`AETUNER_MOCK_SNS_REG` 初始值、`AETUNER_MOCK_SNS_FAIL=read|write|all` I2C 出错、`AETUNER_MOCK_SNS_STUCK=1` 写入无效、`AETUNER_MOCK_SNS_REINIT_S=n` 每 n 秒模拟传感器重新初始化。1.5.0：模拟 GPIO7（IR-CUT，存进共享状态文件），`AETUNER_MOCK_IRCUT_DIR`、`AETUNER_MOCK_IRCUT_FAIL=1` 见第 0d 节。1.6.0：模拟 `/dev/vpss` 的组 0 属性（存进共享状态文件），故障注入见第 0e 节。1.6.1：慢快门手动时按 lib_hiae 模拟帧长（auto → manual 时冻结 E，帧长 = clamp(E ÷ 阈值, min, max) + 2），模拟的 SetDayParam 被 MPI 校验拒绝时整个不生效（SLOW_SHUTTER.md §8.3） | qemu 测试和现场演练 |

## 6. 已知事实与限制（务必阅读）

- **抗闪与 40ms**：AE 库先把快门上限向下取整到整行，再向下取整到 1/(2f) 的整数倍（ABI_CHECK §9）。25fps 时帧长 1351 行，传感器最多只能曝光 1349 行，凑不满 4 个 10ms（1351.2 行）。所以 **`antiflicker_en=1` 时实际上限是 30ms**：aetuner 写入 30060µs，AE 用 1013 行 = 29988µs，比 10ms 减少约 9.5dB 增益。要达到规格里“Line 约 1349、增益降约 4 倍”，需要：
  - `antiflicker_en=0`：50Hz 交流灯光下，如果快门不是 10ms 的整数倍，可能出现横纹；40ms 时约等于 4 个周期，影响很小；
  - 或者 `ae_mode=slowshutter`：降帧，快门可到 40 / 50 / ... / 80ms。

  `02_once.sh af0` 专门测试 40ms。
- **ld-uClibc 不支持 RPATH/RUNPATH**（编译时没开 `LDSO_RUNPATH`）。所以海思库的 NEEDED 写成了绝对路径 `/app/lib/...`，见 ABI_CHECK §8。RUNPATH=/app/lib 仍然保留。
- **读-改-写的竞争（现场已证实，P0-2）**：robcat 的 ISO 线程每 40ms 检查一次，ISO 档位变化时执行 Get→改→Set。它 Get 之后、Set 之前 aetuner 写入的值，会被它的旧副本整体覆盖。1.0.0 的 diag2 里，restore 写入后就被这样改回，留下“曝光是 aetuner 的、路线是出厂的”混合状态。1.1.0 的应对是写入后保持校验（`hold_ms`）、常驻进程在 Set 后加密轮询，以及基于写入历史的基线纠正。反过来，robcat 被 aetuner 覆盖的字段（comp 等）不在受控范围内，它下一轮会自己写回；恢复时这些动态字段只写一次，不和 robcat 抢。
- **夜间模式**：`Sony385_SetNightParam` 把 SysGain 上限设成 445888、ISPDGain 上限设成 1024。aetuner 默认会把这两项改成自己的值；如果希望夜间保留 robcat 的设置，把对应键设成 `keep`。
- vreg 后端读不到权重表和直方图（它们在 ISP 硬件寄存器里），`ave_lum` 为 0。vreg 后端支持手动曝光，但**不支持 ISP 模块**（NR/DP/锐化不在 VirtReg 的 AE 区），这些键会被忽略并在状态里说明。
- **1.6.0 待现场确认**：robcat 是否在运行中重新建组（例如在 App 里改分辨率或码流设置）。重新建组后 `bNrEn` 会回到 1，`nr3d_check_s` 会在几秒内重新关掉，`nr3d.overwrites` 会增加；如果看到它增加，说明有这条路径。
- **1.3.0 待现场确认**：单字节读 0x3009 在设备上是否安全（先用厂商 `i2c_read` 试，见第 0b 节）；HCG 打开后 robcat 的日夜切换、重启 ISP 是否会把 0x3009 改回 0x02（可临时设 `hcg_check_s=10` 观察 `hcg.overwrites`）。
- **1.2.0 待现场确认**：
  1. 手动曝光在慢快门模式下能否超过一帧（SDK 文档没有写明 AE 在手动模式下是否降帧）。看 `manual_ok`：如果快门停在一帧（约 39.9ms），说明需要另外降帧（例如 `HI_MPI_ISP_SetPubAttr` 的帧率，本版没有做）；
  2. 手动快门是否被 `ExpTimeRange` 限制（`note` 会提示，必要时把 `slow_exp_max_us` 也设到同样的值）；
  3. 4 个 ISP 结构体已对照设备 libisp.so 的反汇编核对一致（ABI_CHECK §11）。上机后日志里应有 `ISP module xx: ... ok (N bytes, guard intact)`；如果设备固件和导出的库不是同一版本，运行时保护会停用不一致的模块；
  4. robcat 夜间模式是否还会改写 YUV 锐化（白天模式的 ISO 线程每 40ms 写一次，若夜间也写，`overwrites` 会持续增加，日志里每次都有 WARN）。
- **待现场确认（离线无法验证）**：
  1. `/dev/isp_dev` 的 `ISP_DEV_SET_FD` 由第二个进程调用时，内核侧是否有副作用。按 SDK 惯例只是绑定 fd 的私有数据，01 的探针会验证；
  2. 慢快门降帧是否稳定；
  3. 24 小时稳定性。离线浸泡测试见第 8 节。
- **开机后第一次启动**：tmpfs 状态文件在重启后消失，此时基线来自现场值，`orig_file` 只用于 1.0.0 的“现场值等于目标值”判断。重启后 robcat 会重新初始化 ISP，所以现场值就是 robcat 的值。

## 7. 构建

完整步骤、工具链组成、实测结果和常见问题见 **[BUILD.md](BUILD.md)**。简要流程（Ubuntu 24.04）：

```sh
sudo apt install gcc-arm-linux-gnueabi qemu-user unifdef patchelf busybox git python3 cmake
sh toolchain/bootstrap.sh --hiview   # 拉 uClibc v0.9.33.2 头文件、libjpeg-turbo 3.1.0（和 HIVIEW），生成 toolchain/sysroot 和 ext/jpeg-arm
make                                 # → build/ 和 bin/（已 strip）
make test                            # qemu-arm -L devroot：单元测试 + 集成测试
make abicheck SDK_INC=$PWD/ext/HIVIEW/mod/mpp/3519/inc/hisisdk
make webui                           # 改了 src/webui.html 之后重新生成 src/webui.h
busybox sh tests/onsite_selftest.sh .
sh tests/onsite_flow.sh . devroot 3  # 02/03 现场脚本的离线全流程（约 5 分钟）
```

编译和测试用到的设备文件（uClibc 运行库、7 个海思库、`app_start.sh`）已放在 `devroot/`，清单和 md5 见 `devroot/README.md`。用一份新的设备导出时，先用 `toolchain/prep_rootfs.sh` 解包。zip 包会把 `libc.so.0` 等符号链接变成空文件，这个脚本会把它们还原。

工具链：Ubuntu 的 `gcc-arm-linux-gnueabi`（gcc 13），`-mcpu=cortex-a7 -mfloat-abi=softfp`。头文件取自 uClibc 0.9.33.2 源码，`bits/uClibc_config.h` 和启动代码 `crt1.S` 是手写的。链接时只用设备上的原件（uClibc、海思 MPI/ISP/AE 库），不碰宿主机的 glibc；libgcc 静态链入。设备的 `ld-uClibc` 不认 RUNPATH，所以链接用的海思库副本把 SONAME 改成了 `/app/lib/` 下的绝对路径（`patchelf`）。用这套脚本重新编译 1.1.0 的源码，结果与 1.1.0 发布包的 `bin/` 逐字节相同。

## 8g. 离线测试结果（1.6.2 / aegrab 1.3.1）

| 测试 | 结果 |
|---|---|
| `ae_unittest`（qemu） | **473/473 通过**（新增 58 项：让 JPEG 编码的每一次内存分配依次失败，检查返回 `NOMEM`、没有剩余内存块、没有重复释放；旧代码在同样的测试下失败） |
| `tests/qemu_integration.py`（qemu） | **300/300 通过**（新增 4 项：GET / POST 参数不带 `=` 时正常应答，守护进程仍在） |
| JPEG 输出 | 2 幅图 × 4 组参数，1.3.1 与 1.3.0 的文件逐字节相同 |
| 未做 | 设备上的 1.6.2 / aegrab 1.3.1 验证 |

## 8f. 离线测试结果（1.6.1）

| 测试 | 结果 |
|---|---|
| `ae_unittest` | **355/355 通过**（新增 9 项：慢快门手动时 `exp_min` = 手动快门、阈值 = 系统增益上限并写进结构体；配置的 `exp_min_us` 被替换；手动快门高于慢快门上限时 Min = Max 且通过 MPI 校验；手动快门为 auto 时不覆盖；回到 auto 或 `ae_mode=keep` 时，写过的两项回到 robcat 的值，没写过则保持 keep） |
| `tests/qemu_integration.py`（qemu） | **278/278 通过**（`--native` 为 231/231）。第 6 节新增 5 项：1.5 s 手动时 `exp_min` / 阈值的实际值；不离开手动改成 0.5 s（2 fps）；20 ms 时 25 fps；`exp_op=auto` 后 `exp_min` 回到 30、阈值回到 32768；再切回 1.5 s。第 8 节改为检查慢快门手动时 `/api/effective` 的阈值和 `exp_min_us`。旧的 `ae_logic.c` / `aetuner.c` 配新 mock：6 项失败（1.5 s 达不到） |
| 网页 | headless Chromium 对 mock 守护进程（慢快门手动 1.5 s）：`exp_min_us`、`slow_gain_threshold` 显示由 aetuner 设定的说明，实际值不标红，无控制台错误 |
| `onsite_selftest.sh` / `onsite_flow.sh` | 0 失败 |
| 编译 | 无警告，重复编译结果逐字节相同；同一环境先重编 1.6.0 的源码，四个文件与 1.6.0 的 md5 逐字节相同。`bin/aegrab` 不变，其余三个的 md5 见 `MD5SUMS.device` |
| 未做 | `make abicheck`（结构体和偏移没有改动）；设备上的 1.6.1 验证（SLOW_SHUTTER.md §8.5） |

## 8e. 离线测试结果（1.6.0）

| 测试 | 结果 |
|---|---|
| `ae_unittest` | **233/233 通过**（新增 21 项：`nr3d` 只接受 keep/off/on/0/1、`nr3d_check_s` 范围、ioctl 编码里的大小和方向、`bNrEn` 在字节 20、布局检查接受设备值并拒绝 5 种异常、驱动错误码翻译、状态文件 `vpss.nr3d_off` 往返） |
| `tests/qemu_integration.py`（qemu） | **232/232 通过**（`--native` 为 225/225）。新增第 10 节 33 项：默认 keep 只读不写、每次状态请求读一次；`nr3d=off` 一次 Set、回读、只有字 5 变化、日志；重复设置不重写；`GET /api/nr3d`、POST 返回 405；`/api/effective`；`nr3d=keep` / `enable=0` / `/api/restore` / SIGTERM 都重新打开；robcat 重新建组后被定期检查发现并重新关掉；kill -9 后重启按状态文件打开；`--once`、`--dry-run`、`--once --restore`；Set 被拒、结构体异常、Set 无效（回读不一致）、没有 `/dev/vpss` 都只停用 3DNR 开关而曝光照常接管；网页含 3D 降噪一栏 |
| 网页 | headless Chromium 对 mock 守护进程：3D 降噪一栏显示实际状态，点“关闭”→“应用”后状态行变为 `bNrEn = 0`，预设填入正确，无控制台错误 |
| `make abicheck` | 通过：在原有 65 + 44 项之外，`VPSS_GRP_ATTR_S` 大小、13 个字段偏移和 2 个 ioctl 大小与 HIVIEW 头文件一致；把 `bNrEn` 的位置故意改错会编译失败 |
| `onsite_selftest.sh` / `onsite_flow.sh` | 0 失败 |
| 编译 | 无警告，重复编译结果逐字节相同；同一环境先重编 1.5.0 的源码，三个文件与 1.5.0 的 md5 逐字节相同。md5 见 `MD5SUMS.device` |

## 8d. 离线测试结果（1.5.0）

| 测试 | 结果 |
|---|---|
| `ae_unittest` | **212/212 通过**（新增 10 项：`ircut` 只接受 keep/day/night、文本形式、掩码地址 0x12147200 / 数据地址 0x121473fc、状态文件 `gpio.ircut_night` 往返） |
| `tests/qemu_integration.py`（qemu） | **199/199 通过**（`--native` 为 192/192）。新增第 9 节 26 项：默认 keep 只读不写、每次状态请求读一次；`ircut=night` 只写一次、不回读；重复设置不重写；`GET /api/ircut`、POST 返回 405；`/api/effective` 读出 night；`ircut=keep` / `enable=0` / `/api/restore` / SIGTERM 都切回白天；kill -9 后重启按状态文件切回；`--once`、`--dry-run`、`--once --restore`；引脚不是输出时不写、`/dev/mem` 打不开只停用 IR-CUT 而曝光照常接管；网页含 IR-CUT 一栏 |
| 编译 | 无警告，重复编译结果逐字节相同；同一环境重编 1.4.0 的源码，三个文件与 1.4.0 的 md5 逐字节相同。md5：aetuner `e614d0ee37b8e22bb0369d4b13f5406d`、aeprobe `2a29b1a8c642622ee8d41351dba2e917`、aetuner-mock `627c157164a4ed7b9623948e512160cf`（也写在 `MD5SUMS.device` 里） |
| 网页 | headless Chromium：IR-CUT 一栏点“夜间”→ 底部显示 1 项未应用 →“应用”后实际值和状态行变为夜间（GPIO7_7 = 0），改回“保持”并应用后切回白天；无脚本错误 |
| 其他 | `onsite_selftest.sh` 通过 |

**上机前先做一次只读确认**：`devmem 0x12147400` 的 bit7 应为 1（输出），`devmem 0x121473fc` 的 bit7 为 1（白天）。然后用 `aetuner --once --set ircut=night` 试一次，应能听到切换声，输出里有 `IR-CUT: night, GPIO7_7 = 0`；`aetuner --once --restore` 切回白天。

## 8c. 离线测试结果（1.4.0）

| 测试 | 结果 |
|---|---|
| `ae_unittest` | **202/202 通过** |
| `tests/qemu_integration.py`（qemu） | **173/173 通过**（`--native` 为 166/166）。新增第 8 节 14 项：`/api/effective` 每个配置键一项且不含 `http_token`；AE 值按配置单位读回（`exp_max_us` 40000 → 实际 30060）；生效的 RouteEx；keep 的键给出 robcat 的值；`hcg=keep` 时不访问 I2C；慢快门下上限在 `slow_exp_max_us`、`exp_max_us` 为 null；手动曝光、NR、锐化、HCG 读回；改 `http_port` 后仍报运行中的端口并列入 `restart_pending`；POST 返回 405；网页使用新接口 |
| `make webui-check` | `src/webui.h` 与 `src/webui.html` 一致（`make test` / `make native-test` 会先检查） |
| 网页 | 用 qemu 运行 ARM 版 `aetuner-mock`，headless Chromium 测 23 个场景：只提交改动项、keep 不被覆盖、401 时弹出令牌输入并记住、超范围 / 自定义路线未填 / 锐化自动与数值混用时拦下、抗闪取整提示、星空预设应用并保存、慢快门下淡化快门上限、停止接管和重新接管、手机宽度无横向溢出；无脚本错误 |
| 其他 | `make abicheck`、`onsite_selftest.sh`、`onsite_flow.sh` 均通过；ELF 检查同 BUILD.md，无 `GLIBC_` 版本 |

## 8b. 离线测试结果（1.3.0）

| 测试 | 结果 |
|---|---|
| `ae_unittest` | **202/202 通过**（新增 15 项：`hcg` 只接受 keep/0/1、地址和周期范围、0x3009 合法值、开关取值保留 FRSEL、状态文件 `sns.hcg_on` 往返） |
| `tests/qemu_integration.py`（qemu） | **159/159 通过**（`--native` 为 152/152）。新增第 7 节 28 项：默认 keep 不访问 I2C；`hcg=1` 写入并回读、场景增益减半；`GET /api/hcg`；重复设置不重写；`hcg=keep` / `enable=0` / `/api/restore` / SIGTERM 都关回 0x02；kill -9 后重启按状态文件关回；`hcg_check_s` 发现传感器重新初始化后重写；`--once`、`--dry-run`、`--once --restore`；0x3009 值不合法时不写、I2C 写失败、写入无效（回读不一致）、连续 3 次读失败只停用 HCG 而曝光照常接管。第 5 节加了完整 aetuner 二进制的 mock HCG |
| I2C 系统调用 | 用 qemu-arm `-strace` 跑 ARM 版 `src/sns.c`：读 = 一次 `ioctl(fd, 0x707, …)`；写 = `ioctl(fd, 0x706, 0x1a)` 后 `write` 3 字节，与厂商 `i2c_read` / `i2c_write` 一致 |
| 网页 | headless Chromium：HCG 下拉框读出和提交配置，状态行显示 0x3009 的值，无脚本错误 |

## 8a. 离线测试结果（1.2.0）

ARM 二进制按 BUILD.md 编译，在 qemu-arm 里用 `devroot` 中设备自己的 uClibc 和海思库运行：

| 测试 | 结果 |
|---|---|
| `ae_unittest` | **187/187 通过**（新增 51 项：新配置键和范围、慢快门截断到 65533 行、手动曝光字段映射 / 应用 / MPI 校验 / diff / 写回、固定帧率提示、ISP 目标生成、apply/diff/validate、带保护区的 Get（越界、取值异常、缺符号、后端错误、首次探测发现未写字段）、状态文件里 ISP 基线和历史的往返） |
| `tests/qemu_integration.py`（qemu） | **130/130 通过**（第 1–5 节原有测试全部通过；`--native` 模式下跳过第 5 节，为 124/124。新增第 6 节 24 项：2 s 截断、手动 1.5 s / Again 31744 生效且降帧、robcat 改回后手动仍有效、固定帧率下 `manual_ok=0`、ISP 四个模块生效且静态坏点表不变、robcat 改回动态坏点后重写、退出后 ISP 恢复成 robcat 的值、ISP 基线由状态文件纠正、结构体越界和缺符号只停用对应模块） |
| 网页 | headless Chromium 打开内嵌页面，无脚本错误；手动曝光 / ISP 输入框能读出和提交配置 |
| `make abicheck` | 通过：HIVIEW V1.0.5.0 头文件与设备库反汇编得到的 65 项 AE 偏移、44 项 ISP 偏移全部一致 |
| `onsite_selftest.sh` / `onsite_flow.sh` | 0 失败 |
| ELF | 解释器 `/lib/ld-uClibc.so.0`；海思库 NEEDED 为 `/app/lib/` 绝对路径；无 `GLIBC_` 版本；aeprobe 不引用任何 Set 符号 |

## 8. 离线测试结果（1.1.0）

| 测试 | 结果 |
|---|---|
| `build/ae_unittest`（qemu） | **136/136 通过**。在 1.0.0 的基础上新增：AE 抗闪取整规则（含 0.95 周期阈值；30000µs 在 L500=16890 下只有 20000µs，与现场一致）、新的 `ae_af_quantize`（30060 / 40060 / 33393 / 80060，以及 10–90ms 每 1ms 的往返）、写入历史（只记录与 robcat 不同的值、容量上限）、基线纠正（5 个被污染的字段加路线）、状态文件往返（逐字节一致）、缺失和损坏的状态文件、可选的 hist 字段、新配置项的默认值 |
| `tests/qemu_integration.py` | **106/106 通过**。新增：mock 按设备规则取整（实际 29988µs）、`exp_limit_ok` 生效校验、P0-1 回归（30000µs 的路线节点会被标出，mock 给出 19982µs）、tmpfs 状态文件内容、常驻进程中 robcat 旧副本 Set 被重写且**不会被学成基线**、`/api/restore` 的异步守护、退出恢复顶住 2 次旧副本 Set、`--once` 顶住 2 次、`--once --restore` 顶住 1 次（多进程共享 mock ISP，再用新进程 `--dry-run` 验证没有差异）、被污染的现场值由状态文件纠正（删掉 `orig_file` 证明用的是状态文件）、`--http` 只走 AF_UNIX 套接字、套接字缺失时回退 TCP、无人监听时退出码 2 且不卡住、退出时删除套接字 |
| `tests/onsite_selftest.sh`（busybox sh） | 通过：proc 提取函数；04 安装、重复安装、99 回滚（app_start.sh 逐字节还原，两条路径都验证）；所有脚本语法检查 |
| `tests/onsite_flow.sh`（新增） | 通过：在宿主机上用 qemu 里的 aetuner-mock、伪造的 robcat PID、554 端口和递增的 IntCnt，完整跑通 02 和 03。API 全部经由控制套接字；A 阶段 `exp_limit_ok=1`；C 阶段检测到改回；`/api/restore` 守护结束；退出恢复校验通过；套接字已删除 |
| 浸泡测试 | 60 秒：TCP 和 AF_UNIX 共 15.5 万次请求，0 错误；robcat 改回 63 次，旧副本 Set 29 次；RSS +32kB；退出码 0，退出恢复完成 |
| ABI | 与 1.0.0 相同（65 项断言），结构体没有变化。aeprobe 的动态符号里没有任何 Set |

## 9. 目录

```
bin/        aetuner aeprobe aetuner-mock aegrab（ARM，uClibc，已 strip）
conf/       aetuner.conf
onsite/     ONSITE_TEST.md fetch.sh common.sh 01_probe.sh 02_once.sh 03_daemon.sh 04_install.sh 99_rollback.sh collect.sh
src/        ae_abi.h abi_expect.h isp_abi.h isp_abi_expect.h isp_mod.[ch] sns.[ch] ircut.[ch] vpss.[ch] aetuner.c aeprobe.c ae_logic.[ch] be_mpi.c be_vreg.c be_mock.c vreg_map.[ch] config.[ch] http.[ch] isp_proc.[ch] util.[ch] webui.html webui.h（由 webui.html 生成） backends.c backend.h
            aegrab.c grab.[ch] grab_srv.[ch] grab_dng.[ch] grab_jpeg.[ch]（aegrab，见 GRAB.md）
tests/      unittest.c qemu_integration.py onsite_selftest.sh onsite_flow.sh abi_sdkcheck.c proc_umap_isp.txt
toolchain/  bootstrap.sh prep_rootfs.sh mksysroot.sh mkjpeg.sh armuc-gcc crt1.S uClibc_config.h（见 BUILD.md）
licenses/   libjpeg-turbo 的许可证（静态链接进 aegrab）
devroot/    编译和 qemu 测试用的设备文件：uClibc 运行库、7 个海思库、app_start.sh（清单见 devroot/README.md）
API.md      HTTP API 参考
BUILD.md    编译指南
IRCUT.md    IR-CUT 滤光片的软硬件情况（GPIO7_7，robcat 不自动切换）和手动切换方法
VPSS_3DNR.md  机内 3D 降噪（VPSS 组 0 的 bNrEn、robcat 的 NRS 强度表、ioctl 和结构体、现场测试）和 1.6.0 的开关
re/         逆向脚本 + evidence/（反汇编片段、字段映射、调用图、robcat 比对、robcat ISO 查找表）
tools/      交接包里的现场工具（tn.py recv.py vreg_dump.sh snap.sh onvif.py），未改动；mkwebui.py 生成 src/webui.h
MD5SUMS.device  fetch.sh 使用的下载清单
```
