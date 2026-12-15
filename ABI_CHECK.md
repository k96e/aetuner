# ABI_CHECK.md：离线 ABI 校验记录

对象：设备上的 `lib_hiae.so`（md5 `3a9bb2ddd78dd8f558c179e94b739647`）、`libisp.so`（`4d4e6518…`）、`libmpi.so`（`d2de8ab1…`），版本 `Hi3519V101_ISP_V1.0.4.0 B040`，编译于 2017-11-10。设备快照里所有库的 md5 都与 `device_files.tar` 一致，共核对 69 个文件。

工具：binutils `arm-linux-gnueabi-objdump`（2.42），以及 `re/` 下的几个脚本：

| 脚本 | 作用 |
|---|---|
| `callgraph.py` | 计算函数的调用闭包 |
| `fieldmap.py` | 跟踪符号寄存器，还原 VirtReg 偏移和结构体偏移的对应关系 |
| `strrefs.py` | 解析 PC 相对寻址引用的字符串 |
| `sigmatch.py` | 对 .so 和 robcat 中的同名函数做归一化指令序列比对 |
| `callers.py`、`annot.py` | 分析 robcat 的调用点 |

原始证据都在 `re/evidence/`：各函数的完整反汇编、字段映射表、调用图、robcat 比对结果。

结论：

| 检查项 | 结论 |
|---|---|
| 结构体布局 | V1.0.5.0 SDK 头文件的布局与 V1.0.4.0 库**完全一致**。65 项偏移和 sizeof 由反汇编得到，写进了 `src/abi_expect.h`，由 `src/ae_abi.h`（本项目的结构体）和 `tests/abi_sdkcheck.c`（SDK 原头文件）**同时**用 `_Static_assert` 校验，两边都通过 |
| 在非 robcat 进程中调用 Get/Set | **可以**。前置条件只依赖内核状态，不依赖本进程的初始化状态 |
| Get/Set/Query 的调用闭包 | 不包含任何 Init、Exit 或 Register 逻辑 |
| 链接到的 .so 的构造函数 | 只有 gcc crtstuff 自带的 `frame_dummy`，`_init` 是空函数 |
| robcat 中静态链接的同名函数 | Get/SetExposureAttr、Get/SetAERouteAttrEx、QueryExposureInfo、ISP_RouteExCheck 的归一化指令序列与 .so **100% 相同**，`AeExtRegsRead` 为 99.7% |

---

## 1. 头文件来源

找不到 V1.0.4.0 SDK。使用的是 GitHub `openhisilicon/HIVIEW` 仓库 `mod/mpp/3519/inc/hisisdk/` 下的头文件，对应 Hi3519V101 MPP V1.0.5.0（`hi_defines.h` 里 `HICHIP=HI3519_V101`）。另一个仓库 `nikitos1550/hi3519v101_go` 的 `application/sdk/hi3516av200/include` 与它逐字节相同。

本项目**没有直接 include SDK 头文件**。`src/ae_abi.h` 只摘录了需要的类型，名字与 SDK 保持一致，偏移以反汇编结果为准。验证方法：`make abicheck SDK_INC=…/hisisdk`。

## 2. 结构体偏移对照表（反汇编证据 → `_Static_assert`）

### 2.1 `ISP_EXPOSURE_ATTR_S`（sizeof 416）

证据来自 `HI_MPI_ISP_GetExposureAttr`（lib_hiae `0x1ac48`）。`r6` 是用户传入的结构体指针，`r7` 是 AE 扩展寄存器块的基址 V。完整列表见 `re/evidence/fieldmap_GetExposureAttr.txt`，Set 方向见 `fieldmap_SetExposureAttr.txt`。

| 结构体偏移 | 字段 | VirtReg 来源 | 指令（Get） |
|---:|---|---|---|
| 0 | bByPass | V+0x001 u8 & 1 | `1ad38 str r3,[r6]` |
| 4 | enOpType | V+0x056 u16 bit0（1 表示 MANUAL） | `1ad74 streq sl,[r6,#4]` |
| 8 | u8AERunInterval | V+0x198 u8 | `1ad8c strb r0,[r6,#8]` |
| 12 | bHistStatAdjust | V+0x156 u16 & 1 | `1ad4c` |
| 16 | bAERouteExValid | V+0x3d4 u8 & 1 | `1ad68` |
| 20..32 | stManual.en*OpType | V+0x056 的 bit3、bit9、bit10、bit11 | `1afcc..1affc ubfx` |
| 36..48 | stManual.u32ExpTime..ISPDGain | V+0x05c..0x068 | `1b004..1b028` |
| **52 / 56** | **stExpTimeRange.Max / Min** | **V+0x010 / 0x014** | `1ad98 / 1ada4` |
| 60 / 64 | stAGainRange.Max / Min | V+0x018 / 0x01c | `1adb0 / 1adbc` |
| 68 / 72 | stDGainRange | V+0x020 / 0x024 | |
| 76 / 80 | stISPDGainRange | V+0x028 / 0x02c | |
| 84 / 88 | stSysGainRange | V+0x030 / 0x034 | |
| 92 | u32GainThreshold | V+0x038 | `1ae10` |
| 96 | u8Speed | V+0x00b | `1ae1c strb` |
| 98 | u16BlackSpeedBias | V+0x52e u16 | `1ae2c strh` |
| 100 / 101 | u8Tolerance / u8Compensation | V+0x00c / 0x00d | |
| 102 | u16EVBias | V+0x158 u16 | |
| 104 | enAEStrategyMode | V+0x15a & 3（大于 1 时取 2） | `1ae84` |
| 108 / 110 | u16HistRatioSlope / u8MaxHistOffset | V+0x15c / 0x15b | |
| 112 | enAEMode | V+0x002 u8（大于 1 时取 2） | `1ae68` |
| 116 / 120 / 124 | stAntiflicker.bEnable / u8Frequency / enMode | V+0x009 bit4 / V+0x008 / V+0x009 & 3 | `1aeb0 ubfx #4,#1` |
| 128 / 132 | stSubflicker.bEnable / u8LumaDiff | V+0x19c & 1 / V+0x19d | |
| 136 / 138 | stAEDelayAttr | V+0x03c / 0x03e u16 | |
| 140 / 144 | bManualExpValue / u32ExpValue | V+0x000 & 1 / V+0x1c8 | |
| 148 / 152 / 156 | enFSWDRMode / bWDRQuick / u16ISOCalCoef | V+0x526 & 3 / V+0x527 & 1 / V+0x706 | |
| 158 | au8Weight[15][17] | **ISP 硬件寄存器** `0x113a0000+`（ISP0），不在 VirtReg 里 | `1af30` 循环，`strb r0,[fp,#1]!`，基址 r6+157 |

用设备实测数据交叉验证（`vreg_single_reads.txt`）：

- V+0x008 处的字为 `0x40001932`，所以 V+8 = 0x32 = **50Hz**，V+9 = 0x19：bit4=1 表示抗闪开启，`&3`=1 表示 `enMode=AUTO`，V+0xb = 0x40 = Speed 64。
- V+0x00c 处的字为 `0x00002402`，所以 Tolerance = 2，Comp = 0x24 = 36。
- 上面两组值与 proc 的 `Speed 64`、`Tole 2`、`Comp 36`、`AnFlick 1` 一致。V+0x3c 的 u16 = 8，与 `BDelay 8` 一致。

### 2.2 `ISP_AE_ROUTE_EX_S`（sizeof 388）与 `ISP_AE_ROUTE_S`（sizeof 260）

| 证据 | 结论 |
|---|---|
| `GetAERouteAttrEx` `1f048 mov r2,#388; bl memset` | sizeof = 388 = 4 + 16×24 |
| `1f0bc lsl r2,r4,#5; sub r4,r2,r4,lsl #3` | 节点步长 24 字节 |
| 节点数 | `IO_READ16(V+0x28e)` 后 `uxtb`，即低字节 |
| 节点 i | V+0x294+i×20：IntTime、Again、Dgain、IspDgain、IrisFNO，各 u32 |
| `u32IrisFNOLin` | `IO_READ16(V+0x570+i×2)`，只保存 16 位 |
| `GetAERouteAttr`（非 Ex） | 节点数在 V+0x082，节点 i 在 V+0x084+i×12（IntTime、SysGain、IrisFNO），FNOLin 在 V+0x550+i×2；结构体步长 16（`lsl #4`） |

### 2.3 `ISP_EXP_INFO_S`（sizeof 4824）

证据来自 `QueryExposureInfo`（`0x1c5cc`），其中 `fp = r7 + 4096`。

| 偏移 | 字段 | 来源 |
|---:|---|---|
| 0 / 16 / 20 / 24 / 28 | ExpTime / AGain / DGain / ISPDGain / Exposure | V+0x040 / 0x044 / 0x048 / 0x04c / 0x050 |
| 4 / 8 / 12 | Short / Median / Long ExpTime | V+0x538 / 0x53c / 0x528 |
| 32 / 36 | bExposureIsMAX / s16HistError | V+0x054 & 1 / V+0x00e |
| 40 | au32AE_Hist1024Value | 从 ISP 寄存器 `0x113b4000` 读取（`sl=r7+36`，`str [sl,#4]!`） |
| 4136 / 4146 | Hist5 / u8AveLum | fp+40 / fp+50（根据直方图计算） |
| 4148 / 4152 / 4156 / 4160 / 4164 / 4168 / 4172 | Lines500ms / PirisFNO / **Fps** / ISO / ISOCalibrate / RefExpRatio / FirstStableTime | V+0x1c0 / 0x1c4 / 0x290 / 0x530 / 0x708 / 0x52c / 0x534 |
| 4176 | stAERoute（**实际生效**的路线） | 节点数 V+0x28c，节点 V+0x1cc+i×12 |
| 4436 | stAERouteEx（**实际生效**的扩展路线） | 节点数 V+0x3d6，节点 V+0x3d8+i×20 |

`u32Fps` 的单位是 **fps×100**：`AeExtRegsDefault` 在 `0x3634` 处对 V+0x290 写入了 `movw r1,#2500`。

### 2.4 编译期校验

```
src/abi_expect.h            65 项 AE_OFS/AE_SIZE（值来自上表）
src/ae_abi.h                对本项目结构体做 _Static_assert，编译 aetuner/aeprobe 时自动校验
tests/abi_sdkcheck.c        对 SDK 原头文件做同样的断言：make abicheck → "SDK headers match device offsets"
```

负向验证：用 `-fshort-enums` 编译时触发了 114 条 `ABI mismatch` 错误，说明断言确实有效。编译参数里固定带有 `-fno-short-enums`。

## 3. 入口检查与 VirtReg 地址来源

以 `GetExposureAttr` 为例，其余 6 个函数的结构相同：

```
1ac50 cmp r0,#1 ; bhi            → IspDev > 1         返回 0xA01C8003（ILLEGAL_PARAM）
1ac94 cmp r1,#0 ; beq            → 空指针             返回 0xA01C8006（NULL_PTR）
1aca8 ldr r0,[r7,r0,lsl#2]       → 本库全局变量 g_as32IspFd[dev]
1acb4 blt 1b07c → open("/dev/isp_dev",O_RDONLY) + ioctl(fd, 0x40044900 ISP_DEV_SET_FD, &dev)
                                   （惰性打开，失败返回 0xA01C8040）
1acc4 ioctl(fd, 0x8004491C ISP_MEM_INFO_GET, &u32)；u32 != 1 时返回 0xA01C8041（MEM_NOT_INIT）
1acfc IO_READ32(dev ? 0x212700 : 0x202700) → (v>>8)&0xff = AE 库序号 n
1ad18 V = (0x250 + n) << 12 = 0x250000 + n*0x1000
```

fd 数组是 `g_as32AeFd`：GOT 槽 `0x3228c` 通过 `R_ARM_GLOB_DAT` 指向 `0x32414`，位于 `.data` 段，初值为 `ffffffff ffffffff`，即 `{-1,-1}`。所以新进程第一次调用时一定会走惰性 `open` 分支，不会误用 fd 0。

**这些检查都不依赖本进程的初始化状态**：fd 是在函数内部惰性打开的；“内存是否已初始化”查的是内核里的状态，robcat 已经完成了初始化，所以内核会返回 1。

`IO_READ32 → VReg_GetVirtAddr`（libisp `0x46f70`）的流程：

1. 惰性 `open("/dev/isp_dev")`；
2. 对 `0x200000/0x210000`（ISP 扩展寄存器，64KB）、`0x250000`（AE）、`0x260000`（AWB）、`0x270000`（AF），调用 `ioctl(fd, 0xC01049A3 VREG_DRV_GETADDR, {size, base, phys, virt})` 查询物理地址；
3. 调用 `HI_MPI_SYS_Mmap(phys, 4KB/64KB)`；
4. ISP 硬件寄存器（`0x11380000+0x6ffff`、`0x11480000+…`）直接映射物理地址。

`HI_MPI_SYS_Mmap`（libmpi `0xe7e0`）的流程：惰性 `open("/dev/mem", 0x1002 = O_RDWR|O_DSYNC)`，再 `mmap(PROT_READ|PROT_WRITE, MAP_SHARED)`。**不检查 `HI_MPI_SYS_Init` 状态。**

`IO_READ8/16` 和 `IO_WRITE8/16` 的实现是“对齐 32 位字的读-改-写”（`0x47424`、`0x47498`）。vreg 后端完全照此实现（`src/vreg_map.h`）。

所以 robcat 的 `/proc/<pid>/maps` 里能看到 VirtReg 的 `/dev/mem` 共享映射，第二个进程会走完全相同的路径。MPI 后端可以作为主方案。

## 4. 调用闭包（`re/evidence/callgraph.txt`）

```
GetExposureAttr     → IO_READ8/16/32, open, ioctl, close, fprintf, perror, __stack_chk_fail
SetExposureAttr     → 以上 + IO_WRITE8/16/32, printf, puts
Get/SetAERouteAttr(Ex) → IO_*, ISP_Route(Ex)Check（→ IO_READ8/16, printf）, memset, ioctl, open
QueryExposureInfo   → IO_*, ioctl, open, __aeabi_uldivmod（→ __aeabi_idiv0 → raise）
IO_*                → VReg_GetVirtAddr → HI_MPI_SYS_Mmap, ioctl(GETADDR), open
```

调用闭包里**没有** `VReg_Init`（`ioctl 0x401049A0` 会分配内存）、`VReg_Exit`（会释放内存，后果严重）、`HI_MPI_ISP_*Init/Exit`、`HI_MPI_AE_Register`、`HI_MPI_SYS_Init`、`HI_MPI_VB_*`。整个程序只引用了 `be_mpi.c` 里的 7 个函数。

`raise` 的风险：`QueryExposureInfo` 根据直方图求平均值时，如果除数为 0，lib_hiae 自带的 `__aeabi_idiv0` 会 `raise(SIGFPE)`。aetuner 和 aeprobe 都装了只计数的 SIGFPE 处理函数，计数通过 `/api/status` 的 `sigfpe` 字段暴露。`raise` 返回后除法结果为 0，不会导致进程退出。

## 5. Set 的参数校验（本地预检，完整复刻）

`SetExposureAttr`（`0x1a028`）的校验顺序和提示信息见 `re/evidence/strings_SetExposureAttr.txt`：

| 检查 | 规则 |
|---|---|
| 布尔与枚举字段 | bByPass、bHistStatAdjust、bAERouteExValid、enOpType ≤ 1；AERunInterval ≥ 1；enAEMode、enAEStrategyMode ≤ 1 |
| 各增益与曝光时间范围 | Max ≥ Min，且 AGain、DGain、ISPDGain、SysGain 的 Max 和 Min 都 ≥ 0x400 |
| 其他 | GainThreshold ≥ 0x400；抗闪 bEnable、enMode ≤ 1；Subflicker bEnable ≤ 1，LumaDiff ≤ 100；bManualExpValue ≤ 1；**u32ExpValue ≠ 0**；au8Weight 每项 ≤ 15；FSWDRMode ≤ 2；bWDRQuick ≤ 1 |

**注意**：前 5 个字段（bypass、histstat、routeex、optype、runinterval）在后面的范围检查**之前**就已经写入了。也就是说，一次失败的 Set 可能只写了一半。为此 `ae_validate_exp()` 完整复刻了全部检查，每次 Set 之前都会先通过预检。

`ISP_RouteExCheck`（`0x1e4e4`）的规则：

| 规则 | 说明 |
|---|---|
| 节点数 | ≤ 16 |
| 单个节点 | IntTime ≥ 1；Again、Dgain ∈ [0x400, 0x3FFFFF]；IspDgain ∈ [0x400, 0x40000] |
| 等效系统增益 | `(Ag×Dg×IspDg)>>20` ≤ 0xFFFFFFFF |
| 相邻节点 | 曝光量 `E=IntTime×((Ag×Dg×IspDg)>>20)` 单调不减；如果改动的分量超过 1 个，则 E 必须相等 |
| P-Iris 额外规则 | FNO ≤ F1.0，FNOLin ∈ [1, 1024]（仅当 `V+0x176 & 3 == 1` 时生效，本设备是 DC-Iris） |

`ae_validate_route_ex()` 复刻了以上全部规则，单元测试覆盖了每一条。

`SetAERouteAttrEx` 的写入顺序（`0x1ecd8`）：`V+0x3d5 = 0` → 写节点数（u16，地址 V+0x28e）→ 写各节点 → `V+0x3d5 = 1`（更新标志）。`SetAERouteAttr` 的写入顺序：`V+0x80 = 0` → `V+0x82` → 写各节点 → `V+0x80 = 1`。vreg 后端照此顺序实现。

参数生效方式：`AeRun`（`0xd37c`）每帧都**无条件**调用 `AeExtRegsRead` 读取 163 个扩展寄存器，所以写入后下一帧就生效。

## 6. 构造函数与 DT_INIT（`re/evidence/constructors.txt`）

| 库 | `.init_array` 内容 | `_init`（DT_INIT） |
|---|---|---|
| lib_hiae、libisp、libmpi、lib_hidefog、libVoiceEngine | 1 项，都是 `frame_dummy`（crtstuff） | 4 条指令的空函数（push/pop） |
| libupvqe、libdnvqe | 1 项，无符号名，反汇编确认是 `frame_dummy`（`__register_frame_info`） | 同上 |

## 7. 与 robcat 中静态链接代码的比对（`re/evidence/robcat_sigmatch.txt`）

比对方法：把指令序列归一化（去掉分支目标、调用目标和 PC 相对常量，保留助记符、寄存器和立即数），用 8-gram 投票定位后再做 difflib 逐条比对。

| 函数 | .so 地址 | robcat 地址 | 相同指令 |
|---|---|---|---|
| HI_MPI_ISP_GetExposureAttr | 0x1ac48 | 0x39c320 | 368/368 |
| HI_MPI_ISP_SetExposureAttr | 0x1a028 | 0x39b700 | 724/724 |
| HI_MPI_ISP_GetAERouteAttrEx | 0x1ef94 | 0x39e1ec | 217/217 |
| HI_MPI_ISP_SetAERouteAttrEx | 0x1ebc0 | 0x39de18 | 226/226 |
| HI_MPI_ISP_QueryExposureInfo | 0x1c5cc | 0x39c92c | 416/416 |
| ISP_RouteExCheck | 0x1e4e4 | 0x39d73c | 422/422 |
| AeExtRegsRead（AE 算法读参数） | 0x4ae8 | 0x386898 | 1469/1473 |

结论：**robcat 内的 AE 算法和 MPI，与 /app/lib 中的库使用完全相同的 VirtReg 布局**。非 Ex 的 `Get/SetAERouteAttr` 在 robcat 中找不到 100% 匹配的副本，可能是被链接器裁掉了，也可能是 robcat 根本没有用到。aetuner 只读取这个结构、**从不写入**，所以不影响结论。

## 8. 构建产物的 ABI（`readelf`）

| 项 | 值 |
|---|---|
| 解释器 | `/lib/ld-uClibc.so.0` |
| ELF Flags | `0x5000200`（EABI5，soft-float ABI），不含 `Tag_ABI_VFP_args`，即 softfp，与设备 libc 一致 |
| CPU 与浮点 | `Tag_CPU_name: 7VE`（`-mcpu=cortex-a7`），`Tag_FP_arch: VFPv4` |
| NEEDED（aetuner、aeprobe） | `/app/lib/lib_hiae.so`、`/app/lib/libisp.so`、`/app/lib/libmpi.so`、`/app/lib/lib_hidefog.so`、`/app/lib/libVoiceEngine.so`、`/app/lib/libupvqe.so`、`/app/lib/libdnvqe.so`、`libm.so.0`、`libpthread.so.0`、`libdl.so.0`、`libc.so.0` |
| RUNPATH | `/app/lib` |
| NEEDED（aetuner-mock） | 只有 `libc.so.0` |
| aeprobe 的动态符号（1.1.0） | 用 `-DAE_MPI_READONLY` 编译，只引用 `HI_MPI_ISP_GetExposureAttr`、`GetAERouteAttrEx`、`GetAERouteAttr`、`QueryExposureInfo`。`arm-linux-gnueabi-readelf --dyn-syms bin/aeprobe \| grep Set` 输出为空 |

关于 RUNPATH 和绝对路径的 NEEDED：**设备上的 ld-uClibc 0.9.33.2 编译时没有开启 `LDSO_RUNPATH`，DT_RPATH 和 DT_RUNPATH 都会被忽略**。用 qemu-strace 实测：它只搜索 `/lib`、`/usr/lib` 和 `LD_LIBRARY_PATH`。robcat 能找到 /app/lib 下的库，靠的是 `app_init.sh` 里 export 的 `LD_LIBRARY_PATH`。

uClibc 的 `_dl_load_shared_library` 遇到带 `/` 的 NEEDED 时，会先按完整路径直接加载，失败后再退回按文件名搜索。所以海思库的 NEEDED 写成了 `/app/lib/<名字>`，这样 aetuner 无论在 telnet 会话还是开机脚本里，都不依赖环境变量。

实现方法：只给**链接用的库副本**设置 `SONAME=/app/lib/<名字>`（`toolchain/mksysroot.sh` 中的 `linkabs/`），设备上的库本身不改动。RUNPATH 按规格保留，虽然在这台设备上不起作用，但也没有坏处。

所有未定义符号都在链接阶段，用设备上的真实库解析过（使用 `-Wl,-nostdlib`，只链接设备库）。qemu-arm 加载这些库也正常。

## 9. 抗闪取整规则（1.1.0，对应现场报告 P0-1）

现场现象：1.0.0 写入 `ExpTimeRange.u32Max=30000`，Query 的实际路线显示最大快门只有 19982µs（675 行）。

`lib_hiae.so` 的 `AeCalcAntiflicker2`（`re/evidence/dis_AeCalcAntiflicker2.isra.4.txt`）逐条还原如下。`x` 是以 1/256 行为单位的曝光时间，`f` 是抗闪频率，`L` 是 Lines500ms：

```
0x13120  r0 = L * 4864 / (20 * f)        阈值 = 0.95 个半周期（4864/20 = 243.2 = 0.95 x 256）
0x13144  x < 阈值        -> 返回 x（不取整）
0x1315c  k = x * f / (256 * L)           向下取整到整半周期
0x13164  k == 0          -> k = 1
0x1316c  返回 k * 256 * L / f
```

关键在于 `x` 传进来之前已经被**取整到整行**：30000µs × 16890 / 500000 = 1013.4 → 1013 行。3 个 10ms 需要 3 × 337.8 = 1013.4 行，1013 行差了不到半行，于是 k = floor(1013 × 50 / 16890) = 2，结果是 2 × 337.8 = 675 行 = 19982µs，与现场完全一致。

1.1.0 的写法（`ae_af_quantize`）：

| 量 | 公式 | 40000µs、50Hz、25fps、L=16890 |
|---|---|---|
| 请求的半周期数 | k = floor(exp × 2f / 10^6) | 4 |
| 一帧之内（fixfps 且 `fps_cap=1`） | k×(L/f) + 2 ≤ L×200/fps_x100 − 2，否则 k 减 1 | 4×337.8+2 = 1353 > 1349 → k=3 |
| 写入值 | ceil((k×L/f + 2) × 500000 / L) | **30060µs**（1015.4 行） |
| AE 实际上限 | 按上面的库函数：1015 行 → k=3 → 1013 行 | **29988µs** |

多出的 2 行余量保证“先取整到整行”之后仍然够 k 个半周期，Lines500ms 有 ±1 的抖动也不受影响。`L` 取自 Query 的 `u32LinesPer500ms`（只在 fixfps 下采样），取不到时用 16875。单元测试覆盖了 10–90ms 每 1ms 一档的往返：写入值按库函数取整后，正好等于预期的 k 个半周期。

运行时校验：应用约 4 秒后，aetuner 读取 Query 的 `stAERouteEx`（AE 实际使用的路线），取最大的 `u32IntTime`，与预期值比较，容差为半个抗闪周期的一半。结果显示在 `/api/status` 的 `exp_limit_ok`、`effective_exp_max_us`、`exp_limit_msg`，不一致时记 WARN 日志。`route_mode=custom` 时，如果某个节点正好落在整周期上（例如 30000），`note` 里会提示它只有 20000µs 生效，并给出建议值（30060）。

## 10. /proc/umap/isp 中的 “AnFlick” 列（1.1.0）

1.0.0 的 aeprobe 检查 “proc AnFlick == stAntiflicker.bEnable”，在现场失败：设备上 bEnable=1，而该列显示的值等于 `enAEMode`。追踪 proc 打印函数的取值来源：这一列读的是 AE 上下文 `+0x580`，它由 `AeExtRegsRead` 从 VirtReg `+0x002`（`enAEMode`）拷贝而来，不是抗闪使能（VirtReg `+0x0e0`）。所以这一列名不副实，1.1.0 改为与 `enAEMode` 比较，并且只记 WARN，不再作为必过项。

## 11. 1.2.0 新增：手动曝光字段与 ISP 模块结构体

### 11.1 手动曝光（`ISP_EXPOSURE_ATTR_S.enOpType` / `stManual`）

这些字段在 1.1.0 的结构体里早已存在（§2 的偏移断言覆盖 `stManual` 的 36..48 字节），1.2.0 只是开始写它们。`SetExposureAttr`（lib_hiae `1a164..1a75c`）把它们存到 VirtReg：

| 结构体字段 | 偏移 | VirtReg |
|---|---|---|
| `enOpType` | 4 | `+0x056` u16 的 bit0（在函数开头先写） |
| `stManual.enExpTimeOpType` / `enAGainOpType` / `enDGainOpType` / `enISPDGainOpType` | 20 / 24 / 28 / 32 | `+0x056` 的 bit3 / bit9 / bit10 / bit11 |
| `stManual.u32ExpTime` / `u32AGain` / `u32DGain` / `u32ISPDGain` | 36 / 40 / 44 / 48 | `+0x05c` / `+0x060` / `+0x064` / `+0x068`（u32） |

mpi 后端走 MPI 本身；vreg 后端按上表写，先写数值、再写各分量的 op 位、最后写 bit0，避免 AE 在一瞬间用旧数值跑手动分量（最终状态与 MPI 相同）。本地预检对 op 字段只允许 0/1，与 MPI 一致。传感器上限取自 OpenIPC `imx385_cmos.c`（hi3519v101）：`FULL_LINES_MAX = 0xFFFF`，最长积分 VMAX−2 = 65533 行；`L500 = 1126 × 15 = 16890`（与设备 Query 一致），所以 65533 × 500000 / 16890 = 1939994µs。

### 11.2 ISP 模块结构体：来源与可信度

| MPI | 结构体 | 大小 | aetuner 写的字段（偏移） |
|---|---|---|---|
| `HI_MPI_ISP_Get/SetNRAttr` | `ISP_NR_ATTR_S` | 28 | `bEnable`(0)、`enOpType`(4)、`stManual.u8Thresh`(8) |
| `HI_MPI_ISP_Get/SetDPAttr` | `ISP_DP_ATTR_S` | 32788 | `stDynamicAttr.bEnable`(0)；`stStaticAttr` 从 16 开始，原样写回 |
| `HI_MPI_ISP_Get/SetYuvSharpenAttr` | `ISP_YUV_SHARPEN_ATTR_S` | 384 | `bEnable`(0)、`enOpType`(4)、`stManual.u8TextureSt`(12)、`u8EdgeSt`(13) |
| `HI_MPI_ISP_Get/SetBayerSharpenAttr` | `ISP_BAYER_SHARPEN_ATTR_S` | 148 | `bEnable`(0)（`enOpType` 在 8） |

定义见 `src/isp_abi.h`，有 `_Static_assert`。来源是两份互相独立、逐字段一致的 Hi3519V101 头文件：

- HIVIEW 仓库里的 V1.0.5.0 SDK `hi_comm_isp.h`；
- OpenIPC `openhisilicon` 的 `libraries/isp/arch/hi3519v101/include/hi_comm_isp.h`，也就是该芯片开源 libisp（`libraries/isp/arch/hi3519v101/src/main/mpi_isp.c`）编译所用的头文件。两份头文件里的 AE 结构体也和 §2 从设备 lib_hiae 反推出的布局一致。

**对照设备库核对（1.2.0 发布时补做）**：拿到设备导出的 `/app/lib/libisp.so`（md5 `4d4e6518036dcd8836339efa4d43feb0`，即 `devroot/app/lib/libisp.so`）以后，逐个反汇编了 4 个 Get 和 4 个 Set（`re/evidence/dis_HI_MPI_ISP_{Get,Set}{NR,DP,YuvSharpen,BayerSharpen}Attr.txt`）。Get 把寄存器值逐字段写进调用方的结构体，存储指令的立即数就是字段偏移：

| 函数 | 关键证据 | 结论 |
|---|---|---|
| `GetNRAttr` 0x301d4 | `str [r7]`=bEnable、`str [r7,#4]`=enOpType、`strb [r7,#8]`/`#9`=u8Thresh/u8ThreshLong、16 次 `strb [r5,#1]!` 从 r7+10 开始写 au8Thresh | 与头文件一致，大小 28 |
| `GetDPAttr` 0x2d410 | 动态部分 `str [r6]`、`strh #4/#6/#8/#10`、`strb #12`；静态 `str [r6,#16]`、`strh #20`（BrightCount，`ubfx #0,#12`）、`strh #22`=0；亮点表从 `r6+24` 每次 +4 写 4095 项；暗点表 `memset(r6+16404, 0, 16380)`；bShow 写在 `r6+32768+16` | 与头文件一致，大小 32788 |
| `GetYuvSharpenAttr` 0x33988 | `[r4]`=bEnable、`#4`=enOpType、`str #8`=bEnLowLumaShoot、`strb #12..#21`、LumaThd 从 #22、`strb [r3,#26]`=LumaWgt；自动部分从 `r4+32`（16 个 BOOL），u8 数组在 #96/#112/…/#240，LumaThd[4][16] 在 #256、LumaWgt 在 #320 | 与头文件一致，大小 384 |
| `GetBayerSharpenAttr` 0x32ab0 | `[r7]`=bEnable、`#4`=enShpAlgSel、`#8`=enOpType、手动 `strb #12/#13`、`strh #14`、`strb #16..#19`；自动 astShp 从 #20 每项 4 字节、astShpEx 从 #84 | 与头文件一致，大小 148 |

对应的 Set 从同样的偏移读取（例如 SetNRAttr 的 `ldrb [r7,#8]`、SetDPAttr 的 `ldrh [r4,#4..#10]`、`ldrb [r4,#16]`、`ldrh [r4,#20]`）。这些数字整理成 `src/isp_abi_expect.h`（44 项），和 AE 的 `abi_expect.h` 一样，由 `src/isp_abi.h`（产品编译）和 `tests/abi_sdkcheck.c`（`make abicheck`，HIVIEW 头文件）共用，两边都通过。

运行时的保护仍然保留，防止设备固件和这份导出的库版本不同：

1. **符号**：用 `dlsym` 查找，缺哪个只停用对应模块（aeprobe 编译时带 `AE_MPI_READONLY`，从不查找 Set）；
2. **越界**：Get 读入 `sizeof + 1024` 字节的缓冲区，后面填固定图案；图案被改说明库里的结构体更大，停用模块（不会踩坏 aetuner 的内存）；
3. **偏移**：每个模块第一次读时用 0xA5 和 0x5A 两种图案各读一次，任何受控字段在两次里都保持原图案，说明 Get 没写到那个偏移，停用模块；
4. **取值**：读回的结构体必须通过 `isp_validate`（逐条复刻开源 `mpi_isp.c` 中对应 Set 的检查：bool 只能 0/1、op 类型 0/1、DP 阈值 ≤ 0xFFF、坏点表项 ≤ 0x3FFFFFF 且总数 ≤ 4095、`u8JagCtrl` ≤ 0x3F、`u16LumaThd` ≤ 0xFFF 等），否则停用；
5. **写入**：Set 前对修改后的结构体再做一遍同样的校验；Set 后读回比较受控字段，连续 3 次失败停用。

这些检查挡得住“结构体变大”和“受控字段挪了位置”，挡不住“受控字段没动、但中间某个非受控字段的含义变了”。后一种情况下，aetuner 只是把 Get 读到的字节原样写回，不会凭空写入错值。

开源 libisp 里这几个 MPI 的实现：`ISP_CHECK_OPEN`（按需 open `/dev/isp_dev` 并 `ISP_DEV_SET_FD`，与 AE 的 MPI 走同一条路径，见 §3）、`ISP_CHECK_MEM_INIT`（ioctl 查询，不初始化）。NR 的 `bEnable` 由 Set 直接写到硬件寄存器（算法只在初始化时写一次）；DP 的 Get 会把静态坏点表合并到 BrightCount（DarkCount 置 0），Set 再写回静态 LUT，所以 Get→Set 原样往返不改变静态校正。

### 11.3 在设备上核对

1. 启动后看日志：每个用到的模块都应有 `ISP module <名字>: HI_MPI_ISP_Get...Attr ok (<大小> bytes, guard intact)`；
2. `aetuner --http GET /api/isp`：检查数值是否合理（例如 NR `au8Thresh` 是递增的 16 个数、DP 的阈值都 ≤ 0xFFF、`u16BrightCount` 与标定的热像素数量相当）；
3. 换了固件版本时，对新的 `libisp.so` 重复 11.2 的反汇编核对（`arm-linux-gnueabi-objdump -d --no-show-raw-insn`，起止地址取自 `readelf --dyn-syms`），看存储指令的偏移是否等于 `src/isp_abi_expect.h`。不一致时把结构体和这份表改成新库的布局再编译。

## 12. 1.6.0 新增：VPSS 组属性（3DNR 开关）

3DNR 开关只读写一个结构体 `VPSS_GRP_ATTR_S`（96 字节），走 `/dev/vpss` 的 ioctl，不调用 libmpi 的 VPSS 函数。来源和核对：

| 项目 | 依据 |
|---|---|
| 访问路径 | 设备 libmpi.so（md5 `d2de8ab145de5cf023ba480179d5e41c`）的 `HI_MPI_VPSS_GetGrpAttr`（0x35d90）/ `SetGrpAttr`（0x35f20）：按组号取 fd，没有就 `open("/dev/vpss", O_RDONLY)` 并 `ioctl(0x4004502a, &(grp << 16))` 绑定，然后一次 ioctl，返回值就是驱动的 `HI_ERR_*`。没有 Init，也不需要 `HI_MPI_SYS_Init`（`re/evidence/libmpi_vpss_grpattr.txt`） |
| 大小 | ioctl 编码：Get `0x80605001`、Set `0x40605000`，都是 96 字节。HIVIEW V1.0.5.0 头文件的 `sizeof(VPSS_GRP_ATTR_S)` 也是 96；同一文件里 NRS / NRX / SnapNRS / NRSAutoInfo / GrpQuery / GrpParam 的大小（48 / 204 / 36 / 36 / 16 / 32）也和设备库的 ioctl 编码全部一致，说明 VPSS 头文件与设备的 V1.0.4.0 相同 |
| 偏移 | 头文件：`bNrEn` 在字节 20（字 5），NR 属性在字 6..9。`tests/abi_sdkcheck.c` 断言 `sizeof`、13 个字段偏移和 2 个 ioctl 大小（`make abicheck`）；把 `VGA_NR` 故意改成 6 会编译失败 |
| 现场 | 2026-12-15 设备上 GetGrpAttr 的 96 字节与头文件逐字吻合：1920、1080、23（SP420）、0、0、**1**、0、2、0、0、0、1（nodie）、0……（`re/evidence/vpss_device_2026-12-15.txt`） |

运行时保护（`src/vpss.c`、`src/aetuner.c`）：

1. **越界**：ioctl 的缓冲区后面有 256 字节保护区，被改动就报错，不使用读到的数据；
2. **取值**：每次读都要通过 `vpss_attr_plausible()`（宽高 64..8192、像素格式 ≤ 64、5 个布尔值只能 0/1、视频类型、参考帧 1..4、参考源和输出模式在枚举范围内、去隔行模式 ≤ 3），不通过就停用开关，一个字节也不写；
3. **写入**：只改字 5，其余 23 个字原样写回；写后再读，24 个字必须与写入的完全相同，否则报错，连续 3 次停用。
