/* ircut.h - IR-CUT filter switch (1.5.0), see IRCUT.md.
 *
 * The filter is driven by one GPIO level: GPIO7_7 (PL061 at 0x12147000), 1 = day (filter
 * in), 0 = night (filter out).  robcat sets it once at boot (night, 200 ms, day) and never
 * writes it again; the app / cloud IR settings only store parameters.  So a switch is one
 * write and nothing has to watch the pin.
 *
 * Access is what robcat itself does: mmap the GPIO7 page of /dev/mem and write the PL061
 * masked data address base + (1 << (7 + 2)) = 0x12147200, which changes bit 7 only (no
 * read-modify-write, the other pins of GPIO7 are not touched).  Reads use the all-bits data
 * address 0x121473fc and the direction register 0x12147400 (bit 7 must be 1 = output). */
#ifndef AE_IRCUT_H
#define AE_IRCUT_H

#define IRCUT_GPIO_BASE  0x12147000u
#define IRCUT_BIT        0x80u       /* GPIO7_7 */
#define IRCUT_DATA_OFS   0x3fcu      /* data, all bits */
#define IRCUT_MASK_OFS   0x200u      /* data, bit 7 only: 1 << (7 + 2) */
#define IRCUT_DIR_OFS    0x400u      /* direction, 1 = output */

typedef struct {
    const char *name;
    int (*read)(unsigned *data, unsigned *dir);   /* GPIO7 DATA / DIR; 0 or -errno */
    int (*write)(int night);                      /* one masked write of bit 7; 0 or -errno */
} ircut_io_t;

extern const ircut_io_t ircut_io_devmem;
#ifndef AE_NO_MOCK
extern const ircut_io_t ircut_io_mock;            /* be_mock.c */
#endif

#endif
