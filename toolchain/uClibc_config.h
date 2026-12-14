/* Hand-written uClibc 0.9.33.2 config, reconstructed from the device's
 * /lib/libuClibc-0.9.33.2.so exported symbol set (see README "Toolchain"). */
#if !defined __FEATURES_H && !defined __need_uClibc_config_h
# error Never include <bits/uClibc_config.h> directly; use <features.h> instead
#endif
#define __UCLIBC_MAJOR__ 0
#define __UCLIBC_MINOR__ 9
#define __UCLIBC_SUBLEVEL__ 33
#define __TARGET_arm__ 1
#define __TARGET_ARCH__ "arm"
#define __CONFIG_ARM_EABI__ 1
#define __CONFIG_ARM_OABI__ 0
#define __ARCH_ANY_ENDIAN__ 1
#define __ARCH_LITTLE_ENDIAN__ 1
#define __ARCH_WANTS_LITTLE_ENDIAN__ 1
#define __ARCH_HAS_MMU__ 1
#define __ARCH_USE_MMU__ 1
#define __UCLIBC_HAS_FLOATS__ 1
#define __UCLIBC_HAS_FPU__ 1
#define __DO_C99_MATH__ 1
#define __UCLIBC_HAS_THREADS__ 1
#define __UCLIBC_HAS_THREADS_NATIVE__ 1
#define __UCLIBC_HAS_TLS__ 1
#define __UCLIBC_HAS_SYSLOG__ 1
#define __UCLIBC_HAS_LFS__ 1
#define __UCLIBC_HAS_REALTIME__ 1
#define __UCLIBC_HAS_ADVANCED_REALTIME__ 1
#define __UCLIBC_HAS_EPOLL__ 1
#define __UCLIBC_HAS_SOCKET__ 1
#define __UCLIBC_HAS_IPV4__ 1
#define __UCLIBC_HAS_IPV6__ 1
#define __UCLIBC_HAS_RPC__ 1
#define __UCLIBC_HAS_FULL_RPC__ 1
#define __UCLIBC_HAS_REENTRANT_RPC__ 1
#define __UCLIBC_HAS_WCHAR__ 1
#define __UCLIBC_HAS_CTYPE_TABLES__ 1
#define __UCLIBC_HAS_CTYPE_SIGNED__ 1
#define __UCLIBC_HAS_GETOPT_LONG__ 1
#define __UCLIBC_HAS_GNU_GETOPT__ 1
#define __UCLIBC_HAS_PROGRAM_INVOCATION_NAME__ 1
#define __UCLIBC_HAS_REGEX__ 1
#define __UCLIBC_HAS_FTW__ 1
#define __UCLIBC_HAS_NFTW__ 1
#define __UCLIBC_HAS_GLOB__ 1
#define __UCLIBC_HAS_GNU_GLOB__ 1
#define __UCLIBC_HAS_WORDEXP__ 1
#define __UCLIBC_HAS_GETPT__ 1
#define __UCLIBC_HAS_PTY__ 1
#define __UCLIBC_HAS_TM_EXTENSIONS__ 1
#define __UCLIBC_HAS_GLIBC_CUSTOM_STREAMS__ 1
#define __UCLIBC_HAS_GLIBC_CUSTOM_PRINTF__ 1
#define __UCLIBC_PRINTF_SCANF_POSITIONAL_ARGS__ 1
#define __UCLIBC_HAS_STDIO_BUFSIZ_4096__ 1
#define __UCLIBC_HAS_STDIO_BUILTIN_BUFFER_NONE__ 1
#define __UCLIBC_HAS_FOPEN_LARGEFILE_MODE__ 1
#define __UCLIBC_HAS_OBSOLETE_BSD_SIGNAL__ 1
#define __UCLIBC_HAS_OBSOLETE_SYSV_SIGNAL__ 1
#define __UCLIBC_SUSV3_LEGACY__ 1
#define __UCLIBC_SUSV4_LEGACY__ 1
#define __UCLIBC_LINUX_SPECIFIC__ 1
#define __UCLIBC_BSD_SPECIFIC__ 1
#define __UCLIBC_NTP_LEGACY__ 1
#define __UCLIBC_DYNAMIC_ATEXIT__ 1
#define __UCLIBC_HAS_SSP__ 1
#define __UCLIBC_HAS_COMPAT_RES_STATE__ 1
#define __UCLIBC_HAS_LIBUTIL__ 1
#define __UCLIBC_HAS_CRYPT__ 1
#define __UCLIBC_TRUNCATE64_HAS_4_ARGS__ 1
#define __UCLIBC_MMAP_HAS_6_ARGS__ 1
#define __UCLIBC_HAVE_ASM_SET_DIRECTIVE__ 1
#define __UCLIBC_HAVE_ASM_WEAK_DIRECTIVE__ 1
#define __UCLIBC_HAVE_SIGNED_ZERO__ 1
#define __UCLIBC_ASM_GLOBAL_DIRECTIVE__ .global
#define __UCLIBC_ASM_LINE_SEP__ ;
#define __UCLIBC_HAS_STDIO_SHUTDOWN_ON_ABORT__ 1
/* deliberately NOT defined (absent from device libc or affects inline ABI):
 * __UCLIBC_HAS_STDIO_GETC_MACRO__ / PUTC_MACRO (keep FILE opaque),
 * __UCLIBC_HAS_XLOCALE__ / LOCALE (no __ctype_b_loc), __UCLIBC_HAS_FORTIFY__,
 * __UCLIBC_HAS_SYS_ERRLIST__, __UCLIBC_HAS_SYS_SIGLIST__, __UCLIBC_HAS_ARC4RANDOM__ */
