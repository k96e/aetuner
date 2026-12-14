/* ircut.c - GPIO7_7 (IR-CUT) through /dev/mem (see ircut.h) */
#include "ircut.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

static volatile unsigned *g_gpio;     /* GPIO7 page, mapped on first use and kept */

static int gpio_map(void)
{
    if (g_gpio) return 0;
    int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (fd < 0) return -errno;
    void *p = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)IRCUT_GPIO_BASE);
    int e = errno;
    close(fd);
    if (p == MAP_FAILED) return -e;
    g_gpio = p;
    return 0;
}

static int dm_read(unsigned *data, unsigned *dir)
{
    int r = gpio_map();
    if (r) return r;
    *data = g_gpio[IRCUT_DATA_OFS / 4] & 0xff;
    *dir = g_gpio[IRCUT_DIR_OFS / 4] & 0xff;
    return 0;
}

static int dm_write(int night)
{
    int r = gpio_map();
    if (r) return r;
    g_gpio[IRCUT_MASK_OFS / 4] = night ? 0 : IRCUT_BIT;
    return 0;
}

const ircut_io_t ircut_io_devmem = { "devmem", dm_read, dm_write };
