# 编译指南

本文按实际跑通的步骤写成：在一台干净的 Ubuntu 24.04 x86_64 上，从本仓库出发，生成设备可用的 `bin/aetuner`、`bin/aeprobe`、`bin/aetuner-mock`、`bin/aegrab`，并在 qemu 里用设备自己的 uClibc 和海思库跑完全部测试。

## 1. 工具链是怎么组成的

没有用海思原厂的 `arm-hisiv500-linux`，而是用 Ubuntu 软件源的交叉编译器，再配上设备自己的 C 库和海思库：

| 组成 | 来源 | 位置 |
|---|---|---|
| 编译器 | Ubuntu `gcc-arm-linux-gnueabi`（gcc 13），`-mcpu=cortex-a7 -mfloat-abi=softfp -mfpu=neon-vfpv4 -marm` | 系统包 |
| C 库头文件 | uClibc **v0.9.33.2** 源码，只拷贝头文件（`unifdef -U_LIBC`，去掉 `*_hidden_proto`），不执行 uClibc 的构建系统 | `ext/uClibc`（bootstrap 拉取，按 commit 固定） |
| `bits/uClibc_config.h` | 手写，按设备 `libuClibc-0.9.33.2.so` 导出的符号还原配置 | `toolchain/uClibc_config.h` |
| 启动代码 | 手写的 `crt1.S`，调用 `__uClibc_main` | `toolchain/crt1.S` |
| 链接用的库 | **只用设备上的原件**：uClibc 运行库、7 个海思 MPI/ISP/AE 库；不链接宿主机的 glibc，libgcc 静态链入 | `devroot/`（已在仓库里） |
| 海思库的 SONAME | 设备的 `ld-uClibc` 不认 RUNPATH，所以链接时用的副本把 SONAME 改成 `/app/lib/<名字>.so`（`patchelf`），二进制里的 NEEDED 就是绝对路径。设备上的库本身不动 | `toolchain/sysroot/linkabs` |
| libjpeg-turbo | **3.1.0**（commit `20ade4de…`），只给 aegrab 的 JPEG 输出用。`toolchain/mkjpeg.sh` 用上面的包装脚本和 cmake 交叉编译成静态库（Neon intrinsics，不带 TurboJPEG API、算术编码和工具），aegrab 静态链接，设备上不需要新增任何库。许可证见 `licenses/libjpeg-turbo/` | `ext/libjpeg-turbo`（bootstrap 拉取，按 commit 固定）→ `ext/jpeg-arm` |
| 海思 SDK 头文件 | 不参与编译。`src/ae_abi.h`、`src/isp_abi.h` 只摘录用到的类型，偏移按设备库的反汇编确定；HIVIEW（openhisilicon）的 V1.0.5.0 头文件只用于 `make abicheck` 交叉核对 | `ext/HIVIEW`（可选） |

组装工作由这几个脚本完成：`toolchain/bootstrap.sh`（拉源码、检查工具）→ `toolchain/mksysroot.sh`（生成 `toolchain/sysroot` 和 `crt1.o`）→ `toolchain/mkjpeg.sh`（生成 `ext/jpeg-arm/lib/libjpeg.a`）→ 编译时的包装脚本 `toolchain/armuc-gcc`。

## 2. 步骤

```bash
sudo apt install gcc-arm-linux-gnueabi qemu-user unifdef patchelf busybox git python3 cmake libjpeg-turbo8-dev
```

`cmake` 用来编译 libjpeg-turbo；`libjpeg-turbo8-dev` 只有 `make native-test`（宿主机 gcc）需要。

```bash
git clone https://github.com/k96e/aetuner && cd aetuner
```

```bash
sh toolchain/bootstrap.sh --hiview
```

`bootstrap.sh` 会检查宿主机工具，把 uClibc v0.9.33.2 拉到 `ext/uClibc` 并核对 commit（`e12ceeed5a1a…`），把 libjpeg-turbo 3.1.0 拉到 `ext/libjpeg-turbo` 并核对 commit（`20ade4dea958…`）。带 `--hiview` 时还会稀疏拉取 HIVIEW 的 `mod/mpp/3519/inc/hisisdk`（只有 `make abicheck` 需要），最后运行 `mksysroot.sh` 和 `mkjpeg.sh`。已经 bootstrap 过的目录，再运行一次 `bootstrap.sh`（或只运行 `sh toolchain/mkjpeg.sh`）就能补上 libjpeg-turbo。需要访问 github.com，约 1 分钟。`ext/`、`toolchain/sysroot/`、`toolchain/crt1.o`、`build/` 都在 `.gitignore` 里。

```bash
make
```

生成 `build/` 下带符号的版本，以及 `bin/` 下 strip 过的版本（默认用 `arm-linux-gnueabi-strip`）。

```bash
make test
```

先用 `qemu-arm -L devroot` 跑单元测试，再跑 `tests/qemu_integration.py`。第 5 节会直接运行完整的 `aetuner`（会加载 7 个海思库），确认在 qemu 里没有 `/dev/isp_dev` 时能干净地退出。

```bash
make abicheck SDK_INC=$PWD/ext/HIVIEW/mod/mpp/3519/inc/hisisdk
```

```bash
busybox sh tests/onsite_selftest.sh .
```

```bash
sh tests/onsite_flow.sh . devroot 1
```

最后两条是现场脚本的离线测试。`onsite_flow.sh` 的第三个参数是 03 守护阶段的分钟数（默认 3）。

不装 ARM 工具链也能先验证逻辑：`make native-test` 用宿主机 gcc 编译单元测试和 aetuner-mock，跳过需要 ARM 二进制的第 5、5b 节。

## 3. 本仓库实测结果（Ubuntu 24.04，gcc 13.3.0）

| 项目 | 结果 |
|---|---|
| 重现 1.1.0 | 用同一套脚本编译 1.1.0 的源码（commit `55af2f4`），`bin/` 三个文件与 1.1.0 发布包**逐字节相同**（md5 与当时的 `MD5SUMS.device` 一致：aetuner `85d42173…`、aeprobe `3e5e6a20…`、aetuner-mock `4a1323de…`） |
| 1.2.0 编译 | 无警告。sysroot 放在不同路径下编出来的结果也逐字节相同。md5：aetuner `48f8197b39a322ffc6f7470d33429f0a`、aeprobe `71f29059c6632c92ba1a1a2105ae3369`、aetuner-mock `fbd7a75bb3d02a02c495dae5ea8a74d1`（也写在 `MD5SUMS.device` 里） |
| 1.3.0 编译 | 无警告。md5：aetuner `598d44951ea0645edcafb90ad48dba4d`、aeprobe `edec4b6e70f82b5e28516bc761d1d019`、aetuner-mock `af0f419e9ae58394c3817a0f7d0a0eac`（也写在 `MD5SUMS.device` 里） |
| 1.4.0 编译 | 无警告，重复编译结果逐字节相同。同一环境先重编 1.3.0 的源码，三个文件与上一行的 md5 逐字节相同。md5：aetuner `27c11a6c1a474bfe91231fd6b5010f4a`、aeprobe `35cd01c953ca2327ac147fb3bf387365`、aetuner-mock `efa5c4f3b746a3fdc56cbddc3a9c5054`（也写在 `MD5SUMS.device` 里） |
| 1.5.0 编译 | 无警告，重复编译结果逐字节相同。同一环境先重编 1.4.0 的源码，三个文件与上一行的 md5 逐字节相同。md5：aetuner `e614d0ee37b8e22bb0369d4b13f5406d`、aeprobe `2a29b1a8c642622ee8d41351dba2e917`、aetuner-mock `627c157164a4ed7b9623948e512160cf`（也写在 `MD5SUMS.device` 里） |
| 1.6.0 编译 | 无警告，重复编译结果逐字节相同。同一环境先重编 1.5.0 的源码，三个文件与上一行的 md5 逐字节相同。md5：aetuner `ef20176195b704af6d09f9ecb04ac085`、aeprobe `f5bffbe3b54bf6e9ff4f2add2ea7f83f`、aetuner-mock `87cc697042938d040aa2564a0f53327b`（也写在 `MD5SUMS.device` 里） |
| aegrab 1.0.3 编译 | 无警告，`make clean && make` 两次结果逐字节相同（1.0.0 `913752d7…`，1.0.1 `6682829a…`，1.0.2 `c82ed64e11e9197e3a4cd303615718ee`）。合并 1.6.0 后，aetuner、aeprobe、aetuner-mock 与上一行（1.6.0）的 md5 逐字节相同（`util.c` 的日志前缀改为编译期宏，aetuner 的展开结果不变）。md5：aegrab `64ac56ae6312013d198431760253c05c`（也写在 `MD5SUMS.device` 里） |
| aegrab 1.1.0 编译 | 无警告，`make clean && make` 两次结果逐字节相同。aetuner、aeprobe、aetuner-mock 与 1.6.0 的 md5 逐字节相同（HTTP 服务在新文件 `src/grab_srv.c` 里，不动 `http.c`）。md5：aegrab `8ab11f550c84444dd3e166a829473423`（也写在 `MD5SUMS.device` 里） |
| aegrab 1.2.0 编译 | 无警告，`make clean && make` 两次结果逐字节相同。同一环境先重编 1.1.0 的源码，`bin/` 四个文件与提交的 1.1.0 逐字节相同；1.2.0 的 aetuner、aeprobe、aetuner-mock 仍与 1.6.0 逐字节相同（DNG 在新文件 `src/grab_dng.c` 里，只进 aegrab）。md5：aegrab `a36b36d2a2ca0c416218f660416ac2a3`（也写在 `MD5SUMS.device` 里） |
| aegrab 1.3.0 编译 | 无警告，`make clean && make` 两次结果逐字节相同；libjpeg-turbo 放在不同路径下编出来的 `libjpeg.a`（md5 `e4ff62c6923996c23916c810377923bc`）和 aegrab 也逐字节相同。同一环境先重编 1.6.1 + aegrab 1.2.0 的源码，`bin/` 四个文件与提交的版本逐字节相同；1.3.0 的 aetuner、aeprobe、aetuner-mock 仍与 1.6.1 逐字节相同。aegrab 从 58 KB 变为 300 KB（strip 后），增加的几乎都是 libjpeg-turbo。md5：aegrab `aeaa971a3ce37636e613589868bcb555`（也写在 `MD5SUMS.device` 里） |
| 1.6.2 + aegrab 1.3.1 编译 | 重复编译结果逐字节相同。同一环境先重编 1.6.1 + aegrab 1.3.0 的源码：aetuner、aeprobe、aetuner-mock 与提交的版本逐字节相同，aegrab 只差 2 个字节，是 libjpeg-turbo 写入的编译日期（`build 20261219` / `20261222`），所以换一天编译 aegrab 的 md5 会变。md5：aetuner `99a0e5a0c224b82c66ed9c95e4a3b01b`、aeprobe `4f1d86b5be5ccb00fb9a89c1d5598433`、aetuner-mock `d518706c414c5909294dbf4aa25f61f2`、aegrab `bc310fa227a19f2f7521a62e76f6b3cc`（也写在 `MD5SUMS.device` 里） |
| `make test`（1.6.2 + aegrab 1.3.1） | 单元测试 473/473，qemu 集成测试 300/300 |
| `make test`（aegrab 1.3.0） | 单元测试 415/415，qemu 集成测试 296/296（新增第 5d 节）；`make native-test` 为 415/415、231/231 |
| `make test` | 单元测试 346/346，qemu 集成测试 272/272（含第 5、5b、5c 节；aegrab 1.1.0 时为 302/302、257/257；aegrab 1.0.3 时为 264/264、246/246，1.6.0 时为 233/233、232/232，1.5.0 时为 212/212、199/199，1.4.0 时为 202/202、173/173，1.3.0 时为 159/159，1.2.0 时为 187/187、130/130） |
| `make abicheck` | 通过：HIVIEW 头文件与设备库反汇编得到的 65 项 AE 偏移、44 项 ISP 偏移全部一致；1.6.0 起另有 VPSS 组属性的大小、13 个字段偏移和 2 个 ioctl 大小（ABI_CHECK §12） |
| `onsite_selftest.sh` / `onsite_flow.sh` | 0 失败 |

检查生成的二进制：

```bash
arm-linux-gnueabi-readelf -lW bin/aetuner | grep interpreter
```

```bash
arm-linux-gnueabi-readelf -dW bin/aetuner | grep -E 'NEEDED|RUNPATH'
```

```bash
arm-linux-gnueabi-readelf --dyn-syms -W bin/aeprobe | grep -c HI_MPI_ISP_Set
```

应分别看到：解释器 `/lib/ld-uClibc.so.0`；NEEDED 是 `/app/lib/lib_hiae.so` 等 7 个绝对路径，加上 `libm.so.0 libpthread.so.0 libdl.so.0 libc.so.0`，RUNPATH 是 `/app/lib`；aeprobe 的 Set 符号数为 `0`（它是只读的）。`readelf -V` 里不应出现任何 `GLIBC_` 版本。

## 4. 用完整的设备导出代替 devroot

`devroot/` 只放了构建和测试必需的文件（清单和 md5 见 `devroot/README.md`）。如果要用一份新的设备导出（例如别的固件版本）：

```bash
sh toolchain/prep_rootfs.sh device_files.zip ../rootfs
```

```bash
ROOTFS=$PWD/../rootfs sh toolchain/bootstrap.sh
```

```bash
make clean && make && make test ROOTFS=$PWD/../rootfs
```

**zip 包会丢符号链接。** 在 Windows 上打的 zip 里，`lib/libc.so.0`、`ld-uClibc.so.0`、`libm.so.0` 等都是 0 字节文件。直接拿来用，链接时会报 `undefined reference to 'strerror'`、`'perror'`、`'dlerror'`，qemu 也起不来。`prep_rootfs.sh` 会把它们还原成 uClibc 的标准链接（`libc.so.0 -> libuClibc-0.9.33.2.so` 等），设备上的库文件本身不动。

## 5. 常见问题

| 现象 | 原因与处理 |
|---|---|
| `undefined reference to strerror/perror/dlerror`，以及 `libc.so.0, needed by ... not found` | 链接目录里的 `libc.so.0` 等是空文件（zip 导出）。用 `prep_rootfs.sh` 处理后重新运行 `bootstrap.sh` |
| `uClibc source not found` | 没有运行 `bootstrap.sh`，或者 `ext/uClibc` 被删了 |
| `ext/uClibc is at ..., expected ...` | `ext/uClibc` 不是 v0.9.33.2，删掉 `ext/uClibc` 后重新运行 bootstrap |
| qemu 里每次都打印 `cache '/etc/ld.so.cache' is corrupt` | `make test` 会在 `devroot/etc/` 下写一个空的 uClibc 缓存来避免这个提示；手动运行 qemu 前先 `make test` 一次 |
| 想用海思的 `arm-hisiv500-linux` | 运行 `make CC=arm-hisiv500-linux-gcc STRIP=arm-hisiv500-linux-strip`。`MPILIBS` 仍然需要 `toolchain/sysroot/linkabs`，所以先运行 bootstrap |
| `make abicheck` 报偏移不一致 | 说明给的 SDK 头文件和设备库对不上。以 `src/abi_expect.h`、`src/isp_abi_expect.h`（来自设备库反汇编）为准，见 ABI_CHECK §2、§11 |

## 6. 部署

把 `bin/aetuner`（和需要时的 `bin/aeprobe`）放到设备的 `/app/bin/`，配置文件是 `conf/aetuner.conf`。现场测试和安装流程见 `onsite/ONSITE_TEST.md`（01 探测 → 02 单次 → 03 守护 → 04 安装，99 回滚）。
