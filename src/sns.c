/* sns.c - IMX385 register access over /dev/i2c-N (see sns.h for the rules) */
#include "sns.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* linux/i2c.h + linux/i2c-dev.h (kept local: the uClibc sysroot carries no kernel headers) */
#define SNS_I2C_SLAVE_FORCE 0x0706
#define SNS_I2C_RDWR        0x0707
#define SNS_I2C_M_RD        0x0001
struct sns_i2c_msg { unsigned short addr, flags, len; unsigned char *buf; };
struct sns_i2c_rdwr { struct sns_i2c_msg *msgs; unsigned int nmsgs; };

static int g_bus = 0, g_addr = 0x1a;

void sns_i2c_setup(int bus, int addr7) { g_bus = bus; g_addr = addr7; }

static int dev_open(void)
{
    char p[32];
    snprintf(p, sizeof p, "/dev/i2c-%d", g_bus);
    int fd = open(p, O_RDWR | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
}

static int i2c_read(unsigned reg, unsigned *val)
{
    int fd = dev_open();
    if (fd < 0) return fd;
    unsigned char a[2] = { (unsigned char)(reg >> 8), (unsigned char)reg }, d = 0;
    struct sns_i2c_msg m[2] = {
        { (unsigned short)g_addr, 0, 2, a },
        { (unsigned short)g_addr, SNS_I2C_M_RD, 1, &d },
    };
    struct sns_i2c_rdwr x = { m, 2 };
    int r = ioctl(fd, SNS_I2C_RDWR, &x) < 0 ? -errno : 0;
    close(fd);
    if (r == 0) *val = d;
    return r;
}

static int i2c_write(unsigned reg, unsigned val)
{
    int fd = dev_open();
    if (fd < 0) return fd;
    int r = 0;
    unsigned char b[3] = { (unsigned char)(reg >> 8), (unsigned char)reg, (unsigned char)val };
    if (ioctl(fd, SNS_I2C_SLAVE_FORCE, (unsigned long)g_addr) < 0) r = -errno;
    else {
        ssize_t n = write(fd, b, sizeof b);
        if (n < 0) r = -errno;
        else if (n != (ssize_t)sizeof b) r = -EIO;
    }
    close(fd);
    return r;
}

const sns_io_t sns_io_i2c = { "i2c", i2c_read, i2c_write };
