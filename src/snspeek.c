/*
 * snspeek - READ-ONLY register reader for the IMX385 on I2C (Hi3519V101 / robcat device).
 *
 * Purpose: confirm on the device, without changing anything, what libsns_imx385.so left in the
 * sensor: 0x3009 (FRSEL[1:0], FDG_SEL = bit4 = HCG), black level, standby, gain, VMAX, SHS1.
 * Facts used here come from the driver disassembly (re/evidence/libsns_imx385_hcg.txt):
 *   bus 0 (/dev/i2c-0), 7-bit address 0x1a (0x34 8-bit), 16-bit register address, 8-bit data;
 *   init writes 0x3009 = 0x02 (LCG), 0x300a/0x300b = 0xf0/0x00, 0x3000 = 0, 0x3002 = 0;
 *   per-frame sync list = 0x3020/21 (SHS1), 0x3014/15 (GAIN), 0x3018/19 (VMAX).
 *
 * How it stays read-only:
 *   - every access is ONE ioctl(I2C_RDWR) with two messages: [write 2 address bytes] then
 *     [repeated start, read N bytes].  The address bytes only move the sensor's read pointer.
 *     There is no code path that sends a data byte to the sensor.
 *   - no I2C_SLAVE / I2C_SLAVE_FORCE on the shared bus, no write(2) on the fd.
 *   - no HiSilicon library is linked (NEEDED: libc only), no MPI call, no /dev/mem.
 * If the adapter does not support I2C_RDWR, snspeek stops with exit code 2 (no fallback).
 *
 * usage: snspeek [-b bus] [-a addr7] [-n samples] [-i interval_ms] [-F regfile] [reg[:count]]...
 *   default: bus 0, addr 0x1a, 3 samples 300 ms apart, the standard register set.
 *   reg[:count]: extra raw dump, e.g. 0x3000:0x30 (count <= 64, reg 0x3000..0x3fff only).
 *   -F regfile : offline test - read "reg value" pairs from a text file instead of I2C.
 * exit: 0 sensor identified and readable; 1 read ok but identity checks failed; 2 I/O error / usage.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* linux/i2c.h + linux/i2c-dev.h (kept local: the uClibc sysroot carries no kernel headers) */
#define SP_I2C_RDWR 0x0707
#define SP_I2C_M_RD 0x0001
struct sp_i2c_msg { unsigned short addr, flags, len; unsigned char *buf; };
struct sp_i2c_rdwr { struct sp_i2c_msg *msgs; unsigned int nmsgs; };

#define REG_BASE 0x3000
#define REG_SPAN 0x1000
static unsigned char g_fake[REG_SPAN];
static unsigned char g_fake_set[REG_SPAN];
static int g_fd = -1, g_addr = 0x1a, g_fake_mode = 0;

static int rd(unsigned reg, unsigned char *buf, unsigned n)
{
    if (reg < REG_BASE || reg + n > REG_BASE + REG_SPAN || n == 0 || n > 64) return -EINVAL;
    if (g_fake_mode) {
        for (unsigned i = 0; i < n; i++) {
            if (!g_fake_set[reg - REG_BASE + i]) return -EIO;
            buf[i] = g_fake[reg - REG_BASE + i];
        }
        return 0;
    }
    unsigned char a[2] = { (unsigned char)(reg >> 8), (unsigned char)reg };
    struct sp_i2c_msg m[2] = {
        { (unsigned short)g_addr, 0, 2, a },
        { (unsigned short)g_addr, SP_I2C_M_RD, (unsigned short)n, buf },
    };
    struct sp_i2c_rdwr x = { m, 2 };
    if (ioctl(g_fd, SP_I2C_RDWR, &x) < 0) return -errno;
    return 0;
}

static int load_fake(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return -1; }
    char line[128];
    while (fgets(line, sizeof line, f)) {
        unsigned r, v;
        if (line[0] == '#' || sscanf(line, "%x %x", &r, &v) != 2) continue;
        if (r < REG_BASE || r >= REG_BASE + REG_SPAN || v > 0xff) continue;
        g_fake[r - REG_BASE] = (unsigned char)v; g_fake_set[r - REG_BASE] = 1;
    }
    fclose(f);
    return 0;
}

static void msleep(unsigned ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

/* one snapshot of the registers we care about, read as 3 short blocks */
struct snap {
    unsigned char b0[12];   /* 0x3000..0x300b */
    unsigned char b1[15];   /* 0x3014..0x3022 */
    unsigned char b2[1];    /* 0x3044 */
    int err;
};
#define R0(s, r) ((s)->b0[(r) - 0x3000])
#define R1(s, r) ((s)->b1[(r) - 0x3014])

static void take(struct snap *s)
{
    memset(s, 0, sizeof *s);
    if ((s->err = rd(0x3000, s->b0, sizeof s->b0)) != 0) return;
    if ((s->err = rd(0x3014, s->b1, sizeof s->b1)) != 0) return;
    s->err = rd(0x3044, s->b2, sizeof s->b2);
}

static unsigned gain_of(const struct snap *s) { return R1(s, 0x3014) | ((R1(s, 0x3015) & 0x03u) << 8); }
static unsigned vmax_of(const struct snap *s) { return R1(s, 0x3018) | (R1(s, 0x3019) << 8) | ((R1(s, 0x301a) & 0x03u) << 16); }
static unsigned hmax_of(const struct snap *s) { return R1(s, 0x301b) | (R1(s, 0x301c) << 8); }
static unsigned shs1_of(const struct snap *s) { return R1(s, 0x3020) | (R1(s, 0x3021) << 8) | ((R1(s, 0x3022) & 0x03u) << 16); }

static void print_snap(int idx, const struct snap *s)
{
    unsigned v = vmax_of(s), sh = shs1_of(s);
    printf("SAMPLE %d: 3000=%02x 3002=%02x 3005=%02x 3007=%02x 3009=%02x 300a=%02x 300b=%02x 3044=%02x"
           " | GAIN=%u (%.1f dB) VMAX=%u HMAX=%u SHS1=%u -> lines=%d\n",
           idx, R0(s, 0x3000), R0(s, 0x3002), R0(s, 0x3005), R0(s, 0x3007), R0(s, 0x3009),
           R0(s, 0x300a), R0(s, 0x300b), s->b2[0],
           gain_of(s), gain_of(s) / 10.0, v, hmax_of(s), sh, (int)v - 1 - (int)sh);
}

static int checks = 0, fails = 0;
static void check(int ok, int fatal, const char *fmt, ...)
{
    va_list ap;
    checks++;
    printf("CHECK %s ", ok ? "PASS" : (fatal ? "FAIL" : "WARN"));
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    if (!ok && fatal) fails++;
}

static void dump(unsigned reg, unsigned cnt)
{
    unsigned char buf[64];
    int e = rd(reg, buf, cnt);
    if (e) { printf("DUMP 0x%04x:%u error %d (%s)\n", reg, cnt, e, strerror(-e)); return; }
    for (unsigned i = 0; i < cnt; i++) {
        if (i % 16 == 0) printf("%sDUMP %04x:", i ? "\n" : "", reg + i);
        printf(" %02x", buf[i]);
    }
    putchar('\n');
}

static void usage(void)
{
    fprintf(stderr, "usage: snspeek [-b bus] [-a addr7] [-n samples] [-i interval_ms] [-F regfile] [reg[:count]]...\n"
                    "READ-ONLY: every access is one I2C_RDWR (address write + repeated-start read).\n");
}

int main(int argc, char **argv)
{
    int bus = 0, samples = 3, interval = 300, opt;
    const char *fake = NULL;
    setvbuf(stdout, NULL, _IOLBF, 0);
    while ((opt = getopt(argc, argv, "b:a:n:i:F:h")) != -1) {
        switch (opt) {
        case 'b': bus = atoi(optarg); break;
        case 'a': g_addr = (int)strtol(optarg, NULL, 0); break;
        case 'n': samples = atoi(optarg); break;
        case 'i': interval = atoi(optarg); break;
        case 'F': fake = optarg; break;
        default: usage(); return 2;
        }
    }
    if (bus < 0 || bus > 15 || g_addr < 0x03 || g_addr > 0x77 || samples < 1 || samples > 50 ||
        interval < 0 || interval > 10000) { usage(); return 2; }

    char dev[32];
    if (fake) {
        if (load_fake(fake) < 0) return 2;
        g_fake_mode = 1;
        snprintf(dev, sizeof dev, "file:%s", fake);
    } else {
        snprintf(dev, sizeof dev, "/dev/i2c-%d", bus);
        /* O_RDWR is what the i2c-dev ioctl needs; nothing is ever written through this fd */
        g_fd = open(dev, O_RDWR);
        if (g_fd < 0) { printf("SNSPEEK: ERROR open %s: %s\n", dev, strerror(errno)); return 2; }
    }
    printf("snspeek: %s addr7=0x%02x (8-bit 0x%02x), %d sample(s) every %d ms, read-only (I2C_RDWR)\n",
           dev, g_addr, g_addr << 1, samples, interval);

    struct snap s[50];
    int nok = 0;
    for (int i = 0; i < samples; i++) {
        if (i) msleep((unsigned)interval);
        take(&s[i]);
        if (s[i].err) {
            printf("SAMPLE %d: read error %d (%s)\n", i, s[i].err, strerror(-s[i].err));
            if (s[i].err == -ENOTTY || s[i].err == -EOPNOTSUPP || s[i].err == -EINVAL) {
                printf("SNSPEEK: ERROR adapter refused I2C_RDWR (%s) - stop, no fallback\n", strerror(-s[i].err));
                return 2;
            }
            continue;
        }
        print_snap(i, &s[i]);
        nok++;
    }
    if (nok == 0) { printf("SNSPEEK: ERROR no sample could be read (sensor not at 0x%02x on %s?)\n", g_addr, dev); return 2; }

    const struct snap *f = NULL;
    for (int i = 0; i < samples; i++) if (!s[i].err) { f = &s[i]; break; }

    /* identity / state checks (values written by imx385_linear_1080p30_init) */
    check(R0(f, 0x300a) == 0xf0 && R0(f, 0x300b) == 0x00, 1,
          "black level 0x300a/0x300b = 0x%03x (driver init 0x0f0) - right chip and address", R0(f, 0x300a) | (R0(f, 0x300b) << 8));
    check(R0(f, 0x3000) == 0x00, 1, "0x3000 STANDBY = 0x%02x (0 = streaming)", R0(f, 0x3000));
    check(R0(f, 0x3002) == 0x00, 0, "0x3002 XMSTA = 0x%02x (driver init 0x00)", R0(f, 0x3002));
    check(R0(f, 0x3005) == 0x01, 0, "0x3005 ADBIT = 0x%02x (driver init 0x01, 12 bit)", R0(f, 0x3005));
    check(f->b2[0] == 0xe1, 0, "0x3044 = 0x%02x (driver init 0xe1)", f->b2[0]);
    check(R0(f, 0x3009) == 0x02, 0, "0x3009 = 0x%02x (driver init 0x02: FRSEL=2, FDG_SEL=0)", R0(f, 0x3009));
    check(hmax_of(f) == 0x1130, 0, "HMAX = %u (driver init 4400)", hmax_of(f));
    check(vmax_of(f) > 0 && shs1_of(f) < vmax_of(f), 0, "SHS1 %u < VMAX %u", shs1_of(f), vmax_of(f));
    check(gain_of(f) <= 720, 0, "GAIN %u <= 720 (driver clamp)", gain_of(f));

    /* 0x3009 is not in the per-frame sync list: it must be identical in every sample */
    int stable = 1, n3009 = 0;
    for (int i = 0; i < samples; i++)
        if (!s[i].err) { n3009++; if (R0(&s[i], 0x3009) != R0(f, 0x3009) || R0(&s[i], 0x300a) != R0(f, 0x300a)) stable = 0; }
    check(stable, 1, "0x3009/0x300a identical in all %u readable sample(s)", (unsigned)n3009);

    for (int i = optind; i < argc; i++) {
        unsigned reg = 0, cnt = 1;
        char *c = strchr(argv[i], ':');
        reg = (unsigned)strtoul(argv[i], NULL, 0);
        if (c) cnt = (unsigned)strtoul(c + 1, NULL, 0);
        if (reg < REG_BASE || reg + cnt > REG_BASE + REG_SPAN || cnt == 0 || cnt > 64) {
            printf("DUMP %s: out of range (0x3000..0x3fff, count 1..64)\n", argv[i]);
            continue;
        }
        dump(reg, cnt);
    }

    unsigned r = R0(f, 0x3009);
    printf("HCG: reg3009=0x%02x FDG_SEL(bit4)=%u FRSEL(bits1:0)=%u -> %s\n", r, (r >> 4) & 1, r & 3,
           (r >> 4) & 1 ? "HCG (high conversion gain) ON" : "LCG (HCG off)");
    printf("LIVE: GAIN=%u VMAX=%u SHS1=%u lines=%d\n", gain_of(f), vmax_of(f), shs1_of(f),
           (int)vmax_of(f) - 1 - (int)shs1_of(f));
    if (nok < samples) printf("NOTE: %d of %d sample(s) failed to read\n", samples - nok, samples);
    printf("SNSPEEK: %s (%d checks, %d fatal)\n", fails ? "FAIL" : "OK", checks, fails);
    if (g_fd >= 0) close(g_fd);
    return fails ? 1 : 0;
}
