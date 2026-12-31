/*
 * A22 5G (MT6833) sensors under XNU: a READ-ONLY blind scan for the chips Android reaches through the SCP
 * (ICM-40607 accel+gyro, MMC5603 magnetometer, STK33562 light/proximity). Boot-arg a22sens=N.
 *
 *   1  scans I2C0 (0x11e00000, GPIO 97/98, mode 1 as cust.dtsi leaves it). Pins untouched.
 *   2  as 1, then sets GPIO 99/100 from mode 2 (SCP?) to mode 1 (SCL1/SDA1) and scans I2C1 (0x11d20000).
 *   3  as 2, and turns on the STK3xxx (I2C1 0x46: STATE 0x00 bit0 PS, bit1 ALS) and logs proximity (0x11/0x12)
 *      and light (0x13/0x14) twice a second for 60 s. The ONLY write is STK's STATE register.
 *   4  looks for the ICM-40607 over SPI by bit-banging GPIO 31-34 (cust.dtsi leaves them in mode 2, likely the
 *      SCP's SPI). GPIO34 (the only one with a pull) is taken as MISO and never driven; the 6 orders of CS/CLK/MOSI
 *      on 31-33 are tried, modes 0 and 3, reading WHO_AM_I (0x75 | 0x80 = read). Expected 0x38. Reads only.
 *      sens3.log: found at CS 32, CLK 31, MOSI 33, MISO 34 (modes 0 and 3).
 *   5  turns the ICM-40607's accelerometer on (PWR_MGMT0 0x4e <- 0x03, low-noise; gyro stays off) and logs X/Y/Z
 *      (0x1f-0x24, big endian, +-16 g default = 2048 counts a g) twice a second for 60 s, with a portrait/landscape
 *      guess. At the end PWR_MGMT0 <- 0 again. The only write is that register.
 *      sens4.log: the data come LITTLE endian (the SCP set INTF_CONFIG0), ACCEL_CONFIG0 0x29 = +-8 g, 4096 a g.
 *      Face up Z = -1 g, upright Y = -1 g, left X = +1 g: the chip's axes are the opposite of Android's.
 *   6  the accelerometer for good, 10 times a second, handed to bsd/dev/redwood_scp.c's kern.redwood.accel
 *      ("x y z count", 1/1000 m/s^2, Android's axes) that userland/src/inject.c turns into backboardd's orientation.
 *   7  as 6, and the STK3xxx (light + proximity) read with it, 10 times a second, into kern.redwood.als:
 *      "lux proximity near count" (lux = raw/4, a guess: indoors raw ~1100-2000; near 1 = something covers it,
 *      from FLAG 0x10 bit0, the chip's own threshold). inject.c (boot-arg als=1) hands it to iOS.
 *
 * Only reads: each address gets "write register pointer, repeated start, read 1 byte". Nothing is written
 * into any chip. Under XNU the SCP never ran, so taking its pins is safe; a reboot puts everything back.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/redwood_input.h>
#include <sys/systm.h>
#include <sys/sysctl.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define I2C0_PHYS   0x11e00000
#define I2C1_PHYS   0x11d20000
#define I2C5_PHYS   0x11e01000      /* the charger's bus: its timing (set by LK) is copied if a bus has none */
#define IICW_PHYS   0x11e03000      /* imp_iic_wrap_w: I2C0, I2C5 ... */
#define IICWS_PHYS  0x11d23000      /* imp_iic_wrap_ws: I2C1 ... */
#define IIC_STA     0xe00
#define IIC_CLR     0xe04
#define GPIO_PHYS   0x10005000
#define GPIO_MODE0  0x300           /* 8 pins a register, 4 bits a pin, stride 0x10 */

#define I2C_DATA_PORT 0x00
#define I2C_SLAVE_ADDR 0x04
#define I2C_INTR_MASK 0x08
#define I2C_INTR_STAT 0x0c
#define I2C_CONTROL 0x10
#define I2C_TRANSFER_LEN 0x14
#define I2C_TRANSAC_LEN 0x18
#define I2C_TIMING 0x20
#define I2C_START 0x24
#define I2C_EXT_CONF 0x28
#define I2C_LTIMING 0x2c
#define I2C_HS 0x30
#define I2C_IO_CONFIG 0x34
#define I2C_FIFO_ADDR_CLR 0x38
#define I2C_TRANSFER_LEN_AUX 0x44
#define I2C_CLOCK_DIV 0x48
#define I2C_SOFTRESET 0x50

#define ST_COMP 1u
#define ST_ACKERR 2u
#define ST_HS_NACK 4u
#define ST_ARB_LOST 8u
#define ST_ALL 0x1f
#define CTL_RS (1u << 1)
#define CTL_CLK_EXT (1u << 3)
#define CTL_DIR_CHANGE (1u << 4)
#define CTL_ACKERR_DET (1u << 5)
#define CTL_LEN_CHANGE (1u << 6)

static inline uint16_t r16(vm_offset_t b, uint32_t at) { return *(volatile uint16_t *)(b + at); }
static inline void w16(vm_offset_t b, uint32_t at, uint16_t v) { *(volatile uint16_t *)(b + at) = v; }
static inline uint32_t r32(vm_offset_t b, uint32_t at) { return *(volatile uint32_t *)(b + at); }
static inline void w32(vm_offset_t b, uint32_t at, uint32_t v) { *(volatile uint32_t *)(b + at) = v; }

static int
rd(vm_offset_t i2c, uint8_t addr, uint8_t reg, uint8_t *val)
{
	uint16_t st = 0;

	w16(i2c, I2C_INTR_STAT, ST_ALL);
	w16(i2c, I2C_FIFO_ADDR_CLR, 1);
	w16(i2c, I2C_SLAVE_ADDR, (uint16_t)(addr << 1));
	w16(i2c, I2C_INTR_MASK, ST_COMP | ST_ACKERR | ST_HS_NACK | ST_ARB_LOST);
	w16(i2c, I2C_CONTROL, CTL_ACKERR_DET | CTL_CLK_EXT | CTL_DIR_CHANGE | CTL_RS | CTL_LEN_CHANGE);
	w16(i2c, I2C_TRANSFER_LEN, 1);
	w16(i2c, I2C_TRANSFER_LEN_AUX, 1);
	w16(i2c, I2C_TRANSAC_LEN, 2);
	w16(i2c, I2C_DATA_PORT, reg);
	w16(i2c, I2C_START, 1);
	for (int spin = 0; spin < 500; spin++) {         /* ~5 ms */
		st = r16(i2c, I2C_INTR_STAT);
		if (st & (ST_COMP | ST_ACKERR | ST_HS_NACK | ST_ARB_LOST)) {
			break;
		}
		delay(10);
	}
	w16(i2c, I2C_INTR_STAT, ST_ALL);
	if (!(st & ST_COMP) || (st & (ST_ACKERR | ST_HS_NACK | ST_ARB_LOST))) {
		w16(i2c, I2C_SOFTRESET, 1);
		return st ? st : -1;
	}
	*val = r16(i2c, I2C_DATA_PORT) & 0xff;
	return 0;
}

static int
wr(vm_offset_t i2c, uint8_t addr, uint8_t reg, uint8_t val)
{
	uint16_t st = 0;

	w16(i2c, I2C_INTR_STAT, ST_ALL);
	w16(i2c, I2C_FIFO_ADDR_CLR, 1);
	w16(i2c, I2C_SLAVE_ADDR, (uint16_t)(addr << 1));
	w16(i2c, I2C_INTR_MASK, ST_COMP | ST_ACKERR | ST_HS_NACK | ST_ARB_LOST);
	w16(i2c, I2C_CONTROL, CTL_ACKERR_DET | CTL_CLK_EXT);
	w16(i2c, I2C_TRANSFER_LEN, 2);
	w16(i2c, I2C_TRANSFER_LEN_AUX, 0);
	w16(i2c, I2C_TRANSAC_LEN, 1);
	w16(i2c, I2C_DATA_PORT, reg);
	w16(i2c, I2C_DATA_PORT, val);
	w16(i2c, I2C_START, 1);
	for (int spin = 0; spin < 500; spin++) {
		st = r16(i2c, I2C_INTR_STAT);
		if (st & (ST_COMP | ST_ACKERR | ST_HS_NACK | ST_ARB_LOST)) {
			break;
		}
		delay(10);
	}
	w16(i2c, I2C_INTR_STAT, ST_ALL);
	if (!(st & ST_COMP) || (st & (ST_ACKERR | ST_HS_NACK | ST_ARB_LOST))) {
		w16(i2c, I2C_SOFTRESET, 1);
		return st ? st : -1;
	}
	return 0;
}

#define STK_ADDR 0x46

static void
stk_watch(vm_offset_t i2c)
{
	uint8_t st0 = 0, b[5];
	int e = wr(i2c, STK_ADDR, 0x00, 0x03);         /* PS_EN | ALS_EN */

	(void)rd(i2c, STK_ADDR, 0x00, &st0);
	printf("a22sens: step 3: STK STATE <- 0x03 %s, reads %#x. Cover the sensor (top, next to the camera) and shine a light on it\n",
	    e ? "ERROR" : "ok", st0);
	delay(200 * 1000);
	for (unsigned t = 0; t < 120; t++) {
		bool ok = true;
		for (unsigned k = 0; k < 5 && ok; k++) {
			ok = !rd(i2c, STK_ADDR, (uint8_t)(0x10 + k), &b[k]);
		}
		if (ok) {
			printf("a22sens: t=%u.%us proximity %u | light %u | FLAG %#x\n", t / 2, (t % 2) * 5,
			    ((unsigned)b[1] << 8) | b[2], ((unsigned)b[3] << 8) | b[4], b[0]);
		} else {
			printf("a22sens: t=%u.%us STK read failed\n", t / 2, (t % 2) * 5);
		}
		delay(500 * 1000);
	}
	(void)wr(i2c, STK_ADDR, 0x00, 0x00);          /* off again, as we found it */
	printf("a22sens: step 3: STK off again\n");
}

static void
dump_bus(const char *name, vm_offset_t i2c)
{
	printf("a22sens: %s: CTL %#x TIMING %#x LTIMING %#x HS %#x CLKDIV %#x EXT %#x IO %#x\n", name,
	    r16(i2c, I2C_CONTROL), r16(i2c, I2C_TIMING), r16(i2c, I2C_LTIMING), r16(i2c, I2C_HS),
	    r16(i2c, I2C_CLOCK_DIV), r16(i2c, I2C_EXT_CONF), r16(i2c, I2C_IO_CONFIG));
}

static void
ids_of(vm_offset_t i2c, const char *name, uint8_t a)
{
	static const struct { uint8_t addr, reg, want; const char *chip; } known[] = {
		{ 0x68, 0x75, 0x38, "ICM-40607 (WHO_AM_I)" }, { 0x69, 0x75, 0x38, "ICM-40607 (WHO_AM_I)" },
		{ 0x30, 0x39, 0x10, "MMC5603 (product ID)" },
		{ 0x48, 0x3e, 0x00, "STK3xxx (PID, 0x5x)" }, { 0x47, 0x3e, 0x00, "STK3xxx (PID, 0x5x)" },
		{ 0x46, 0x3e, 0x00, "STK3xxx (PID, 0x5x)" }, { 0x49, 0x3e, 0x00, "STK3xxx (PID, 0x5x)" },
	};
	char line[160];
	int n = 0;
	uint8_t v;

	for (unsigned k = 0; k < sizeof(known) / sizeof(known[0]); k++) {
		if (known[k].addr == a && !rd(i2c, a, known[k].reg, &v)) {
			printf("a22sens: %s 0x%02x reg %#x = %#x -> %s%s\n", name, a, known[k].reg, v, known[k].chip,
			    known[k].want && v == known[k].want ? " FOUND" : "");
		}
	}
	for (unsigned r = 0; r < 16; r++) {
		int e = rd(i2c, a, (uint8_t)r, &v);
		n += snprintf(line + n, sizeof(line) - n, e ? " --" : " %02x", v);
	}
	printf("a22sens: %s 0x%02x regs 0-f:%s\n", name, a, line);
}

static void
scan(const char *name, vm_offset_t i2c, vm_offset_t i2c5)
{
	uint8_t v;
	unsigned found = 0;

	dump_bus(name, i2c);
	if (r16(i2c, I2C_TIMING) == 0 || r16(i2c, I2C_CLOCK_DIV) == 0) {
		w16(i2c, I2C_SOFTRESET, 1);
		w16(i2c, I2C_TIMING, r16(i2c5, I2C_TIMING));
		w16(i2c, I2C_LTIMING, r16(i2c5, I2C_LTIMING));
		w16(i2c, I2C_HS, r16(i2c5, I2C_HS));
		w16(i2c, I2C_CLOCK_DIV, r16(i2c5, I2C_CLOCK_DIV));
		w16(i2c, I2C_EXT_CONF, r16(i2c5, I2C_EXT_CONF));
		w16(i2c, I2C_IO_CONFIG, r16(i2c5, I2C_IO_CONFIG));
		dump_bus("timing copied from I2C5", i2c);
	}
	for (unsigned a = 0x08; a < 0x78; a++) {
		int e = rd(i2c, (uint8_t)a, 0, &v);
		if (!e) {
			printf("a22sens: %s answers 0x%02x\n", name, a);
			found++;
			ids_of(i2c, name, (uint8_t)a);
		} else if (e != ST_ACKERR && e != (ST_ACKERR | ST_COMP)) {
			printf("a22sens: %s 0x%02x odd error %#x\n", name, a, e);
		}
	}
	printf("a22sens: %s: %u device(s)\n", name, found);
}

static void
gpio_mode(vm_offset_t gpio, unsigned pin, int set)
{
	uint32_t at = GPIO_MODE0 + (pin / 8) * 0x10, sh = (pin % 8) * 4;
	uint32_t v = r32(gpio, at);

	if (set >= 0) {
		w32(gpio, at, (v & ~(0xfu << sh)) | ((uint32_t)set << sh));
	}
	printf("a22sens: GPIO%u mode %u%s\n", pin, (r32(gpio, at) >> sh) & 0xf, set >= 0 ? " (set)" : "");
}

#define G_DIR_SET(p)  (0x004 + ((p) / 32) * 0x10)
#define G_DIR_CLR(p)  (0x008 + ((p) / 32) * 0x10)
#define G_OUT_SET(p)  (0x104 + ((p) / 32) * 0x10)
#define G_OUT_CLR(p)  (0x108 + ((p) / 32) * 0x10)
#define G_DIN(p)      (0x200 + ((p) / 32) * 0x10)
#define G_BIT(p)      (1u << ((p) % 32))

static vm_offset_t g;
static void pin_out(unsigned p, int v) { w32(g, v ? G_OUT_SET(p) : G_OUT_CLR(p), G_BIT(p)); }
static unsigned pin_in(unsigned p) { return (r32(g, G_DIN(p)) & G_BIT(p)) ? 1 : 0; }

static uint8_t
spi_reg(unsigned cs, unsigned ck, unsigned mo, unsigned mi, int cpol, uint8_t reg)
{
	uint16_t out = (uint16_t)((reg | 0x80) << 8), in = 0;

	pin_out(ck, cpol);
	delay(5);
	pin_out(cs, 0);
	delay(5);
	for (int b = 15; b >= 0; b--) {
		pin_out(mo, (out >> b) & 1);
		delay(2);
		pin_out(ck, !cpol);             /* leading edge: the chip samples MOSI (modes 0 and 3 alike) */
		delay(2);
		in = (uint16_t)((in << 1) | pin_in(mi));
		pin_out(ck, cpol);
		delay(2);
	}
	pin_out(cs, 1);
	delay(5);
	return (uint8_t)(in & 0xff);
}

static void
spi_write(unsigned cs, unsigned ck, unsigned mo, uint8_t reg, uint8_t val)
{
	uint16_t out = (uint16_t)(((reg & 0x7f) << 8) | val);

	pin_out(ck, 0);
	pin_out(cs, 0);
	delay(5);
	for (int b = 15; b >= 0; b--) {
		pin_out(mo, (out >> b) & 1);
		delay(2);
		pin_out(ck, 1);
		delay(2);
		pin_out(ck, 0);
		delay(2);
	}
	pin_out(cs, 1);
	delay(5);
}

#define ICM_CS 32
#define ICM_CK 31
#define ICM_MO 33
#define ICM_MI 34

extern volatile int32_t redwood_ext_accel[4];   /* bsd/dev/redwood_scp.c: x y z (mm/s^2) and a count */

static void
icm_pins(vm_offset_t gpio)
{
	g = gpio;
	w32(g, G_DIR_CLR(ICM_MI), G_BIT(ICM_MI));
	gpio_mode(gpio, ICM_MI, 0);
	pin_out(ICM_CS, 1);
	pin_out(ICM_CK, 0);
	pin_out(ICM_MO, 0);
	w32(g, G_DIR_SET(ICM_CS), G_BIT(ICM_CS));
	w32(g, G_DIR_SET(ICM_CK), G_BIT(ICM_CK));
	w32(g, G_DIR_SET(ICM_MO), G_BIT(ICM_MO));
	gpio_mode(gpio, ICM_CS, 0);
	gpio_mode(gpio, ICM_CK, 0);
	gpio_mode(gpio, ICM_MO, 0);
}

static volatile int32_t a22_als[4];          /* lux, proximity raw, near, count */

static int
als_sample(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	char text[64] = "none";

	if (a22_als[3] != 0) {
		snprintf(text, sizeof(text), "%d %d %d %d", a22_als[0], a22_als[1], a22_als[2], a22_als[3]);
	}
	return SYSCTL_OUT(req, text, strlen(text) + 1);
}
SYSCTL_DECL(_kern_redwood);
SYSCTL_PROC(_kern_redwood, OID_AUTO, als, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_ANYBODY, NULL, 0,
    als_sample, "A", "");

static void
stk_read(vm_offset_t i2c, uint32_t n)
{
	uint8_t b[5];

	for (unsigned k = 0; k < 5; k++) {
		if (rd(i2c, STK_ADDR, (uint8_t)(0x10 + k), &b[k])) {
			return;
		}
	}
	a22_als[0] = (int32_t)((((unsigned)b[3] << 8) | b[4]) / 4);
	a22_als[1] = (int32_t)(((unsigned)b[1] << 8) | b[2]);
	a22_als[2] = (b[0] & 1) ? 0 : 1;
	a22_als[3] = (int32_t)n;
}

static void
icm_feed(vm_offset_t gpio, vm_offset_t stk)
{
	uint8_t b[6];

	icm_pins(gpio);
	spi_write(ICM_CS, ICM_CK, ICM_MO, 0x4e, 0x03);
	delay(50 * 1000);
	printf("a22sens: step 6: WHO_AM_I %#x, accelerometer into kern.redwood.accel 10 times a second\n",
	    spi_reg(ICM_CS, ICM_CK, ICM_MO, ICM_MI, 0, 0x75));
	for (uint32_t n = 1;; n++) {
		for (unsigned k = 0; k < 6; k++) {
			b[k] = spi_reg(ICM_CS, ICM_CK, ICM_MO, ICM_MI, 0, (uint8_t)(0x1f + k));
		}
		int x = (int16_t)((b[1] << 8) | b[0]), y = (int16_t)((b[3] << 8) | b[2]), z = (int16_t)((b[5] << 8) | b[4]);
		/* counts (4096 a g) to 1/1000 m/s^2, axes turned to Android's (face up z = +9.8) */
		redwood_ext_accel[0] = x * 9807 / 4096;      /* rot1: with -x landscape came out swapped */
		redwood_ext_accel[1] = -y * 9807 / 4096;
		redwood_ext_accel[2] = -z * 9807 / 4096;
		redwood_ext_accel[3] = (int32_t)n;
		if (stk != 0) {
			stk_read(stk, n);
			if (n <= 3 || n % 600 == 0) {
				printf("a22sens: step 7: sample %u: light %d lux, proximity %d, near %d\n", n, a22_als[0], a22_als[1],
				    a22_als[2]);
			}
		}
		if (n <= 3 || n % 600 == 0) {
			printf("a22sens: step 6: sample %u: %d %d %d mm/s2\n", n, redwood_ext_accel[0], redwood_ext_accel[1],
			    redwood_ext_accel[2]);
		}
		delay(100 * 1000);
	}
}

static void
icm_watch(vm_offset_t gpio)
{
	icm_pins(gpio);
	uint8_t who = spi_reg(ICM_CS, ICM_CK, ICM_MO, ICM_MI, 0, 0x75);
	uint8_t cfg = spi_reg(ICM_CS, ICM_CK, ICM_MO, ICM_MI, 0, 0x50);
	spi_write(ICM_CS, ICM_CK, ICM_MO, 0x4e, 0x03);
	delay(50 * 1000);
	printf("a22sens: step 5: WHO_AM_I %#x, ACCEL_CONFIG0 %#x, PWR_MGMT0 now %#x. Turn the phone: upright, "
	    "on its left side, on its right side, face up on the table\n", who, cfg,
	    spi_reg(ICM_CS, ICM_CK, ICM_MO, ICM_MI, 0, 0x4e));
	for (unsigned t = 0; t < 120; t++) {
		uint8_t b[6];
		for (unsigned k = 0; k < 6; k++) {
			b[k] = spi_reg(ICM_CS, ICM_CK, ICM_MO, ICM_MI, 0, (uint8_t)(0x1f + k));
		}
		int x = (int16_t)((b[1] << 8) | b[0]), y = (int16_t)((b[3] << 8) | b[2]), z = (int16_t)((b[5] << 8) | b[4]);
		int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, az = z < 0 ? -z : z;
		const char *o = (az > ax && az > ay) ? (z > 0 ? "flat (face up?)" : "flat (face down?)") :
		    (ay >= ax) ? (y > 0 ? "Y axis +" : "Y axis -") : (x > 0 ? "X axis +" : "X axis -");
		printf("a22sens: t=%u.%us accel X %d Y %d Z %d (mg: %d %d %d) -> %s\n", t / 2, (t % 2) * 5, x, y, z,
		    x * 1000 / 4096, y * 1000 / 4096, z * 1000 / 4096, o);
		delay(500 * 1000);
	}
	spi_write(ICM_CS, ICM_CK, ICM_MO, 0x4e, 0x00);
	printf("a22sens: step 5: accelerometer off again\n");
}

static void
icm_spi_hunt(vm_offset_t gpio)
{
	static const unsigned ord[6][3] = { {31,32,33}, {31,33,32}, {32,31,33}, {32,33,31}, {33,31,32}, {33,32,31} };
	const unsigned mi = 34;

	g = gpio;
	for (unsigned p = 31; p <= 34; p++) {
		gpio_mode(gpio, p, -1);
	}
	w32(g, G_DIR_CLR(mi), G_BIT(mi));
	gpio_mode(gpio, mi, 0);
	for (unsigned o = 0; o < 6; o++) {
		unsigned cs = ord[o][0], ck = ord[o][1], mo = ord[o][2];
		for (int cpol = 0; cpol <= 1; cpol++) {
			pin_out(cs, 1);
			pin_out(ck, cpol);
			pin_out(mo, 0);
			w32(g, G_DIR_SET(cs), G_BIT(cs));
			w32(g, G_DIR_SET(ck), G_BIT(ck));
			w32(g, G_DIR_SET(mo), G_BIT(mo));
			gpio_mode(gpio, cs, 0);
			gpio_mode(gpio, ck, 0);
			gpio_mode(gpio, mo, 0);
			uint8_t who = spi_reg(cs, ck, mo, mi, cpol, 0x75);
			uint8_t r0 = spi_reg(cs, ck, mo, mi, cpol, 0x00);
			printf("a22sens: step 4: CS %u CLK %u MOSI %u MISO %u mode %d: WHO_AM_I %#x, reg0 %#x%s\n", cs, ck, mo, mi,
			    cpol ? 3 : 0, who, r0, who == 0x38 ? "  <- ICM-40607 FOUND" : "");
			w32(g, G_DIR_CLR(cs), G_BIT(cs));   /* back to inputs before the next order */
			w32(g, G_DIR_CLR(ck), G_BIT(ck));
			w32(g, G_DIR_CLR(mo), G_BIT(mo));
		}
	}
	printf("a22sens: step 4 done\n");
}

static void
sens_thread(void *parameter, __unused wait_result_t result)
{
	uint32_t step = (uint32_t)(uintptr_t)parameter;
	vm_offset_t i2c0 = ml_io_map(I2C0_PHYS, 0x1000), i2c1 = ml_io_map(I2C1_PHYS, 0x1000);
	vm_offset_t i2c5 = ml_io_map(I2C5_PHYS, 0x1000), iicw = ml_io_map(IICW_PHYS, 0x1000);
	vm_offset_t iicws = ml_io_map(IICWS_PHYS, 0x1000), gpio = ml_io_map(GPIO_PHYS, 0x1000);

	delay(20 * 1000 * 1000);        /* after the charger's first reads, so the two never share a moment */
	if (step == 6) {
		icm_feed(gpio, 0);
		return;
	}
	if (step == 7) {
		uint8_t st0 = 0;

		w32(iicws, IIC_CLR, 0xf);   /* I2C1's clock gate, as in step 2 */
		delay(100);
		gpio_mode(gpio, 99, 1);
		gpio_mode(gpio, 100, 1);
		delay(1000);
		if (r16(i2c1, I2C_TIMING) == 0 || r16(i2c1, I2C_CLOCK_DIV) == 0) {
			w16(i2c1, I2C_SOFTRESET, 1);
			w16(i2c1, I2C_TIMING, r16(i2c5, I2C_TIMING));
			w16(i2c1, I2C_LTIMING, r16(i2c5, I2C_LTIMING));
			w16(i2c1, I2C_HS, r16(i2c5, I2C_HS));
			w16(i2c1, I2C_CLOCK_DIV, r16(i2c5, I2C_CLOCK_DIV));
			w16(i2c1, I2C_EXT_CONF, r16(i2c5, I2C_EXT_CONF));
			w16(i2c1, I2C_IO_CONFIG, r16(i2c5, I2C_IO_CONFIG));
		}
		int e = wr(i2c1, STK_ADDR, 0x00, 0x03);     /* PS_EN | ALS_EN */
		(void)rd(i2c1, STK_ADDR, 0x00, &st0);
		printf("a22sens: step 7: STK STATE <- 0x03 %s, reads %#x; light and proximity into kern.redwood.als\n",
		    e ? "ERROR" : "ok", st0);
		icm_feed(gpio, e ? 0 : i2c1);
		return;
	}
	if (step == 5) {
		icm_watch(gpio);
		return;
	}
	if (step == 4) {
		icm_spi_hunt(gpio);
		return;
	}
	printf("a22sens: clocks w STA %#x, ws STA %#x\n", r32(iicw, IIC_STA), r32(iicws, IIC_STA));
	for (unsigned p = 97; p <= 100; p++) {
		gpio_mode(gpio, p, -1);
	}
	w32(iicw, IIC_CLR, 0x1);        /* I2C0 gate (I2C5 is bit 1) */
	delay(100);
	scan("I2C0", i2c0, i2c5);
	if (step >= 2) {
		w32(iicws, IIC_CLR, 0xf);   /* the ws gates (I2C1 among them): only turns clocks on */
		delay(100);
		gpio_mode(gpio, 99, 1);
		gpio_mode(gpio, 100, 1);
		delay(1000);
		printf("a22sens: clocks ws STA %#x\n", r32(iicws, IIC_STA));
		scan("I2C1", i2c1, i2c5);
		if (step >= 3) {
			stk_watch(i2c1);
		}
	}
	printf("a22sens: scan done\n");
}

void
redwood_a22sensors_init(void)
{
	uint32_t step = 0;
	thread_t thread;

	if (!PE_parse_boot_argn("a22sens", &step, sizeof(step)) || step == 0) {
		return;
	}
	if (kernel_thread_start(sens_thread, (void *)(uintptr_t)step, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
