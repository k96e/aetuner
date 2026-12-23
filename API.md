# aetuner HTTP API 参考（1.6.2）

本文档面向调用 aetuner 接口的人：网页、脚本，或在设备上直接操作的人。内容按 `src/aetuner.c`、`src/http.c`、`src/config.c` 的实现整理。下面的返回示例按 mock 后端（`aetuner-mock`）的实际输出整理，`backend`、`io` 等字段换成了真机上的值；数值与真机不同，字段结构相同。

设计背景、工作流程和已知限制见 [README.md](README.md)。配置文件的逐项注释见 `conf/aetuner.conf`。

---

## 1. 连接方式

| 方式 | 地址 | 说明 |
|---|---|---|
| TCP | `http://<设备IP>:8899/` | 端口和监听地址由 `http_port`、`http_bind` 决定，默认 `0.0.0.0:8899`。`http_port=0` 关闭 TCP |
| 本机控制套接字 | `ctl_socket`，默认 `/mnt/ram/aetuner.sock` | AF_UNIX 套接字，lo 没启用也能用。`ctl_socket` 为空则不监听 |

在设备上推荐用自带的客户端，不需要 curl 或 wget：

```sh
/app/bin/aetuner --http GET /api/status
/app/bin/aetuner --http POST /api/config 'exp_max_us=40000&persist=0'
```

`--http 方法 路径 [表单体]` 依次尝试：控制套接字 → `http_bind` → 已启用的非回环网卡地址 → 127.0.0.1（lo 启用时），每个连接超时 2 秒。它从配置文件（`-c`，默认 `/app/config/aetuner.conf`）读取 `ctl_socket`、`http_port`、`http_token`，并自动带上 token。退出码：0 = 2xx，1 = 其他状态码，2 = 连不上。

### 服务器特性

- HTTP/1.0，每个请求处理完就关闭连接（`Connection: close`），不支持 keep-alive。
- 单线程，最多同时 8 个连接；单个请求（头加体）不超过 16 KB，否则返回 413；5 秒内没收完整个请求就断开。
- 所有响应都带 `Access-Control-Allow-Origin: *`、`Access-Control-Allow-Headers: X-Token, Content-Type`、`Cache-Control: no-store`。`OPTIONS` 请求一律返回 200、空体，可以通过浏览器的跨域预检。
- `/api/*` 返回 `application/json`；`GET /` 返回内置网页（`text/html`）。

---

## 2. 请求格式

- **参数**可以放在查询串（`?a=1&b=2`）里，也可以放在 `application/x-www-form-urlencoded` 请求体里，两处的参数合并处理（查询串在前）。值按 URL 编码解码，`+` 解成空格。一个请求最多 48 个参数。
- **不支持 JSON 请求体**。请求体里只要出现 `{`，整个体都不解析；这时 `POST /api/config` 会返回 400 `no configuration keys given`。
- **方法**：服务器只区分 `POST` 和非 `POST`。下文写作 `GET` 的只读接口，用其他方法请求也按 GET 处理；明确要求方法的接口用错方法时返回 405。
- 数字可以写十进制或 `0x` 开头的十六进制（例如 `hcg_i2c_addr=0x1a`）。

---

## 3. 鉴权

`http_token` 为空（默认）时不鉴权。

设置了 `http_token` 后，所有 `/api/*` 请求必须带上 token，二选一：

- 参数 `token=<值>`（查询串或表单体都可以）；
- 请求头 `X-Token: <值>`。

缺少或不对时返回 `401 {"ok":false,"error":"token required"}`。`GET /` 网页本身不需要 token，网页遇到 401 时会弹窗让你输入 token，并保存在浏览器里。

注意：

- 本机控制套接字同样要求 token。`--http` 用的是**配置文件里**的 token，如果只通过 API 设置了 token 而没有保存（`persist=0`），`--http` 会拿到 401。
- `http_token` 改动后立即生效（不需要重启），修改它的那次请求本身仍按旧 token 鉴权。
- `GET /api/config` 和 `POST /api/config` 返回的 `config.http_token` 是明文（调用它们本来就需要 token）；`GET /api/effective` 不输出 `http_token`。

---

## 4. 返回格式与错误码

成功和失败的返回都是 JSON 对象，顶层有 `ok` 字段。出错时的统一格式：

```json
{"ok":false,"error":"exp_max_us: 'abc' is not a valid value"}
```

| 状态码 | 含义 |
|---|---|
| 200 | 请求已处理。少数接口在 200 时也可能返回 `ok:false`，见各接口说明 |
| 400 | 参数错误：未知的键、值不合法或超范围、键之间冲突、按新配置生成目标失败、没有给出任何配置键、`on` 不是 0/1。**400 时不做任何改动** |
| 401 | 设置了 `http_token`，但请求没带或带错 |
| 404 | `/api/` 下没有这个接口（`unknown endpoint`），或路径不在 `/api/` 下（`not found`） |
| 405 | 方法不对（`use POST`、`GET only`） |
| 409 | `POST /api/restore` 写回快照失败，或 aetuner 打开的 HCG / 切到的 IR-CUT 夜间 / 关掉的 3DNR 没能切回 |
| 413 | 请求超过 16 KB |
| 503 | 内存不足；或 `GET /api/hcg`、`GET /api/ircut`、`GET /api/nr3d` 时对应开关已停用 / 读取失败 |

### 值的约定

| 写法 | 含义 |
|---|---|
| `keep` | 不改动这一项，保留 robcat 设的值 |
| `auto` | 交给 AE 或 ISP 自动决定（只有部分键接受，见第 6 节） |
| 增益 | 1024 = 1 倍。31744 ≈ 31 倍 |
| 快门 | 微秒（µs） |
| 状态类整数 | 通常 1 = 是/正常，0 = 否/异常，-1 = 未知/尚未检查 |
| 时间戳 | Unix 秒（`*_ts`、`taken_at`、`ts`） |

---

## 5. 接口一览

| 方法与路径 | 读写 | 作用 |
|---|---|---|
| `GET /` | — | 内置网页 |
| [`GET /api/status`](#51-get-apistatus) | 只读 | 运行状态：当前曝光、接管状态、ISP 模块、HCG、IR-CUT、3DNR、目标。适合每秒轮询 |
| [`GET /api/effective`](#52-get-apieffective) | 只读 | 按配置键给出设备上实际生效的值。会现读硬件，不要每秒轮询 |
| [`GET /api/config`](#53-get-apiconfig) | 只读 | 当前配置和由它生成的目标 |
| [`POST /api/config`](#54-post-apiconfig) | 写 | 修改配置并立即应用 |
| [`POST /api/restore`](#55-post-apirestore) | 写 | 写回 robcat 快照，停止接管 |
| [`POST /api/enable`](#56-post-apienable) | 写 | 重新开始接管（`on=1`）或停止接管（`on=0`） |
| [`GET /api/hcg`](#57-get-apihcg) | 只读 | 现读一次传感器 0x3009（HCG） |
| [`GET /api/ircut`](#58-get-apiircut) | 只读 | 1.5.0：现读一次 IR-CUT 引脚（GPIO7_7） |
| [`GET /api/nr3d`](#58a-get-apinr3d) | 只读 | 1.6.0：现读一次 VPSS 组 0 属性（3DNR 开关） |
| [`GET /api/isp`](#59-get-apiisp) | 只读 | NR / DP / YUV 锐化 / Bayer 锐化的完整结构体 |
| [`GET /api/raw`](#510-get-apiraw) | 只读 | 曝光相关 SDK 结构体的原始内容 |
| [`GET /api/orig`](#511-get-apiorig) | 只读 | robcat 快照（恢复基线） |

---

### 5.1 `GET /api/status`

返回进程的运行状态。每次调用会做一次 `QueryExposureInfo`，经 `/dev/mem` 读一次 GPIO7（IR-CUT 引脚的状态），并经 `/dev/vpss` 做一次 `GetGrpAttr`（3DNR 开关的状态）；开关停用后不再读。不读 I2C，也不做其他 Get。可以每秒轮询（网页就是这么做的）。

示例（节选；`target` 与 `GET /api/config` 中的相同）：

```json
{
  "ok": true,
  "exp_time_us": 29988, "lines": 1013,
  "again": 18507, "dgain": 1024, "ispdgain": 1024,
  "sysgain": 18507, "sysgain_x": 18.1,
  "iso": 1807, "ave_lum": 72, "hist_error": 1, "exposure_is_max": 0,
  "fps": 25.0, "lines_per_500ms": 16890, "exposure": 54200,
  "range_max_us": 30060, "range_ag_max": 31744, "route_ex_valid": 1,
  "compensation": 29, "ev_bias": 1400,
  "exp_eff_us": 30000, "effective_exp_max_us": 29988,
  "exp_limit_ok": 1, "exp_limit_msg": "AE shutter limit 29988 us as expected",
  "op_type": "auto",
  "manual": {"exp_op": 0, "exp_us": 16384, "again_op": 0, "again": 1024,
             "dgain_op": 0, "dgain": 1024, "ispdgain_op": 0, "ispdgain": 1024},
  "sensor_max_exp_us": 1939994,
  "isp": {
    "nr": {"avail": 1, "sets": 1, "overwrites": 0, "error": "",
           "live": {"nr_enable": 1, "nr_op": 1, "nr_thresh": 8}},
    "dp": {"avail": 1, "sets": 0, "overwrites": 0, "error": "", "live": {"dpc_dynamic": 1}},
    "yuv_sharpen": {"avail": 1, "sets": 0, "overwrites": 0, "error": "",
                    "live": {"sharpen_enable": 1, "sharpen_op": 0, "sharpen_texture": 48, "sharpen_edge": 64}},
    "bayer_sharpen": {"avail": 1, "sets": 0, "overwrites": 0, "error": "", "live": {"bayer_sharpen_enable": 1}},
    "baseline": {"nr_enable": 1, "nr_op": 0, "nr_thresh": 40}
  },
  "hcg": {"mode": "keep", "wanted": -1, "avail": -1, "reg": -1, "reg_hex": "", "on": -1, "state": -1,
          "set_by_aetuner": 0, "sets": 0, "overwrites": 0, "reads": 0, "read_ts": 0,
          "check_s": 0, "io": "i2c", "bus": 0, "addr": 26, "error": ""},
  "ircut": {"mode": "keep", "wanted": -1, "avail": 1, "night": 0, "data_hex": "0x80", "dir_hex": "0x80",
            "set_by_aetuner": 0, "sets": 0, "reads": 1, "read_ts": 1797315773, "io": "devmem", "error": ""},
  "nr3d": {"mode": "keep", "wanted": -1, "avail": 1, "on": 1, "state": -1, "set_by_aetuner": 0, "grp": 0,
           "max_w": 1920, "max_h": 1080, "ref_frames": 2, "sets": 0, "overwrites": 0, "reads": 1,
           "read_ts": 1797335725, "check_s": 5, "io": "dev", "error": ""},
  "guard_active": 0, "hold_rewrites": 0, "l500": 16890,
  "enforcing": 1, "enable": 1,
  "overwrite_count": 0, "last_overwrite_ts": 0, "last_overwrite": "",
  "set_count": 2, "set_fail": 0, "get_fail": 0, "abi_tripped": 0,
  "uptime_s": 4, "backend": "mpi", "dry_run": 0, "version": "1.5.0", "sigfpe": 0,
  "target_ok": 1,
  "target": { "...": "..." }
}
```

**当前曝光**（来自 `QueryExposureInfo`；Query 失败时这一组不出现，改为 `"query_error":"0x..."`）

| 字段 | 说明 |
|---|---|
| `exp_time_us` / `lines` | 当前快门（µs）及换算的行数 |
| `again` / `dgain` / `ispdgain` | 当前模拟 / 数字 / ISP 数字增益（1024 = 1 倍） |
| `sysgain` / `sysgain_x` | 三者乘积，`sysgain_x` 为倍数 |
| `iso` / `ave_lum` / `hist_error` / `exposure_is_max` / `exposure` | Query 原值：ISO、平均亮度、直方图误差、是否已到曝光上限、总曝光量 |
| `fps` / `lines_per_500ms` | 帧率；每 500 ms 的行数（真机 16890），快门与行数换算用 |

**最近一次 Get 到的曝光属性**（首次 Get 之前不出现）

| 字段 | 说明 |
|---|---|
| `range_max_us` / `range_ag_max` | 设备上 `stExpTimeRange.u32Max` / `stAGainRange.u32Max` |
| `route_ex_valid` | `bAERouteExValid` |
| `compensation` / `ev_bias` | robcat 动态调整的两个值 |
| `op_type` | `"auto"` / `"manual"` |
| `manual` | `stManual` 的内容。`*_op`：0 = 自动，1 = 手动 |

**快门上限核对**（仅在接管中、目标有效、且有 AE 上限时出现）

| 字段 | 说明 |
|---|---|
| `exp_eff_us` | 按 AE 库的取整规则算出的实际快门上限 |
| `effective_exp_max_us` | 从 Query 的实际路线里读到的最大快门（尚未核对时为 0） |
| `exp_limit_ok` | 1 = 两者一致，0 = 不一致（会写 WARN 日志），-1 = 尚未核对（启动或改参后约 4 秒核对） |
| `exp_limit_msg` | 核对结果说明 |

**手动曝光核对**（`exp_op=manual` 生效后才出现）

| 字段 | 说明 |
|---|---|
| `manual_ok` | 1 = 实际快门和增益与目标一致，0 = 不一致 |
| `manual_msg` | 说明。例如固定帧率下手动快门超过一帧时，会提示改用 `ae_mode=slowshutter` |

**ISP 模块**（`isp`，键为 `nr`、`dp`、`yuv_sharpen`、`bayer_sharpen`）

| 字段 | 说明 |
|---|---|
| `avail` | 1 = 可用，0 = 已停用（原因见 `error`），-1 = 还没用过 |
| `sets` / `overwrites` | aetuner 写入次数；发现被 robcat 改回并重写的次数 |
| `error` | 停用原因，正常时为空串 |
| `live` | 最近一次读到的受控字段（读过之后才出现）。`*_op`：0 = 自动，1 = 手动 |
| `isp.baseline` | robcat 原值（恢复时写回），只含 aetuner 接管过的字段 |

模块被停用不影响曝光接管；`POST /api/enable?on=1` 会重新尝试。

**HCG**（`hcg` 对象，与 `GET /api/hcg` 相同；`/api/status` 不额外读 I2C，给的是最近一次读到的值）

| 字段 | 说明 |
|---|---|
| `mode` | 配置值：`"keep"`、`"0"`、`"1"` |
| `wanted` | 1 = 要求 HCG，0 = 要求 LCG，-1 = 不管（keep） |
| `avail` | 1 = 可用，0 = 已停用（见 `error`），-1 = 还没用过 |
| `reg` / `reg_hex` | 最近一次读到的 0x3009 的值（-1 / 空串 = 没读过）。正常为 0x02（LCG）或 0x12（HCG） |
| `on` | `reg` 的 bit4，-1 = 未知 |
| `state` | aetuner 写入并回读确认的状态：1 / 0，-1 = 未知 |
| `set_by_aetuner` | 1 = HCG 是 aetuner 打开的，恢复或退出时会关回 |
| `sets` / `overwrites` / `reads` | 写入次数 / 发现被改回并重写的次数 / 读取次数 |
| `read_ts` | 最近一次读取的时间 |
| `check_s` / `io` / `bus` / `addr` | 周期检查间隔；I/O 方式（真机 `i2c`，mock 为 `mock`）；I2C 总线号；7 位地址（十进制，26 = 0x1a） |
| `error` | 停用原因 |

**IR-CUT**（`ircut` 对象，1.5.0，与 `GET /api/ircut` 相同）

GPIO7_7 控制滤光片：1 = 白天（滤光片挡上），0 = 夜间（滤光片移开）。每次 `/api/status` 都会读一次引脚，所以这里是当前状态。背景见 [IRCUT.md](IRCUT.md)。

| 字段 | 说明 |
|---|---|
| `mode` | 配置值：`"keep"`、`"day"`、`"night"` |
| `wanted` | 1 = 要求夜间，0 = 要求白天，-1 = 不管（keep，或停止接管且不需要切回） |
| `avail` | 1 = 可用，0 = 已停用（见 `error`），-1 = 还没访问过 |
| `night` | 1 = 夜间，0 = 白天，-1 = 未知。取最近一次读取或 aetuner 最近一次写入中较新的那个 |
| `data_hex` / `dir_hex` | 最近一次读到的 GPIO7 数据（`0x121473fc`）和方向（`0x12147400`）寄存器，空串 = 没读过。bit7（0x80）是 IR-CUT 引脚。切换后不回读，所以在下一次读取之前，`data_hex` 可能还是切换前的值，以 `night` 为准 |
| `set_by_aetuner` | 1 = 当前的夜间由 aetuner 负责，停止接管、restore、`ircut=keep` 或退出时会切回白天。设置 `ircut=night` 时如果引脚本来就是夜间，也算 aetuner 的 |
| `sets` / `reads` / `read_ts` | 写入次数 / 读取次数 / 最近一次读取的时间 |
| `io` | 访问方式：真机 `devmem`，mock 为 `mock` |
| `error` | 停用或写入失败的原因。第一次访问时检查方向寄存器 bit7 是否为 1（输出），不是就停用、不写；`/dev/mem` 打不开也会停用 |

和 HCG 不同，IR-CUT 写入后不回读，也没有周期检查（robcat 开机后不再写这个引脚）。开关被停用不影响曝光接管，`POST /api/enable?on=1` 会重新尝试。

**3DNR**（`nr3d` 对象，1.6.0，与 `GET /api/nr3d` 相同）

VPSS 组 0 的 `bNrEn`：时域 + 空域 3D 降噪的总开关（和 ISP 的 2D 降噪 `nr_enable` 无关）。每次 `/api/status` 都会读一次，所以这里是当前状态。背景见 [VPSS_3DNR.md](VPSS_3DNR.md)。

| 字段 | 说明 |
|---|---|
| `mode` | 配置值：`"keep"`、`"off"`、`"on"` |
| `wanted` | 1 = 要求打开，0 = 要求关闭，-1 = 不管（keep，或停止接管且不需要打开） |
| `avail` | 1 = 可用，0 = 已停用（见 `error`），-1 = 还没读过 |
| `on` | 最近一次读到的 `bNrEn`：1 开，0 关，-1 没读过 |
| `state` | aetuner 写入并回读确认（或发现已经是）的值，-1 = 未知 |
| `set_by_aetuner` | 1 = 当前的“关”由 aetuner 负责，停止接管、restore、`nr3d=keep` 或退出时会重新打开。设置 `nr3d=off` 时如果本来就是关的，也算 aetuner 的 |
| `grp` / `max_w` / `max_h` / `ref_frames` | 组号（固定 0）；最近一次读到的组尺寸和参考帧数（没读到过时这三项不出现） |
| `sets` / `overwrites` | 写入次数 / 发现被改回而重写的次数（例如 robcat 重新建组） |
| `reads` / `read_ts` / `check_s` | 读取次数 / 最近一次读取的时间 / 定期检查间隔（`nr3d_check_s`） |
| `io` | 访问方式：真机 `dev`（`/dev/vpss` 的 ioctl），mock 为 `mock` |
| `error` | 停用或写入失败的原因。驱动错误码会翻译成名字，例如 `HI_ERR_VPSS 0xa0078009 (NOT_PERM)` |

切换方式是 GetGrpAttr → 只改 `bNrEn` → SetGrpAttr → 再 GetGrpAttr 核对。每次读都检查结构体是否像预期的视频组，不像就停用开关、不写。没有 `/dev/vpss`、结构体异常、连续 3 次读或写失败都只停用这个开关，不影响曝光接管；`POST /api/enable?on=1` 会重新尝试。

**接管与计数**

| 字段 | 说明 |
|---|---|
| `enforcing` | 1 = 正在接管（`enable=1`，且没有暂停、没有触发 ABI 熔断） |
| `enable` | 配置里的 `enable` |
| `guard_active` | 1 = 恢复后的后台守护正在进行（restore / `enable=0` 之后持续 `hold_ms` 校验），变回 0 表示稳定 |
| `hold_rewrites` | 守护期间被改回而重写的次数 |
| `overwrite_count` / `last_overwrite_ts` / `last_overwrite` | 发现 robcat 改回并重写的总次数、最近一次的时间和内容 |
| `set_count` / `set_fail` / `get_fail` | Set 次数、Set 失败次数、Get 失败次数。连续失败 5 次后暂停接管 |
| `abi_tripped` | 1 = 读到的结构体不合理，触发 ABI 熔断，已停止接管 |
| `l500` | 每 500 ms 的行数（用于换算） |
| `sensor_max_exp_us` | 传感器极限快门（65533 行，真机约 1939994 µs） |
| `uptime_s` / `backend` / `dry_run` / `version` / `sigfpe` | 运行时长；后端（`mpi` / `vreg` / `mock`）；是否 dry-run；版本；lib_hiae 除零被拦下的次数 |
| `target_ok` / `target` | 目标是否有效；目标内容（见 5.3） |

---

### 5.2 `GET /api/effective`

按**配置键**给出设备上实际生效的值，单位和写法与配置相同（µs、1024 = 1 倍、枚举名、`auto`），方便和配置逐项对照。

每次调用都会现读：`GetExposureAttr`、`GetAERouteAttrEx`、每个未停用 ISP 模块的完整 Get、IR-CUT 引脚、VPSS 组 0 属性，`hcg≠keep` 时还读一次 I2C。开销比 `/api/status` 大，不要每秒调用（网页 10 秒一次）。只接受 GET，POST 返回 405。

```json
{
  "ok": true,
  "ts": 1797315106,
  "effective": {
    "enable": 1,
    "exp_min_us": 30, "exp_max_us": 30060, "slow_exp_max_us": null,
    "again_max": 31744, "dgain_max": 4096, "ispdgain_max": 2048, "sysgain_max": 253952,
    "ae_mode": "fixfps", "slow_gain_threshold": null,
    "antiflicker_en": 1, "antiflicker_freq": 50, "antiflicker_mode": "auto",
    "compensation": 29, "ev_bias": 1400, "speed": 64, "tolerance": 2, "strategy": "highlight",
    "hist_ratio_slope": 128, "max_hist_offset": 16,
    "exp_op": "auto", "me_exp_us": "auto", "me_again": "auto", "me_dgain": "auto", "me_ispdgain": "auto",
    "route_mode": null,
    "route": "30:1024:1024:1024;30060:1024:1024:1024;30060:31744:1024:1024;30060:31744:4096:1024;30060:31744:4096:2048",
    "nr_enable": 1, "nr_thresh": "auto", "dpc_dynamic": 1,
    "sharpen_enable": 1, "sharpen_texture": "auto", "sharpen_edge": "auto", "bayer_sharpen_enable": 1,
    "hcg": null,
    "ircut": "day",
    "nr3d": "on",
    "watch_interval_ms": 1000, "settle_delay_s": 10, "restore_on_exit": 1,
    "http_port": 8899, "http_bind": "0.0.0.0", "...": "其余守护进程参数"
  },
  "source": {
    "ae": "ok", "route": "ok", "nr": "ok", "dp": "ok", "yuv_sharpen": "ok", "bayer_sharpen": "ok",
    "hcg": "not read (hcg=keep: I2C not accessed)",
    "ircut": "ok",
    "nr3d": "ok"
  },
  "restart_pending": [],
  "route_ex_valid": 1
}
```

| 字段 | 说明 |
|---|---|
| `effective.<键>` | 每个配置键一项（`http_token` 除外） |
| `source` | 各部分的读取结果：`"ok"`，或失败原因（例如 `GetExposureAttr failed: 0x...`、ISP 模块的停用原因） |
| `restart_pending` | 已通过 API 修改、但要重启才生效的键 |
| `route_ex_valid` | 设备上的 `bAERouteExValid`；AE 读取失败时为 -1 |

各类键的取值来源：

- **曝光键**：现读 `GetExposureAttr`。`me_*` 在对应分量为自动时给 `"auto"`。
- **`route`**：生效的 RouteEx，格式 `t:ag:dg:idg;...`；`bAERouteExValid=0` 时为空串。`route_mode` 无法从设备读回，固定为 null。
- **ISP 键**：现读各模块。`nr_thresh`、`sharpen_texture`、`sharpen_edge` 在自动模式下给 `"auto"`。
- **`hcg`**：1 / 0。`hcg=keep` 时不访问 I2C，给最近一次读到的值，从没读过则为 null（`source.hcg` 写明原因）。
- **`ircut`**：现读 GPIO7_7，给 `"day"` / `"night"`；开关已停用或读取失败时为 null（`source.ircut` 写明原因）。
- **`nr3d`**：1.6.0，现读 VPSS 组 0 的 `bNrEn`，给 `"on"` / `"off"`；开关已停用或读取失败时为 null（`source.nr3d` 写明原因）。`nr3d_check_s` 和其他守护进程参数一样给当前值。
- **`enable`**：1 = 正在接管。
- **其余键**（守护进程参数）：守护进程正在用的值。需要重启才生效的键给启动时的值。

null 表示当前读不到（原因见 `source`），或在当前 `ae_mode` 下不使用：固定帧率时 `slow_exp_max_us`、`slow_gain_threshold` 为 null；慢快门时 `exp_max_us` 为 null，上限显示在 `slow_exp_max_us`。1.6.1：慢快门手动快门时，`exp_min_us` 是 aetuner 设的手动快门时间，`slow_gain_threshold` 是系统增益上限，与配置不同属正常（见 6.4）。

---

### 5.3 `GET /api/config`

返回当前配置（内存中的，含通过 API 改过但没保存的值）和由它生成的目标。

```json
{
  "ok": true,
  "config": {
    "enable": 1, "exp_min_us": "keep", "exp_max_us": 40000,
    "again_max": 31744, "dgain_max": 4096, "ispdgain_max": 2048, "sysgain_max": "auto",
    "ae_mode": "fixfps", "...": "每个配置键一项，见第 6 节",
    "hcg": "keep", "hcg_check_s": 0, "hcg_i2c_bus": 0, "hcg_i2c_addr": 26
  },
  "target_ok": 1,
  "target_error": "",
  "target": {
    "mask": 66557,
    "exp_max_us": 30060, "exp_max_requested_us": 40000, "exp_min_us": 30,
    "again_max": 31744, "dgain_max": 4096, "ispdgain_max": 2048,
    "sysgain_max": 253952, "gain_threshold": 31744000,
    "ae_mode": 1, "exp_eff_us": 30000,
    "antiflicker_en": 1, "antiflicker_freq": 50, "antiflicker_mode": 1,
    "route_ctl": 1,
    "route": "30:1024:1024:1024;30060:1024:1024:1024;30060:31744:1024:1024;30060:31744:4096:1024;30060:31744:4096:2048",
    "note": "exp_max 40000->30060 us = 3 x 10000 us + 2 lines (antiflicker 50Hz, Lines500ms 16890, below one frame); AE limit 30000 us",
    "exp_op": 0, "me_exp_op": 0, "me_exp_us": 16384, "me_again_op": 0, "me_again": 1024,
    "me_dgain_op": 0, "me_dgain": 1024, "me_ispdgain_op": 0, "me_ispdgain": 1024,
    "isp": {"mask": 6, "nr_op": 1, "nr_thresh": 8}
  }
}
```

- `config`：数值键给数字；`keep` / `auto` 和枚举键给字符串；`hcg_i2c_addr` 以十进制给出（26 = 0x1a）。
- `target`：实际要写进 SDK 的值，`keep` 的项已经替换成 robcat 的值。这里用的是 SDK 的取值，不是配置的写法：`ae_mode` 0 = 慢快门、1 = 固定帧率；`antiflicker_mode` 0 = normal、1 = auto；`*_op` 0 = 自动、1 = 手动。
  - `exp_max_us` 是抗闪取整、帧长限制、传感器极限截断之后的上限，`exp_max_requested_us` 是配置值，`exp_eff_us` 是按 AE 取整规则预期的实际上限。
  - `note` 写明做了哪些调整（抗闪取整、截断、慢快门提示等），应展示给用户。
  - `route_ctl`：1 = 由 aetuner 控制路线，`route` 为要写入的 RouteEx。
  - `mask`、`isp.mask` 是内部用的字段位掩码。
- `target_ok` 为 0 时，`target_error` 说明目标为什么生成不了，这时不接管。

---

### 5.4 `POST /api/config`

部分更新配置：只需要给出要改的键，没给的键保持不变。处理顺序：

1. 逐个解析参数，任何一个键未知或值不合法 → 400，什么都不改；
2. 检查键之间的约束（见下）→ 不通过则 400；
3. 如果 `enable=1`，用新配置生成目标，并按 `SetExposureAttr` / `ISP_RouteExCheck` 的规则校验 → 不通过则 400；
4. 换上新配置，立即应用：`enable=1` 时写入（Get → 只改受控字段 → Set → 读回），`enable` 从 1 改成 0 时写回快照；然后同步 HCG、IR-CUT 和 3DNR；
5. 默认保存到配置文件。

参数：

| 参数 | 说明 |
|---|---|
| 任意配置键 | 见第 6 节。至少给一个，否则 400 `no configuration keys given` |
| `persist` | **默认保存**；`persist=0` 表示只应用不保存。保存的位置是启动时 `-c` 指定的配置文件。dry-run 模式下不保存 |
| `token` | 鉴权用，不当作配置键 |

示例：

```sh
curl -X POST http://192.168.1.138:8899/api/config -d 'exp_max_us=60000&nr_thresh=8&hcg=1&persist=0'
```

```json
{
  "ok": true,
  "applied": true,
  "hcg_applied": true,
  "saved": false,
  "restart_required": [],
  "hcg": {"mode": "1", "wanted": 1, "avail": 1, "reg": 18, "reg_hex": "0x12", "on": 1, "state": 1,
          "set_by_aetuner": 1, "sets": 1, "overwrites": 0, "reads": 3, "read_ts": 1797315116,
          "check_s": 0, "io": "i2c", "bus": 0, "addr": 26, "error": ""},
  "ircut_applied": true,
  "ircut": {"mode": "keep", "wanted": -1, "avail": 1, "night": 0, "data_hex": "0x80", "dir_hex": "0x80",
            "set_by_aetuner": 0, "sets": 0, "reads": 12, "read_ts": 1797315116, "io": "devmem", "error": ""},
  "nr3d_applied": true,
  "nr3d": {"mode": "keep", "wanted": -1, "avail": 1, "on": 1, "state": -1, "set_by_aetuner": 0, "grp": 0,
           "max_w": 1920, "max_h": 1080, "ref_frames": 2, "sets": 0, "overwrites": 0, "reads": 13,
           "read_ts": 1797315116, "check_s": 5, "io": "dev", "error": ""},
  "target": {"exp_max_us": 30060, "exp_max_requested_us": 60000, "note": "exp_max 60000->30060 us = ...", "...": "..."},
  "config": {"...": "完整的新配置"}
}
```

| 字段 | 说明 |
|---|---|
| `applied` | 写入（或 `enable=0` 时的恢复）是否成功。为 false 时新配置**已经换上**（没给 `persist=0` 时也已保存），只是这次写入失败；接管中的守护进程会在后续轮询中重试，原因看日志和 `/api/status` 的 `set_fail`、`get_fail` |
| `hcg_applied` | HCG 同步是否成功（不需要动 HCG 时为 true；HCG 开关已停用而又需要切换时为 false） |
| `ircut_applied` | 1.5.0：IR-CUT 切换是否成功，规则同 `hcg_applied` |
| `nr3d_applied` | 1.6.0：3DNR 切换是否成功（含回读核对），规则同 `hcg_applied` |
| `saved` | 是否已写入配置文件 |
| `restart_required` | 这次改动中需要重启才生效的键（`http_port`、`http_bind`、`log_file`、`orig_file`、`ctl_socket`、`state_file`、`hcg_i2c_bus`、`hcg_i2c_addr`） |
| `hcg` / `ircut` / `nr3d` / `target` / `config` | 应用后的 HCG、IR-CUT、3DNR 状态（字段见 5.1）、目标、完整配置 |

键之间的约束（违反时返回 400 及对应的 `error`）：

| 约束 | 错误信息 |
|---|---|
| `exp_min_us` < `exp_max_us`（两者都不是 keep 时） | `exp_min_us (50000) must be < exp_max_us (40000)` |
| 慢快门时 `exp_min_us` < `slow_exp_max_us` | `exp_min_us must be < slow_exp_max_us` |
| `sharpen_texture` 和 `sharpen_edge` 不能一个是 `auto`、另一个是数字 | `sharpen_texture/sharpen_edge: a number means manual sharpen, 'auto' means automatic - do not mix` |
| `route_mode=custom` 必须同时有 `route` | `route_mode=custom needs route=` |
| 目标生成或 SDK 等效校验失败 | 具体原因，例如路线节点不合规 |

单键错误的格式：`unknown key 'foo'`、`exp_max_us: 'abc' is not a valid value`、`ircut: 'dusk' is not a valid value`、`nr3d: 'auto' is not a valid value`、`again_max: 100 out of range [1024, 4194303]`、`route: value too long`、`http_bind: illegal character`（字符串里不能有控制字符、`"`、`\`）。

---

### 5.5 `POST /api/restore`

把 robcat 快照写回设备，把 `enable` 设为 0 并停止接管；如果 HCG 是 aetuner 打开的，会关回 LCG；如果 IR-CUT 的夜间是 aetuner 切的，会切回白天；如果 3DNR 是 aetuner 关的，会重新打开。写入后在后台守护 `hold_ms`（被 robcat 改回就重写），HTTP 不等待守护结束；`/api/status` 的 `guard_active` 变回 0 表示稳定。

| 参数 | 说明 |
|---|---|
| `persist` | **默认不保存**；`persist=1` 时把 `enable=0` 保存到配置文件 |

```json
{"ok":true,"enable":0,"saved":false}
```

写回快照失败，或 HCG / IR-CUT / 3DNR 没能切回时，返回 409，`ok` 为 false。只接受 POST，其他方法返回 405。

---

### 5.6 `POST /api/enable`

| 参数 | 说明 |
|---|---|
| `on` | 必填，`1` 或 `0`，否则 400 `on=0|1 required` |
| `persist` | **默认不保存**；`persist=1` 时把 `enable` 保存到配置文件 |

- `on=1`：设置 `enable=1`，清除 ABI 熔断和连续失败计数，重新尝试被停用的 ISP 模块、HCG、IR-CUT 和 3DNR 开关，重新生成目标并立即写入（包括按配置切换 HCG、IR-CUT、3DNR）。目标生成失败时返回 400。用于“连续失败 5 次后暂停接管”“模块被停用”之后恢复。
- `on=0`：与 `POST /api/restore` 相同。

```json
{"ok":true,"enable":1,"saved":false}
```

`on=1` 时如果这次写入、HCG、IR-CUT 或 3DNR 同步失败，返回 200 且 `ok:false`，`enable` 仍为 1，守护进程会继续重试。只接受 POST。

---

### 5.7 `GET /api/hcg`

现读一次传感器 0x3009（单字节 I2C 读），返回 `{"ok":true,"hcg":{...}}`，`hcg` 对象的字段见 5.1。

- HCG 开关已停用，或这次读取失败时：返回 503，`ok:false`，仍附带 `hcg` 对象（看 `error`）。
- 这个接口只读。切换 HCG 用 `POST /api/config` 的 `hcg=0|1|keep`；POST 本接口返回 405。
- 即使 `hcg=keep`，调用这个接口也会访问 I2C。只想看状态而不碰 I2C，请用 `/api/status` 的 `hcg`。

---

### 5.8 `GET /api/ircut`

1.5.0。经 `/dev/mem` 读一次 GPIO7 的数据和方向寄存器，返回 `{"ok":true,"ircut":{...}}`，`ircut` 对象的字段见 5.1。

```json
{"ok":true,"ircut":{"mode":"night","wanted":1,"avail":1,"night":1,"data_hex":"0x00","dir_hex":"0x80","set_by_aetuner":1,"sets":1,"reads":5,"read_ts":1797315773,"io":"devmem","error":""}}
```

- 开关已停用或这次读取失败时：返回 503，`ok:false`，仍附带 `ircut` 对象，原因在 `error`。例如引脚不是输出：

  ```json
  {"ok":false,"ircut":{"mode":"keep","wanted":-1,"avail":0,"night":-1,"data_hex":"0x80","dir_hex":"0x00","set_by_aetuner":0,"sets":0,"reads":1,"read_ts":1797315781,"io":"devmem","error":"GPIO7_7 is not an output (GPIO7 DIR 0x00) - not the IR-CUT pin of this board, not touched"}}
  ```

- 这个接口只读，切换用 `POST /api/config` 的 `ircut=day|night|keep`；POST 本接口返回 405。
- `/api/status` 每次也会读引脚，平时看状态用它就够了。

---

### 5.8a `GET /api/nr3d`

1.6.0。经 `/dev/vpss` 对 VPSS 组 0 做一次 `GetGrpAttr`，返回 `{"ok":true,"nr3d":{...},"attr":[...]}`。`nr3d` 对象的字段见 5.1；`attr` 是读到的 `VPSS_GRP_ATTR_S`（96 字节）的 24 个 32 位字，字 5 是 `bNrEn`（各字的含义见 [VPSS_3DNR.md](VPSS_3DNR.md) §3）。

```json
{"ok":true,"nr3d":{"mode":"off","wanted":0,"avail":1,"on":0,"state":0,"set_by_aetuner":1,"grp":0,"max_w":1920,"max_h":1080,"ref_frames":2,"sets":1,"overwrites":0,"reads":4,"read_ts":1797335725,"check_s":5,"io":"dev","error":""},"attr":[1920,1080,23,0,0,0,0,2,0,0,0,1,0,0,0,0,0,0,0,0,0,0,0,0]}
```

- 开关已停用或这次读取失败时：返回 503，`ok:false`，仍附带 `nr3d` 对象（没有 `attr`），原因在 `error`。例如没有 `/dev/vpss`：

  ```json
  {"ok":false,"nr3d":{"mode":"keep","wanted":-1,"avail":0,"on":-1,"state":-1,"set_by_aetuner":0,"grp":0,"sets":0,"overwrites":0,"reads":0,"read_ts":0,"check_s":5,"io":"dev","error":"GetGrpAttr of VPSS group 0 (/dev/vpss, dev) failed: No such file or directory"}}
  ```

- 这个接口只读，切换用 `POST /api/config` 的 `nr3d=off|on|keep`；POST 本接口返回 405。
- `/api/status` 每次也会读，平时看状态用它就够了。

---

### 5.9 `GET /api/isp`

对 4 个 ISP 模块各做一次带保护区的完整 Get，返回 SDK 结构体的全部字段（字段名与海思 SDK 相同）：

```json
{
  "ok": true,
  "nr": {"bEnable": 1, "enOpType": 1, "stManual": {"...": "..."}, "stAuto": {"...": "..."}},
  "dp": {"stDynamicAttr": {"...": "..."}, "stStaticAttr": {"...": "..."}},
  "yuv_sharpen": {"bEnable": 1, "enOpType": 0, "stManual": {"...": "..."}, "stAuto": {"...": "..."}},
  "bayer_sharpen": {"bEnable": 1, "enShpAlgSel": 0, "enOpType": 0, "stManual": {"...": "..."}}
}
```

已停用或读取失败的模块给 `{"error":"..."}`，顶层 `ok` 始终为 true。DP 结构体约 32 KB，这个接口比较重，只在排查时用。

---

### 5.10 `GET /api/raw`

现读曝光相关的 4 个 SDK 结构体，原样输出：

```json
{
  "ok": true,
  "rc": ["0x0", "0x0", "0x0", "0x0"],
  "ISP_EXPOSURE_ATTR_S": {"bByPass": 0, "enOpType": 0, "bAERouteExValid": 1, "stManual": {"...": "..."}, "stAuto": {"...": "..."}},
  "ISP_AE_ROUTE_EX_S": {"u32TotalNum": 5, "astRouteExNode": ["..."]},
  "ISP_AE_ROUTE_S": {"u32TotalNum": "...", "astRouteNode": ["..."]},
  "ISP_EXP_INFO_S": {"u32ExpTime": 29988, "u32AGain": 18507, "...": "..."}
}
```

`rc` 依次是 `GetExposureAttr`、`GetAERouteAttrEx`、`GetAERouteAttr`、`QueryExposureInfo` 的返回码；读取失败的结构体不出现。前两个中任一失败时 `ok` 为 false（状态码仍为 200）。

---

### 5.11 `GET /api/orig`

当前的恢复基线（robcat 快照），也就是 restore 和退出时写回的内容。

```json
{
  "ok": true,
  "source": "live",
  "taken_at": 1797315102,
  "file": "/app/config/aetuner.orig",
  "file_valid": 1,
  "exp": {"...": "ISP_EXPOSURE_ATTR_S"},
  "route_ex": {"...": "ISP_AE_ROUTE_EX_S"},
  "route": {"...": "ISP_AE_ROUTE_S"},
  "isp": {"nr_enable": 1, "nr_op": 0, "nr_thresh": 40}
}
```

| 字段 | 说明 |
|---|---|
| `ok` | 快照是否有效 |
| `source` | 基线的来源：`live`（启动时现场读取）、`file`（`orig_file`）、`state`（tmpfs 状态文件）、`live+state`（现场值经状态文件纠正） |
| `taken_at` | 快照时间 |
| `file` / `file_valid` | `orig_file` 的路径，以及其中是否有有效快照 |
| `isp` | ISP 字段的 robcat 原值，只含 aetuner 接管过的字段 |

---

## 6. 配置键

配置文件（`key=value`）、`--set key=value` 和 `POST /api/config` 使用同一套键。“keep/auto”一列表示该键除数值外是否接受 `keep`、`auto`。“重启”一列打勾的键通过 API 修改后会保存，但要重启进程才生效。

### 6.1 接管开关与自动曝光范围

| 键 | 取值 | keep/auto | 默认 | 说明 |
|---|---|---|---|---|
| `enable` | 0–1 | — | 1 | 1 = 接管；0 = 写回快照并停止接管 |
| `exp_min_us` | 1–2000000 | keep | keep | `stExpTimeRange.u32Min`（µs）。慢快门时它也是帧长的下限；1.6.1 起慢快门手动快门时由 aetuner 设定，见 6.4 |
| `exp_max_us` | 1–2000000 | keep | 40000 | `stExpTimeRange.u32Max`（µs），固定帧率时使用。抗闪开启时按半周期取整再加 2 行（40000 → 30060，AE 实际 29988）；超过传感器极限 65533 行时截断 |
| `again_max` | 1024–4194303 | keep | 31744 | `stAGainRange.u32Max`。IMX385 模拟增益上限 31744 |
| `dgain_max` | 1024–4194303 | keep | 4096 | `stDGainRange.u32Max` |
| `ispdgain_max` | 1024–262144 | keep | 2048 | `stISPDGainRange.u32Max` |
| `sysgain_max` | 1024–2147483647 | keep、auto | auto | `stSysGainRange.u32Max`。auto = 三项上限的乘积 |
| `ae_mode` | `fixfps` / `slowshutter` | keep | fixfps | `enAEMode`。慢快门时快门上限改用 `slow_exp_max_us`，`u32GainThreshold` 用 `slow_gain_threshold` |
| `slow_exp_max_us` | 1–2000000 | — | 80000 | 慢快门下的快门上限。传感器极限约 1.94 s |
| `slow_gain_threshold` | 1024–2147483647 | — | 32768 | 慢快门下的 `u32GainThreshold`。帧长约为 E ÷ 阈值（E 为 AE 内部的总曝光量），限制在 `exp_min_us` 到慢快门上限之间（[SLOW_SHUTTER.md](SLOW_SHUTTER.md) §1）。1.6.1 起慢快门手动快门时由 aetuner 设定，见 6.4 |
| `fps_cap` | 0–1 | — | 1 | 固定帧率加抗闪时，把上限收敛到一帧以内 |
| `antiflicker_en` | 0–1 | keep | 1 | `stAntiflicker.bEnable` |
| `antiflicker_freq` | 1–255 | keep | 50 | `stAntiflicker.u8Frequency`（Hz） |
| `antiflicker_mode` | `normal` / `auto` | keep | keep | `stAntiflicker.enMode`。robcat 用的是 auto |

### 6.2 AE 细项（一般保持 keep）

| 键 | 取值 | keep/auto | 默认 | 说明 |
|---|---|---|---|---|
| `compensation` | 0–255 | keep | keep | `u8Compensation`。**robcat 以 40 ms 周期动态调整，不建议控制** |
| `ev_bias` | 0–65535 | keep | keep | `u16EVBias`。同上 |
| `speed` | 0–255 | keep | keep | `u8Speed` |
| `tolerance` | 0–255 | keep | keep | `u8Tolerance` |
| `strategy` | `highlight` / `lowlight` | keep | keep | `enAEStrategyMode` |
| `hist_ratio_slope` | 0–65535 | keep | keep | `u16HistRatioSlope`。robcat 按 ISO 档位修改；恢复时只写一次 |
| `max_hist_offset` | 0–255 | keep | keep | `u8MaxHistOffset`。同上 |

### 6.3 曝光路线

| 键 | 取值 | keep/auto | 默认 | 说明 |
|---|---|---|---|---|
| `route_mode` | `auto` / `sdk` / `custom` / `keep` | — | auto | `auto`：快门优先的 5 节点路线（见 README 第 3 节）；`sdk`：`bAERouteExValid=0`，交给 SDK；`custom`：用 `route`；`keep`：不动路线 |
| `route` | 字符串，最长 511 字节 | — | 空 | `route_mode=custom` 时的路线：`快门µs:again:dgain:ispdgain;...`，最多 16 个节点。会按 `ISP_RouteExCheck` 的规则校验 |

### 6.4 手动曝光

| 键 | 取值 | keep/auto | 默认 | 说明 |
|---|---|---|---|---|
| `exp_op` | `auto` / `manual` | keep | keep | `enOpType`。manual 时，下面 `me_*` 中给了数字的分量使用手动值 |
| `me_exp_us` | 1–2000000 | keep、auto | keep | 手动快门（µs）。auto = 快门仍由 AE 决定。固定帧率下最多一帧（25 fps 约 39.9 ms），更长需要 `ae_mode=slowshutter`；超过 65533 行时截断 |
| `me_again` | 1024–4194303 | keep、auto | keep | 手动模拟增益 |
| `me_dgain` | 1024–4194303 | keep、auto | keep | 手动数字增益 |
| `me_ispdgain` | 1024–262144 | keep、auto | keep | 手动 ISP 数字增益 |

1.6.1：慢快门 + `exp_op=manual` + `me_exp_us` 为数字时，aetuner 另外写两项，配置里的值此时不用：

| 字段 | 写入值 | 原因 |
|---|---|---|
| `stExpTimeRange.u32Min`（`exp_min_us`） | min(`me_exp_us`, 慢快门上限) | 手动模式下 AE 的帧长 = clamp(冻结的 E ÷ 阈值, Min, Max) + 2 行，手动快门不能超过一帧。Min 等于手动快门，帧长就够长 |
| `u32GainThreshold`（`slow_gain_threshold`） | 系统增益上限 | E ÷ 阈值变小，帧长只由手动快门决定，短快门保持 25 fps |

离开这种状态后（`exp_op=auto`、`me_exp_us=auto`、固定帧率等），配置为 `keep` 的这两项写回 robcat 的值。`target.note` 里写明实际值。原理和现场数据见 [SLOW_SHUTTER.md](SLOW_SHUTTER.md) §8。

### 6.5 降噪、坏点、锐化

| 键 | 取值 | keep/auto | 默认 | 说明 |
|---|---|---|---|---|
| `nr_enable` | 0–1 | keep | keep | 2D 降噪开关 |
| `nr_thresh` | 0–255 | keep、auto | keep | 数字 = 手动强度；auto = 按 ISO 的自动表 |
| `dpc_dynamic` | 0–1 | keep | keep | 动态坏点校正（会去掉单像素的暗星）。静态坏点表不改 |
| `sharpen_enable` | 0–1 | keep | keep | YUV 锐化开关 |
| `sharpen_texture` | 0–255 | keep、auto | keep | 纹理强度。与 `sharpen_edge` 要么都是数字（手动），要么都是 auto，不能混用 |
| `sharpen_edge` | 0–255 | keep、auto | keep | 边缘强度 |
| `bayer_sharpen_enable` | 0–1 | keep | keep | Bayer 锐化开关 |
| `isp_watch_interval_ms` | 500–60000 | — | 3000 | 上面这些模块的轮询周期 |

### 6.6 传感器 HCG

| 键 | 取值 | keep/auto | 默认 | 重启 | 说明 |
|---|---|---|---|---|---|
| `hcg` | 0–1 | keep | keep | | 1 = HCG，0 = LCG，keep = 不访问 I2C。只在 `enable=1` 时生效；改回 keep、`enable=0`、restore 或退出时，aetuner 打开过的 HCG 会关回 LCG |
| `hcg_check_s` | 0–3600 | — | 0 | | 0 = 只在自己写之后回读；n = 另外每 n 秒读一次，被改回就重写 |
| `hcg_i2c_bus` | 0–15 | — | 0 | ✓ | `/dev/i2c-N` |
| `hcg_i2c_addr` | 0x03–0x77 | — | 0x1a | ✓ | 7 位地址（IMX385 为 0x1a，即 8 位写法的 0x34） |

### 6.7 IR-CUT 滤光片（1.5.0）

| 键 | 取值 | keep/auto | 默认 | 说明 |
|---|---|---|---|---|
| `ircut` | `day` / `night`（也接受 0 / 1） | keep | keep | `night` = 移开滤光片（GPIO7_7 = 0），`day` = 挡上（= 1），keep = 不切换（开机时 robcat 设为白天）。只在 `enable=1` 时生效；改回 keep、`enable=0`、restore 或退出时，aetuner 切到的夜间会切回白天。**只动滤光片**：ISP 仍是白天参数，饱和度仍自动，夜间画面偏红紫 |

### 6.7a VPSS 3D 降噪（1.6.0）

| 键 | 取值 | keep/auto | 默认 | 说明 |
|---|---|---|---|---|
| `nr3d` | `off` / `on`（也接受 0 / 1） | keep | keep | VPSS 组 0 的 `bNrEn`：`off` = 关掉时域 + 空域 3D 降噪，`on` = 打开，keep = 不写（robcat 建组时是开的）。只在 `enable=1` 时生效；改回 keep、`enable=0`、restore 或退出时，aetuner 关掉的 3DNR 会重新打开。只管开关，不改 robcat 按 ISO 写的降噪强度 |
| `nr3d_check_s` | 0–3600 | — | 5 | `nr3d` 不是 keep 时每 n 秒读一次 `bNrEn`，被改回（例如 robcat 重新建组）就重写；0 = 只在读状态时读，不自动重写 |

### 6.8 守护进程

| 键 | 取值 | 默认 | 重启 | 说明 |
|---|---|---|---|---|
| `watch_interval_ms` | 100–60000 | 1000 | | 轮询周期。每次 Set 之后 `hold_ms` 内改为 200 ms |
| `hold_ms` | 0–60000 | 3000 | | 写入后持续校验，连续这么久一致才算成功 |
| `hold_max_ms` | 0–120000 | 15000 | | 持续校验的最长时间 |
| `restore_on_exit` | 0–1 | 1 | | 收到 SIGTERM / SIGINT 时写回快照 |
| `settle_delay_s` | 0–600 | 10 | | ISP 就绪后等多久再拍快照（只在启动时用） |
| `isp_ready_timeout_s` | 1–3600 | 120 | | 启动时最多等 ISP 就绪多久 |
| `http_port` | 0–65535 | 8899 | ✓ | 0 = 关闭 TCP |
| `http_bind` | 字符串（≤31） | `0.0.0.0` | ✓ | 监听地址 |
| `http_token` | 字符串（≤63） | 空 | | 见第 3 节。改动立即生效 |
| `ctl_socket` | 字符串（≤127） | `/mnt/ram/aetuner.sock` | ✓ | 本机控制套接字，空 = 不监听 |
| `orig_file` | 字符串（≤255） | `/app/config/aetuner.orig` | ✓ | robcat 快照文件（不会被覆盖） |
| `state_file` | 字符串（≤127） | `/mnt/ram/aetuner.state` | ✓ | 本次开机的基线、写入历史，以及 HCG / IR-CUT / 3DNR 是否由 aetuner 切换（kill -9 后重启也能切回），只放 tmpfs |
| `log_file` | 字符串（≤255） | 空 | ✓ | 空 = stderr；否则写文件，256 KB 后轮转到 `.1` |
| `mock_revert_s` | 0–3600 | 0 | | 仅 mock 后端：每 N 秒模拟一次 robcat 改回 |
| `mock_race` | 0–1000 | 0 | | 仅 mock 后端：接下来 N 次 Set 被模拟的 robcat 旧副本改回 |

---

## 7. 常见用法

查看状态：

```sh
curl http://192.168.1.138:8899/api/status
```

临时放宽快门上限并关掉抗闪，不保存（重启后恢复配置文件里的值）：

```sh
curl -X POST http://192.168.1.138:8899/api/config -d 'exp_max_us=40000&antiflicker_en=0&persist=0'
```

星空手动曝光（参数含义见 README 第 0a 节），确认效果后再去掉 `persist=0`：

```sh
curl -X POST http://192.168.1.138:8899/api/config \
  -d 'ae_mode=slowshutter&antiflicker_en=0&slow_exp_max_us=1940000&exp_op=manual&me_exp_us=1500000&me_again=31744&me_dgain=1024&me_ispdgain=1024&dpc_dynamic=0&nr_thresh=8&sharpen_texture=0&sharpen_edge=0&nr3d=off&persist=0'
```

然后看 `/api/status` 的 `manual_ok`、`manual_msg`，或者 `/api/effective` 的 `me_exp_us`。1.6.1 起不需要另设 `slow_gain_threshold` 或 `exp_min_us`（见 6.4）。

打开 HCG，并确认寄存器：

```sh
curl -X POST http://192.168.1.138:8899/api/config -d 'hcg=1&persist=0'
curl http://192.168.1.138:8899/api/hcg          # reg_hex 应为 0x12
```

切到夜间（移开 IR-CUT 滤光片），确认后再切回：

```sh
curl -X POST http://192.168.1.138:8899/api/config -d 'ircut=night&persist=0'
curl http://192.168.1.138:8899/api/ircut        # night 应为 1，data_hex 的 bit7 为 0
curl -X POST http://192.168.1.138:8899/api/config -d 'ircut=day&persist=0'
```

`ircut=keep` 也会把 aetuner 切到的夜间切回白天，之后不再管这个引脚。

关掉机内 3D 降噪，确认后再打开：

```sh
curl -X POST http://192.168.1.138:8899/api/config -d 'nr3d=off&persist=0'
curl http://192.168.1.138:8899/api/nr3d         # on 应为 0，attr 的第 6 个数（字 5）为 0
cat /proc/umap/vpss                             # 设备上：VPSS GRP ATTR 和 VPSS NR PARAM 的 NrEn 为 N
curl -X POST http://192.168.1.138:8899/api/config -d 'nr3d=keep&persist=0'
```

`nr3d=keep` 会把 aetuner 关掉的 3DNR 打开，之后只读不写。

恢复出厂效果，之后重新接管：

```sh
curl -X POST http://192.168.1.138:8899/api/restore
curl -X POST "http://192.168.1.138:8899/api/enable?on=1"
```

设置了 token 时：

```sh
curl -H 'X-Token: <token>' http://192.168.1.138:8899/api/status
curl "http://192.168.1.138:8899/api/status?token=<token>"
```

在设备本机（lo 未启用也可用）：

```sh
/app/bin/aetuner --http GET /api/status
/app/bin/aetuner --http POST /api/restore
```

### 给客户端开发者的建议

- 轮询 `/api/status`（1 秒）展示实时状态；`/api/effective` 10 秒左右一次，或在提交改动后调用一次。
- 提交时只发改动过的键。不想改的项不要发，发 `keep` 会主动放弃 aetuner 对这一项的控制。
- 提交后展示返回里的 `applied`、`saved`、`restart_required`、`hcg_applied` 和 `target.note`。
- 注意 `persist` 的默认值不同：`POST /api/config` 默认**保存**，`/api/restore` 和 `/api/enable` 默认**不保存**。
- 400 的 `error` 是给人看的英文说明，可以直接显示。
