// SPDX-License-Identifier: MIT
// FT9368 identity and capture diagnostics over Linux spidev.
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/spi/spidev.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "brisk-trial.h"
#include "touch-gate.h"
#ifdef WITH_VENDOR_TRIAL
#include "vendor-trial.h"
#endif

enum {
	HEADER_LEN = 7, INFO_LEN = 32, WIDTH = 64, HEIGHT = 80,
	FRAME_LEN = WIDTH * HEIGHT, ATTEMPTS = 6, MAX_SPEED = 1000000,
};

enum framing { SPLIT, DUPLEX };

struct link {
	int fd;
	uint32_t speed;
	enum framing framing;
};

static void wait_ms(unsigned int ms)
{
	struct timespec req = { .tv_sec = ms / 1000,
	                        .tv_nsec = (long)(ms % 1000) * 1000000L };
	while (nanosleep(&req, &req) < 0 && errno == EINTR)
		;
}

static int transfer(int fd, unsigned long cmd, struct spi_ioc_transfer *xf,
                    size_t total)
{
	int ret = ioctl(fd, cmd, xf);
	if (ret < 0) {
		perror("SPI_IOC_MESSAGE");
		return -1;
	}
	if ((size_t)ret != total) {
		fputs("Incomplete SPI transaction.\n", stderr);
		return -1;
	}
	return 0;
}

static int read_register(struct link bus, uint16_t addr, uint8_t *data, uint16_t len)
{
	uint8_t tx[HEADER_LEN + FRAME_LEN] = {
		addr >> 8, addr & 0xff, len >> 8, len & 0xff, 0, 0, 0,
	};
	uint8_t rx[HEADER_LEN + FRAME_LEN];
	size_t total = HEADER_LEN + (size_t)len;
	struct spi_ioc_transfer xf[] = {
		{ .tx_buf = (uintptr_t)tx, .len = HEADER_LEN,
		  .speed_hz = bus.speed, .bits_per_word = 8 },
		{ .rx_buf = (uintptr_t)data, .len = len,
		  .speed_hz = bus.speed, .bits_per_word = 8 },
	};

	// Split means two transfers in the same message, not two CS windows.
	if (bus.framing == SPLIT)
		return transfer(bus.fd, SPI_IOC_MESSAGE(2), xf, total);

	xf[0].len = total;
	xf[0].rx_buf = (uintptr_t)rx;
	if (transfer(bus.fd, SPI_IOC_MESSAGE(1), xf, total) < 0)
		return -1;
	memcpy(data, rx + HEADER_LEN, len);
	return 0;
}

static const char *framing_name(enum framing framing)
{
	return framing == SPLIT ? "split" : "full-duplex";
}

static int write_command(struct link bus, const uint8_t *command, size_t len)
{
	struct spi_ioc_transfer xf = {
		.tx_buf = (uintptr_t)command, .len = len,
		.speed_hz = bus.speed, .bits_per_word = 8,
	};
	return transfer(bus.fd, SPI_IOC_MESSAGE(1), &xf, len);
}

static int wake_sensor(struct link bus)
{
	static const uint8_t request[] = { 0xff, 0, 0, 0 };
	if (write_command(bus, request, sizeof(request)) < 0)
		return -1;
	wait_ms(5);
	return 0;
}

static int measure_identity(struct link bus, unsigned int gap_ms, bool wake)
{
	unsigned int hits = 0, status02 = 0;
	printf("Identity: %s, %" PRIu32 " Hz, gap=%u ms, pre-wake=%s\n",
	       framing_name(bus.framing), bus.speed, gap_ms, wake ? "yes" : "no");
	for (unsigned int attempt = 1; attempt <= ATTEMPTS; ++attempt) {
		uint8_t info[INFO_LEN];
		// Apply the same idle window before every attempt, including the first.
		wait_ms(gap_ms);
		if (wake && wake_sensor(bus) < 0)
			return -1;
		if (read_register(bus, 0x9180, info, INFO_LEN) < 0)
			return -1;
		unsigned int chip = ((unsigned int)info[19] << 8) | info[20];
		bool match = chip == 0x9368 && info[22] == 0xaa &&
		             info[23] == WIDTH && info[24] == HEIGHT;
		hits += match;
		bool uniform02 = info[0] == 2 && !memcmp(info, info + 1, INFO_LEN - 1);
		status02 += uniform02;
		printf("  %u: chip=0x%04x marker=0x%02x geometry=%ux%u%s%s\n",
		       attempt, chip, (unsigned int)info[22], (unsigned int)info[23],
		       (unsigned int)info[24], match ? " OK" : "", uniform02 ? " (all 02)" : "");
	}
	printf("  valid: %u/%u; all 02: %u/%u\n", hits, (unsigned int)ATTEMPTS,
	       status02, (unsigned int)ATTEMPTS);
	return hits;
}

static int capture_frame(struct link bus, uint8_t frame[FRAME_LEN], bool wake_before_read)
{
	static const uint8_t command[] = {
		0x70, 0x07, 0xf8, 0x00, 0x3b, 0, 0, 0, 1, 0, 0,
	};
	if (wake_sensor(bus) < 0 || write_command(bus, command, sizeof(command)) < 0)
		return -1;
	wait_ms(60);
	if (wake_before_read && wake_sensor(bus) < 0)
		return -1;
	return read_register(bus, 0x9080, frame, FRAME_LEN);
}

struct previous_frame {
	bool valid;
	uint8_t pixels[FRAME_LEN];
};

static void summarize_frame(const uint8_t frame[FRAME_LEN], struct previous_frame *previous)
{
	unsigned int hist[256] = {0};
	unsigned int sum = 0, squares = 0, gradient = 0;
	unsigned int min = 255, max = 0, peak = 0, changed = 0;
	for (unsigned int i = 0; i < FRAME_LEN; ++i) {
		unsigned int p = frame[i];
		sum += p;
		squares += p * p;
		if (++hist[p] > peak)
			peak = hist[p];
		if (p < min)
			min = p;
		if (p > max)
			max = p;
		if (i % WIDTH)
			gradient += abs((int)p - frame[i - 1]);
		if (previous->valid && p != previous->pixels[i])
			++changed;
	}
	double mean = (double)sum / FRAME_LEN;
	printf("range=%u..%u mean=%.1f variance=%.1f dominant=%.1f%% dx=%.1f",
	       min, max, mean, (double)squares / FRAME_LEN - mean * mean,
	       100.0 * peak / FRAME_LEN, (double)gradient / (HEIGHT * (WIDTH - 1)));
	if (previous->valid)
		printf(" changed=%u/%u", changed, (unsigned int)FRAME_LEN);
	puts("");
	memcpy(previous->pixels, frame, FRAME_LEN);
	previous->valid = true;
}

static bool wait_enter(unsigned int timeout_ms)
{
	struct pollfd input = { .fd = STDIN_FILENO, .events = POLLIN };
	char answer[32];
	return poll(&input, 1, timeout_ms) > 0 && fgets(answer, sizeof(answer), stdin) &&
	       !strcmp(answer, "\n");
}

static int sample(struct link bus, const char *instruction, const char *label,
                  struct previous_frame previous[2])
{
	printf("%s Press Enter (30 s, Ctrl+C to cancel).\n", instruction);
	if (!wait_enter(30000)) {
		fputs("Capture cancelled.\n", stderr);
		return 2;
	}
	for (unsigned int i = 1; i <= 2; ++i) {
		uint8_t status[6];
		if (wake_sensor(bus) < 0 || read_register(bus, 0x9180, status, sizeof(status)) < 0)
			return 2;
		// Log candidate touch-status bytes without treating them as authoritative.
		printf("%s %u status: byte[1]=%02x byte[2]=%02x\n", label, i,
		       (unsigned int)status[1], (unsigned int)status[2]);
		for (unsigned int order = 0; order < 2; ++order) {
			// Reverse the order on the second repetition to expose ordering effects.
			bool extra_wake = order != (i - 1);
			uint8_t frame[FRAME_LEN];
			if (capture_frame(bus, frame, extra_wake) < 0)
				return 2;
			printf("%s %u read-wake=%s: ", label, i, extra_wake ? "yes" : "no");
			summarize_frame(frame, &previous[extra_wake]);
		}
		if (i < 2)
			wait_ms(100);
	}
	return 0;
}

static int pm_test(int fd, uint32_t speed)
{
	const unsigned int gaps[] = {10, 50, 150};
	struct link bus = { fd, speed, SPLIT };
	int status = 0;
	for (size_t i = 0; i < sizeof(gaps) / sizeof(gaps[0]); ++i)
		if (measure_identity(bus, gaps[i], false) < 0)
			status = 2;
	if (measure_identity(bus, 150, true) < 0)
		status = 2;
	return status;
}

static int capture_test(int fd, uint32_t speed)
{
	struct link bus = { fd, speed, SPLIT };
	int hits = measure_identity(bus, 150, true);
	if (hits != ATTEMPTS) {
		puts("FT9368 did not answer every wake-qualified identity read; no capture.");
		return hits < 0 ? 2 : 1;
	}

	struct previous_frame previous[2] = {0};
	puts("Capture diagnostic: wake before each trigger; compare read with and without extra wake.");
	puts("Aggregate statistics only; no image output or matching.");
	if (sample(bus, "Leave the sensor untouched.", "no-finger", previous) ||
	    sample(bus, "Place and hold a finger on the sensor.", "finger", previous) ||
	    sample(bus, "Lift the finger off the sensor.", "released", previous) ||
	    sample(bus, "Place another finger, or shift the original finger, and hold.", "retouch", previous))
		return 2;
	return 0;
}

enum { POLL_MS = 50, MAX_BAD_POLLS = 8, MIN_SLEEP_MS = 250 };

static int64_t clock_ms(clockid_t clock)
{
	struct timespec ts;
	if (clock_gettime(clock, &ts) < 0) {
		perror("clock_gettime");
		exit(2);
	}
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t sleep_offset_ms(void)
{
	for (unsigned int i = 0; i < 5; ++i) {
		int64_t before = clock_ms(CLOCK_MONOTONIC);
		int64_t boot = clock_ms(CLOCK_BOOTTIME);
		int64_t after = clock_ms(CLOCK_MONOTONIC);
		if (after - before <= 20)
			return boot - (before + (after - before) / 2);
	}
	fputs("Could not get a stable system clock sample.\n", stderr);
	exit(2);
}

static bool sleep_detected(int64_t start_offset)
{
	return sleep_offset_ms() - start_offset >= MIN_SLEEP_MS;
}

static bool flat_frame(const uint8_t *frame)
{
	return !memcmp(frame, frame + 1, FRAME_LEN - 1);
}

static int read_touch(struct link bus, uint8_t *touch)
{
	uint8_t status[6];
	if (wake_sensor(bus) < 0 || read_register(bus, 0x9180, status, sizeof(status)) < 0)
		return -1;
	*touch = status[1];
	return 0;
}

static int collect_frames(void *transport, unsigned int target, unsigned int limit,
                          unsigned int timeout_sec, FrameReceiver receiver, void *receiver_data)
{
	struct link bus = *(const struct link *)transport;
	struct previous_frame previous = {0};
	struct touch_gate gate = { .state = WAIT_RELEASE };
	unsigned int captured = 0, attempts = 0, bad = 0;
	int64_t offset = sleep_offset_ms();
	int64_t deadline = clock_ms(CLOCK_BOOTTIME) + (int64_t)timeout_sec * 1000;

	if (measure_identity(bus, 150, true) != ATTEMPTS) {
		fputs("Cannot establish a stable FT9368 session.\n", stderr);
		return 2;
	}
	printf("Automatic capture: %u samples. Leave the sensor untouched to start.\n", target);
	while (clock_ms(CLOCK_BOOTTIME) < deadline) {
		uint8_t touch;
		if (sleep_detected(offset))
			goto interrupted;
		if (read_touch(bus, &touch) < 0)
			return 2;
		if (sleep_detected(offset))
			goto interrupted;
		if (touch == 0 || touch == 0x11) {
			bad = 0;
		} else if (++bad >= MAX_BAD_POLLS) {
			fprintf(stderr, "Repeated unrecognized touch status: byte[1]=0x%02x.\n",
			        (unsigned int)touch);
			return 2;
		}

		enum touch_event event = touch_update(&gate, touch);
		if (event == RELEASED) {
			if (captured == target) {
				puts("Session complete: final release detected.");
				return 0;
			}
			if (attempts >= limit)
				break;
			if (!previous.valid) {
				if (capture_frame(bus, previous.pixels, false) < 0)
					return 2;
				if (sleep_detected(offset))
					goto interrupted;
				previous.valid = true;
			}
			puts("Touch the sensor and hold until asked to lift.");
		} else if (event == PRESSED) {
			uint8_t frame[FRAME_LEN];
			++attempts;
			if (capture_frame(bus, frame, false) < 0)
				return 2;
			if (sleep_detected(offset))
				goto interrupted;
			if (clock_ms(CLOCK_BOOTTIME) >= deadline)
				break;
			if (flat_frame(frame) || !memcmp(frame, previous.pixels, FRAME_LEN)) {
				puts("Blank or unchanged frame: not counted. Lift and try again.");
			} else {
				if (receiver) {
					printf("Fresh frame (touch %u): ", attempts);
					summarize_frame(frame, &previous);
					int result = receiver(frame, sizeof(frame), receiver_data);
					if (sleep_detected(offset))
						goto interrupted;
					if (result < 0)
						return 2;
					if (result > 0)
						++captured;
					if (result == 2)
						target = captured;
				} else {
					printf("Fresh sample %u/%u: ", ++captured, target);
					summarize_frame(frame, &previous);
				}
				puts("Lift your finger.");
			}
		}
		wait_ms(POLL_MS);
	}
	if (sleep_detected(offset))
		goto interrupted;
	fprintf(stderr, "Session incomplete: %s (%u/%u, %u touches, final release required).\n",
	        attempts >= limit ? "touch limit reached" : "timed out", captured, target, attempts);
	return 1;

interrupted:
	fputs("System sleep detected during capture. Session discarded; restart after resume.\n", stderr);
	return 2;
}

static int automatic_capture(struct link bus, unsigned int target)
{
	return collect_frames(&bus, target, 4 * target + 4, 45, NULL, NULL);
}

static int wait_for_resume(void)
{
	int64_t offset = sleep_offset_ms();
	puts("Suspend the laptop from the desktop menu now. After waking, press Enter.");
	puts("No sensor I/O while waiting (120 s awake time, Ctrl+C to cancel).");
	if (!wait_enter(120000) || !sleep_detected(offset)) {
		fputs("No system sleep detected during the wait; test not completed.\n", stderr);
		return 1;
	}
	return 0;
}

static int sleep_test(struct link bus)
{
	puts("=== Before suspend ===");
	int ret = automatic_capture(bus, 2);
	if (ret)
		return ret;
	ret = wait_for_resume();
	if (ret)
		return ret;

	puts("=== After resume: new session, chip ID checked again ===");
	return automatic_capture(bus, 2);
}

enum operation { IDENTIFY, CAPTURE, TEST_PM, SESSION, TEST_SLEEP, TEST_BRISK, TEST_VENDOR, TEST_VENDOR_SLEEP };

static int probe(int fd, enum operation operation, const char *launcher)
{
	(void)launcher;
	uint32_t mode, max_speed;
	uint8_t bits;
	struct link best = { .fd = fd };
	int best_hits = -1;

	if (ioctl(fd, SPI_IOC_RD_MODE32, &mode) < 0 ||
	    ioctl(fd, SPI_IOC_RD_MAX_SPEED_HZ, &max_speed) < 0 ||
	    ioctl(fd, SPI_IOC_RD_BITS_PER_WORD, &bits) < 0) {
		perror("Read spidev configuration");
		return 2;
	}
	printf("spidev: mode=0x%" PRIx32 " max_speed=%" PRIu32 "Hz bits=%u\n",
	       mode, max_speed, (unsigned int)bits);
	if (!max_speed || (bits && bits != 8) || (mode & ~(uint32_t)(SPI_MODE_3 | SPI_CS_HIGH))) {
		fputs("Unexpected SPI settings; no transfer sent.\n", stderr);
		return 2;
	}

	uint32_t speed = max_speed < MAX_SPEED ? max_speed : MAX_SPEED;
	struct link bus = { fd, speed, SPLIT };
	if (operation == TEST_PM)
		return pm_test(fd, speed);
	if (operation == CAPTURE)
		return capture_test(fd, speed);
	if (operation == SESSION)
		return automatic_capture(bus, 3);
	if (operation == TEST_SLEEP)
		return sleep_test(bus);
#ifdef WITH_BRISK_TRIAL
	if (operation == TEST_BRISK)
		return run_brisk_trial(collect_frames, &bus);
#endif
#ifdef WITH_VENDOR_TRIAL
	if (operation == TEST_VENDOR || operation == TEST_VENDOR_SLEEP)
		return run_vendor_trial(collect_frames, &bus, launcher,
		                        operation == TEST_VENDOR_SLEEP ? wait_for_resume : NULL);
#endif
	for (unsigned int round = 0; round < 2; ++round) {
		for (unsigned int shape = SPLIT; shape <= DUPLEX; ++shape) {
			struct link bus = { fd, speed, shape };
			int hits = measure_identity(bus, 50, false);
			if (hits > best_hits) {
				best = bus;
				best_hits = hits;
			}
		}
		if (best_hits == ATTEMPTS || speed <= 500000)
			break;
		speed = 500000;
	}
	if (best_hits < 2) {
		puts("No repeatable FT9368 identity on one transport configuration; no capture.");
		return best_hits < 0 ? 2 : 1;
	}
	printf("FT9368 identified. Best: %s at %" PRIu32 " Hz, %d/%u valid reads%s.\n",
	       framing_name(best.framing), best.speed, best_hits, (unsigned int)ATTEMPTS,
	       best_hits == ATTEMPTS ? "" : " (link still intermittent)");
	return 0;
}

int main(int argc, char **argv)
{
	struct stat st;
	const char *launcher = NULL;
	enum operation op = IDENTIFY;
	if (argc == 3 && !strcmp(argv[2], "--capture"))
		op = CAPTURE;
	else if (argc == 3 && !strcmp(argv[2], "--pm-test"))
		op = TEST_PM;
	else if (argc == 3 && !strcmp(argv[2], "--session"))
		op = SESSION;
	else if (argc == 3 && !strcmp(argv[2], "--sleep-test"))
		op = TEST_SLEEP;
#ifdef WITH_BRISK_TRIAL
	else if (argc == 3 && !strcmp(argv[2], "--brisk-test"))
		op = TEST_BRISK;
#endif
#ifdef WITH_VENDOR_TRIAL
	else if (argc == 4 && argv[3][0] == '/' &&
	         (!strcmp(argv[2], "--vendor-test") || !strcmp(argv[2], "--vendor-sleep-test"))) {
		op = !strcmp(argv[2], "--vendor-sleep-test") ? TEST_VENDOR_SLEEP : TEST_VENDOR;
		launcher = argv[3];
	}
#endif
	else if (argc != 2) {
		fprintf(stderr, "Usage: %s /dev/spidevN.M [--capture | --pm-test | --session | --sleep-test"
#ifdef WITH_BRISK_TRIAL
		        " | --brisk-test"
#endif
#ifdef WITH_VENDOR_TRIAL
		        " | {--vendor-test | --vendor-sleep-test} /path/to/vendor-sandbox.sh"
#endif
		        "]\n", argv[0]);
		return 2;
	}
	if ((op == CAPTURE || op == TEST_SLEEP || op == TEST_VENDOR_SLEEP) && !isatty(STDIN_FILENO)) {
		fputs("Capture requires an interactive terminal.\n", stderr);
		return 2;
	}
	if ((op == CAPTURE || op == SESSION || op == TEST_SLEEP || op == TEST_BRISK ||
	     op == TEST_VENDOR || op == TEST_VENDOR_SLEEP) &&
	    prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) < 0) {
		perror("Disable core dumps for capture");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	setvbuf(stdin, NULL, _IONBF, 0);
	int fd = open(argv[1], O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) {
		perror(argv[1]);
		return 2;
	}
	if (fstat(fd, &st) < 0 || !S_ISCHR(st.st_mode)) {
		fputs("Not a character device.\n", stderr);
		close(fd);
		return 2;
	}
	int ret = probe(fd, op, launcher);
	close(fd);
	return ret;
}
