# aetuner - build for Hi3516AV200/Hi3519V101 (ARM Cortex-A7/A17, uClibc 0.9.33.2, softfp)
#
#   sh toolchain/bootstrap.sh  -> one-time: fetch uClibc headers + libjpeg-turbo, build toolchain/sysroot and
#                                 ext/jpeg-arm (static libjpeg for aegrab's JPEG output) (BUILD.md)
#   make            -> build/aetuner build/aeprobe build/aetuner-mock build/aegrab (+ stripped copies in bin/)
#   make test       -> unit tests + qemu integration tests (needs qemu-arm, curl, python3)
#   make native-test -> the same with the host gcc (no ARM toolchain / rootfs / qemu)
#   make abicheck   -> compile-time check of SDK headers vs device-derived offsets (needs SDK_INC)
#   make webui      -> regenerate src/webui.h from src/webui.html (the page served at GET /)
#
# CC must produce uClibc 0.9.33.2 binaries.  The reference build uses the
# wrapper in toolchain/ (see README "Toolchain"); arm-hisiv500-linux-gcc works too:
#   make CC=arm-hisiv500-linux-gcc SYSROOT_LIB=...
ifeq ($(origin CC),default)
CC      = $(CURDIR)/toolchain/armuc-gcc
endif
STRIP   ?= arm-linux-gnueabi-strip
ROOTFS  ?= $(CURDIR)/devroot
SDK_INC ?=

ARCHFLAGS = -mcpu=cortex-a7 -mfloat-abi=softfp -mfpu=neon-vfpv4
CFLAGS  ?= -O2
CFLAGS  += $(ARCHFLAGS) -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
           -fno-strict-aliasing -fno-short-enums -ffunction-sections -fdata-sections -Isrc
LDFLAGS += -Wl,--gc-sections -Wl,-rpath,/app/lib -Wl,--enable-new-dtags
# lib_hiae needs IO_* (libisp) and HI_MPI_SYS_Mmap (libmpi); libisp needs lib_hidefog;
# libmpi needs the audio libs, libm and libpthread.  None of them has DT_NEEDED for
# the others, so the executable must carry all of them (no --as-needed).
MPILIBS  = -L$(CURDIR)/toolchain/sysroot/linkabs -Wl,--no-as-needed -l_hiae -lisp -lmpi -l_hidefog -lVoiceEngine -lupvqe -ldnvqe -lm -lpthread -ldl
# aegrab only calls libmpi (VI / VPSS / SYS): no ISP / AE library.  libjpeg-turbo (JPEG output) is linked
# statically from ext/jpeg-arm (toolchain/mkjpeg.sh); nothing new is needed on the device.
JPEG_DIR ?= $(CURDIR)/ext/jpeg-arm
JPEG_INC  = -I$(JPEG_DIR)/include
JPEG_LIB  = $(JPEG_DIR)/lib/libjpeg.a
GRABLIBS = $(JPEG_LIB) -L$(CURDIR)/toolchain/sysroot/linkabs -Wl,--no-as-needed -lmpi -lVoiceEngine -lupvqe -ldnvqe -lm -lpthread -ldl

COMMON   = src/util.c src/config.c src/ae_logic.c src/isp_proc.c src/isp_mod.c
TUNER    = src/aetuner.c src/http.c src/backends.c src/be_mock.c src/sns.c src/ircut.c src/vpss.c $(COMMON)
GRAB     = src/aegrab.c src/grab.c src/grab_srv.c src/grab_dng.c src/grab_jpeg.c src/util.c
GRABT    = src/grab.c src/grab_srv.c src/grab_dng.c src/grab_jpeg.c
# the unit tests make single allocations fail and look for leaks / double frees (tests/unittest.c)
UT_WRAP  = -Wl,--wrap=malloc,--wrap=realloc,--wrap=free
HDRS     = $(wildcard src/*.h)

all: build/aetuner build/aeprobe build/aetuner-mock build/aegrab bin

build:
	mkdir -p build

build/aetuner: $(TUNER) src/be_mpi.c src/be_vreg.c src/vreg_map.c $(HDRS) | build
	$(CC) $(CFLAGS) -o $@ $(TUNER) src/be_mpi.c src/be_vreg.c src/vreg_map.c $(LDFLAGS) $(MPILIBS)

build/aeprobe: src/aeprobe.c src/be_mpi.c src/vreg_map.c $(COMMON) $(HDRS) | build
	$(CC) $(CFLAGS) -DAE_NO_MOCK -DAE_MPI_READONLY -o $@ src/aeprobe.c src/be_mpi.c src/vreg_map.c $(COMMON) $(LDFLAGS) $(MPILIBS)

build/aetuner-mock: $(TUNER) $(HDRS) | build
	$(CC) $(CFLAGS) -DAE_NO_MPI -DAE_NO_VREG -o $@ $(TUNER) $(LDFLAGS)

build/aegrab: $(GRAB) $(HDRS) $(JPEG_LIB) | build
	$(CC) $(CFLAGS) $(JPEG_INC) -DAE_LOG_NAME='"aegrab"' -o $@ $(GRAB) $(LDFLAGS) $(GRABLIBS)

build/ae_unittest: tests/unittest.c src/vpss.c $(GRABT) $(COMMON) $(HDRS) $(JPEG_LIB) | build
	$(CC) $(CFLAGS) $(JPEG_INC) -DAE_NO_MPI -DAE_NO_VREG -o $@ tests/unittest.c src/vpss.c $(GRABT) $(COMMON) $(UT_WRAP) $(LDFLAGS) $(JPEG_LIB) -lm

$(JPEG_LIB):
	@echo "missing $(JPEG_LIB): run sh toolchain/bootstrap.sh (or toolchain/mkjpeg.sh)"; exit 1

bin: build/aetuner build/aeprobe build/aetuner-mock build/aegrab
	mkdir -p bin
	for f in aetuner aeprobe aetuner-mock aegrab; do cp build/$$f bin/$$f && $(STRIP) --strip-all bin/$$f; done

abicheck:
	@test -n "$(SDK_INC)" || { echo "set SDK_INC=<Hi3519V101 mpp/include>"; exit 1; }
	$(CC) $(CFLAGS) -fsyntax-only -I$(SDK_INC) tests/abi_sdkcheck.c && echo "abicheck: SDK headers match device offsets"

test: all build/ae_unittest webui-check
	@# empty uClibc ld.so.cache in the qemu root: otherwise qemu falls back to the host's glibc cache
	@# and ld-uClibc prints "cache '/etc/ld.so.cache' is corrupt" on stderr of every run
	@[ -f $(ROOTFS)/etc/ld.so.cache ] || { mkdir -p $(ROOTFS)/etc && printf 'ld.so-1.7.0\000\000\000\000\000\000' > $(ROOTFS)/etc/ld.so.cache; }
	qemu-arm -L $(ROOTFS) build/ae_unittest tests/proc_umap_isp.txt
	python3 -I tests/qemu_integration.py --rootfs $(ROOTFS) --bin bin

# host build (gcc of the build machine, no rootfs / qemu needed): unit tests + mock daemon
# + the integration tests that do not need the ARM binaries.  libjpeg: the host's
# (Ubuntu: apt install libjpeg-turbo8-dev), HOST_JPEG_CFLAGS / HOST_JPEG_LIBS to override
HOSTCC     ?= gcc
HOSTCFLAGS  = -O2 -std=gnu99 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
              -fno-strict-aliasing -fno-short-enums -Isrc -DAE_NO_MPI -DAE_NO_VREG
HOST_JPEG_CFLAGS ?=
HOST_JPEG_LIBS   ?= -ljpeg
native-test: webui-check
	mkdir -p build/host/bin
	$(HOSTCC) $(HOSTCFLAGS) $(HOST_JPEG_CFLAGS) -o build/host/ae_unittest tests/unittest.c src/vpss.c $(GRABT) $(COMMON) $(UT_WRAP) $(HOST_JPEG_LIBS) -lm
	$(HOSTCC) $(HOSTCFLAGS) -o build/host/bin/aetuner-mock $(TUNER)
	build/host/ae_unittest tests/proc_umap_isp.txt
	python3 -I tests/qemu_integration.py --native --bin build/host/bin

# web page: edit src/webui.html, then `make webui` regenerates the committed src/webui.h
webui:
	python3 tools/mkwebui.py src/webui.html src/webui.h

webui-check:
	python3 tools/mkwebui.py --check src/webui.html src/webui.h

clean:
	rm -rf build bin

.PHONY: all bin test clean abicheck native-test webui webui-check
