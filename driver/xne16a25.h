/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KTC_XNE16A25_H
#define KTC_XNE16A25_H

#ifdef __KERNEL__
#include <linux/errno.h>
#else
#include <errno.h>
#include <stdbool.h>
#endif

/* Shared by the Linux module, userspace diagnostics and the offline tests. */
#define KTC_PRODUCT_SKU "XNE16A25"
#define KTC_SYS_VENDOR "SchenkerTechnologiesGmbH"
#define KTC_BOARD_VENDOR "NB02"
#define KTC_BOARD_NAME "X6FR5xxY"
#define KTC_BIOS "N.1.40A34"
#define KTC_EC "1.55"
#define KTC_HID "INOU0000"
#define KTC_PLATFORM KTC_HID ":00"
#define KTC_DRIVER "ktc_xmg"

enum ktc_sensor {
	KTC_MAIN_HIGH = 0x0464,
	KTC_MAIN_LOW = 0x0465,
	KTC_SECOND_HIGH = 0x046c,
	KTC_SECOND_LOW = 0x046d,
	KTC_FAN_COUNT = 2,
	KTC_CACHE_MS = 1000,
	/* Leave room for the 500 ms control period, including start/step
	 * latency and scheduling jitter, before a passive sample expires.
	 */
	KTC_CONTROL_REFRESH_MS = KTC_CACHE_MS / 4,
	KTC_RPM_MAX_ATTEMPTS = 3,
	/* Sanity bound for the notebook tachometers, not a target RPM. */
	KTC_MAX_RPM = 12000
};

enum ktc_rpm_access {
	KTC_RPM_OBSERVE,   /* idle hwmon or explicit status */
	KTC_RPM_CONTROL,   /* START or STEP */
	KTC_RPM_CACHE_ONLY
};

struct ktc_reading {
	unsigned long updated;
	int result;
	bool initialized;
};

/* Caller supplies monotonic tick counts in the same units. Unsigned
 * subtraction also covers a wrap between publication and retrieval.
 * A cached error throttles repeated failures for the full interval.
 */
static inline bool ktc_rpm_hit(const struct ktc_reading *sample,
			       unsigned long now, unsigned long validity,
			       unsigned long refresh, enum ktc_rpm_access access)
{
	unsigned long age = now - sample->updated;

	if (!sample->initialized || age >= validity)
		return false;
	return access != KTC_RPM_CONTROL || sample->result < 0 || age < refresh;
}

/* jiffies need not advance while asleep. Discard cached errors too. */
static inline void ktc_invalidate_readings(struct ktc_reading *readings)
{
	int channel;

	for (channel = 0; channel < KTC_FAN_COUNT; ++channel)
		readings[channel].initialized = false;
}

/* Negative callback values represent failed ACPI reads. Never convert them
 * to zero RPM. Discard the sample if the high byte changes during the read.
 */
typedef int (*ktc_read_byte)(void *ctx, enum ktc_sensor address);

static inline int ktc_fan_sample(int channel, ktc_read_byte read_byte, void *ctx)
{
	enum ktc_sensor high, low;
	int first, last, fraction, rpm;

	switch (channel) {
	case 0:
		high = KTC_MAIN_HIGH;
		low = KTC_MAIN_LOW;
		break;
	case 1:
		high = KTC_SECOND_HIGH;
		low = KTC_SECOND_LOW;
		break;
	default:
		return -EINVAL;
	}
	first = read_byte(ctx, high);
	if (first < 0 || first > 0xff)
		return -EIO;
	fraction = read_byte(ctx, low);
	if (fraction < 0 || fraction > 0xff)
		return -EIO;
	last = read_byte(ctx, high);
	if (last < 0 || last > 0xff)
		return -EIO;
	if (first != last)
		return -EAGAIN;

	rpm = (first << 8) | fraction;
	return rpm <= KTC_MAX_RPM ? rpm : -ERANGE;
}

/* When the counter crosses a byte boundary, acquire a fresh high-low-high
 * triple under the same lock. Never mask an EC error or reuse a stale RPM.
 */
static inline int ktc_fan_read(int channel, ktc_read_byte read_byte, void *ctx)
{
	int attempt, rpm;

	for (attempt = 0; attempt < KTC_RPM_MAX_ATTEMPTS; ++attempt) {
		rpm = ktc_fan_sample(channel, read_byte, ctx);
		if (rpm != -EAGAIN)
			return rpm;
	}
	return -EAGAIN;
}
#endif
