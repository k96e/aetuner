/* sns.h - direct IMX385 register access for the HCG switch (1.3.0).
 *
 * IMX385 0x3009: FRSEL[1:0] | FDG_SEL bit 4 (1 = high conversion gain).  libsns_imx385.so
 * writes 0x02 there in its init sequence only (linear 1080p, LCG); the per-frame sync list
 * holds SHS1 / GAIN / VMAX and never 0x3009 (re/evidence/libsns_imx385_hcg.txt).
 *
 * Bus access is exactly what the vendor btools do (and what the driver itself does):
 *   write: open /dev/i2c-N, ioctl(I2C_SLAVE_FORCE, 0x1a), write(3) {regH, regL, val}
 *          (= i2c_write 0 0x34 0x3009 0x12 2 1, verified on the device)
 *   read : ONE ioctl(I2C_RDWR): [write 2 address bytes][repeated start, read 1 byte]
 *          (= i2c_read 0 0x34 0x3009 0x3009 2 1)
 * Never more than one data byte per transfer (snspeek's 12..48 byte reads rebooted the box). */
#ifndef AE_SNS_H
#define AE_SNS_H

#define SNS_HCG_REG   0x3009u
#define SNS_HCG_BIT   0x10u      /* FDG_SEL */
#define SNS_LCG_VAL   0x02u      /* driver init value (FRSEL=2, LCG) */

typedef struct {
    const char *name;
    int (*read)(unsigned reg, unsigned *val);     /* 0 or -errno */
    int (*write)(unsigned reg, unsigned val);     /* 0 or -errno */
} sns_io_t;

extern const sns_io_t sns_io_i2c;
#ifndef AE_NO_MOCK
extern const sns_io_t sns_io_mock;                /* be_mock.c */
#endif
void sns_i2c_setup(int bus, int addr7);

/* values aetuner accepts in 0x3009: the driver's 0x02 and its HCG twin 0x12.  Anything else
 * (another frame-rate mode, a different sensor / address, a broken read) disables the switch. */
static inline int sns_hcg_value_ok(unsigned v) { return v == SNS_LCG_VAL || v == (SNS_LCG_VAL | SNS_HCG_BIT); }
/* the value to write for on/off, keeping the other bits of the baseline */
static inline unsigned sns_hcg_value(unsigned baseline, int on) { return on ? (baseline | SNS_HCG_BIT) : (baseline & ~SNS_HCG_BIT); }

#endif
