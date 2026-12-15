# VPSS_3DNR.md：机内 3D 降噪（VPSS 3DNR）和它的开关

适用设备：优络 F3-T-S / UD-6231FWA-E（Hi3516AV200 + IMX385，SDK Hi3519V101 V1.0.4.0，robcat v3.6.8NF）。

结论：

- 这台机器的 3D 降噪（时域 + 空域）在 **VPSS 组 0** 里做，和 ISP 的 2D 降噪（`HI_MPI_ISP_SetNRAttr`，aetuner 的 `nr_enable` / `nr_thresh`）是两回事。总开关是组属性 `VPSS_GRP_ATTR_S.bNrEn`。
- robcat 建组时 `bNrEn = 1`，之后只在 ISO 线程里按 ISO 档位查表写**强度**（`HI_MPI_VPSS_SetGrpNRSParam`，NRS V3），**不再改 `bNrEn`**。
- `bNrEn` 可以在运行中关掉：2026-12-15 现场测试，内核接受，`/proc/umap/vpss` 的 `NrEn` 变成 N，出帧正常，30 秒内没有被改回，写回 1 也正常（§4）。
- aetuner 1.6.0 据此加了手动开关 `nr3d = keep | off | on`（§5）。

原始数据见 `re/evidence/vpss_device_2026-12-15.txt`（现场）和 `re/evidence/libmpi_vpss_grpattr.txt`（设备 libmpi.so 的反汇编和全部 VPSS ioctl）。

## 1. 现场状态（`/proc/umap/vpss`）

```
VI-VPSS is offline.
   GrpID    MaxW    MaxH  PixFmt DieMode   DciEn    NrEn  HistEn StitchBlendEn
       0    1920    1080   SP420   nodie       N       Y       N             N
   GrpID    NrEn   NR_TYPE   REF_NUM   REF_SRC  OPT_MODE  OUT_TYPE      Comp    NR_VER   NR_INTF
       0       Y     VIDEO         2       RFR    MANUAL    NORMAL         Y     VER_3      NR_S
```

| 项目 | 含义 |
|---|---|
| 只有组 0 | 4 个物理通道：0、1 是主、子码流，3 由用户态取帧，2 不出帧。关 NR 对所有通道同时生效 |
| `REF_NUM 2`，`REF_SRC RFR` | 时域降噪用 2 帧重建帧做参考（参考帧压缩存储，模块参数 `rfr_frame_comp = Y`） |
| `OPT_MODE MANUAL`，`NR AUTO ATTR` 为空 | VPSS 自己的“按 ISO 自动调 NR”没有启用，强度完全由用户（robcat）写入 |
| `NR_VER VER_3`，`NR_INTF NR_S` | 最后一次写强度用的是 NRS 接口，V3 结构体 |
| `CostTm` 约 10.6 ms | VPSS 处理一帧的时间；关掉 NR 后约 10.1 ms（§4），帧率不受 VPSS 限制 |

## 2. robcat 的行为

| 时机 | 调用 | 依据 |
|---|---|---|
| 开机建组 | `HI_MPI_VPSS_CreateGrp`，`bNrEn = 1`，`stNrAttr = {VIDEO, 2 帧, RFR, NORMAL}` | 现场 GetGrpAttr（§3） |
| ISO 线程，约每 40 ms（`Sony385_ISO_SetGrpParam`，0x1f95c） | ISO 跨档时 `HI_MPI_VPSS_SetGrpNRSParam`（NRS V3） | 字符串 `HI_MPI_VPSS_SetGrpNRSParam failed` 在该函数里（`robcat_callers.txt`）；现场 NRS 值和 robcat 的 ISO 表第 4 档逐项一致（下表） |

现场 ISO 3100（第 4 档，3000 < ISO ≤ 5080）时读到的 NRS V3 和 robcat 表（`robcat_iso_tables.txt`）的对照：

| NRS V3 字段 | 值 | robcat 表（第 0..4 档） |
|---|---|---|
| `sf0_bright` / `sf0_dark` | 200 / 200 | `0x3c0a8c` 180,180,180,200,**200**（`0x3c0ab4` 第 4 档同值） |
| `sf1_bright` / `sf1_dark` | 88 / 88 | `0x3c0adc` 56,72,100,50,**88** |
| `sfk_bright` / `sfk_dark` | 80 / 80 | `0x3c0b04` 62,70,85,90,**80**（或 `0x3c0cbc` 60,60,80,80,**80**） |
| `tf1_md_thresh` | 100 | `0x3c0b2c` 100,90,95,80,**100** |
| `tf1_still` / `tf2_still` | 11 / 11 | `0x3c0b54` 全为 11 |
| `csf_strength` / `ctf_range` | 156 / 156 | `0x3c0ce4` 128,128,128,128,**156** |
| `ctf_strength` | 8 | `0x3c0d0c` 2,2,8,8,**8** |
| `sf2_*` / `tf2_md_thresh` | 0 | 第二级空域 / 时域没用 |

所以 ROBCAT_ANALYSIS §5 里那些没对上字段的 ISO 表，大部分是 3DNR 强度（已在该节补注）。其余几行（`0x3c0b7c`、`0x3c0ba4`、`0x3c0bcc`、`0x3c0bf4`、`0x3c0c1c`、`0x3c0c44`、`0x3c0c6c`、`0x3c0c94`、`0x3c0a3c`）可能对应同一函数里的 DRC、去雾、锐化、Gamma，还没核对。

推论：

- aetuner 手动曝光时增益固定，ISO 不变，robcat 一直停在同一档，不会再写 NRS（现场 120 秒、3892 次读取，0 次变化）。
- robcat 只写强度，**写强度不会改 `bNrEn`**：关掉后它照样按档位写 NRS，但不起作用。2026-12-15 在自动曝光下遮挡 / 放开镜头让 ISO 跨档补测过，`bNrEn` 保持 0，没有异常（用户反馈，未附日志）。
- 没有在 robcat 里找到运行中调用 `SetGrpAttr` 的地方（离线只核对了 ISO 线程；robcat 二进制不在仓库里，没有做全文件调用搜索）。robcat 如果因改分辨率等原因重新建组，`bNrEn` 会回到 1，所以 aetuner 每 `nr3d_check_s` 秒检查一次（§5）。

## 3. 访问方式

和设备 `/app/lib/libmpi.so`（md5 `d2de8ab145de5cf023ba480179d5e41c`）的 `mpi_vpss.c` 相同：

1. `open("/dev/vpss", O_RDONLY)`；
2. `ioctl(fd, 0x4004502a, &(grp << 16))` 把这个 fd 绑定到组；
3. 每个 MPI 一次 ioctl。驱动直接把 `HI_ERR_VPSS_*` 当 ioctl 返回值（例如 `0xa0078009` = NOT_PERM）。

| MPI | ioctl | 大小 |
|---|---|---|
| `HI_MPI_VPSS_GetGrpAttr` | `0x80605001`（R） | 96 |
| `HI_MPI_VPSS_SetGrpAttr` | `0x40605000`（W） | 96 |
| `HI_MPI_VPSS_GetGrpNRSParam` / `Set…` | `0xc0305014` / `0x40305013` | 48 |
| `HI_MPI_VPSS_GetGrpNRXParam` / `Set…` | `0xc0cc5012` / `0x40cc5011` | 204 |
| `HI_MPI_VPSS_GrpQuery` | `0x8010504c` | 16 |

aetuner 直接发这些 ioctl，不链接 libmpi 的 VPSS 函数，所以 mock 版本也能编译测试。

`VPSS_GRP_ATTR_S`（按 32 位字，Hi3519V101 SDK `hi_comm_vpss.h`）：

| 字 | 字段 | 现场值 |
|---|---|---|
| 0 / 1 | `u32MaxW` / `u32MaxH` | 1920 / 1080 |
| 2 | `enPixFmt` | 23（YUV SP420） |
| 3 / 4 | `bIeEn` / `bDciEn` | 0 / 0 |
| **5** | **`bNrEn`（字节偏移 20）** | **1** |
| 6..9 | `stNrAttr`：`enNrType` / `u32RefFrameNum` / `enNrRefSource` / `enNrOutputMode` | 0 / 2 / 0 / 0 |
| 10 / 11 / 12 | `bHistEn` / `enDieMode` / `bStitchBlendEn` | 0 / 1（nodie） / 0 |
| 13..23 | 拼接融合属性 | 0 |

核对：

- HIVIEW 头文件（V1.0.5.0）里的结构体大小和设备 libmpi 的 ioctl 编码大小全部一致：96、48、204、36、36、16、32。
- `make abicheck` 在编译期断言 `sizeof` 和 13 个字段的偏移（`tests/abi_sdkcheck.c`）。
- 现场读到的 96 字节和上表逐字一致。

运行时 aetuner 每次读都会检查结构体是否像这个视频组（`vpss_attr_plausible()`：宽高、像素格式、布尔值、NR 属性都在合理范围）。不像就停用开关，一个字节也不写。ioctl 用带 256 字节保护区的缓冲区，驱动写过界也会发现。

## 4. 现场测试（2026-12-15）

| 测试 | 结果 |
|---|---|
| GetGrpAttr、GrpQuery、NRS V3 读取 | 与 §1、§3 一致；`enNRVer=3`、`enOptType=0`（手动）、接口为 NR_S |
| `SetGrpAttr` 只改 `bNrEn` 1 → 0 | 内核接受；读回只有这一个字变了；`/proc` 里 `NrEn` 1 秒内变成 N |
| 保持 30 秒 | 一直出帧：NR 开 19.14 fps，关 19.16 fps；没有被改回 1；NRS 仍可读 |
| `CostTm` | 10650 → 10113 µs（约 −5%） |
| 写回 1 | 成功，`/proc` 恢复 Y，`CostTm` 回到 10639 µs |
| 在自动曝光下让 ISO 跨档时关闭 | 用户反馈保持关闭、无异常 |

## 5. aetuner 1.6.0 的开关

| 项目 | 说明 |
|---|---|
| 配置 | `nr3d` = `keep`（默认，只读不写）/ `off` / `on`；`nr3d_check_s`（默认 5）。和其他键一样走配置文件、`--set`、`POST /api/config`；`enable=0` 时不生效 |
| 切换 | GetGrpAttr → 只改字 5 → SetGrpAttr → 再 GetGrpAttr，其余 23 个字必须和写入的一致，否则报错。值已经是目标值就不写 |
| 检查 | `nr3d` 不是 `keep` 时，每 `nr3d_check_s` 秒读一次；发现被改回（例如 robcat 重新建组）就重写，并计入 `overwrites`。另外 `/api/status`（网页每秒一次）、`/api/effective`、`/api/nr3d` 也各读一次 |
| 恢复 | `nr3d=keep`、`enable=0`、`POST /api/restore`、`POST /api/enable?on=0`、SIGTERM（`restore_on_exit=1`）会把 aetuner 关掉的 3DNR 重新打开。是否由 aetuner 关闭记录在 tmpfs 状态文件里（`vpss.nr3d_off=1`），kill -9 后在同一次开机内重启也能打开；`--once --restore` 同样。`--once --set nr3d=off` 退出后保持关闭 |
| 故障隔离 | 没有 `/dev/vpss`、结构体不像预期、连续 3 次读或写失败，都只停用这个开关，曝光接管照常；`/api/status` 的 `nr3d.avail=0`、`nr3d.error` 说明原因，`POST /api/enable?on=1` 会重新尝试。`--once` 时没生效为 `RESULT: PARTIAL`、退出码 1 |
| 不做的事 | 不改强度（NRS / NRX），只管开关；只管组 0 |

关掉以后画面噪点明显增多，但没有时域降噪带来的拖影和涂抹；空域滤波也不再把单像素的暗星抹掉，所以“星空起点”预设里是 `nr3d=off`。

离线测试：mock 后端模拟 `/dev/vpss`（`AETUNER_MOCK_NR3D_FAIL=open|get|set`、`AETUNER_MOCK_NR3D_LAYOUT=bad`、`AETUNER_MOCK_NR3D_STUCK=1`、`AETUNER_MOCK_NR3D_RECREATE_S=n`），qemu 集成测试第 10 节共 33 项。
