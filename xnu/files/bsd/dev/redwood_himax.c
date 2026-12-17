/*
 * The touch screen of the Samsung Galaxy A22 5G (SM-A226BR, MT6833): a Himax HX83112F, the touch
 * half of the panel's own display driver chip (TDDI), on SPI1. A source of touches for
 * /dev/redwood-touch (sys/redwood_input.h). Only with boot-arg touchscreen=3.
 *
 * The chip has no flash: its firmware lives in its RAM and is gone at every reset. The loader
 * (mtkloader/mtkhimax.h, himax_bring_up) hands it the phone's own Himax_firmware_fw_jdi.bin on the
 * way here -- main code to 0x20000000, configuration to 0x10006A00, 0x10007F00 = 0xA99A9AA9 ("no
 * flash": with 0 the firmware waits for a flash that is not there and never scans), a pin reset
 * and reload_to_active. By the time this runs the chip is scanning, and all that is left is to
 * read what it says.
 *
 * There is no SPI framework here, and the loader already speaks to the chip by driving the four
 * pins by hand, so this does the same:
 *   pins     GPIO27 clock, 28 chip select, 29 data out, 30 data in, all at function 0 (GPIO);
 *            SPI mode 3: the clock idles high, data changes on its falling edge
 *   chip     a write is F2 <cmd> <data...>, a read F3 <cmd> 00 <data...>; the touch report is
 *            command 0x30 with the AHB burst (command 0x11) off around it
 *   report   56 bytes: 10 points of 4 bytes (x high, x low, y high, y low; 0xFFFF = none),
 *            byte 52 the number of fingers (0xFF = none), and a checksum: all 56 bytes add up to
 *            0 modulo 256. All zeros means nothing new.
 * The interrupt line (GPIO14) pulses too briefly to be seen by looking at it, so a thread reads
 * the report every 10 ms (boot-arg touch_poll_us=N to change it).
 *
 * Coordinates are 0..1080 by 0..2408 and the panel shows 1080 x 2400.
 */
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <sys/redwood_input.h>
#include <sys/systm.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

#define GPIO_PHYS       0x10005000
#define GPIO_SIZE       0x1000

#define GPIO_DIR0_SET   0x004
#define GPIO_DIR0_CLR   0x008
#define GPIO_DOUT0_SET  0x104
#define GPIO_DOUT0_CLR  0x108
#define GPIO_DIN0       0x200
#define GPIO_MODE(p)    (0x300 + ((p) / 8) * 0x10)

#define PIN_CLK         27
#define PIN_CS          28
#define PIN_MO          29
#define PIN_MI          30

#define TOUCH_W         1080            /* the controller's range */
#define TOUCH_H         2408
#define PANEL_W         1080
#define PANEL_H         2400
#define MAX_FINGERS     10
#define REPORT_SIZE     56
#define POINT_COUNT_AT  52

static vm_offset_t gpio;

static inline uint32_t
rd(uint32_t at)
{
	return *(volatile uint32_t *)(gpio + at);
}

static inline void
wr(uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)(gpio + at) = value;
}

static inline void
pin_set(uint32_t pin, int high)
{
	wr(high ? GPIO_DOUT0_SET : GPIO_DOUT0_CLR, 1u << pin);
}

static inline int
pin_get(uint32_t pin)
{
	return (rd(GPIO_DIN0) >> pin) & 1u;
}

static inline void
pin_settle(void)
{
	(void)rd(GPIO_DIN0);
	(void)rd(GPIO_DIN0);
}

static void
pin_mode(uint32_t pin, uint32_t func)
{
	uint32_t at = GPIO_MODE(pin), shift = (pin % 8) * 4;

	wr(at, (rd(at) & ~(0xfu << shift)) | (func << shift));
}

static void
pins_to_gpio(void)
{
	pin_mode(PIN_CLK, 0);
	pin_mode(PIN_CS, 0);
	pin_mode(PIN_MO, 0);
	pin_mode(PIN_MI, 0);
	pin_set(PIN_CS, 1);
	pin_set(PIN_CLK, 1);
	wr(GPIO_DIR0_SET, (1u << PIN_CS) | (1u << PIN_CLK) | (1u << PIN_MO));
	wr(GPIO_DIR0_CLR, 1u << PIN_MI);
	__asm__ volatile ("dsb sy");
	pin_settle();
}

/*
 * Boot-arg himax_spi=1: fewer bus accesses a bit. Every GPIO access is some 0.36 us (device memory), and the old way
 * took nine a bit -- 1.7 ms a report, every 10 ms, 17% of a processor (run p1). This one: the data line written only
 * when it changes (a read sends 0xFF), one settling read after the clock falls, and the data line read at once after
 * it rises (mode 3: the chip changed it on the falling edge, long before). Some 0.3 MHz either way, far under the chip's.
 */
static uint32_t himax_spi = 1;          /* (on unless himax_spi=0) */

static void
xfer_fast(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	int mo = -1;

	pin_set(PIN_CLK, 1);
	pin_set(PIN_CS, 0);
	pin_settle();
	for (uint32_t i = 0; i < len; i++) {
		uint8_t o = tx ? tx[i] : 0xff, v = 0;

		for (int bit = 7; bit >= 0; bit--) {
			int want = (o >> bit) & 1;

			if (want != mo) {
				pin_set(PIN_MO, want);
				mo = want;
			}
			pin_set(PIN_CLK, 0);
			(void)rd(GPIO_DIN0);
			pin_set(PIN_CLK, 1);
			v = (uint8_t)((v << 1) | pin_get(PIN_MI));
		}
		if (rx) {
			rx[i] = v;
		}
	}
	pin_set(PIN_CS, 1);
	pin_settle();
}

/* One transaction with the chip select held low: len bytes out and as many in. */
static void
xfer(const uint8_t *tx, uint8_t *rx, uint32_t len)
{
	if (himax_spi) {
		xfer_fast(tx, rx, len);
		return;
	}
	pin_set(PIN_CLK, 1);
	pin_set(PIN_CS, 0);
	pin_settle();
	for (uint32_t i = 0; i < len; i++) {
		uint8_t o = tx ? tx[i] : 0xff, v = 0;

		for (int bit = 7; bit >= 0; bit--) {
			pin_set(PIN_MO, (o >> bit) & 1);
			pin_set(PIN_CLK, 0);
			pin_settle();
			pin_set(PIN_CLK, 1);
			pin_settle();
			v = (uint8_t)((v << 1) | pin_get(PIN_MI));
		}
		if (rx) {
			rx[i] = v;
		}
	}
	pin_set(PIN_CS, 1);
	pin_settle();
}

static void
chip_write1(uint8_t cmd, uint8_t value)
{
	uint8_t tx[3] = { 0xF2, cmd, value };

	xfer(tx, NULL, sizeof(tx));
}

static void
read_report(uint8_t *report)
{
	uint8_t tx[3 + REPORT_SIZE], rx[3 + REPORT_SIZE];

	memset(tx, 0xff, sizeof(tx));
	tx[0] = 0xF3;
	tx[1] = 0x30;
	tx[2] = 0x00;
	chip_write1(0x11, 0x00);        /* AHB burst off */
	xfer(tx, rx, sizeof(tx));
	chip_write1(0x11, 0x01);        /* and on again, as the Android driver leaves it */
	memcpy(report, rx + 3, REPORT_SIZE);
}

/* ---- where a finger lands on the picture ---- */

static uint32_t fit;                    /* boot-arg fbfit: how the picture sits on the panel */

/* fbfit=1: the iPhone's proportions, PICTURE_H rows in the middle of the panel */
#define PICTURE_H       (PANEL_W * 2436 / 1125)
#define PICTURE_TOP     ((PANEL_H - PICTURE_H) / 2)
/* fbfit=2: the picture fills the height, its sides cut off */
#define PICTURE_W       (PANEL_H * 1125 / 2436)
#define PICTURE_CROP    ((PICTURE_W - PANEL_W) / 2)
/* fbfit=4: the iPhone's 1125 x 2436 one to one, centred: its edges beyond the panel cut off */
#define ONE_W           1125
#define ONE_H           2436
#define ONE_CROP_X      ((ONE_W - PANEL_W) / 2)
#define ONE_CROP_Y      ((ONE_H - PANEL_H) / 2)

/*
 * fb_zerocopy=1 (MiniIOMobileFramebuffer.cpp): the panel shows the 1125x2436 picture one to one from column fb_zc_x
 * (16 unless said) and row 14, all of the panel's 2408 rows -- the touch goes to the same place of the picture.
 */
static uint32_t zc, zc_x = 16;
#define ZC_ROWS         2408
#define ZC_TOP          ((ONE_H - ZC_ROWS) / 2)

static uint32_t
picture_x(uint32_t x)
{
	if (zc) {
		return (x * (PANEL_W - 1) / TOUCH_W + zc_x) * 65535 / (ONE_W - 1);
	}
	x = x * (PANEL_W - 1) / TOUCH_W;
	if (fit == 4) {
		return (x + ONE_CROP_X) * 65535 / (ONE_W - 1);
	}
	if (fit != 2) {
		return x * 65535 / (PANEL_W - 1);
	}
	return (x + PICTURE_CROP) * 65535 / (PICTURE_W - 1);
}

static uint32_t
picture_y(uint32_t y)
{
	if (zc) {
		return (y * (ZC_ROWS - 1) / TOUCH_H + ZC_TOP) * 65535 / (ONE_H - 1);
	}
	y = y * (PANEL_H - 1) / TOUCH_H;
	if (fit == 4) {
		return (y + ONE_CROP_Y) * 65535 / (ONE_H - 1);
	}
	if (fit != 1) {
		return y * 65535 / (PANEL_H - 1);
	}
	if (y <= PICTURE_TOP) {
		return 0;
	}
	y -= PICTURE_TOP;
	return y >= PICTURE_H ? 65535 : y * 65535 / (PICTURE_H - 1);
}

/* ---- reports ---- */

static bool down[MAX_FINGERS];
static uint32_t last_x[MAX_FINGERS], last_y[MAX_FINGERS];
static unsigned reports, touches, bad_sums;

/* false when the report is not one: nothing new (all zeros) or a bad checksum */
static bool
report_valid(const uint8_t *r)
{
	uint32_t sum = 0, zeros = 0;

	for (int i = 0; i < REPORT_SIZE; i++) {
		sum += r[i];
		zeros += r[i] == 0;
	}
	if (zeros == REPORT_SIZE) {
		return false;
	}
	if (sum % 256 != 0) {
		bad_sums++;
		return false;
	}
	return true;
}

static void
report(const uint8_t *r)
{
	bool seen[MAX_FINGERS] = { false };

	if (r[POINT_COUNT_AT] != 0xff) {
		for (unsigned which = 0; which < MAX_FINGERS; which++) {
			uint32_t x = ((uint32_t)r[4 * which] << 8) | r[4 * which + 1];
			uint32_t y = ((uint32_t)r[4 * which + 2] << 8) | r[4 * which + 3];

			if (x == 0xffff || y == 0xffff || x > TOUCH_W || y > TOUCH_H) {
				continue;
			}
			seen[which] = true;
			touches++;
			if (!down[which] || x != last_x[which] || y != last_y[which]) {
				redwood_touch_post(down[which] ? REDWOOD_TOUCH_MOVE : REDWOOD_TOUCH_DOWN, which,
				    picture_x(x), picture_y(y));
			}
			down[which] = true;
			last_x[which] = x;
			last_y[which] = y;
		}
	}
	for (unsigned which = 0; which < MAX_FINGERS; which++) {
		if (down[which] && !seen[which]) {
			redwood_touch_post(REDWOOD_TOUCH_UP, which, picture_x(last_x[which]), picture_y(last_y[which]));
			down[which] = false;
		}
	}
	reports++;
}

/* a22-backlight.py: is this thread kept waiting? (prints a gap of the loop, or a slow read, of 40 ms or more) */
static void
gap_check(bool after_read)
{
	static uint64_t last_start, read_start;
	static unsigned lines;
	uint64_t now = mach_absolute_time(), ns;

	if (!after_read) {
		if (last_start != 0 && lines < 60) {
			absolutetime_to_nanoseconds(now - last_start, &ns);
			if (ns > 40000000ull) {
				lines++;
				printf("himax: the loop was away %llu ms\n", ns / 1000000);
			}
		}
		last_start = now;
		read_start = now;
		return;
	}
	absolutetime_to_nanoseconds(now - read_start, &ns);
	if (ns > 40000000ull && lines < 60) {
		lines++;
		printf("himax: a read took %llu ms\n", ns / 1000000);
	}
}

/*
 * Boot-arg himax_eint=1: read the chip only when it says there is something -- its interrupt line (GPIO14, EINT 14,
 * falling edge as Android's device tree has it; the EINT controller apirq at 0x1000b000) pulses too briefly to be
 * seen on the pin, but the controller latches the edge. Every millisecond one look at that latch (one register read)
 * instead of a 1 ms read of the chip every 10 ms. Only EINT 14's own bits are changed (the SET/CLR registers).
 * The kernel's GIC does not know the EINT's interrupt: if it fires there it is masked and counted (gic_v3_irq.c).
 */
#define EINT_PHYS       0x1000b000
#define EINT_SIZE       0x1000
#define EINT_NUM        14
#define EINT_BIT        (1u << (EINT_NUM % 32))
#define EINT_STA        (0x000 + (EINT_NUM / 32) * 4)
#define EINT_ACK        (0x040 + (EINT_NUM / 32) * 4)
#define EINT_MASK       (0x080 + (EINT_NUM / 32) * 4)
#define EINT_MASK_CLR   (0x100 + (EINT_NUM / 32) * 4)
#define EINT_SENS       (0x140 + (EINT_NUM / 32) * 4)
#define EINT_SENS_CLR   (0x1c0 + (EINT_NUM / 32) * 4)
#define EINT_POL        (0x300 + (EINT_NUM / 32) * 4)
#define EINT_POL_CLR    (0x380 + (EINT_NUM / 32) * 4)
#define EINT_DOM_EN     (0x400 + (EINT_NUM / 32) * 4)
#define EINT_DBNC       (0x500 + (EINT_NUM / 4) * 4)

static vm_offset_t eint;

static inline uint32_t
eint_rd(uint32_t at)
{
	return *(volatile uint32_t *)(eint + at);
}

static inline void
eint_wr(uint32_t at, uint32_t value)
{
	*(volatile uint32_t *)(eint + at) = value;
	__asm__ volatile ("dsb sy");
}

static bool
eint_setup(void)
{
	eint = ml_io_map(EINT_PHYS, EINT_SIZE);
	if (eint == 0) {
		printf("himax: eint: the controller could not be mapped\n");
		return false;
	}
	printf("himax: eint %u before: sta %#x mask %#x sens %#x pol %#x dom_en %#x dbnc %#x; gpio%u mode %#x dir %u in %u\n",
	    EINT_NUM, eint_rd(EINT_STA), eint_rd(EINT_MASK), eint_rd(EINT_SENS), eint_rd(EINT_POL), eint_rd(EINT_DOM_EN),
	    eint_rd(EINT_DBNC), EINT_NUM, (rd(GPIO_MODE(EINT_NUM)) >> ((EINT_NUM % 8) * 4)) & 0xf, (rd(0x000) >> EINT_NUM) & 1,
	    (rd(GPIO_DIN0) >> EINT_NUM) & 1);
	eint_wr(EINT_SENS_CLR, EINT_BIT);               /* edge */
	eint_wr(EINT_POL_CLR, EINT_BIT);                /* falling */
	eint_wr(EINT_DOM_EN, eint_rd(EINT_DOM_EN) | EINT_BIT);
	eint_wr(EINT_ACK, EINT_BIT);
	eint_wr(EINT_MASK_CLR, EINT_BIT);               /* unmasked: latched from now on */
	printf("himax: eint %u after: sta %#x mask %#x sens %#x pol %#x dom_en %#x\n", EINT_NUM, eint_rd(EINT_STA),
	    eint_rd(EINT_MASK), eint_rd(EINT_SENS), eint_rd(EINT_POL), eint_rd(EINT_DOM_EN));
	return true;
}

static bool
finger_down(void)
{
	for (unsigned i = 0; i < MAX_FINGERS; i++) {
		if (down[i]) {
			return true;
		}
	}
	return false;
}

static void
himax_thread(__unused void *parameter, __unused wait_result_t result)
{
	uint8_t r[REPORT_SIZE];
	uint32_t poll_us = 10000;

	PE_parse_boot_argn("touch_poll_us", &poll_us, sizeof(poll_us));
	PE_parse_boot_argn("fbfit", &fit, sizeof(fit));
	PE_parse_boot_argn("himax_spi", &himax_spi, sizeof(himax_spi));
	PE_parse_boot_argn("fb_zerocopy", &zc, sizeof(zc));
	PE_parse_boot_argn("fb_zc_x", &zc_x, sizeof(zc_x));
	if (zc_x > ONE_W - PANEL_W) {
		zc_x = (ONE_W - PANEL_W) / 2;
	}

	/* boot-arg himax_cpu=N: this thread on processor N only (an A55: 0 or 3-6; 1 and 2 are the A76s), off the fast ones */
	uint32_t on_cpu = ~0u;

	if (PE_parse_boot_argn("himax_cpu", &on_cpu, sizeof(on_cpu))) {
		extern int redwood_bind_to_cpu(uint32_t cpu);   /* osfmk/arm64/user_exception_trace.c */

		printf("himax: on processor %d now (asked for %u)\n", redwood_bind_to_cpu(on_cpu), on_cpu);
	}
	if (poll_us < 1000 || poll_us > 100000) {
		poll_us = 10000;
	}
	gpio = ml_io_map(GPIO_PHYS, GPIO_SIZE);
	pins_to_gpio();
	printf("himax: reading the touch screen every %u us (fbfit=%u, himax_spi=%u)\n", poll_us, fit, himax_spi);

	/* what a read costs: the SPI is driven by hand, the processor is busy all through it */
	uint64_t read_total = 0, read_most = 0, reads = 0;
	uint64_t ms, last_read = 0, last_say = mach_absolute_time(), say_every;
	uint64_t eint_hits = 0, why_count[5] = { 0 };
	uint32_t eint_misses = 0;
	uint32_t use_eint = 1;          /* (on unless himax_eint=0: run h4, 0.4% of a processor idle instead of 17%) */

	PE_parse_boot_argn("himax_eint", &use_eint, sizeof(use_eint));
	if (use_eint && !eint_setup()) {
		use_eint = 0;
	}
	nanoseconds_to_absolutetime(NSEC_PER_MSEC, &ms);
	nanoseconds_to_absolutetime(20 * NSEC_PER_SEC, &say_every);

	for (;;) {
		uint64_t now = mach_absolute_time(), read_began, read_ns;
		int why = 0;            /* 1 the line pulsed, 2 a finger is down, 3 now and then, 4 polling */

		if (!use_eint) {
			why = 4;
		} else {
			if (eint_rd(EINT_STA) & EINT_BIT) {
				eint_wr(EINT_ACK, EINT_BIT);
				eint_hits++;
				why = 1;
			} else if (finger_down() && now - last_read >= 10 * ms) {
				why = 2;        /* a pulse missed while a finger moves: not more than 10 ms late anyway */
			} else if (now - last_read >= 250 * ms) {
				why = 3;
			}
		}
		if (why != 0) {
			why_count[why]++;
			if (why == 4) {
				gap_check(false);
			}
			read_began = mach_absolute_time();
			read_report(r);
			absolutetime_to_nanoseconds(mach_absolute_time() - read_began, &read_ns);
			read_total += read_ns;
			read_most = read_ns > read_most ? read_ns : read_most;
			reads++;
			last_read = read_began;
			if (why == 4) {
				gap_check(true);
			}
			if (report_valid(r)) {
				report(r);
				/* a touch found now and then with no pulse ever seen, three times: the line does not reach the latch */
				if (why == 3 && use_eint && eint_hits == 0 && ++eint_misses == 3) {
					use_eint = 0;
					printf("himax: eint: three touches and no pulse -- reading every %u us instead\n", poll_us);
				}
			}
		}
		if (now - last_say >= say_every) {
			last_say = now;
			printf("himax: so far %u reports, %u finger positions, %u bad checksums; "
			    "last finger 0 at %u, %u; a read takes %llu us on average, %llu at the most (%llu reads: %llu on a pulse, "
			    "%llu for a finger down, %llu now and then, %llu polling; %llu pulses)\n", reports, touches, bad_sums, last_x[0],
			    last_y[0], reads ? read_total / reads / 1000 : 0, read_most / 1000, reads, why_count[1], why_count[2],
			    why_count[3], why_count[4], eint_hits);
		}
		delay(use_eint ? 1000 : poll_us);
	}
}

void
redwood_himax_init(void)
{
	uint32_t which = 0;
	thread_t thread;

	/* 1 Goodix (POCO), 2 OmniVision TD4160 (Infinix), 3 this phone's Himax */
	if (!PE_parse_boot_argn("touchscreen", &which, sizeof(which)) || which != 3) {
		return;
	}
	if (kernel_thread_start(himax_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		printf("himax: cannot start the thread that reads the touch screen\n");
	}
}
