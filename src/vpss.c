/* vpss.c - VPSS group attribute access through /dev/vpss (see vpss.h) */
#include "vpss.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

#define GUARD 256u

static int g_fd = -1, g_fd_grp = -1;     /* one fd, bound to one group, kept open like libmpi does */

static void drop_fd(void)
{
    if (g_fd >= 0) close(g_fd);
    g_fd = g_fd_grp = -1;
}

static int bind_grp(int grp)
{
    if (g_fd >= 0 && g_fd_grp == grp) return 0;
    drop_fd();
    int fd = open(VPSS_DEV, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    unsigned v = (unsigned)grp << 16;
    int r = ioctl(fd, VPSS_IOC_BIND, &v);
    if (r) {
        r = r == -1 ? -errno : r;
        close(fd);
        return r;
    }
    g_fd = fd;
    g_fd_grp = grp;
    return 0;
}

/* one ioctl with a guard area behind the structure: the kernel copies exactly the size in the
 * ioctl number, so a changed guard means the number and the structure do not agree */
static int vio(int grp, unsigned cmd, unsigned *w)
{
    int r = bind_grp(grp);
    if (r) return r;
    unsigned char buf[VPSS_ATTR_SIZE + GUARD];
    memcpy(buf, w, VPSS_ATTR_SIZE);
    memset(buf + VPSS_ATTR_SIZE, 0xa5, GUARD);
    r = ioctl(g_fd, cmd, buf);
    if (r == -1) {
        r = -errno;
        drop_fd();                       /* driver gone or fd broken: open again next time */
        return r;
    }
    if (r) return r;                     /* HI_ERR_VPSS_* */
    for (unsigned i = 0; i < GUARD; i++) if (buf[VPSS_ATTR_SIZE + i] != 0xa5) return -EOVERFLOW;
    memcpy(w, buf, VPSS_ATTR_SIZE);
    return 0;
}

static int dev_get(int grp, unsigned w[VPSS_ATTR_WORDS])
{
    memset(w, 0, VPSS_ATTR_SIZE);
    return vio(grp, VPSS_IOC_GET_ATTR, w);
}

static int dev_set(int grp, const unsigned w[VPSS_ATTR_WORDS])
{
    unsigned c[VPSS_ATTR_WORDS];
    memcpy(c, w, VPSS_ATTR_SIZE);
    return vio(grp, VPSS_IOC_SET_ATTR, c);
}

const vpss_io_t vpss_io_dev = { "dev", dev_get, dev_set };

int vpss_attr_plausible(const unsigned w[VPSS_ATTR_WORDS], char *why, size_t n)
{
    const char *m = NULL;
    if (w[VGA_MAXW] < 64 || w[VGA_MAXW] > 8192 || w[VGA_MAXH] < 64 || w[VGA_MAXH] > 8192) m = "u32MaxW / u32MaxH";
    else if (w[VGA_PIXFMT] > 64) m = "enPixFmt";
    else if (w[VGA_IE] > 1 || w[VGA_DCI] > 1 || w[VGA_NR] > 1 || w[VGA_HIST] > 1 || w[VGA_STITCH] > 1) m = "a HI_BOOL (bIeEn / bDciEn / bNrEn / bHistEn / bStitchBlendEn)";
    else if (w[VGA_NR_TYPE] != 0) m = "stNrAttr.enNrType (not a video group)";
    else if (w[VGA_NR_REFNUM] < 1 || w[VGA_NR_REFNUM] > 4) m = "stNrAttr.u32RefFrameNum";
    else if (w[VGA_NR_REFSRC] > 2 || w[VGA_NR_OUTMODE] > 1) m = "stNrAttr.stNrVideoAttr";
    else if (w[VGA_DIE] > 3) m = "enDieMode";
    if (!m) return 1;
    snprintf(why, n, "VPSS_GRP_ATTR_S does not look as expected (%s: words %u %u %u %u %u %u %u %u %u %u %u %u %u)", m,
             w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12]);
    return 0;
}

void vpss_err_text(int r, char *out, size_t n)
{
    static const char *const names[] = { NULL, "INVALID_DEVID", "INVALID_CHNID", "ILLEGAL_PARAM", "EXIST", "UNEXIST",
        "NULL_PTR", "NOT_CONFIG", "NOT_SUPPORT", "NOT_PERM", NULL, NULL, "NOMEM", "NOBUF", "BUF_EMPTY", "BUF_FULL",
        "SYS_NOTREADY", "BADADDR", "BUSY" };
    if (r < 0 && r > -4096) { snprintf(out, n, "%s", r == -EOVERFLOW ? "the driver wrote past the 96-byte structure" : strerror(-r)); return; }
    unsigned u = (unsigned)r, c = u & 0x1fffu;
    const char *nm = c < sizeof names / sizeof *names && names[c] ? names[c] : NULL;
    if (nm) snprintf(out, n, "HI_ERR_VPSS 0x%08x (%s)", u, nm);
    else snprintf(out, n, "error 0x%08x", u);
}
