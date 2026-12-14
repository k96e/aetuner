# devroot：编译和 qemu 测试用的设备文件（最小集）

来源：设备导出包 `device_files.zip`（md5 `015070b4c73ede668c5603959532eb4d`），设备是 Hi3516AV200 + IMX385，robcat v3.6.8NF。这里只放构建和测试**必需**的文件，全部原样拷贝，没有改动：

| 路径 | 用途 |
|---|---|
| `lib/`（uClibc 0.9.33.2 运行库、`ld-uClibc`、`libgcc_s.so.1`） | 链接目标（`toolchain/sysroot/linklib`），以及 `qemu-arm -L devroot` 的动态库根目录 |
| `app/lib/` 的 7 个海思库：`lib_hiae` `libisp` `libmpi` `lib_hidefog` `libVoiceEngine` `libupvqe` `libdnvqe` | aetuner / aeprobe 直接链接的库（`MPILIBS`），也是 ABI_CHECK 反汇编的对象 |
| `app/scripts/app_start.sh` | `tests/onsite_selftest.sh` 用它测试 04 安装 / 99 回滚 |

`lib/` 下的 `*.so.0` 是**符号链接**（uClibc 的标准布局）。设备导出的 zip 包丢了符号链接，变成 0 字节文件，`toolchain/prep_rootfs.sh` 会把它们还原成链接；这里已经是还原后的结果。

没有放进来的：robcat、传感器库、其他海思库、配置、脚本和设备快照（构建和测试都用不到）。需要完整导出时用 `sh toolchain/prep_rootfs.sh device_files.zip <目录>`，再以 `ROOTFS=<目录>` 运行 `toolchain/mksysroot.sh` 和 `make test`。

海思的库属于 Hi3519V101 SDK，版权归海思所有；uClibc 运行库是 LGPL-2.1。

## 校验（md5）

```
a24a34175f40e6a360d2cffa0e465e6a  app/lib/libVoiceEngine.so
3a9bb2ddd78dd8f558c179e94b739647  app/lib/lib_hiae.so
e2d2a892f325ca705ea5f9a1f616412f  app/lib/lib_hidefog.so
5a4c38b3592558521c94723a9518a3c5  app/lib/libdnvqe.so
4d4e6518036dcd8836339efa4d43feb0  app/lib/libisp.so
d2de8ab145de5cf023ba480179d5e41c  app/lib/libmpi.so
a6588aad00ad64567ede95a6c64f2ab1  app/lib/libupvqe.so
7f36f2145109b3a6429e9b83de9556c3  app/scripts/app_start.sh
5210acb32a971158d213dea22c9f7621  lib/ld-uClibc-0.9.33.2.so
5e9eaa8285509533cd6de28bad75ccc6  lib/libcrypt-0.9.33.2.so
4234cb8b82faaeb515f3c42550b66f37  lib/libdl-0.9.33.2.so
cf9ba84e73fbd74a35409f586cb3d499  lib/libgcc_s.so.1
b703c505b399acb5557acf7322e891dc  lib/libm-0.9.33.2.so
6e7df5552423d19c36707c54e002e82f  lib/libnsl-0.9.33.2.so
f1d5ef592c4bcc46998b850072084f31  lib/libpthread-0.9.33.2.so
527b91293aea4c51b56f6fa942a728d6  lib/libresolv-0.9.33.2.so
04354c5da8488a5660f2dba151891ae7  lib/librt-0.9.33.2.so
359026d25923fb1f37136e6393ca8175  lib/libthread_db-0.9.33.2.so
41d26b449042f55ccac4abf907551091  lib/libuClibc-0.9.33.2.so
add36be31d2b59a4d75ea44eb457233d  lib/libutil-0.9.33.2.so
```
