/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef KTC_UAPI_H
#define KTC_UAPI_H
#include <linux/ioctl.h>
#include <linux/types.h>

#define KTC_DEVICE_NAME "ktc_fans"
#define KTC_DEVICE_PATH "/dev/" KTC_DEVICE_NAME
#define KTC_ABI 1
#define KTC_WATCHDOG_MS 2500
#define KTC_PERCENT_MIN 60
#define KTC_PERCENT_MAX 100
/* Optional ABI 1 extension. KTC_START remains a 60..100% session. */
#define KTC_QUIET_MIN 30
#define KTC_QUIET_V1 (1U << 0)
/* Guarded fallback if a confirmed lease cannot be handed back. */
#define KTC_QUIET_RECOVERY (1U << 1)

enum {
	KTC_EC_MIN_C = 1,
	KTC_EC_MAX_C = 125,
	KTC_EC_FULL_C = 85,
};

/* The EC may be hotter than the userspace samples. The independent
 * minimum is a staircase, not an interpolation of the user curve.
 */
static inline unsigned int ktc_quiet_floor(int hotter_c)
{
	static const struct {
		int from_c;
		unsigned int percent;
	} limits[] = {
		{ KTC_EC_FULL_C, KTC_PERCENT_MAX },
		{ 80, 95 }, { 75, 80 }, { 70, 60 },
		{ 65, 50 }, { 60, 40 }, { 55, 35 },
	};
	unsigned int i;

	for (i = 0; i < sizeof(limits) / sizeof(limits[0]); ++i)
		if (hotter_c >= limits[i].from_c)
			return limits[i].percent;
	return KTC_QUIET_MIN;
}

enum ktc_mode {
	KTC_UNAVAILABLE,
	KTC_MAINBOARD,
	KTC_PROGRAM,
	KTC_RECOVERY,
	KTC_EXTERNAL
};

/* GET returns controller state. CHECK also samples the EC, without writes.
 * Since 0.3.8, O_RDONLY | O_NONBLOCK is reserved for background observers.
 * GET and CHECK return -EAGAIN if the controller lock is held. Background
 * CHECK returns -EBUSY during a lease. No status is copied on either error.
 * A successful lock acquisition does not bound subsequent firmware latency.
 * O_RDONLY without O_NONBLOCK is for explicit, serialized diagnostics.
 * These restrictions never change the owner's handshake or STOP.
 * If CHECK observes that firmware took over, the old lease is revoked.
 * That CHECK reports -EPIPE in error and clears owner and duty readbacks.
 * GET without a session cannot determine whether an external controller
 * has since taken over. Only a successful CHECK can confirm KTC_MAINBOARD.
 * Failed CHECK returns no temperatures or duties. A mode or duty conflict
 * disarms further PWM writes for that session, including recovery PWM.
 * Since 0.3.9 GET preserves that error and suppresses stale readings.
 * The original owner can still STOP. START has a separate deadline and
 * STEP cannot renew an expired lease. An in-flight firmware operation
 * may complete later. Handoff remains possible after either deadline.
 * Since 0.3.10 START returns -EBUSY on contention. Check the status
 * again before requesting a new takeover. STEP and STOP spanning a
 * change of lease return -ESTALE even on the same open description.
 * A STEP overtaken by another successful STEP also returns -ESTALE.
 * Since 0.3.11 STEP uses one generation across both kinds of change.
 * Active CHECK shares the lease deadline and discards expired readings.
 * pwm1/pwm2 indicate duty in percent, not a measurement of rotor speed.
 * For a quiet lease only, GET on the owning file reports the EC temperatures
 * of the last successful STEP. Both are -1 before the first confirmed step,
 * for other files and for standard leases. CHECK samples live temperatures
 * without replacing the STEP report. Each confirmed quiet duty is the larger
 * of the requested value and ktc_quiet_floor(max(cpu_c, gpu_c)).
 * Negative values denote unavailable readings.
 */
struct ktc_status {
	__u32 abi;
	__u32 mode;
	__u32 owner; /* this open file description owns control */
	__s32 pwm1;
	__s32 pwm2;
	__s32 cpu_c;
	__s32 gpu_c;
	__s32 error; /* last negative errno for diagnostic purposes */
};

struct ktc_step {
	__u32 abi;
	__u32 fan1;
	__u32 fan2;
};

#define KTC_MAGIC 0xbc
#define KTC_GET   _IOR(KTC_MAGIC, 0, struct ktc_status)
#define KTC_CHECK _IOR(KTC_MAGIC, 1, struct ktc_status)
#define KTC_START _IO(KTC_MAGIC, 2)
#define KTC_STEP  _IOW(KTC_MAGIC, 3, struct ktc_step)
#define KTC_STOP  _IO(KTC_MAGIC, 4)
/* This side-effect-free capability query does not claim a lease. */
#define KTC_QUIET_CAPS  _IOR(KTC_MAGIC, 5, __u32)
#define KTC_START_QUIET _IO(KTC_MAGIC, 6)
#endif
