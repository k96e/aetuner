# IRCUT.md：IR-CUT 滤光片的软硬件情况和手动切换

适用设备：优络 F3-T-S / UD-6231FWA-E（Hi3516AV200 + IMX385，robcat v3.6.8NF，md5 `019f364a000b3161e1f00b41645246ee`）。

结论：

- IR-CUT 由 **GPIO7_7** 单脚电平控制：**1 = 白天（滤光片挡上），0 = 夜间（滤光片移开）**。2026-12-15 现场写 0 时能听到切换声，AWB 的 R 增益随之下降（§4）。
- 这台机器**没有自动日夜切换**：没有光敏器件，robcat 开机强制切到白天一次之后就不再管这个引脚。App / 云端的日夜设置只保存配置，不会执行。
- 手动切换只需写一个寄存器：`devmem 0x12147200 32 0x00`（夜）/ `0x80`（日），见 §3。

反汇编摘录和数据见 `re/evidence/robcat_ircut_excerpts.txt`（capstone 反汇编，地址都是 robcat 的虚拟地址）。

## 1. 硬件

| 项目 | 情况 | 依据 |
|---|---|---|
| IR-CUT 控制脚 | GPIO7_7（PL061，基址 0x12147000；pinmux 0x120400F0 = 0，即 GPIO 功能），输出 | robcat 外设配置 `+0x670/+0x674`；现场 DIR 0x12147400 = 0x80 |
| 驱动方式 | 类型 2：单脚电平，保持即可，不需要脉冲。白天 = 1，夜间 = 0 | `prph_ircut_switch`；现场写 0 有切换声 |
| GPIO1_3 | 初始化时置 0 并保持（配置里的“A 脚”），类型 2 下切换时不再动它，用途不明 | `prph_io_init` 类型 2 分支；现场 GPIO1 DIR bit3 = 1，DATA bit3 = 0 |
| 红外补光灯 | robcat 配置里未启用（`+0x684 = 0`），没有受控的 IR 灯 | 外设配置 |
| 光敏 / ADC | 无：`build.config` 中 `hw.lightdetect = 0`，没有加载 lsadc 驱动，也没有设备节点 | `/xparam/customized/build.config`、`lsmod`、`/dev` |

robcat 的板级 GPIO 表（0x427e30，板型 3，共 7 项）还声明了 GPIO3_4、3_5、4_2、7_4、7_6，但在本机配置里，IR-CUT、IR 灯、LED、复位键这几项中只有 IR-CUT 是启用的。7_4 / 7_6 的 pinmux 为 1（不是 GPIO 功能），所以写 GPIO7 的 bit7 不会影响它们。

## 2. robcat 的行为

### 2.1 GPIO 访问

robcat 不经过 `/sys/class/gpio`，而是 `open("/dev/mem")` 后 mmap PL061 寄存器，直接读写（所以 sysfs 里看不出引脚被占用）：

| 函数 | 作用 |
|---|---|
| 0x17368 | 按板型选表（参数 3 → 0x427e30），打开 `/dev/mem` |
| 0x1764c / 0x174dc | 写 pinmux，mmap GPIO 组 |
| 0x178c4 | 设为输出：`DIR(0x400) |= 1<<pin` |
| 0x179b8 | 写电平：`*(base + (1 << (pin + 2))) = val << pin`（PL061 的掩码数据地址，只影响这一位） |
| 0x177f0 | 读电平 |

外设配置结构体在 0x42eff0（.data 初值；2026-12-15 读运行中 robcat 的 `/proc/<pid>/mem`，值相同）：

| 偏移 | 值 | 含义 |
|---|---|---|
| +0x654 | 1 | IR-CUT 启用 |
| +0x658 | 2 | IR-CUT 类型（0、1 为双脚脉冲，2 为单脚电平，3 为无） |
| +0x65c / +0x660 | 1 / 3 | A 脚 = GPIO1_3 |
| +0x668 | 0 | A 脚初始值 |
| +0x670 / +0x674 | 7 / 7 | B 脚 = GPIO7_7 |
| +0x67c / +0x680 | 1 / 0 | B 脚白天值 / 夜间值 |
| +0x684 | 0 | IR 灯未启用 |
| +0x6a0 / +0x6d0 | 0 / 0 | LED、复位键未启用 |

### 2.2 时序

```
开机
  prph_io_init（类型 2，0x18850）
      GPIO1_3 = 0；GPIO7_7 = 0（夜）；usleep(200ms)；GPIO7_7 = 1（日）
  media_sys_init（0x1d26c）
      按日夜状态 [0x438af8] 选择 Sony385_SetDayParam 或 SetNightParam，再调用 0x1a8c0
  prph_thread（任务入口 0x18a74，只执行一次）
      puts("===== DAY MODE =====")
      prph_ircut_switch(0)      → GPIO7_7 = 1
      irled_switch(0)           → IR 灯未启用，直接返回 -1
      0x1c578(0)                → ISP 白天参数 + 彩色
      return                    （线程结束，本机线程列表里没有它）
之后
  只有收到 exipc 命令 SET_IR_SWITCH（do_robcat_cmd，0x2b984）才会再次切换：
      prph_ircut_switch(m)、irled_switch(m)、0x1c578(m)，m = 请求值 != 0
```

- `prph_ircut_switch(mode)`（0x18210）：类型 2 时，mode ≠ 0 写 B 脚夜间值 0，mode = 0 写 B 脚白天值 1。类型 0 / 1 是 A、B 两脚各打 200ms 的脉冲，本机不走这个分支。
- `0x1c578(mode)`：日夜状态有变化时记录时间；mode = 0 调用传感器操作表的白天参数（`Sony385_SetDayParam`），否则调用夜间参数；最后调用 0x1a8c0。
- `0x1a8c0`（`set_night_vision`）**只改饱和度**：夜间 `enOpType = MANUAL, u8Saturation = 0`（黑白），白天 `enOpType = AUTO`。它不碰 IR-CUT。`ROBCAT_ANALYSIS.md` §2 原先把它写成了“IR-CUT 和 IR 灯”，已更正。

### 2.3 不起作用的入口

| 入口 | 实际效果 |
|---|---|
| App / 云端 `set_ircut_req`（type = auto/day/night/manual，sensitivity，ircut_switch，irled_switch） | 处理函数（约 0x478f8 起）调用 0x1dc70 → 0x17348，后者经函数指针 0x437d54 回调，**运行时为 NULL**（2026-12-15 读进程内存确认），然后只保存参数。不会切换 |
| ONVIF `IrCutFilter` | ONVIF imaging 是空壳（见交接文档） |
| 光敏 / ADC 阈值（配置键 `adc_threshold_*`） | 只被解析，没有光敏读取循环 |

所以“切完 IR-CUT 就不管了”是设计如此：这个固件没有自动日夜判断，开机后一直停在白天，直到有人发 `SET_IR_SWITCH`。

## 3. 手动切换

### 3.1 读状态

```sh
devmem 0x121473fc      # GPIO7 数据：bit7（0x80）= 1 白天 / 0 夜间
devmem 0x12147400      # GPIO7 方向：bit7 应为 1（输出）
```

### 3.2 切换（推荐：写 GPIO7_7）

```sh
devmem 0x12147200 32 0x00   # 夜间：移开滤光片
devmem 0x12147200 32 0x80   # 白天：放回滤光片
```

0x12147200 = GPIO7 基址 + (1 << (7 + 2))，是 PL061 只对应 bit7 的掩码数据地址：写入时硬件只改 bit7，同组其他引脚不受影响，也不需要先读后写，所以不会和 robcat 抢写。robcat 自己也是这样写的（0x179b8）。`himm 0x12147200 0x80` 效果相同。

也可以用 sysfs（gpio 编号 7 × 8 + 7 = 63：`echo 63 > /sys/class/gpio/export`，再写 `value`），但没有现场试过，devmem 更直接，也不改方向。

### 3.3 效果和限制

- **只动滤光片**。ISP 仍是白天参数，饱和度仍是自动，所以夜间状态下画面会带红紫色偏（近红外进入 R 通道），AWB 会部分拉回。需要黑白时另设饱和度（`HI_MPI_ISP_SetSaturationAttr` 手动 0，robcat 的 0x1a8c0 就是这样做的）。
- **robcat 不会改回**：开机那次之后它不再写这个引脚，除非收到 `SET_IR_SWITCH`。
- **重启恢复白天**：开机流程最后总是强制白天。
- **与 aetuner 不冲突**：写 GPIO 不触发 robcat 的 `SetDayParam` / `SetNightParam`，曝光接管不受影响。反过来，如果用 `SET_IR_SWITCH` 切换，robcat 会改 SysGain / ISPDGain 上限（夜）或重写快门上限和路线（日），aetuner 会在一个轮询周期内写回（见 `ROBCAT_ANALYSIS.md`）。
- 星空监视：IMX385 对近红外敏感，移开滤光片能多收一些光；本机没有受控的 IR 补光，收益取决于环境中的近红外。

## 4. 现场记录（2026-12-15，192.168.1.139）

| 步骤 | GPIO7 数据 | AWB R 增益（Gain0） | 色温 | 画面平均 RGB |
|---|---|---|---|---|
| 切换前（robcat 开机后的白天状态） | 0x80 | 0x204 | 4878 K | 89.8 / 91.3 / 90.1 |
| `devmem 0x12147200 32 0x00` 之后 | 0x00 | 0x15c | 3968 K | 94.5 / 95.2 / 94.4 |

- 写 0 时能听到切换声（用户确认），方向寄存器不变（0x80）。
- AWB 的 R 增益明显下降，与“近红外进入 R 通道”一致。
- 两次 AE 数据相隔约 15 分钟（模拟增益 31744 → 15858，曝光行数 2502 → 1349），中间场景亮度可能有变化，不能据此算出移开滤光片后的进光增益。要量化，需要在同一场景下几秒内做 日 → 夜 → 日 的背靠背采样。

## 5. 未做的事

- `SET_IR_SWITCH` 的 exipc 报文格式没有逆向，所以还不能用它做“完整切换”（滤光片 + ISP 夜间参数 + 黑白）。
- 黑白夜视（夜间同时把饱和度设为手动 0）没有做。

## 6. aetuner 中的开关（1.5.0）

已做进 aetuner：配置项 `ircut=keep|day|night`，网页“IR-CUT 滤光片”一栏，`GET /api/ircut`（详见 `README.md` 第 0d 节）。

- 和 robcat 一样 mmap `/dev/mem` 写掩码地址 `0x12147200`；因为 robcat 开机后不再写这个引脚，写后**不回读、不轮询**，只在读状态（`/api/status`、`/api/effective`、`/api/ircut`）时读一次 `0x121473fc`。
- 第一次访问先检查方向寄存器 `0x12147400` 的 bit7 是 1（输出），否则停用开关、不写。
- 与 HCG 一样：`ircut=keep`、停止接管、退出时把 aetuner 切到的夜间切回白天；状态文件记录 `gpio.ircut_night=1`，kill -9 后重启也能切回。
