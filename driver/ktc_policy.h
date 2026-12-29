/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KTC_POLICY_H
#define KTC_POLICY_H
#include "ktc_uapi.h"
#include "xne16a25.h"

/* Fixed X6FR5xxY protocol. No user-supplied EC addresses. */
enum ktc_field {
	KTC_CPU_C = 0x043e,
	KTC_GPU_C = 0x044f,
	KTC_MODE = 0x0751,
	KTC_PWM_A = 0x1804,
	KTC_PWM_B = 0x1809,
};
enum {
	KTC_FULL = 1 << 6,
	KTC_MODE_INVALID = 0xff,
	KTC_PWM_SCALE = 2, /* 200 controller units = 100% */
	KTC_PWM_MAX = KTC_PERCENT_MAX * KTC_PWM_SCALE,
	KTC_FAN_MIN_RPM = 500,
	/* All real reads are already paced by the EC transport. */
	KTC_PWM_READ_ATTEMPTS = 3,
	KTC_START_READ_ATTEMPTS = 4,
	KTC_START_FULL_CONFIRMATIONS = 2,
	/* START budget in milliseconds, including lock contention and
	 * transition time. Match the client control sample freshness limit.
	 */
	KTC_START_TIMEOUT_MS = 1500,
	/* No transaction dispatched. Negative write results can mean lost
	 * acknowledgements and must not be mistaken for this case.
	 */
	KTC_WRITE_EXPIRED = 1,
	/* A skipped byte read, outside both the wire and errno ranges.
	 * Do not disarm recovery on the basis of an unissued transaction.
	 */
	KTC_READ_EXPIRED = KTC_MODE_INVALID + 1,
};
struct ktc_io {
	int (*read)(enum ktc_field field);
	int (*write)(enum ktc_field field, unsigned int value);
	int (*rpm)(int index, enum ktc_rpm_access access);
	void (*fault)(enum ktc_field field, int error, int expected, int observed);
	void (*settle_start)(void);
	/* Covers START, STEP and in-lease CHECK, never the handoff. */
	bool (*expired)(void);
};
struct ktc_policy {
	const struct ktc_io *io;
	bool claimed; /* Includes an unconfirmed mode write until release verifies it. */
	int pwm1;
	int pwm2;
	bool quiet; /* Set only after both full-speed replies have been verified. */
	int step_cpu_c;
	int step_gpu_c;
	/* Exact claimed mode. Zero (no KTC_FULL bit) permanently disarms
	 * PWM writes until a new, verified takeover.
	 */
	int recovery_mode;
};

static inline bool ktc_skipped_read(const struct ktc_policy *p, int raw)
{
	return raw == KTC_READ_EXPIRED && p->io->expired();
}

static inline void ktc_clear_quiet(struct ktc_policy *p)
{
	p->quiet = false;
	p->step_cpu_c = -1;
	p->step_gpu_c = -1;
}

/* The owner check and the duty snapshot share ktc_lock in ktc_query. */
static inline void ktc_step_temperatures(const struct ktc_policy *p, struct ktc_status *s)
{
	bool visible = s->owner && p->claimed && p->quiet;

	s->cpu_c = visible ? p->step_cpu_c : -1;
	s->gpu_c = visible ? p->step_gpu_c : -1;
}

static inline unsigned int ktc_min_duty(const struct ktc_policy *p)
{
	return p->claimed && p->quiet ? KTC_QUIET_MIN : KTC_PERCENT_MIN;
}

static inline void ktc_drop_claim(struct ktc_policy *p)
{
	ktc_clear_quiet(p);
	p->claimed = false;
	p->recovery_mode = 0;
	p->pwm1 = -1;
	p->pwm2 = -1;
}

/* A valid clear bit ends the lease at the first observation, even in a
 * read-only CHECK. A later set bit cannot restore the previous owner's
 * rights. An ambiguous read must leave the handoff obligation intact.
 */
static inline int ktc_observe_mode(struct ktc_policy *p)
{
	int mode = p->io->read(KTC_MODE);

	if (ktc_skipped_read(p, mode))
		return -ETIMEDOUT;
	/* A CHECK from a second file observes the same session as STEP.
	 * A later match cannot make a conflict safe again. */
	if (p->claimed && mode != p->recovery_mode)
		p->recovery_mode = 0;
	if (mode < 0 || (mode | KTC_FULL) >= KTC_MODE_INVALID)
		return -EIO;
	if (p->claimed && !(mode & KTC_FULL))
		ktc_drop_claim(p);
	return mode;
}

/* Recheck immediately before ECRW. An observed handoff is final even if
 * a different controller reasserts the bit before the next read.
 */
static inline int ktc_mode_transition(int observed, unsigned int target)
{
	if (observed < 0 || (observed | KTC_FULL) >= KTC_MODE_INVALID ||
	    (target | KTC_FULL) >= KTC_MODE_INVALID)
		return -EAGAIN;
	if (!(target & KTC_FULL) && !(observed & KTC_FULL))
		return -EPIPE;
	return (observed ^ target) == KTC_FULL ? 0 : -EAGAIN;
}

static inline int ktc_thermal(const struct ktc_policy *p, struct ktc_status *s,
			      enum ktc_rpm_access access)
{
	int i, rpm;

	s->cpu_c = p->io->read(KTC_CPU_C);
	if (p->io->expired())
		return -ETIMEDOUT;
	s->gpu_c = p->io->read(KTC_GPU_C);
	if (p->io->expired())
		return -ETIMEDOUT;
	if (s->cpu_c < KTC_EC_MIN_C || s->cpu_c > KTC_EC_MAX_C ||
	    s->gpu_c < KTC_EC_MIN_C || s->gpu_c > KTC_EC_MAX_C)
		return -ENODATA;
	for (i = 0; i < KTC_FAN_COUNT; ++i) {
		rpm = p->io->rpm(i, access);
		if (p->io->expired())
			return -ETIMEDOUT;
		if (rpm < KTC_FAN_MIN_RPM || rpm > KTC_MAX_RPM)
			return -ENODATA;
	}
	return 0;
}

static inline int ktc_owned(struct ktc_policy *p)
{
	int mode;

	if (p->io->expired())
		return -ETIMEDOUT;
	mode = ktc_observe_mode(p);
	if (mode < 0)
		return mode;
	if (!p->claimed)
		return -EPIPE;
	if (p->io->expired())
		return -ETIMEDOUT;
	return p->recovery_mode ? 0 : -ESTALE;
}

static inline int ktc_fault(struct ktc_policy *p, enum ktc_field field,
			    int error, int expected, int observed)
{
	p->recovery_mode = 0;
	if (p->io->fault)
		p->io->fault(field, error, expected, observed);
	return error;
}

/* A successful WMI write can still read back our *previous* duty briefly.
 * Only poll that particular transition. Never repeat a write, accept rounded
 * values, or overwrite a change by firmware or another controller. If either
 * fan has reached its target, a subsequent regression is a conflict too.
 */
static inline int ktc_verify_pair(struct ktc_policy *p, int raw_a, int raw_b,
				  bool after_write)
{
	const enum ktc_field fields[] = { KTC_PWM_A, KTC_PWM_B };
	const int targets[] = { raw_a, raw_b };
	const int previous[] = { p->pwm1 * KTC_PWM_SCALE, p->pwm2 * KTC_PWM_SCALE };
	bool pending[] = { after_write && p->pwm1 >= 0 && previous[0] != raw_a,
			   after_write && p->pwm2 >= 0 && previous[1] != raw_b };
	int attempt, channel, value, rc;

	for (attempt = 0; attempt < KTC_PWM_READ_ATTEMPTS; ++attempt) {
		for (channel = 0; channel < KTC_FAN_COUNT; ++channel) {
			value = p->io->read(fields[channel]);
			if (ktc_skipped_read(p, value))
				return -ETIMEDOUT;
			if (value < 0)
				return ktc_fault(p, fields[channel], -EIO, targets[channel], value);
			if (value == targets[channel]) {
				pending[channel] = false;
			} else if (!pending[channel] || value != previous[channel] ||
				   attempt + 1 == KTC_PWM_READ_ATTEMPTS) {
				return ktc_fault(p, fields[channel],
						 after_write ? -EBADMSG : -ESTALE,
						 targets[channel], value);
			}
			if (p->io->expired())
				return -ETIMEDOUT;
		}
		if (!pending[0] && !pending[1])
			return 0;
		rc = ktc_owned(p);
		if (rc)
			return rc;
	}
	return -EBADMSG;
}

static inline void ktc_clear_readings(struct ktc_status *s)
{
	s->pwm1 = -1;
	s->pwm2 = -1;
	s->cpu_c = -1;
	s->gpu_c = -1;
}

static inline int ktc_probe_mode(struct ktc_policy *p, struct ktc_status *s)
{
	bool was_claimed = p->claimed;
	int prior_mode = p->recovery_mode;
	int mode;

	if (p->io->expired())
		return -ETIMEDOUT;
	mode = ktc_observe_mode(p);
	if (mode < 0)
		return mode;
	if (was_claimed && !p->claimed) {
		s->owner = 0;
		return -EPIPE;
	}
	if (!p->claimed && (mode & KTC_FULL))
		return -EBUSY;
	if (prior_mode && mode != prior_mode)
		return -ESTALE;
	if (p->io->expired())
		return -ETIMEDOUT;
	return mode;
}

/* Keep the raw PWM pair until START has verified the first ramp.
 * Only the public CHECK response uses integer percentages.
 */
struct ktc_snapshot {
	int mode;
	int raw[KTC_FAN_COUNT];
};

/* Publish only a complete sample bracketed by consistent mode reads.
 * START uses the final mode byte for its guarded transition.
 */
static inline int ktc_sample_status(struct ktc_policy *p, struct ktc_status *s,
				    struct ktc_snapshot *snapshot, enum ktc_rpm_access access)
{
	struct ktc_status values = {};
	int mode, a, b, ret;

	ktc_clear_readings(s);
	mode = ktc_probe_mode(p, s);
	if (mode < 0)
		return mode;
	ret = ktc_thermal(p, &values, access);
	if (ret)
		return ret;
	if (p->claimed) {
		/* Compare both raw channels before rounding. Never retry a
		 * mismatched read for a settled pair. */
		a = p->pwm1 * KTC_PWM_SCALE;
		b = p->pwm2 * KTC_PWM_SCALE;
		ret = ktc_verify_pair(p, a, b, false);
		if (ret)
			return ret;
	} else {
		a = p->io->read(KTC_PWM_A);
		if (p->io->expired())
			return -ETIMEDOUT;
		b = p->io->read(KTC_PWM_B);
		if (p->io->expired())
			return -ETIMEDOUT;
		if (a <= 0 || b <= 0 || a > KTC_PWM_MAX || b > KTC_PWM_MAX)
			return -EPROTO;
	}
	ret = ktc_probe_mode(p, s);
	if (ret < 0)
		return ret;
	if (ret != mode)
		return -EAGAIN;
	snapshot->mode = mode;
	snapshot->raw[0] = a;
	snapshot->raw[1] = b;
	s->cpu_c = values.cpu_c;
	s->gpu_c = values.gpu_c;
	return 0;
}

static inline int ktc_inspect(struct ktc_policy *p, struct ktc_status *s)
{
	struct ktc_snapshot snapshot;
	int rc = ktc_sample_status(p, s, &snapshot, KTC_RPM_OBSERVE);

	if (rc)
		return rc;
	s->pwm1 = snapshot.raw[0] / KTC_PWM_SCALE;
	s->pwm2 = snapshot.raw[1] / KTC_PWM_SCALE;
	return 0;
}

static inline int ktc_write_duty(struct ktc_policy *p, enum ktc_field field, int raw)
{
	int rc = ktc_owned(p);

	if (rc)
		return rc;
	rc = p->io->write(field, raw);
	if (rc == KTC_WRITE_EXPIRED)
		return -ETIMEDOUT;
	if (rc)
		return ktc_fault(p, field, -EREMOTEIO, raw, rc);
	return p->io->expired() ? -ETIMEDOUT : 0;
}

/* The EC acknowledged a mode write but still reports our exact mode.
 * A stopped owner can no longer raise the curve on a temperature rise.
 * Only raise verified duties. Confirm both raw channels before the first
 * write and after each change, and check ownership at every write.
 */
static inline void ktc_recovery_full(struct ktc_policy *p)
{
	const enum ktc_field fields[] = { KTC_PWM_A, KTC_PWM_B };
	int raw[KTC_FAN_COUNT];
	int i;

	if (!p->claimed || !p->recovery_mode ||
	    p->pwm1 < KTC_QUIET_MIN || p->pwm1 > KTC_PERCENT_MAX ||
	    p->pwm2 < KTC_QUIET_MIN || p->pwm2 > KTC_PERCENT_MAX)
		return;
	raw[0] = p->pwm1 * KTC_PWM_SCALE;
	raw[1] = p->pwm2 * KTC_PWM_SCALE;
	if (raw[0] == KTC_PWM_MAX && raw[1] == KTC_PWM_MAX)
		return;
	if (ktc_verify_pair(p, raw[0], raw[1], false))
		return;
	for (i = 0; i < KTC_FAN_COUNT; ++i) {
		if (raw[i] == KTC_PWM_MAX)
			continue;
		if (ktc_write_duty(p, fields[i], KTC_PWM_MAX))
			return;
		raw[i] = KTC_PWM_MAX;
		if (ktc_verify_pair(p, raw[0], raw[1], true) ||
		    ktc_owned(p) || !p->recovery_mode)
			return;
		p->pwm1 = raw[0] / KTC_PWM_SCALE;
		p->pwm2 = raw[1] / KTC_PWM_SCALE;
	}
}

/* Never restore a stale profile byte. Only remove our own full-fan bit.
 * A verified transition to firmware is the only successful handoff.
 */
static inline int ktc_give_back(struct ktc_policy *p)
{
	int mode, observed, rc;

	ktc_clear_quiet(p);
	if (!p->claimed)
		return 0;
	mode = ktc_observe_mode(p);
	if (mode < 0) {
		p->recovery_mode = 0;
		return mode;
	}
	if (!p->claimed)
		return 0;
	rc = p->io->write(KTC_MODE, mode & ~KTC_FULL);
	if (rc == -EPIPE) {
		ktc_drop_claim(p);
		return 0;
	}
	observed = ktc_observe_mode(p);
	if (!p->claimed)
		return 0;
	if (!rc && observed == mode && mode == p->recovery_mode)
		ktc_recovery_full(p);
	/* No second PWM attempt, even on later watchdog ticks.
	 * The firmware may already have cleared the bit during
	 * the guarded write sequence.
	 */
	p->recovery_mode = 0;
	return p->claimed ? -EIO : 0;
}

/* The EC ramps independently when full mode is enabled. During takeover
 * only, allow intermediate samples on the way up from the firmware duty.
 * They NEVER acknowledge a write. Confirm both channels at maximum twice
 * under the same owner before the first curve step can be accepted.
 */
static inline int ktc_start_pair(struct ktc_policy *p, int floor[KTC_FAN_COUNT])
{
	const enum ktc_field fields[] = { KTC_PWM_A, KTC_PWM_B };
	int channel, attempt, value, rc, consecutive = 0;

	if (!p->claimed || p->pwm1 >= 0 || p->pwm2 >= 0)
		return -EPERM;
	p->io->settle_start();
	for (channel = 0; channel < KTC_FAN_COUNT; ++channel) {
		rc = ktc_write_duty(p, fields[channel], KTC_PWM_MAX);
		if (rc)
			return rc;
	}
	for (attempt = 0; attempt < KTC_START_READ_ATTEMPTS; ++attempt) {
		for (channel = 0; channel < KTC_FAN_COUNT; ++channel) {
			value = p->io->read(fields[channel]);
			if (ktc_skipped_read(p, value))
				return -ETIMEDOUT;
			if (value < 0)
				return ktc_fault(p, fields[channel], -EIO, KTC_PWM_MAX, value);
			if (!value || value < floor[channel] || value > KTC_PWM_MAX)
				return ktc_fault(p, fields[channel], -EBADMSG, KTC_PWM_MAX, value);
			if (p->io->expired())
				return -ETIMEDOUT;
			floor[channel] = value;
		}
		rc = ktc_owned(p);
		if (rc)
			return rc;
		if (floor[0] == KTC_PWM_MAX && floor[1] == KTC_PWM_MAX &&
		    ++consecutive == KTC_START_FULL_CONFIRMATIONS) {
			p->pwm1 = KTC_PERCENT_MAX;
			p->pwm2 = KTC_PERCENT_MAX;
			return 0;
		}
	}
	channel = floor[0] < KTC_PWM_MAX ? 0 : 1;
	return ktc_fault(p, fields[channel], -EBADMSG, KTC_PWM_MAX, floor[channel]);
}

static inline int ktc_program_pair(struct ktc_policy *p, unsigned int a, unsigned int b)
{
	int raw_a, raw_b, rc;
	bool change_a = p->pwm1 != (int)a;
	bool change_b = p->pwm2 != (int)b;

	if (!p->claimed || p->pwm1 < 0 || p->pwm2 < 0)
		return -EPIPE;
	if (a < ktc_min_duty(p) || b < ktc_min_duty(p) ||
	    a > KTC_PERCENT_MAX || b > KTC_PERCENT_MAX)
		return -ERANGE;
	raw_a = (int)a * KTC_PWM_SCALE;
	raw_b = (int)b * KTC_PWM_SCALE;
	/* Refuse to overwrite an unexpected change by another controller. */
	if (change_a || change_b) {
		rc = ktc_verify_pair(p, p->pwm1 * KTC_PWM_SCALE, p->pwm2 * KTC_PWM_SCALE, false);
		if (rc)
			return rc;
	}
	if (change_a) {
		rc = ktc_write_duty(p, KTC_PWM_A, raw_a);
		if (rc)
			return rc;
	}
	if (change_b) {
		rc = ktc_write_duty(p, KTC_PWM_B, raw_b);
		if (rc)
			return rc;
	}
	rc = ktc_verify_pair(p, raw_a, raw_b, change_a || change_b);
	if (rc)
		return rc;
	rc = ktc_owned(p);
	if (rc)
		return rc;
	p->pwm1 = (int)a;
	p->pwm2 = (int)b;
	return 0;
}

/* The caller always invokes ktc_give_back on a failed activation or step. */
static inline int ktc_take(struct ktc_policy *p, bool quiet)
{
	struct ktc_status status = {};
	struct ktc_snapshot before;
	int mode, ret;

	if (p->claimed)
		return -EBUSY;
	ktc_clear_quiet(p);
	ret = ktc_sample_status(p, &status, &before, KTC_RPM_CONTROL);
	if (ret)
		return ret;
	mode = before.mode;
	p->claimed = true;
	p->recovery_mode = 0;
	p->pwm1 = -1;
	p->pwm2 = -1;
	ret = p->io->write(KTC_MODE, mode | KTC_FULL);
	/* Neither a conflict at the last mode read nor a pre-dispatch
	 * timeout authorizes a release write against a possible new owner.
	 */
	if (ret == -EAGAIN || ret == KTC_WRITE_EXPIRED) {
		ktc_drop_claim(p);
		return ret == KTC_WRITE_EXPIRED ? -ETIMEDOUT : ret;
	}
	if (p->io->expired())
		return -ETIMEDOUT;
	if (ret || ktc_observe_mode(p) != (mode | KTC_FULL))
		return -EIO;
	if (p->io->expired())
		return -ETIMEDOUT;
	p->recovery_mode = mode | KTC_FULL;
	ret = ktc_start_pair(p, before.raw);
	if (!ret)
		p->quiet = quiet;
	return ret;
}

static inline int ktc_feed(struct ktc_policy *p, const struct ktc_step *step)
{
	struct ktc_status status = {};
	unsigned int minimum = ktc_min_duty(p);
	int ret, hotter_c;

	if (!p->claimed)
		return -EPERM;
	if (!p->recovery_mode)
		return -ESTALE;
	if (step->abi != KTC_ABI || step->fan1 < minimum ||
	    step->fan2 < minimum || step->fan1 > KTC_PERCENT_MAX ||
	    step->fan2 > KTC_PERCENT_MAX)
		return -EINVAL;
	ret = ktc_thermal(p, &status, KTC_RPM_CONTROL);
	if (ret)
		return ret;
	hotter_c = status.cpu_c > status.gpu_c ? status.cpu_c : status.gpu_c;
	if (!p->quiet) {
		if (hotter_c >= KTC_EC_FULL_C)
			return ktc_program_pair(p, KTC_PERCENT_MAX, KTC_PERCENT_MAX);
		return ktc_program_pair(p, step->fan1, step->fan2);
	}

	/* Only the low channel is raised. At the full-speed threshold the
	 * shared floor forces both channels to maximum, regardless of demand.
	 */
	minimum = ktc_quiet_floor(hotter_c);
	ret = ktc_program_pair(p, step->fan1 < minimum ? minimum : step->fan1,
			      step->fan2 < minimum ? minimum : step->fan2);
	if (!ret) {
		p->step_cpu_c = status.cpu_c;
		p->step_gpu_c = status.gpu_c;
	}
	return ret;
}
#endif
