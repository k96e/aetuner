# aegrab：单帧抓取（raw / yuv / dng / jpeg）

`aegrab` 是与 aetuner 分开的小工具（`bin/aegrab`，约 50 KB）。它从 robcat 正在运行的视频通路里取**一帧**，写成文件后退出；1.1.0 起也可以用 `aegrab serve` 常驻，通过 HTTP 接口按请求取帧（第 8 节）；1.2.0 起 raw 帧可以直接存成通用的 DNG 文件（第 9 节）；1.3.0 起 yuv 帧可以直接存成 JPEG，HTTP 接口也能返回 JPEG，适合轮询做预览（第 10 节）。它不读写曝光，与 aetuner 互不依赖；两者同时运行没有问题。

## 0. 版本记录

| 版本 | 设备实测 | 改动 |
|---|---|---|
| 1.0.0 | **yuv 成功**：`OK yuv 1920x1080 nv21 ... wait_ms=89 skipped=8`，丢掉的正好是通道 3 队列里的 8 帧旧帧。说明帧结构体按 184 字节处理、pts 过滤、内存映射都没问题。**raw 失败**：dump 属性设置和 `EnableBayerDump` 都返回成功，但 15 s 内 raw 通道 18 每次都返回 `0xa010800e`（`HI_ERR_VI_BUF_EMPTY`），一帧也没有 | — |
| 1.0.1 | yuv 的颜色按 NV21 解释正常（待用户确认实物颜色）。**raw 仍失败**，但诊断给出了关键信息：打开 dump 后回读属性已生效（pixfmt 14），通道 18 的帧深度是 1；`/proc/umap/vb` 池 0 里 **VIU 占 4 块**（平时固定 2 块），`MinFree` 从 17 降到 15。说明硬件 dump 在工作、缓冲块也够，只是帧没有进通道 18 的队列 | raw 通道的帧深度改为在 `EnableBayerDump` **之后**设置（按 SDK 工具的顺序；怀疑打开 dump 会把 raw 通道复位、帧深度清零）。打开后回读 dump 属性和帧深度并打印。raw 超时时，在恢复之前把 `/proc/umap/vi` 和 `/proc/umap/vb` 打到 stderr，用来区分“没有缓冲块”（看 `VbFail`、VIU 占用块数）和“根本没出帧” |
| 1.0.2 | yuv 颜色经实物确认为 NV21（蓝色窗帘）。**raw 在通道 19 成功**：`--raw-chn 19` 输出 `OK raw 1920x1080 ... wait_ms=384 skipped=1`；18 和 20 仍然超时。打开 dump 后通道 18～22 的帧深度只有被设置的那个为 1，没有别的通道被驱动改动。图像检查：值在 98～4095 之间，Gr 和 Gb 两个绿色平面均值几乎相同（782.4 / 783.1，中位数都是 598），说明 RGGB 排列和 12 bit 拼包顺序都对；最暗处 R/B 约 230、G 约 248，即黑电平约 240；去马赛克后画面正常，没有错位或条纹 | 新增 `--raw-chn N`（18～22，默认 18）：从哪个 VI 通道取 dump 帧。SDK 头文件注释说 dev 0 有 3 个 raw 通道（18、19、20），18 是 `VIU_GET_RAW_CHN` 宏算的，V1.0.4.0 可能不同。打开 dump 后打印 18～22 各通道的帧深度。状态文件多记一项 `chn=`（旧文件没有这一项时按 18 处理） |
| 1.0.3 | — | `--raw-chn` 默认值改为 19。旧版本留下的状态文件没有 `chn=`，仍按 18 恢复（那几版只用过 18） |
| 1.1.0 | 未上机（取帧流程与 1.0.3 相同，只是加了 HTTP 入口） | 新增 `aegrab serve`：常驻进程，监听 TCP 端口，每个请求抓一帧并在响应体里直接返回（第 8 节）。没有网页，只有接口。命令行的 raw / yuv / `--restore` 不变 |
| 1.3.1 | 未上机 | 修复：JPEG 编码过程中扩大输出缓冲区失败（内存不足）时，会重复释放旧缓冲区并泄漏新缓冲区，serve 进程可能崩溃。现在输出缓冲区由 aegrab 自己管理，这种情况返回 503 `nomem`，进程继续运行。编码结果与 1.3.0 逐字节相同，其他不变 |
| 1.3.0 | **jpeg 成功**（2026-12-19，`aegrab serve`，1080p q=80，7 次请求）：`copy_ms` 41～44，`enc_ms` 74～82（细节和噪点多的一帧 105 ms、790 KB），一般画面 157～188 KB；`wait_ms` 57～93（含复制），单次请求合计约 130～170 ms。`skipped` 每次 8～9，通道 3 的队列每次都是满的，说明没有别的程序在取这个通道。`y=` 出现过 0、6、13 和 255，**VPSS 输出是全范围**，默认 `range=full` 正确。每秒一次连续轮询正常。`max_age_ms`、`scale=2` 还没在设备上试 | 新增 `aegrab jpeg`（`--quality`、`--scale 2`、`--range limited`、`--from f.nv21`）和 `/api/jpeg`；yuv / jpeg 新增 `--max-age-ms` / `max_age_ms`（取队列里已有的最新帧，不等新帧，第 10.3 节）。所有响应多了 `X-Frame-Copy-Ms`、`X-Frame-Queued`，dng / jpeg 多了 `X-Frame-Encode-Ms`。修复：HTTP 参数不带 `=`（如 `?foo`）时 serve 进程崩溃。raw / yuv / dng 的取帧和输出不变 |
| 1.2.0 | 未上机（取帧流程不变）。DNG 写入已用一帧实拍 raw（ISO 4786）离线验证：LibRaw（rawpy）和 imagecodecs 读出的像素与原 raw 逐位相同，压缩与不压缩都是；`exiftool -validate` 为 OK；LibRaw 算出的 camera→sRGB 矩阵就是 ISP 的 CCM，白平衡与视频一致 | 新增 `aegrab dng`、`--compress`（无损 JPEG）、`--black`、`--isp`，`aegrab dng --from f.raw` 离线转换已有的 raw 文件；HTTP 新增 `/api/dng`（第 9 节）。raw / yuv 的行为不变 |

做成独立程序的原因：写 U 盘可能卡住几秒，帧结构体的 ABI 也有风险（第 4 节）。放在 aetuner 里，这两种情况都会拖住或打断曝光接管。

## 1. 用法

```
aegrab raw -o /mnt/usb/f.raw
aegrab yuv -o /mnt/usb/f.nv21
aegrab dng -o /mnt/usb/f.dng [--compress]     # 1.2.0，见第 9 节
aegrab dng --from f.raw -o f.dng              # 把已有的 raw 文件转成 DNG，不碰设备
aegrab jpeg -o /mnt/usb/f.jpg [--quality 80] [--scale 2]   # 1.3.0，见第 10 节
aegrab jpeg --from f.nv21 -o f.jpg            # 把已有的 NV21 文件转成 JPEG，不碰设备
aegrab --restore
aegrab serve -p 8898            # HTTP 接口，见第 8 节
```

| 选项 | 说明 |
|---|---|
| `raw` | VI 的 Bayer dump，即 ISP 之前的原始数据 |
| `yuv` | VPSS 通道的输出，即 ISP 处理之后、与视频相同的画面 |
| `dng` | 与 `raw` 取同一帧，存成 DNG 文件（第 9 节）。`--skip`、`--timeout-ms`、`--raw-chn`、`--state` 与 raw 相同 |
| `jpeg` | 1.3.0：与 `yuv` 取同一帧，存成 JPEG（第 10 节）。`--skip`、`--timeout-ms`、`--vpss`、`--max-age-ms` 与 yuv 相同 |
| `--quality Q` | jpeg：1～100，默认 80 |
| `--scale 1\|2` | jpeg：2 = 宽高各减半（2×2 平均），1080p 输出 960×540，默认 1 |
| `--range full\|limited` | jpeg：`limited` 表示帧是视频电平（Y 16～235），展开到 0～255 再编码；默认 `full`，原样写入（第 10.2 节） |
| `--max-age-ms MS` | yuv / jpeg：队列里最新的那帧如果比请求时刻早不超过 MS，就直接用它，不等新帧；默认 0 = 等请求之后的新帧（第 10.3 节） |
| `--compress` | dng：无损 JPEG 压缩（DNG 压缩方式 7），默认不压缩 |
| `--black N` | dng：写进文件的黑电平，默认 240（实测值） |
| `--isp FILE` | dng：白平衡、颜色矩阵、ISO、曝光从哪里读，默认 `/proc/umap/isp`；`none` 表示不读，用内置的默认值 |
| `--from FILE` | dng：不抓帧，把 `aegrab raw` 存下的文件转成 DNG。不需要设备节点，也不读 `/proc/umap/isp`（除非给了 `--isp`）。jpeg：把 `aegrab yuv` 存下的 NV21 文件转成 JPEG |
| `--size WxH` | `--from` 文件的尺寸，默认 1920x1080 |
| `-o FILE` | 输出文件。先写 `FILE.tmp`，fsync 后再改名，拔盘或断电不会留下半个文件 |
| `--skip N` | 再多丢 N 帧新帧，取之后的那一帧。默认 raw 为 1，yuv 为 0（见第 3 节） |
| `--timeout-ms MS` | 整次抓取的超时，默认 15000。慢快门下一帧最长约 2 s |
| `--raw-chn N` | raw 从哪个 VI 通道取帧，18～22，默认 19（设备实测，见第 0 节）。一般不需要改 |
| `--vpss G:C` | yuv 用的 VPSS 组号和通道号，默认 `0:3`。该通道必须已有用户队列（`/proc/umap/vpss` 里 Depth > 0），aegrab 不改 robcat 的通道配置 |
| `--state FILE` | raw 用的状态文件，默认 `/mnt/ram/aegrab.state`（tmpfs）。`/tmp` 只有 1 MB，不要放在那里 |
| `--restore` | 只做恢复：撤销被 kill -9 的 raw 抓取留下的 VI dump 状态 |
| `-v` | 打印更多日志（stderr） |

成功时 stdout 输出一行：

```
OK raw 1920x1080 uint16le-12bit pts=123456789 wait_ms=180 skipped=1 bytes=4147200 file=/mnt/usb/f.raw
```

dng 的这一行多了 DNG 的元数据（第 9 节）：

```
OK dng 1920x1080 lj92 black=240 colour=isp neutral=0.497,1.000,0.512 iso=4786 exp_us=9985 pts=123456789 wait_ms=180 skipped=1 bytes=2697486 file=/mnt/usb/f.dng
```

jpeg 的这一行（1.3.0）：尺寸是输出尺寸，`y=` 是这一帧亮度的最小值和最大值（用来判断电平范围，第 10.2 节），`copy_ms` 是从 MMZ 复制两个平面的时间，`enc_ms` 是 JPEG 编码时间；用了队列里的帧时多一项 `queued=1`（下面的数字只是格式示例，不是实测值）：

```
OK jpeg 1920x1080 q=80 scale=1 range=full y=4..251 pts=123456789 wait_ms=60 copy_ms=45 enc_ms=70 skipped=8 bytes=402113 file=/mnt/usb/f.jpg
```

`dng` 的退出码与 `raw` 相同；写 DNG 失败（内存不足）时退出码为 1，VI 状态照常恢复。

| 退出码 | 含义 |
|---|---|
| 0 | 成功 |
| 1 | 失败，没有留下任何改动（原因在 stderr） |
| 2 | 参数错误，或设备节点 `/dev/vi`（yuv 时为 `/dev/vpss`）、`/dev/mem`、`/dev/sys` 打不开 |
| 3 | **raw 的 VI dump 状态没能恢复**。如果帧已经抓到，文件照样写出；状态文件保留，按提示运行 `aegrab --restore` |

## 2. 输出格式

| 类型 | 格式 | 1080p 大小 |
|---|---|---|
| raw | 每像素一个 uint16（小端），值为 0～4095（12 bit），按行排列，没有行填充，没有文件头。Bayer 排列为 RGGB（与 `/proc/umap/isp` 的 `Bayer` 一致，已用实拍数据核对）。**没有减黑电平**，实测黑电平约 240 | 1920×1080×2 = 4,147,200 字节 |
| dng | 1.2.0：DNG 文件，里面是与 raw 相同的像素（16 bit 容器，12 bit 值，RGGB，没有减黑电平），另带黑电平、白电平、白平衡、颜色矩阵、ISO、曝光时间。可选无损压缩。见第 9 节 | 不压缩 4,147,840 字节；压缩后视画面而定（实拍帧 2,697,486 字节） |
| yuv | NV21：先是 Y 平面（宽×高），再是 V/U 交错的色度平面（宽×高/2）。没有行填充，没有文件头。已用实拍颜色核对 | 1920×1080×1.5 = 3,110,400 字节 |
| jpeg | 1.3.0：基线 JPEG（JFIF，YCbCr 4:2:0，标准 Huffman 表），由 yuv 帧直接编码，见第 10 节 | 视画面和质量而定，1080p q=80 实测一般 160～190 KB，噪点多时约 0.8 MB |

在电脑上查看：

```bash
ffmpeg -f rawvideo -pix_fmt nv21 -s 1920x1080 -i f.nv21 f.png
```

```bash
ffmpeg -f rawvideo -pix_fmt bayer_rggb16le -s 1920x1080 -i f.raw -vf "lutrgb=r=val*16:g=val*16:b=val*16" f_raw.png
```

第二条把 12 bit 值放大 16 倍再去马赛克，只用于快速预览，没有白平衡和黑电平校正。分析用 numpy 直接读：`np.fromfile("f.raw", "<u2").reshape(1080, 1920)`。

两种格式都已在设备上用实拍数据核对过（第 0 节 1.0.2）。

## 3. 拿到的是哪一帧

传感器一直在逐帧曝光，aegrab 不会触发额外的曝光。它取的是 robcat 视频里某一帧的副本：raw 是这一帧进 ISP 之前的数据，yuv 是 VPSS 输出的这一帧。

- 开始时先记下系统时间戳 `t0`（`HI_MPI_SYS_GetCurPts`）。时间戳（pts）早于 `t0` 的帧都是请求之前就排进队列的旧帧，全部丢掉。VPSS 通道 3 的队列里通常有 8 帧旧帧，raw 的 dump 队列也可能有残留。
- 之后再丢 `--skip` 帧。raw 默认丢 1 帧：dump 刚打开时的第一帧可能不完整，这一点还没在设备上验证。yuv 默认不丢。
- 刚改过曝光参数（例如 aetuner 的 `me_exp_us`）时，新值要过 1～3 帧才生效，可以用 `--skip 3`。
- 卷帘快门下，拿到的那一帧有一部分曝光发生在请求之前：最多早一个快门时间。
- 等待时间约为“当前帧读完 + (skip + 1) 帧”。25 fps 时不到 0.2 s；慢快门 2 s 一帧、skip=1 时约 4～6 s。`wait_ms` 记录了实际用时。

## 4. 对 robcat 和视频流的影响

| | raw | yuv |
|---|---|---|
| 改动 | 临时改 VI dev 0 的 dump 属性（RAW，12bpp，不裁剪，取自 VI 端口），打开 Bayer dump，再把 raw 通道 19 的帧深度设为 1。抓完后关闭 dump，帧深度和 dump 属性改回原值 | 不改任何配置 |
| 缓冲块 | 打开 dump 期间，从公共池 0 借 1 块（12bpp 紧凑格式 3,110,400 字节，池 0 的块是 3,159,552 字节）。性能检查时池 0 最少仍有 17 块空闲。16bpp 的 dump 放不进任何公共块，所以固定用 12bpp | 不额外占块。取帧时占着 VPSS 队列里的 1 块，复制完立即归还 |
| 内存带宽 | 打开期间，每帧多写约 3 MB | 无 |
| 对视频 | 视频照常编码，不中断 | 无影响。但如果 robcat 或 face_server 也从这个通道取帧（例如人脸检测），aegrab 取走的帧它就拿不到了，丢的帧数等于第 3 节中 `skipped` 加 1 |

**恢复的保证（raw）**：

1. 任何改动之前，先用独占方式（`O_EXCL`）写入状态文件：原 dump 属性、原帧深度、pid。写入失败就不做任何改动。
2. 正常结束、出错、超时、收到 SIGINT / SIGTERM / SIGHUP 时，都会恢复并删除状态文件。
3. 被 kill -9 时状态文件会留下来。下一次 `aegrab raw` 运行时先按它恢复，也可以手动运行 `aegrab --restore`。状态文件里的 pid 如果仍是一个运行中的 aegrab，就按“另一个 aegrab 正在抓 raw”处理，拒绝同时抓取。
4. 状态文件写到一半就被杀时内容不完整。此时还没做任何改动，直接删除即可。
5. 重启后 tmpfs 被清空，VI 也重新初始化，不需要恢复。

## 5. ABI 依据（对设备 `/app/lib/libmpi.so` 的反汇编）

aegrab 只调用 14 个 libmpi 函数：VI 的 Get/SetDevDumpAttr、Enable/DisableBayerDump、Get/SetFrameDepth、GetFrame、ReleaseFrame，VPSS 的 GetDepth、GetChnFrame、ReleaseChnFrame，SYS 的 GetCurPts、Mmap、Munmap。全部在设备库的导出表里。它只链接 libmpi 及其依赖的音频库，不链接 ISP / AE 库，也不调用任何 Init / Exit。

| 项目 | 设备上 | 说明 |
|---|---|---|
| `VI_DUMP_ATTR_S` | 32 字节（ioctl `0x4020492f` / `0x80204930`） | 与 HIVIEW 头文件一致 |
| `VIDEO_FRAME_INFO_S` | **184 字节**（`VI_ReleaseFrame` 的 ioctl `0x40b84915`、`VPSS_ReleaseChnFrame` 的 `0x40b8501f`；`VI_GetFrame` 的 `0xc0c04914` = 184 + 超时参数，内部按 0xb8 字节 memcpy） | HIVIEW（V1.0.5.0）头文件是 192 字节，**不能直接用**。差的 8 字节应当在结构体末尾的 `VIDEO_SUPPLEMENT_S` 里（推测是 V1.0.5.0 新增的 DNG 地址字段），所以 `u32PoolId` 的位置与头文件不同。aegrab 只读前 116 字节（宽、高、像素格式、压缩方式、物理地址、步长、pts），整个结构体原样交还给 Release* |
| raw 通道 | **19**（`--raw-chn` 可改） | 设备实测：dump 帧进的是通道 19，18 和 20 一直为空。V1.0.5.0 头文件的 `VIU_GET_RAW_CHN(0)` 算出的是 18（`VIU_MAX_CHN_NUM` 2 + 16，再加 0），和这个固件不一致。`VI_GetFrame` / `VI_SetFrameDepth` 接受的通道号上限是 22（`cmp r0, #0x16`） |
| VPSS 参数范围 | 组 ≤ 127，通道 ≤ 11 | `cmp r0, #0x7f`、`cmp r1, #0xb` |
| 像素格式枚举 | Bayer 12bpp = 14，SP420 = 23 | 取自 HIVIEW 头文件。V1.0.4.0 的枚举值没有在库里直接验证过；运行时检查返回帧的格式，不符就停止（见下） |
| `HI_MPI_SYS_Mmap` / `Munmap` | 自己按页对齐，以 `O_RDWR\|O_DSYNC` 打开 `/dev/mem` 映射（不经缓存） | 与 aetuner 的 vreg 路径相同（ABI_CHECK §3） |

**运行时检查**（不符合时都会释放已取到的帧，raw 还会恢复 VI 状态；退出码 1，stderr 给出读到的字段）：

- 结构体后面接 256 字节保护区。MPI 写入超过 184 字节就停止。
- 宽、高在 64～4608 × 64～4096 之间且为偶数。
- 不接受压缩帧。
- 像素格式为 14（raw）或 23（yuv）。
- 物理地址非 0，步长在合理范围内（raw 至少为宽×12/8）。
- pts 不晚于当前时间 5 s 以上，也不早于开始时间 10 分钟以上。

## 6. 上机验证

先按 [onsite/ONSITE_TEST.md](onsite/ONSITE_TEST.md) 第 1 节用 `fetch.sh` 把发布包下载到 `/mnt/ram/aetuner_test`（`aegrab` 已列在 `MD5SUMS.device` 里，会一起校验）。以下命令都在这个目录下执行，`/mnt/usb` 换成 U 盘实际的挂载点。

首次使用时建议按这个顺序。yuv 不改任何配置，所以先做 yuv。

```bash
cat /proc/umap/vb /proc/umap/vi /proc/umap/vpss /proc/umap/venc > /mnt/ram/before.txt
```

```bash
./aegrab yuv -o /mnt/usb/t.nv21 -v
```

```bash
./aegrab raw -o /mnt/usb/t.raw -v
```

```bash
cat /proc/umap/vb /proc/umap/vi /proc/umap/vpss /proc/umap/venc > /mnt/ram/after.txt
```

要核对的项目（1、3 已在 1.0.2 实测通过，见第 0 节）：

1. 两次抓取都输出 `OK`，尺寸为 1920x1080。如果 raw 报 “not a 12 bit Bayer frame (want pixfmt 14)”，说明 V1.0.4.0 的枚举值和头文件不同，把 stderr 的整行发回来即可，VI 状态已经恢复。
2. 对比 `before.txt` 和 `after.txt`：VI 的 `VbFail` 没有增加，VENC 没有丢帧，VB 池 0 的 `MinFree` 不低于 16。抓取期间看着实时画面，确认没有卡顿。
3. 在电脑上按第 2 节转换。yuv 的画面应与视频一致；raw 应能看出画面，没有错位或条纹。出现错位说明 12 bit 的拼包顺序不对（目前按小端位流：3 字节放 2 个像素）。
4. 连抓 3 次 raw，`pts` 应一直递增，`skipped` 应为 1。
5. 恢复测试：`./aegrab raw -o /mnt/usb/k.raw --skip 50 &`，1 秒后 `kill -9` 它。这时 `/mnt/ram/aegrab.state` 应当存在。然后运行 `./aegrab --restore`，应输出 `RESTORE OK ... restored`，状态文件随之删除。

## 7. 测试

- `make test` / `make native-test`：单元测试用模拟的 MPI 覆盖 raw 和 yuv 的完整流程（模拟的 MPI 在打开 dump 时会把 raw 通道帧深度清零，所以按 1.0.0 的顺序会取不到帧）。包括：恢复后 VI 状态与原来完全一致；每一帧都被释放；旧帧被丢弃；GetFrame 出错、像素格式不对、保护区被写、超时、被信号打断时都能恢复；恢复失败时保留状态文件，之后可以恢复；kill -9 后下次运行先恢复；不完整的状态文件；12 bit 解包；NV21 去除行填充；yuv 拒绝帧深度为 0 的通道。
- qemu 集成测试（第 5b 节）：aegrab 能在 qemu 里用设备的 ld-uClibc 和 libmpi 正常加载，参数检查正确，没有设备节点时以退出码 2 退出，不留状态文件和输出文件。
- DNG：见第 9.5 节。
- 真实取帧只能在设备上验证（第 6 节）。

## 8. HTTP 接口（`aegrab serve`，1.1.0）

```bash
./aegrab serve -p 8898 --log /mnt/ram/aegrab.log &
```

`aegrab serve` 常驻前台（用 `&` 或 `nohup` 放到后台），监听一个 TCP 端口。每个请求抓一帧，帧数据直接放在响应体里返回，不写文件。只提供接口，没有网页。抓帧流程和命令行完全相同（第 3、4 节），恢复保证也相同。

| 选项 | 说明 |
|---|---|
| `-p`, `--port N` | 端口，默认 8898（aetuner 是 8899，两者可以同时运行） |
| `--bind ADDR` | 监听地址，默认 `0.0.0.0` |
| `--token T` | 设置后每个请求都要带 `X-Token: T` 头或 `token=T` 参数，否则 401 |
| `--log FILE` | 日志文件（256 KB 后轮转为 `FILE.1`），默认 stderr。每个请求记一行 |
| `--skip`、`--timeout-ms`、`--raw-chn`、`--vpss`、`--state`、`-v` | 与第 1 节相同，作为各请求的默认值 |
| `--compress`、`--black`、`--isp`、`--quality`、`--scale`、`--range`、`--max-age-ms` | `/api/dng`、`/api/jpeg`（`--max-age-ms` 也包括 `/api/yuv`）的默认值 |

启动时检查 `/dev/vi`、`/dev/vpss`、`/dev/mem`、`/dev/sys`，任一不能访问或端口绑定失败就以退出码 2 退出；之后先按状态文件做一次恢复（同 `--restore`）。SIGINT / SIGTERM / SIGHUP 结束进程，正在进行的 raw 抓取先恢复 VI 状态再退出（退出码 0）。

### 8.1 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET 或 POST | `/api/raw` | 抓一帧 raw（第 2 节格式）。参数：`skip`（0～100，默认 1）、`timeout_ms`（100～120000，默认 15000）、`raw_chn`（18～22，默认 19） |
| GET 或 POST | `/api/yuv` | 抓一帧 yuv（NV21）。参数：`skip`（默认 0）、`timeout_ms`、`vpss=G:C`（默认 `0:3`）、`max_age_ms`（1.3.0，0～120000，默认 0，第 10.3 节） |
| GET 或 POST | `/api/dng` | 1.2.0：抓一帧 raw，以 DNG 文件返回（第 9 节）。参数：与 `/api/raw` 相同，另有 `compress`（0 / 1，默认 0）、`black`（0～4094，默认 240） |
| GET 或 POST | `/api/jpeg` | 1.3.0：抓一帧 yuv，以 JPEG 返回（第 10 节）。参数：与 `/api/yuv` 相同，另有 `quality`（1～100，默认 80）、`scale`（1 / 2，默认 1）、`range`（`full` / `limited`，默认 `full`） |
| GET | `/api/status` | JSON：版本、pid、运行时间、请求数、成功 / 失败次数、状态文件是否残留（`state_pending`）、默认参数、最近一次抓取的结果 |
| POST | `/api/restore` | 同 `aegrab --restore`。JSON 的 `restored` 表示是否真的做了恢复 |
| GET | `/` | JSON 形式的接口列表 |

参数可以放在 URL 里，POST 时也可以放在 `application/x-www-form-urlencoded` 请求体里。不认识的参数直接 400（避免拼错后悄悄用了默认值）。

**成功**：`200`，`Content-Type: application/octet-stream`，响应体就是帧数据（raw 1920×1080 为 4,147,200 字节，yuv 为 3,110,400 字节），帧信息在响应头里：

| 响应头 | 例子 |
|---|---|
| `X-Frame-Type` | `raw` / `yuv` / `dng` / `jpeg` |
| `X-Frame-Format` | `uint16le-12bit` / `nv21` / `dng`（不压缩）/ `dng-lj92`（无损 JPEG）/ `jpeg` |
| `X-Frame-Width`、`X-Frame-Height` | `1920`、`1080`（jpeg 为输出尺寸，`scale=2` 时 `960`、`540`） |
| `X-Frame-Pts` | 帧的 pts（µs） |
| `X-Frame-Skipped` | 丢掉的帧数（旧帧 + skip） |
| `X-Frame-Queued` | 1.3.0：`1` 表示用的是请求前就在队列里的帧（`max_age_ms`），否则 `0` |
| `X-Frame-Wait-Ms` | 抓取用时（等帧 + 复制，不含编码） |
| `X-Frame-Copy-Ms` | 1.3.0：其中从 MMZ 复制的时间 |
| `X-Frame-Encode-Ms` | 1.3.0，只有 dng / jpeg：编码用时 |
| `Content-Disposition` | `attachment; filename="aegrab-<pts>.raw"`（yuv 为 `.nv21`，dng 为 `.dng`）；jpeg 为 `inline; filename="aegrab-<pts>.jpg"`，浏览器直接显示 |
| `X-Dng-Meta` | 只有 dng：`lj92 black=240 colour=isp neutral=0.497,1.000,0.512 iso=4786 exp_us=9985`（第 9 节） |
| `X-Jpeg-Meta` | 只有 jpeg：`q=80 scale=1 range=full y=4..251`（第 10 节） |

`/api/dng` 的 `Content-Type` 是 `image/x-adobe-dng`，响应体是完整的 DNG 文件（1080p 不压缩 4,147,840 字节，压缩后视画面而定）。`/api/jpeg` 的 `Content-Type` 是 `image/jpeg`。

**失败**：JSON `{"ok":false,"code":"...","error":"..."}`：

| 状态码 | `code` | 含义 |
|---|---|---|
| 400 | `bad_param` / `bad_request` | 参数不合法或请求格式错误，什么都没动 |
| 401 | `unauthorized` | 设置了 `--token` 但请求没带或不对 |
| 404 / 405 | `not_found` / `method` | 路径或方法不对 |
| 409 | `busy` | 另一个 aegrab（例如命令行的 `aegrab raw`）正在抓 raw |
| 500 | `mpi` / `format` | MPI 调用出错，或帧的字段不合理（第 5 节的运行时检查）。VI 状态已恢复 |
| 500 | `restore_failed` | **VI dump 状态没能恢复**。即使帧已经抓到也不返回；状态文件保留，`/api/status` 的 `state_pending` 为 true。用 `POST /api/restore` 重试，下一次 raw 请求也会先重试恢复 |
| 503 | `stopped` / `nomem` | 抓取时收到了结束信号，或内存不足 |
| 504 | `timeout` | 超时内没有新帧。VI 状态已恢复 |

### 8.2 例子

```bash
curl -o f.raw -D - http://192.168.1.138:8898/api/raw
```

```bash
curl -o f.nv21 "http://192.168.1.138:8898/api/yuv?skip=3"
```

```bash
curl -X POST http://192.168.1.138:8898/api/raw -d 'skip=2&timeout_ms=8000' -o f.raw
```

```bash
curl -o f.dng "http://192.168.1.138:8898/api/dng?compress=1"
```

```bash
curl http://192.168.1.138:8898/api/status
```

```bash
curl -H 'X-Token: <token>' -o f.raw http://192.168.1.138:8898/api/raw
```

Python：

```python
import requests, numpy as np
r = requests.get("http://192.168.1.138:8898/api/raw", timeout=30)
r.raise_for_status()
w, h = int(r.headers["X-Frame-Width"]), int(r.headers["X-Frame-Height"])
img = np.frombuffer(r.content, "<u2").reshape(h, w)
```

### 8.3 行为说明

- **一次只处理一个请求**。抓帧期间其他连接在监听队列里排队（最多 8 个），前一个结束后依次处理，所以两次抓取不会重叠。客户端超时要按“排在前面的请求用时 + 本次用时”设置；慢快门下一次 raw 可能要 4～6 s。
- 请求（请求头 + 请求体，最多 8 KB）必须在 5 s 内发完，否则直接断开。响应整体最多发 60 s。
- 客户端在抓取期间断开，这一帧照常抓完、恢复，然后丢弃。
- 帧数据在进程内存里暂存：raw 峰值约 7 MB（12 bit 紧凑数据 + 解包后的数据），yuv 约 3 MB，dng 约 8.5 MB（解包后的数据 + DNG 文件），jpeg 约 4.5 MB（yuv 帧 + 拆开的色度平面 + JPEG 文件），发送完立即释放。空闲时只占一个监听端口，不碰 VI / VPSS。
- 与命令行 aegrab 共用状态文件（同一个 `--state`），两者同时抓 raw 时后来的一方得到 409 / 退出码 1，不会互相破坏。
- HTTP/1.0，每个连接一个请求，`Connection: close`。带 `Access-Control-Allow-Origin: *`，浏览器里的脚本也能调用并读取 `X-Frame-*` 头。
- **没有加密**；`--token` 只是防止误调用。不要把这个端口暴露到不可信的网络。

### 8.4 测试

- 单元测试（`make test` / `make native-test`）用模拟的 MPI 驱动 HTTP 处理函数：raw / yuv 的响应体和 `X-Frame-*` 头、GET 参数和 POST 表单、各种非法参数返回 400 且不碰设备、超时 504、信号 503、恢复失败 500 并保留状态文件、`/api/restore`、`/api/status` 计数、404 / 405 / OPTIONS、不完整的请求、超长请求 413、请求体不足、令牌（头和参数两种）；另有一项在子进程里经真实 TCP 走完 accept 循环并用 SIGTERM 结束。
- qemu 集成测试（第 5b 节）：`--help` 包含 serve，serve 的非法参数退出码 2，没有设备节点时以退出码 2 退出且不留状态文件。
- 真实取帧与 1.0.3 相同，只能在设备上验证；HTTP 入口本身尚未上机。
- `/api/dng` 的测试见第 9.5 节，`/api/jpeg` 的见第 10.6 节。

## 9. DNG 输出（`aegrab dng`、`/api/dng`，1.2.0）

DNG 是 Adobe 定义的公开原始图像格式（基于 TIFF）。aegrab 把 raw 帧原样放进 DNG，再写上解码需要的元数据，常见的 raw 软件就能直接打开，不用再手动指定尺寸、Bayer 排列和黑电平。像素值与 `aegrab raw` 的完全相同，没有减黑电平、没有缩放，也没有做任何处理。

```bash
./aegrab dng -o /mnt/usb/f.dng
```

```bash
./aegrab dng -o /mnt/usb/f.dng --compress --skip 3
```

```bash
./aegrab dng --from /mnt/usb/old.raw -o /mnt/usb/old.dng
```

最后一条把以前用 `aegrab raw` 存下的文件转成 DNG。它不碰 VI / VPSS，不需要设备节点，也不读 `/proc/umap/isp`（当前的 ISP 状态和那个旧文件无关），所以颜色用内置默认值（9.2 节）。如果那张图就是在现在的光照下拍的，可以加 `--isp /proc/umap/isp`。

### 9.1 写入的内容

文件按 DNG 1.4 写成（`DNGBackwardVersion` 1.1），小端，原始图像就在 IFD0 里，不带缩略图。

| 项目 | 值 | 来源 |
|---|---|---|
| 图像 | 1920×1080，CFA（`PhotometricInterpretation` 32803），每像素 16 bit | 抓到的帧 |
| Bayer 排列 | `CFARepeatPatternDim` 2×2，`CFAPattern` 按 `/proc/umap/isp` 的 `Bayer` 列（设备上为 RGGB，第 0 节已用实拍核对）；读不到时为 RGGB | ISP |
| `BlackLevel` | 240 | 固定值（`--black` / `black=` 可改）。黑电平要经 ISP 库才能读，aegrab 不链接 ISP 库，所以用实测值：一帧夜间实拍数据（ISO 4786）里，R/Gr/Gb/B 四个通道的 0.1% 分位为 225～241，1% 分位为 239～263 |
| `WhiteLevel` | 4095 | 12 bit |
| `AsShotNeutral` | 1/R 增益、1、1/B 增益（以 G 增益为 1） | ISP 当前的 AWB 增益（`Gain0`～`Gain3`） |
| `ColorMatrix1`、`CalibrationIlluminant1` | 由 AWB 增益和 CCM 推出（9.2 节），光源标为 D65 | ISP 当前的 CCM（`Color00`～`Color22`） |
| `Make` / `Model` / `UniqueCameraModel` | `HiSilicon` / `Hi3519V101 IMX385` / `HiSilicon Hi3519V101 IMX385 (aegrab)` | 固定 |
| `Software` / `DateTime` | `aegrab 1.2.0` / 设备当前时间 | — |
| Exif `ExposureTime` | `Line` × 29.63 µs（每行 0.5 s / 16875 行，与 aetuner 的换算相同） | ISP 的 AE 信息 |
| Exif `ISOSpeedRatings` | `Iso` 列 | ISP 的 AE 信息 |
| Exif `DateTimeOriginal` | 同 `DateTime` | — |

ISP 状态是在抓到帧之后马上读的，不是逐帧同步的数据：AWB 和 AE 变化较慢，平时没有问题；刚改过曝光（例如 aetuner 的手动曝光）时，用 `--skip 3` 等参数生效后再抓。ISO 是 ISP 报告的总增益，其中 ISP 数字增益（`IspDg`）在 raw 之后才乘上去，raw 本身并不包含它。曝光时间的换算只适用于线性模式（设备当前就是线性模式）。

### 9.2 颜色怎么来的

ISP 渲染视频时做的是：`sRGB(线性) = CCM × diag(R, G, B 增益) × (raw − 黑电平)`。CCM 每行之和为 1（`/proc` 里是符号位 + 8.8 定点，`0x 160` = 1.375，`0x804d` = −0.301）。

所以 camera → XYZ = M(sRGB→XYZ) × CCM × diag(增益)，`ColorMatrix1` 取它的逆（XYZ → camera），再缩放到 D65 白点映射后的最大分量为 1。因为 CCM 每行之和为 1，AWB 认定的白色映射到 XYZ 里正好是 D65 白点，映射到 camera 空间正好是 1/增益，也就是 `AsShotNeutral`。两者一致，raw 软件用“相机白平衡”打开时，白平衡和色彩与视频相同（只差 ISP 的伽马、饱和度、DRC 等后续处理）。实测：LibRaw 从文件算出的 camera→sRGB 矩阵与 ISP 的 CCM 一致到小数点后三位，白平衡系数为 2.011 / 1 / 1.952，即 `0x221/0x10f` 和 `0x211/0x10f`。

读不到 `/proc/umap/isp`，或读到的增益不在 0.25～16 之间、CCM 某行之和不在 0.5～1.5 之间、矩阵不可逆时，改用内置默认值：设备在 5780 K 日光下的增益和 CCM（`tests/proc_umap_isp.txt`）。`OK` 行、`X-Dng-Meta` 和日志里的 `colour=isp` / `colour=default` 表示用的是哪一种。默认值的白平衡只适合日光，别的光照下请在 raw 软件里重新设白平衡。

这不是传感器的标定矩阵。海思的 CCM 是按实际光源插值出来的，矩阵只对拍摄时的光照严格成立；在 raw 软件里换到差别很大的色温后，颜色可能不如真正标定过的相机准确。

### 9.3 压缩（`--compress` / `compress=1`）

不压缩时，图像是一条 1920×1080×2 字节的 strip，文件 4,147,840 字节（比 raw 多 640 字节的元数据）。

`--compress` 用 DNG 的无损 JPEG（TIFF `Compression` 7，ITU T.81 lossless，预测器 1），按 256×256 分块（1080p 为 8×5 = 40 块，右边和下边的块按 TIFF 规定补齐，补的是最后两列 / 两行，保持 Bayer 相位）。每块是一个带 2 个交错分量的 JPEG（宽 128），每个像素都用左边同色的像素预测；每块的 Huffman 表按这块的数据单独生成。这是 DNG 文件里常见的写法，支持 DNG 的软件都应当能解。解出来与原数据逐位相同。

| | 一帧夜间实拍数据（ISO 4786，噪声大） |
|---|---|
| 不压缩 | 4,147,840 字节 |
| `--compress` | 2,697,486 字节（65%） |

压缩率取决于噪声：增益越低、画面越平，文件越小。耗时在 x86 上约 60 ms；在设备的 Cortex-A7 上还没测（qemu 里约 0.25 s，不代表真机速度），预计在 1 s 以内。不压缩几乎不额外耗时。

### 9.4 兼容性

已用这一帧实拍数据验证（压缩与不压缩两种文件都验证过；ARM 版用 qemu 运行 `aegrab dng --from` 生成，与 x86 生成的文件逐字节相同）：

| 工具 | 结果 |
|---|---|
| rawpy 0.28.0（LibRaw 0.22.2） | 像素与原 raw 逐位相同；Bayer RGGB，黑电平 240×4，白电平 4095，相机白平衡 2.011 / 1 / 1.952；`postprocess()` 出图颜色正常（蓝色窗帘、暖色墙面） |
| tifffile 2026.12.12 + imagecodecs 2026.11.11 | 两种文件都能解码，像素逐位相同 |
| exiftool 12.76 `-validate` | OK，没有警告 |

Lightroom / Camera Raw、darktable、RawTherapee 没有在这里实际打开过。文件只用了 DNG 1.1 就有的标签和压缩方式，这些软件应当都能读。

### 9.5 测试

- 单元测试：`/proc/umap/isp` 的 AWB 增益、CCM（`0x 160` 这种中间带空格的写法、符号位）、ISO、行数、Bayer 列的解析；`ColorMatrix1 × D65 = AsShotNeutral`；增益不合理和没有 ISP 文件时改用默认值；无损 JPEG 用测试里自带的独立解码器做往返校验（含 0→32768→65535 这种需要 16 位类别的跳变、全平块、边缘补齐）；300×270 的整幅图（含不完整的边缘块）两种压缩都逐位还原，并检查所有 TIFF / DNG / Exif 标签；`grab_raw` 加 `grab_dng_encode` 的整个流程；`GET` / `POST /api/dng` 的响应头、`Content-Type`、`compress=1&black=64`、非法参数 400 且不碰设备、超时 504 并恢复、`/api/status` 记录 dng 请求。
- qemu 集成测试（第 5c 节）：ARM 版 `aegrab dng --from` 生成的 DNG 由 Python 解析，检查标签、strip 数据逐位等于输入、AsShotNeutral 来自 `--isp` 文件；`--compress --black 200` 生成 4 个以 `FF D8 FF C3` 开头的分块且文件更小；尺寸不对、文件不存在退出 1；非法参数退出 2；没有 `/dev/vi` 时 `aegrab dng` 退出 2 且不留状态文件。
- 设备上的取帧部分与 raw 相同，DNG 只是在抓完之后改写输出，尚未上机。

## 10. JPEG 输出（`aegrab jpeg`、`/api/jpeg`，1.3.0）

取的帧与 `aegrab yuv` 完全相同（VPSS 组 0 通道 3，ISP 之后、与视频一样的画面），抓完后在进程里编码成 JPEG。编码器是 libjpeg-turbo 3.1.0，静态链接进 aegrab，用 Neon 加速，设备上不需要新增任何库。

```bash
./aegrab jpeg -o /mnt/usb/f.jpg
```

```bash
./aegrab jpeg -o /mnt/usb/f_small.jpg --scale 2 --quality 70
```

```bash
./aegrab jpeg --from /mnt/usb/old.nv21 -o /mnt/usb/old.jpg
```

```bash
curl -o f.jpg "http://192.168.1.138:8898/api/jpeg?quality=85"
```

第三条把以前用 `aegrab yuv` 存下的 NV21 文件转成 JPEG，不碰设备（`--size WxH` 指定尺寸，默认 1920x1080）。

### 10.1 编码方式

| 项目 | 做法 |
|---|---|
| 输入 | NV21 本身就是 YCbCr 4:2:0，正好是 JPEG 最常用的格式。Y 平面原样交给编码器（`jpeg_write_raw_data`，宽度是 8 的倍数时连复制都不做），色度只把交错的 V/U 拆成两个平面（JPEG 的 Cb = U，Cr = V）。**没有 RGB 转换，也没有色度重采样** |
| 格式 | 基线 JPEG，JFIF，YCbCr 4:2:0（Y 2×2，Cb、Cr 1×1），8 bit。不带 EXIF |
| 量化 | IJG 标准量化表按 `quality` 缩放（与 cjpeg、大多数相机软件相同），默认 80 |
| DCT / Huffman | 整数 DCT（`JDCT_ISLOW`），标准 Huffman 表，一遍完成（不做 Huffman 优化，省一遍扫描）。DCT、量化和 Huffman 编码都走 libjpeg-turbo 的 Neon 代码 |
| `scale=2` | Y 和色度都按 2×2 求平均后再编码，1080p 输出 960×540。要求宽高是 4 的倍数 |
| 边缘 | 宽高不是 16 的倍数时（1080 行不是），编码器需要的补齐行重复最后一行，补齐列重复最后一列 |
| 输出尺寸 | 宽高为 16～8192 的偶数 |

### 10.2 电平范围（`--range` / `range=`）

JFIF 规定 YCbCr 是全范围（0～255）。VPSS 输出的是全范围还是视频电平（Y 16～235、C 16～240），取决于 robcat 设的 CSC（robcat 里有 `HI_MPI_VI_SetCSCAttr`）。**2026-12-19 设备实测是全范围**：几帧的 `y=` 分别为 0..240、6..255、13..255、23..255，低于 16、高于 235 的值都有。所以用默认的 `full` 即可，`limited` 只在 robcat 改了 CSC 时才需要。

- 默认 `full`：样本原样写进 JPEG，一个字节都不改。
- `limited`：先按 `Y' = (Y − 16) × 255 / 219`、`C' = (C − 128) × 255 / 224 + 128` 展开（查表，超出范围的截断），再编码。

判断方法：`OK` 行和 `X-Jpeg-Meta` 里的 `y=最小..最大` 是这一帧亮度的范围。拍一个既有深暗处又有高光的画面，如果 `y=` 的下限低于 16 或上限高于 235，就是全范围，用默认值；如果始终落在 16～235 以内，而且 JPEG 看起来发灰、对比度低，就是视频电平，用 `range=limited`。第 2 节的 ffmpeg 命令（`-pix_fmt nv21`）按视频电平解释 NV21；如果那样转出来的 PNG 看着对，而默认的 JPEG 更灰，也说明是视频电平。

### 10.3 取队列里已有的最新帧（`--max-age-ms` / `max_age_ms`）

默认行为与 yuv 相同：只要请求之后的新帧（第 3 节），所以要等到下一帧出来。25 fps 时等 0～40 ms，慢快门下最长要等一整帧（约 2 s）。

给了 `max_age_ms`（且 `skip` 为 0）时：

1. 先用不等待的方式（超时 0）把通道队列取空，只留下最新的一帧，其余的立即释放（计入 `skipped`）。中途取到一帧比请求时刻还新，就停止往下取，直接用它。
2. 留下的那帧如果比请求时刻早不超过 `max_age_ms`，就用它：不用等，`X-Frame-Queued: 1`，`OK` 行多一项 `queued=1`。
3. 否则把它也释放，照常等新帧（与不给 `max_age_ms` 时相同）。队列是空的时候也一样。

适合轮询预览：25 fps 时用 `max_age_ms=200` 就行；慢快门下可以用一帧的长度（例如 `max_age_ms=2500`），每次请求就不必再等一整帧。只想要“按下之后”的那一帧时（例如刚改过曝光），不要用这个参数，或者用 `skip`（`skip` 大于 0 时这个参数不起作用）。

`HI_MPI_VPSS_GetChnFrame` 的超时 0 表示不等待，这是 SDK 的约定，在这台设备上还没验证；如果设备上它实际是阻塞的，表现就是 `queued` 一直为 0，结果和不给参数时一样，不会出错。

### 10.4 轮询

aegrab serve 一次只处理一个请求，每个请求独立抓一帧，所以“轮询”就是反复请求 `/api/jpeg`。**请串行轮询**：上一张返回之后再发下一个请求。用 `setInterval` 按固定间隔发请求，一旦单次耗时超过间隔，请求就会在监听队列里越堆越多（最多 8 个），延迟越来越大。

浏览器里（`Access-Control-Allow-Origin: *` 已经带上，页面放在哪里都行）：

```html
<img id="v">
<script>
const v = document.getElementById("v");
const url = "http://192.168.1.138:8898/api/jpeg?scale=2&max_age_ms=200";
function next() { v.src = url + "&t=" + Date.now(); }
v.onload = () => setTimeout(next, 500);    // 上一张显示出来后再等 0.5 s
v.onerror = () => setTimeout(next, 3000);  // 出错（例如正在抓 raw、超时）时慢一点重试
next();
</script>
```

命令行：

```bash
while true; do curl -s -o latest.jpg "http://192.168.1.138:8898/api/jpeg?scale=2&max_age_ms=200"; sleep 1; done
```

每次请求的开销：

| 部分 | 说明 |
|---|---|
| 等帧 | 0～40 ms（25 fps）；用了 `max_age_ms` 且队列里有帧时为 0。只占时间，不占 CPU |
| 复制 | 从 MMZ 读 3.1 MB。`HI_MPI_SYS_Mmap` 的映射不经缓存（第 5 节），**实测 41～44 ms**，占 CPU。`scale=2` 也要读完整的一帧 |
| 编码 | 占 CPU，1080p q=80 **实测 74～82 ms**，细节和噪点多时约 105 ms。`scale=2` 只有约 1/4 的像素 |
| 发送 | 1080p q=80 实测一般 160～190 KB，噪点多的画面可到约 0.8 MB；`scale=2` 约其 1/4 |
| 抢帧 | 每次请求都会把通道 3 队列里的旧帧取走丢掉（第 4 节）。如果 robcat 也从这个通道取帧（例如人脸检测），轮询期间它会少拿到这些帧。1.0.0 实测队列是满的（8 帧），说明当时没有别的程序在取，但轮询时仍建议确认人脸检测、抓拍功能正常 |
| 与 raw / dng | 请求按顺序处理：轮询期间的 raw 请求最多多等一次 jpeg 请求；正在抓 raw（慢快门下 4～6 s）时，jpeg 请求排在后面 |

按实测，一次 1080p 请求约占 120 ms CPU（复制 + 编码），墙钟时间约 130～170 ms。每秒 1 张约占一个核的 12%，每秒 2 张约 25%。建议：完整 1080p 每秒 1～2 张；要更快就用 `scale=2`，再加 `max_age_ms=200` 省掉等帧。编码会和 robcat、aetuner 抢 CPU，可以把 aegrab 的优先级调低：

```bash
nice -n 10 ./aegrab serve -p 8898 --log /mnt/ram/aegrab.log &
```

### 10.5 性能（1080p 已上机，`scale=2` / `max_age_ms` 待测）

2026-12-19 设备实测（`aegrab serve`，`/api/jpeg` 默认参数，7 次请求）：

| 项目 | 实测 |
|---|---|
| `copy_ms` | 41～44 |
| `enc_ms` | 74～82；细节和噪点多的一帧 105 |
| `wait_ms`（等帧 + 复制） | 57～93；有一次 208（同一帧 790 KB、`y=0..240`，画面突变，可能当时帧间隔变长） |
| 文件大小 | 157～188 KB；噪点多的一帧 790 KB |
| `skipped` | 8～9：每次请求时队列都是满的，没有别的程序在取通道 3 |

`scale=2` 和 `max_age_ms` 还没有设备数据。按像素数估计，`scale=2` 编码约 20 ms，复制仍是约 42 ms；加 `max_age_ms=200` 后 `wait_ms` 应只剩复制时间。测量方法：

```bash
./aegrab jpeg -o /mnt/ram/t.jpg
```

```bash
./aegrab jpeg -o /mnt/ram/t2.jpg --scale 2
```

```bash
./aegrab yuv -o /mnt/ram/t.nv21 -v
```

前两条的 `OK` 行给出 `copy_ms` 和 `enc_ms`，第三条的 `-v` 日志也打印复制时间（`yuv: ... copy N ms`）。另外请核对：

1. JPEG 的画面、颜色与视频一致；按 10.2 节看 `y=` 判断电平范围。
2. `aegrab serve` 用 10.4 节的脚本每秒轮询一次、持续几分钟：`top` 里 aegrab 的 CPU 占用；实时画面不卡；对比前后的 `/proc/umap/venc`、`/proc/umap/vpss`，VENC 不丢帧；人脸检测、抓拍照常工作。
3. `max_age_ms=200` 时 `X-Frame-Queued` 应为 1，`X-Frame-Wait-Ms` 只剩复制时间。

### 10.6 测试

- 单元测试（`make test` / `make native-test`）：编码 5 种尺寸（含宽高不是 8 / 16 倍数的 70×38、18×16），用 libjpeg 解码回 YCbCr，检查 JFIF 头、4:2:0 采样、Y / Cb / Cr 与输入一致（Cb = U，Cr = V，PSNR 门限 38 / 30 dB）；默认参数和 `y=` 统计；质量越低文件越小；`scale=2` 等于 2×2 平均；`range=limited` 把 16 / 235 映射到 0 / 255、色度 128 不变；8 种非法输入（质量、缩放、范围、长度、raw 帧、奇数宽、过小、`scale=2` 时宽不是 4 的倍数）都拒绝且不分配内存；`grab_yuv` 加 `grab_jpeg_encode` 的整个流程。`max_age_ms`：取 3 帧旧帧里最新的一帧且不等新帧、太旧时释放后等新帧、队列为空、`skip` 为 1 时不起作用、取到坏帧或 GetChnFrame 出错，每种情况每一帧都被释放。`/api/jpeg`：响应头（`image/jpeg`、`inline`、`X-Jpeg-Meta`、`X-Frame-Queued`、`X-Frame-Copy-Ms`、`X-Frame-Encode-Ms`）、解码后与 yuv 帧一致、POST 表单 `quality=50&scale=2&range=limited`、`max_age_ms`、`/api/yuv?max_age_ms`、10 种非法参数 400 且不碰设备、超时 504、serve 的默认值、`/api/status`、`GET /`。ASan / UBSan 下全部通过，没有泄漏。
- qemu 集成测试（第 5d 节）：ARM 版 `aegrab jpeg --from` 的 `OK` 行、JPEG 标记（SOI / JFIF / SOF0 尺寸和 4:2:0 / EOI）；有 Pillow 时解码比对亮度（PSNR > 35 dB）和 Cr；`--scale 2 --quality 50 --range limited` 输出 160×120 且更小；尺寸不对、文件不存在、`scale=2` 时宽不是 4 的倍数退出 1；9 种非法参数退出 2；没有 `/dev/vpss` 时 `aegrab jpeg` 退出 2 且不写文件。
- 真实取帧与 yuv 相同，只能在设备上验证（10.5 节）。

### 10.7 许可证

libjpeg-turbo 的许可证是 IJG 许可证加 BSD 3 条款许可证，全文在 `licenses/libjpeg-turbo/`（`LICENSE.md`、`README.ijg`）。按 IJG 许可证的要求注明：bin/aegrab 部分基于 Independent JPEG Group 的工作（This software is based in part on the work of the Independent JPEG Group）。
