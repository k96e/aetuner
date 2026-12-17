# ROBCAT_MEDIA.md：robcat 的对外媒体接口

分析对象：`/app/bin/robcat`，固件 v3.6.8NF，4.2 MB，非 PIC 的 EXEC，stripped（只有 `.dynsym`）。设备为 Hi3516AV200 + IMX385（2MP）。

和 `ROBCAT_ANALYSIS.md`（讲的是曝光参数何时被改写）不同，本文只关心 robcat **对外提供视频 / 音频 / 图片的接口**，以及每个接口的编码细节。

定位方法：`.rodata` 字符串 + NEEDED 依赖 + 现场工具（`tools/onvif.py`、`onsite/common.sh` 的 554 健康检查）交叉印证。字符串原文见 `re/evidence/robcat_media_strings.txt`（按接口分段，带文件内地址）。所有结论都标了证据地址，没证据的地方写“未解出”。

## 0. 总览

robcat 一个进程里塞了四套对外媒体通道，全部静态/动态链接进同一个二进制：

| # | 接口 | 传输 | 对谁 | 用途 | 证据 |
|---|---|---|---|---|---|
| 1 | **RTSP 服务器** | TCP 554 + RTP/UDP | 局域网任意客户端（VLC 等） | 实时音视频拉流 | `nvt/easy_rtsp/libRtspAccess` 全套 `RTSP_*`、SDP、`rtsp://%s:%hu/%s` |
| 2 | **ONVIF (gSOAP)** | HTTP 8080 | NVR / ONVIF 客户端 | 设备发现、取流 URI、编码配置、PTZ、事件 | `http://%s:%hu/onvif/device_service`、大量 `__trt__`/`__tds__`/`__tptz__` |
| 3 | **云端 SDK（Ulucu / “anyan”）** | 厂商私有（`libulk_net`、`libsdk_video`） | 青柚/Ulucu 云平台和手机 App | 远程直播、TF 卡回放、报警/抓图/人脸上传 | `Ulu_SDK_*`、`anyan_*`、`xplat/anyan/` |
| 4 | **LAN 私有命令通道（EIPC / MCTP）** | TCP + UDP 广播 | 同网段的厂商 App | 取流、回放、OSD/码率/分辨率设置、格式化 TF 卡 | `EIPC_CMD_REQ_*`、`MCTP/1.0`、`do_broadcast_cmd` |

另有抓图（JPEG）通过 HTTP 直传第三方对象存储（upyun / 腾讯云），见 §6。

thttpd（`/app/bin/thttpd`，`app_start.sh` 启动）只服务 `/app/web` 静态网页，**不**是媒体接口；RTSP 和 ONVIF 都由 robcat 自己监听。

视频规格（robcat 内置默认值，`.data` 0x429020，见 §1.5；`fw.ini` 可覆盖）：

- **主码流 main（VENC chn 0）**：1920×1080，**H.265**，VBR，15 fps，GOP 45，512 kbps。
- **子码流 sub（VENC chn 1）**：640×480，**H.265**，VBR，15 fps，GOP 45，300 kbps。
- chn 2：320×240，H.265，7 fps，128 kbps，给人脸/智能分析用，RTSP 只开放 2 路（`.data` 0x432a78 = 2）。
- 实际出流只支持 H.264 和 H.265（§1.5）。**RTSP 不带音频**（SDP 里没有 `m=audio`）。
- 注意：ONVIF 视频源默认值 `0x3dd380 "1280;720;"` 只是 ONVIF 层的占位，不是编码器分辨率。

---

## 1. RTSP 服务器（接口 #1，最常用）

来源是一套第三方/自研库，源码路径字符串写死为 `nvt/easy_rtsp/libRtspAccess/rs_rtsp.c`、`rs_rtp.c`（`0x3e1504`、`0x3e0ccc`）。服务器线程 `RTSP_SvrThrFxn`（`0x3e0ef8`）。

### 1.1 监听端口和 URL

- 端口由 `RTSP_SetServerPort`（`0x3e0fc0`）设置，默认 **554**（`onsite/common.sh:38` 的健康检查 `netstat … :554`、`ONSITE_TEST.md` 的 `rtsp://admin:Ulucu888@192.168.1.138:554/0`、`tools/onvif.py` 返回的 URI 都印证了这一点）。
- URL 模板（ONVIF `get_rtsp_uri` 生成）：`rtsp://%s:%hu/%s`（`0x3dc668`）。
- RTSP 服务端自己解析的路径有两套：
  - **简写**：URL 分类函数（代码 0x2d17e4）用 `strstr` 判断：含 `/main/` → 通道 0，含 `/sub/` → 通道 1，否则返回 −1 交给后面的数字/`ch01/` 解析。现场常用的 `…:554/0`（主）、`…/1`（子）走数字解析，由 `RTSP_GetChannel` 得到通道号。**URL 只决定选哪一路，不决定编码**（§1.5）。
  - **长写（QuickTime 风格）**：`mpeg4/ch01/main/av_stream`、`mpeg4/ch01/sub/av_stream`（`0x3e1978`/`0x3e1a80`），`Content-Base: rtsp://%s/mpeg4/ch01/main/av_stream/`（`0x3e1efc`）。
- 轨道：视频 `trackID=0`（`0x3e1bdc`）。SETUP 解析代码认识 `track1`/`track2` 和 `RTP_STREAM_AUDIO`（`0x3e1fe4`、`0x3e2128`），但 DESCRIBE 从不输出音频媒体行（全文件没有 `m=audio` 字符串），所以客户端拿不到音频轨。

### 1.2 RTSP 方法与会话

事件处理器一一对应 RTSP 方法：

| 方法 | 处理函数 | 地址 |
|---|---|---|
| OPTIONS | `RTSP_EventHandleOptions` | `0x3e0f08` |
| DESCRIBE | `RTSP_EventHandleDescribe` | `0x3e0e98` |
| SETUP | （在 `RTSP_EventHandlePlay`/SETUP 分支） | — |
| PLAY | `=======RTSP_EventHandlePlay========`（`0x3e2300`） | — |
| PAUSE | `RTSP_EventHandlePause` | `0x3e0ee0` |
| TEARDOWN | `RTSP_EventHandleTeardown` | `0x3e0ec4` |
| 心跳 | `RTSP_EventHandleHeartbeat` | `0x3e0e7c` |
| 未知 | `RTSP_EventHandleUnknown` | `0x3e0f20` |

OPTIONS 回的能力集：`Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN, SET_PARAMETER`（`0x3e1614`）。服务器标识 `Server: Rtsp Server`（`0x3e11f4`），还有一行带分辨率的 `Server: Rtsp Server %d*%d*%d*%d`（`0x3e1774`）。

会话超时：`Session: %s;timeout=120`（UDP，`0x3e21fc`）/ `timeout=60`（TCP，`0x3e226c`）。

### 1.3 鉴权

Digest 鉴权，realm 写死 **`Surveillance Server`**：
`WWW-Authenticate: Digest realm="Surveillance Server",nonce="%s"`（`0x3e1798`）。
错误提示 `You input password is error`（`0x3e17dc`）、`Can't find you input name in db`（`0x3e17fc`）。也存在 `no AUTHORIZATION`（`0x3e1414`）分支——即可配置为**不鉴权**，这与现场 URL 里直接带 `admin:Ulucu888` 一致（既支持匿名也支持 Digest）。

> 安全提示：realm 固定、口令是出厂默认（`Ulucu888`），且 554 默认对 `0.0.0.0` 监听。任何能连到设备网段的人都能拉流。这属于设备本身的暴露面，aetuner 不触碰。

### 1.4 SDP / 编码细节（核心）

DESCRIBE 返回 `Content-Type: application/sdp`（`0x3e1710`/`0x3e1fa4`）。SDP 会话头：

```
o=StreamingServer 3331435948 1116907222000 IN IP4 %s      (0x3e1b34)
s=h264.mp4                                                  (0x3e1b6c)
c=IN IP4 0.0.0.0                                            (0x3e1b7c)
t=0 0
a=control:*
a=range:npt=0-
```

DESCRIBE（代码 0x2d2e64 起）按通道的 `VideoConfig[chn].iEncoding`（`0x3e1b90 "VideoConfig[%d].iEncoding = %d"`）选媒体行。通道号 > 2 或 iEncoding > 4 时直接走 H.264 分支；否则经 `.rodata` 0x3f0f38 的映射表 `{2,1,0,12,2}` 进跳转表（0x2d30bc）。iEncoding 的取值和各分支输出：

| iEncoding | 编码 | 分支 | SDP 媒体段 | 字符串地址 |
|---|---|---|---|---|
| 2 | **H.264** | 0x2d2ea0 | `m=video 0 RTP/AVP 96`、`a=control:trackID=0`、`a=rtpmap:96 H264/90000`、`a=fmtp:96 packetization-mode=1; sprop-parameter-sets=<SPS>,<PPS>` | `0x3e1bb8`/`0x3e1bf4`/`0x3e1c10` |
| 3 | **H.265** | 0x2d3568 | `m=video 0 RTP/AVP 96`、`a=control:trackID=0`、`a=rtpmap:96 H265/90000`、`a=Media_header:MEDIAINFO=494D4B48…0500…`；**没有 fmtp，也没有 sprop-vps/sps/pps**，VPS/SPS/PPS 只能从码流里的 IDR 前取 | `0x3e1ca4`/`0x3e1e1c` |
| 0、4 | MJPEG | 0x2d35d4 | `m=video 0 RTP/AVP 26`、`a=rtpmap:26 JPEG/90000`、`Media_header …0400…` | `0x3e1cd4`/`0x3e1cec` |
| 1 | MPEG-4 | 0x2d3640 | `m=video 0 RTP/AVP 99`、`b=AS:1024`、`a=rtpmap:99 MP4V-ES/90000`、`a=fmtp:99 profile-level-id=1`、`a=videoinfo:…`、`a=ptime:20` | `0x3e1d08`…`0x3e1d84` |

MJPEG 和 MPEG-4 分支在 SDP 层存在，但 robcat 的取流线程只接受 H.264/H.265（§1.5），实际不会走到。`a=ptime:20` 也只出现在 MPEG-4 分支，不是音频参数。

H.264 的 `sprop-parameter-sets` 由 `h264_get_sps_pps`（日志 `+++++ H264 SPS&PPS,sps len = %d,pps len = %d`，`0x3ae108`）取出 SPS/PPS，再 Base64 编码（`RTSP_Media_Para_SetBase64`、`MP4ToBase64`，`0x3e0d1c` 是标准 Base64 字母表），存在每路的 RTSP 状态里（0x73ddec0 + 396×chn，`RTSP_GetPropParam` 按 `"%s,%s"` 拼出）。

其他 SDP 行：`b=AS:2097`（`0x3e1bd0`）、`b=AS:5000`（`0x3e1c5c`）是固定的带宽提示，不反映实际码率。`a=Media_header:MEDIAINFO=494D4B48…`（"IMKH" 头）是海康私有行，第 13 字节 `05`/`04`/`01` 分别对应 H.265/MJPEG/H.264。

### 1.5 码流用什么编码：由软件配置决定，不由 URL 决定

结论：**URL 只选通道（main=chn 0、sub=chn 1），每个通道的编码是 VENC 通道自身的配置。** DESCRIBE 每次都去问正在运行的编码器，所以 SDP 一定和实际码流一致。

调用链：

```
RTSP DESCRIBE (0x2d2a00)
  └─ 0x2d618c  对 chn 0、1 循环：
       ├─ 0x1bd04  media_get_venc_param(chn)   读 分辨率/码率 等
       │     分辨率枚举 → 宽高（跳转表 0x2d6230）
       └─ 0x1d96c  media_get_vcodec(chn)
             HI_MPI_VENC_GetChnAttr(chn)，enType == 265 → 返回 2，否则 1
           返回 2 → iEncoding = 3 (H.265)；否则 iEncoding = 2 (H.264)
```

取流线程 `media_get_stream`（代码 0x1ab2c）同样只认这两种：`enType == 0x109 (265)` 标为 H.265，`== 96` 标为 H.264，其他打印 `unsupport video encoder type = [%d]` 并丢弃。

编码器类型在开机 `media_sys_init` 时确定（代码 0x1ce60–0x1d160）：

1. 从内置表 0x429020 取每路默认参数（36 字节一项，字段顺序 mode、stream、resolution、**encode**、cbr、gop、frate、brate、quality，由 `venc chn[%d] param:` 打印函数 0x1b304 的偏移确认）。
2. 如果 `fw.ini` 的 `venc_param_enable_<chn>` 打开，用 fw.ini 的整组参数覆盖（日志 `firmware_venc_param[%d] is enable`）。
3. 再读用户配置 `sysconfig.ini` 的 `venc_chn<chn>_encode`（代码 0x2f9070 → 模块 `media`，键 `video_venc_param:<chn>`），值为 1 或 2 时覆盖 encode；没配就打印 `config media params, but NOT config video codec param. using default firmware param`。这一步只取 encode 一个字段。
4. encode == 2 → VENC payload 265（H.265），否则 → 96（H.264）。结果写进 `/xparam/customized/robcat.log`：`chn[%d] venc encoder type is [%d]`，值是 96 或 265。

所以编码的优先级是：**sysconfig.ini > fw.ini > 内置表**。

#### 配置文件位置

两个文件都在 `/xparam`（独立的 flash 参数分区，刷 `/app` 不影响它）。仓库里没有这些文件的副本，下面的键名来自二进制里的字符串，取值要上机读。

**① 出厂参数 `/xparam/config/fw.ini`**（iniparser 格式，`[节]` + `键 = 值`）

- 开机在 main（代码 0x16170）里由 `pdt_loadfw`（`core/product_test.c`）加载，先校验 `SYS_FIRMWARE`、`param_version` / `param_compat_version`，对不上就不用。
- 视频相关在 `[video_param]` 节（字符串 `0x3e72e4`…`0x3e7f0c`）：

```ini
[video_param]
video_param_enable        = 1     ; 总开关，关掉时日志 "firmware_video_param is NOT enable"
video_stream_num          = 2
venc_param_enable_0       = 1     ; 每路开关，N = 0,1,2
venc_param_stream_0       =
venc_param_resolution_0   =       ; 枚举见下文
venc_param_frate_0        =
venc_param_gop_0          =
venc_param_brate_0        =       ; kbps
venc_param_cbr_0          =       ; 0 = VBR
venc_param_quality_0      =
venc_param_encode_0       =       ; 1 = H.264，2 = H.265
snap_param_venc_chn / snap_param_resolution / vi_param_* / vpss_param_* / videobuff_* ...
```

  同一个文件里还有 `[audio_normal_param]`、`[audio_sonic_param]`、`[network_param]`、`[extra_param]`、`[lens_param]`、`[sensors_param]`、`[ptz_param]`。
- `/mnt/ram/fw.ini` 只是临时副本：厂商工具通过 `REQ_FIRMWARE_PARAM` 读写时，robcat 先 `cp` 到 `/mnt/ram`，改完再 `dos2unix` 并拷回（`0x3b3e74`、`0x3b5c00`、`0x3b5c3c`）。

**② 用户配置 `/xparam/customized/sysconfig.ini`**（`parameters/system_config_ini.c`）

- App、云端、LAN 命令改的参数都落在这里，备份文件是 `/xparam/customized/.sysconfig.ini`。
- `/xparam/.sysconfig_base.ini` 是出厂底板：`sysconfig.ini` 不存在时，robcat 用 `cp` 从它复制一份。
- 另有 `/xparam/customized/sysruntime.ini`（备份 `.sysruntime.ini`）存运行状态。
- 编码参数在 `[media]` 节，键名由 `"%s:venc_chn%d_"` + 字段名拼成（代码 0x2f5fd8–0x2f61c0）：

```ini
[media]
venc_chn0_mode       =
venc_chn0_stream     =
venc_chn0_resolution =
venc_chn0_cbr        =
venc_chn0_gop        =
venc_chn0_frate      =
venc_chn0_brate      =
venc_chn0_quality    =
venc_chn0_encode     =   ; 1 = H.264，2 = H.265；venc_chn1_* 是子码流
```

- 老版本固件把这些参数存成二进制文件 `/xparam/customized/venc.0`…`venc.2`（每个 36 字节，就是上面的结构体）和 `venc.conf`。新固件启动时把它们导入 `sysconfig.ini`，然后删除（代码 0x2f9180–0x2f9300）。

**其他相关文件**

- `/app/config/nvt.config`：ONVIF 的配置文件（profile、用户等），由 `nvt/nvt.c` 初始化时加载（代码 0x2d6c54）。同一处把 RTSP 端口 554（`0x22a`）和 ONVIF HTTP 端口 8080（`0x1f90`）作为常量传入，所以这两个端口是写死在程序里的，不在配置文件里。
- `/app/config/fw.conf`：`app_start.sh` 用的 shell 变量（比如 `SW_WEB`），和编码无关。

上机查看：

```bash
sed -n '/^\[video_param\]/,/^\[/p' /xparam/config/fw.ini
grep -n "venc_chn" /xparam/customized/sysconfig.ini /xparam/.sysconfig_base.ini
grep "venc encoder type" /xparam/customized/robcat.log
```

内置默认表（`.data` 0x429020，没被 fw.ini 覆盖时生效）：

| chn | 用途 | resolution | encode | cbr | gop | fps | kbps | quality |
|---|---|---|---|---|---|---|---|---|
| 0 | main | 0 = 1920×1080 | **2 = H.265** | 0（VBR） | 45 | 15 | 512 | 60 |
| 1 | sub | 3 = 640×480 | **2 = H.265** | 0 | 45 | 15 | 300 | 60 |
| 2 | 智能分析 | 5 = 320×240 | 2 = H.265 | 0 | 21 | 7 | 128 | 60 |

分辨率枚举（跳转表 0x2d6230）：0=1920×1080，1=1280×960，2=1280×720，3=640×480，4=640×360，5=320×240，7=720×576，8=2304×1296，9=2560×1440。

运行中修改：App / 云端的 `set_vcodec` 命令调用 `media_set_vcodec(chn, type)`（`0x3c9110`），`media_set_venc_param` 发现 encode 变了会打印 `modify video encode. need reboot system`（`0x3bf860`）。也就是说**编码切换要重启 robcat 才生效**；码率、帧率、GOP 可以在线改。主、子码流各有自己的 encode 字段，理论上可以一路 H.264、一路 H.265。

怎么确认设备当前是什么编码（任选其一）：

- `grep "venc encoder type" /xparam/customized/robcat.log`：96 = H.264，265 = H.265。
- `cat /proc/umap/venc`，看各通道的 PayLoad 类型。
- 电脑上 `ffprobe rtsp://admin:Ulucu888@<ip>:554/0`（或 VLC 的“编解码器信息”）。

### 1.6 传输模式（RTP）

SETUP 的 `Transport:` 支持三种，`stream setup is_multicast=%d, rtp_protocol=%d`（`0x3df520`）：

| 模式 | 应答 Transport 行 | 地址 |
|---|---|---|
| **RTP/UDP 单播** | `Transport: RTP/AVP;unicast;client_port=%d-%d;source=%s;server_port=%d-%d;ssrc=%X` | `0x3e219c` |
| **RTP/TCP 交织** | `Transport: RTP/AVP/TCP;unicast;interleaved=%d-%d` | `0x3e2224`/`0x3e2288` |
| **多播** | `RTP_Multicast`（ONVIF 侧 `RTP-Multicast`） | `0x3c9f8c` |

RTP 发送在 `rs_rtp.c`：按编码分独立发送线程 `RTP TcpSendH264ThrFxn` / `…H265…` / `…Mpeg4…` / `…Jpeg…`（`0x3e0b94`…`0x3e0c44`），MJPEG 走 `RTP TcpSendMjpegPkt` 并需要 `RTP_GetJpegQTable`（`0x3e0aa0`）。UDP 用 `RTP_CreateUdpSender`（视频/音频各一，`0x3e25a0`）。RTCP：接收端报告 `rr`/`sdes`/`bye`（`0x3e12e8`…`0x3e135c`）。关键事件处理函数 `RtpProcess` / `H265RtpProcess2`（`0x3e08c4`/`0x3e08d0`）。

---

## 2. ONVIF（接口 #2）

基于 **gSOAP**（`SOAP-ENV:Envelope`、`http://www.w3.org/2003/05/soap-envelope` 等命名空间，`0x3c2bf0` 起）。

### 2.1 端点与端口

- 设备服务端点：`http://%s:%hu/onvif/device_service`（`0x3dc5dc`），服务子路径 `http://%s:%hu/onvif/%s`（`0x3dc5c4`）。
- 端口：**8080**，在 nvt 初始化（代码 0x2d6c40）里作为常量 `0x1f90` 传入；现场工具 `tools/onvif.py` 默认也用 8080。
- 设备类型/标识：`onvif://www.onvif.org/type/NetworkVideoTransmitter`（`0x3ddc54`）、`onvif://www.onvif.org/hardware/`、`/manufacturer/`。

### 2.2 鉴权

WS-Security UsernameToken，**PasswordDigest**（`0x3dd774` 的
`…username-token-profile-1.0#PasswordDigest`）。校验逻辑打印 `Username=%s`/`Nonce=%s`/`Password=%s`/`PasswordType=%s`/`wsu__Created=%s`（`0x3dd710`…），失败 `authentication failed! shoud = [%s]`（`0x3dd7d8`）。`tools/onvif.py` 里的 `sha1(nonce+created+pwd)` 就是对着它写的。

### 2.3 Media（trt）—— 取流与编码配置（最相关）

和媒体直接相关的 ONVIF 操作（`__trt__` / `get_*`）：

| 操作 | 作用 | 地址 |
|---|---|---|
| `__trt__GetProfiles` / `GetProfile` | 列出 profile（主/子码流） | `0x3e0234`/`0x3dfefc` |
| `__trt__GetStreamUri` → `get_rtsp_uri` | 返回 `rtsp://ip:554/…`，日志 `token=%s, multicast=%d, rtp_protocol=%d`（`0x3df4bc`） | `0x3dfa20`/`0x3dfeec` |
| `__trt__GetSnapshotUri` | 返回抓图 HTTP URI | `0x3dfa54` |
| `GetVideoEncoderConfiguration` / `get_videoencoder_config` | H.264/H.265 配置：`govlength;profile`（`0x3dc080`：`baseline=0,main=1,extended=2,high=3`）、编码类型 `JPEG=0,MPEG4=1,H264=2`（`0x3dbf98`） | `0x3df480`/`0x3dff10` |
| `get_vsconfig_options` / `get_videosource_config` | 视频源，默认 `vsource_1 "1280;720;"` | `0x3dfe78`/`0x3e026c` |
| `GetSupportedH264Profiles` | `tt:SupportedH264Profiles` | `0x3d4944` |
| 音频 | `get_audioencoder_config`：`G711-0, G726-1, AAc-3`（`0x3dc160`） | `0x3e0284` |

设置编码参数的日志（证明可写）：`@@@ set video encoder quality=%f, frate=%d, EncodingInterval=%d, brate=%d`（`0x3df960`）、`@@@ set video gop=%d`、`@@@ set video w=%d,h=%d`。写进来后由 `media_set_venc_param` 落到海思 VENC（见 §4）。

RTSP 传输能力通过 ONVIF 暴露：`RTP_Unicast`/`RTP_Multicast`/`RTP_TCP`/`RTP_RTSP_TCP`（`0x3ce00c`…）、`MaximumRTSPURILength`、`RTSPStreaming`。

### 2.4 PTZ / Imaging / Events（基本是桩）

- **PTZ**（`__tptz__`）：`ContinuousMove`/`AbsoluteMove`/`RelativeMove`/`Stop`/`GetNodes` 等都在，但日志里全是 `@@@@@@@[todo]`（`0x3e040c` 等），且明写 `Face Camera Not Suppot Zoom with ONVIF`（`0x3e0688`）——这是定焦人脸机，PTZ 不实现实际动作。
- **Imaging**（`__timg__`）：`Move`/`Stop`/`focus far`/`focus near`（`0x3dda08`）标 `[onvif todo]`——空壳，这与 `IRCUT.md:80` “ONVIF `IrCutFilter` 是空壳”一致。
- **Events**（tev）：有实现，暴露 **MotionAlarm** 主题（`0x3de131` 的 `<tns1:VideoSource>…<MotionAlarm>`），支持 `CreatePullPointSubscription`、`PullMessages`。
- **Analytics**（`__tan__`）：规则接口存在，多为 `not support`。

---

## 3. 云端 SDK：Ulucu / “anyan”（接口 #3）

NEEDED 库：`libsdk_video.so.1.9`、`libulk_net.so`、`libulk_voicelink.so`、`libfaad.so.2`（AAC 解码）。源码路径 `xplat/anyan/anyan.c`、`json_anyan_helper.c`、`voicelink.c`、`sonic_helper.c`。这是设备连公有云/手机 App 的主通道，走厂商私有协议，不对外开放端口（设备主动外连）。

### 3.1 实时直播

- `Ulu_SDK_Stream_Event_Report`（`0x32f5`，dynsym）把视频/音频帧推到云：`Video Ulu_SDK_Stream_Event_Report fail`（`0x3b642c`）、`Audio …`（`0x3b64a8`）。
- 用户订阅：`open usr [%d] STREAM_REQ_MAIN video` / `STREAM_REQ_MINOR`（`0x3b66d0`/`0x3b66a8`），即云端也能选主/子码流。
- 支持的帧编码由 `unsupport video frame encode [%d]`（`0x3b6408`）、`unsupport resolution [%d]`（`0x3b63d4`）把关。

### 3.2 回放（TF 卡）

- `do_record_playback` / `play_history_stream` / `send_history_stream`（`0x3b3d50`…）。
- `Ulu_SDK_History_Frame_Send`（`0x3b403c`）、`Ulu_SDK_History_List_Send`（`0x3b694c`）。
- 从 btfs（私有文件系统）读：`play_history_stream_btfs`、`ctrl_history_stream_btfs`（`0x3b6da0`/`0x3b6268`）。

### 3.3 报警 / 抓图 / 人脸上传

- `Ulu_SDK_Alarm_Upload_V3` / `_Ex`（`0x3b6c64`/`0x3b6c90`）、`Ulu_SDK_Screen_Shot_Upload`（`0x3b6cd4`）。
- 人脸/人体：`hd_face_detect_alarm_report_face` / `_body`（`0x3b7720`/`0x3b7778`），上传人脸图 + 背景图，带 `cloud_storage_path` / `cloud_storage_type`。
- 还有 `device_alarm_report`（MTSend，`0x3b7c08`）。

### 3.4 双向语音

`libulk_voicelink` + FAAD：`voicelink.c` 把采样率在 **8000**（对讲）和 **44100**（`0x3b72e8`）之间切；云端下行 AAC 由 `anyan_Audio_AAC_CallBack`→`aac_decoder2PCM`/`aac_decoder2G711a` 解码后送 AO 播放（见 §5）。

---

## 4. 海思 VENC 编码管线（支撑 #1/#3/#4）

平台层 `media/platform/HI3519V101/`（注意：源码树名是 HI3519V101，但设备实际是 Hi3516AV200，SDK 复用）。

- 取流：`media_get_stream` ← `HI_MPI_VENC_GetStream`（`0x3af51c`），超时/查询 `HI_MPI_VENC_Query`。
- 配参：`media_set_venc_param` / `check_venc_param`，打印每路：`stream=%d`、`resolution=%d`、`cbr=%d`、`gop=%d`、`frate`、`brate`、`encode`（`0x3af68c` 起）。
- 码率控制三选一，日志区分 **VBR / CBR / FIXQP**：`>>>[VBR]chn:%d,frate:%d,gop:%d,brate:%d`（`0x3af88c`）、`>>>[CBR]…`（`0x3af908`，另有带 `srcfps/stattime` 的 `0x3af960`）、`>>>[FIXQP]…`（`0x3af934`）。底层 `HI_MPI_VENC_SetRcParam`/`SetChnAttr`。
- 关键帧：`HI_MPI_VENC_RequestIDR`（`0x3afbd4`）——有客户端 SETUP/PLAY 时按需请求 IDR。
- 通路绑定：VI→VPSS→VENC（`VI_BindVpss`、`VENC_BindVpss`，`0x3b35c0`/`0x3b2638`）。VENC 通道由 `VIDEO_INIT_ViVenc` 建立，`Channel 2 no VENC with PERSONCNT or SW_SMARTFACE`（`0x3b30a8`）说明第 3 路（chn 2）是给人脸/智能分析用的，不是对外码流。
- OSD：`osd.c` 用 `HI_MPI_RGN_AttachToChn` 叠加时间/通道名/设备信息到各 VENC 通道。

JPEG 抓图：`media_snap`（`0x3b04a8`）→ `VENC_SnapProcess`/`VENC_SnapStart`，独立的 JPEG 编码通道，`HI_MPI_VENC_GetFd` + select 等一帧，`invalid jpeg format` 把关（`0x3b2ed0`）。

---

## 5. 音频编解码（支撑 #3/#4）

`media/platform/HI3519V101/audio.c` + `media/voice/`。

- 采集编码：`AUDIO_StartAi` → `AUDIO_StartAenc`（`HI_MPI_AENC_*`）。payload 支持 **G.711A / G.711U / AAC**（`OpenG711AEncoder`/`EncodeG711AFrm` 等，`libfaad` 提供 AAC）。`invalid aenc payload type:%d`（`0x3aead0`）、`%s: not support enSample:%d`（`0x3ae774`）。
- 下行播放（对讲）：`AUDIO_StartAdec`（`HI_MPI_ADEC_SendStream`）→ `AUDIO_StartAo`。
- 采样率：`media_audio_set_samplerate`，对讲 8000、AAC 媒体 44100。
- RTSP 不输出音频（SDP 没有 `m=audio`，见 §1.1）。音频只走云端 SDK 和 LAN 私有通道。

---

## 6. 抓图直传第三方对象存储（接口附带）

人脸/报警抓到的 JPEG 除了走云 SDK，还能直接 HTTP PUT 到对象存储：

- **upyun（又拍云）**：`Host: v2.api.upyun.com`（`0x3bbd80`）、`x-upyun-file-type`，日志 `upload to [http://%s/%s] success with >>>>> upyun <<<<<`（`0x3bb840`）。
- **腾讯云**：`… success with >>>>> tencent <<<<<`（`0x3bb9c4`）。
- 目标路径从云端下发的 `cloud_storage_path` / `upload_start_time` 等字段取。

这条是设备**外连**上传，不监听端口。

---

## 7. LAN 私有命令通道（接口 #4）

同网段厂商 App 用的二进制命令协议，和 RTSP/ONVIF 并行：

- 协议标记 `MCTP/1.0`（`0x3e1018`），命令前缀 `CMD:`，解析 `%31s %255s %31s`。
- UDP 广播发现：`do_broadcast_cmd`、`bind broadcast socket`（`0x3b5974`），`recvlen=%d, peer ip:%s, peer port:%u`（`0x3b5a10`）。
- 媒体相关命令（`EIPC_CMD_REQ_*`）：
  - `EIPC_CMD_REQ_AVSTREAM`（`0x3b49d0`）—— 取音视频流。
  - `EIPC_CMD_REQ_RECORD_PLAYBACK` / `RECORD_BITMAP`（`0x3b4a04`/`0x3b49e8`）—— 回放与录像位图。
  - `EIPC_CMD_REQ_FORMAT_TFCARD`（`0x3b4ac0`）。
  - `EIPC_CMD_REQ_GET/SET_OSDINFO`（`0x3b4d14`/`0x3b4d30`）。
- JSON 风格的设置/查询 ack：`set_stream_resolution_ack`、`get_bitrate_ack`、`set_audio_coding_ack`、`get_record_mode_ack`、`set_uploadtype_ack`（`0x3b85d4`…`0x3b964c`）—— 分辨率、码率、GOP、音频编码、录像模式、上传目标全可在线改，最终都落到 §4 的 `media_set_venc_param`。

---

## 8. 对 aetuner 的影响

本文档的接口**都不改曝光/增益/路线**，所以和 aetuner 的轮询重写逻辑没有直接冲突，但有两点要记住：

1. **取流健康是现场测试的底线**。`onsite/common.sh` 把“554 在监听”“robcat PID 不变”“ISP IntCnt 增长”作为每一步的 abort 条件，就是因为 aetuner 的任何误操作如果让 robcat 崩溃，首先表现为 RTSP 断流。调参时务必全程用 VLC 开着 `rtsp://…:554/0` 盯画面。
2. **ONVIF/云端改编码参数不碰 AE**。§2.3 和 §7 改的是分辨率/码率/GOP（VENC 域），不经过 `SetExposureAttr`/`SetAERouteAttrEx`，不会触发 `ROBCAT_ANALYSIS.md` 里的那些改回。唯一的交集是日夜切换（`SET_IR_SWITCH`）会连带跑 `Sony385_SetDayParam`，那条链在 `ROBCAT_ANALYSIS.md §2` 已覆盖。

## 9. 没解出 / 待现场确认

- RTSP 554、ONVIF 8080 已在 nvt 初始化代码里找到常量（§1.5“其他相关文件”），`.data` 0x432a00 的 RTSP 端口默认值也是 554。
- 内置默认（主 1080p H.265、子 640×480 H.265）已从 `.data` 读出（§1.5），但设备上的 `fw.ini` / 配置可能覆盖它们。当前设备的实际编码要看 `robcat.log` 的 `venc encoder type`、`/proc/umap/venc` 或 `ffprobe`。
- `video_stream_num`（`0x3e7488 "video_param:video_stream_num"`）的默认值、以及第 3 路（chn 2，智能分析）是否对外可见，需上机读 `fw.ini` / `netstat` 确认。
- 云 SDK（Ulucu/anyan）的私有协议报文格式未逆向，只到接口函数级别。
