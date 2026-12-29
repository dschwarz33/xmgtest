// SPDX-License-Identifier: GPL-2.0-only
/* One opt-in, file-bound lease for the two XNE16A25 fans. No raw EC API. */
#ifdef __KERNEL__
#include <linux/atomic.h>
#include <linux/compat.h>
#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/jiffies.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/unaligned.h>
#include <linux/wmi.h>
#include <linux/workqueue.h>
#include "ktc_private.h"
#endif
#include "ktc_policy.h"

enum {
	KTC_WMI_METHOD = 4,
	KTC_WMI_INSTANCE = 0,
	KTC_WMI_ARG_SIZE = 8,
	KTC_WMI_DATA = 2,
	KTC_WMI_OPCODE = 5,
	KTC_WMI_WRITE = 0,
	KTC_WMI_READ = 1,
	KTC_RESTORE_RETRY_MS = 1000,
	KTC_RELEASE_ATTEMPTS = 3,
	/* Allow the EC's own initial full-mode transition before the two writes. */
	KTC_START_SETTLE_MS = 200,
};
#define KTC_WMI_GUID "ABBC0F6F-8EA1-11D1-00A0-C90629100000"
#define KTC_WMI_FAILURE 0xfefefefeU

/* Snapshot before copying user data or sleeping. Writers advance this
 * generation under ktc_lock on each lease boundary. File identity alone
 * cannot distinguish two leases on a descriptor shared across threads.
 */
static atomic64_t lease_epoch = ATOMIC64_INIT(0);
/* STEP snapshots this one generation for both lease and duty changes.
 * STOP must remain possible across successful steps of the same lease.
 */
static atomic64_t step_epoch = ATOMIC64_INIT(0);

/* Static storage outlives an unplugged device's open descriptors. Everything
 * below, including the pointers and the expiry, is protected by ktc_lock.
 */
static struct ktc_device *board;
static struct ktc_policy policy = { .pwm1 = -1, .pwm2 = -1 };
static struct wmi_device *bridge;
static struct file *owner;
/* Only a suspended device may return to service without a new probe. */
enum ktc_lifecycle { KTC_ONLINE, KTC_SUSPENDED, KTC_SHUTDOWN };
static enum ktc_lifecycle lifecycle;
static bool recovery_pinned;
static bool wmi_registered;
static int last_error;
static unsigned long deadline;
/* Only START and STEP arm this window. Clear it before any handoff or
 * emergency cooling, even after a timeout. Zero is a valid tick at wrap.
 */
static bool applying;
static unsigned long apply_until;
static void ktc_expire(struct work_struct *work);
static DECLARE_DELAYED_WORK(watchdog, ktc_expire);

static void ktc_lease_boundary_locked(void)
{
	lockdep_assert_held(&ktc_lock);
	atomic64_inc(&lease_epoch);
	atomic64_inc(&step_epoch);
}

bool ktc_expired(void)
{
	lockdep_assert_held(&ktc_lock);
	/* CHECK inherits the owner's deadline. Handoff clears owner before
	 * any EC access so an expired lease never blocks recovery.
	 */
	if (applying)
		return time_after_eq(jiffies, apply_until);
	return owner && time_after_eq(jiffies, deadline);
}

static int ktc_wmi_pwm(enum ktc_field field, bool write, unsigned int value)
{
	u8 request[KTC_WMI_ARG_SIZE] = {};
	struct wmi_buffer in = { .length = sizeof(request), .data = request };
	struct wmi_buffer out = {};
	int rc;

	lockdep_assert_held(&ktc_lock);
	if (!bridge || (field != KTC_PWM_A && field != KTC_PWM_B))
		return -ENODEV;
	if (write && (value < ktc_min_duty(&policy) * KTC_PWM_SCALE || value > KTC_PWM_MAX))
		return -EINVAL;
	put_unaligned_le16(field, request);
	request[KTC_WMI_DATA] = value;
	request[KTC_WMI_OPCODE] = write ? KTC_WMI_WRITE : KTC_WMI_READ;
	if (ktc_expired())
		return write ? KTC_WRITE_EXPIRED : KTC_READ_EXPIRED;
	rc = wmidev_invoke_method(bridge, KTC_WMI_INSTANCE, KTC_WMI_METHOD,
				  &in, &out, sizeof(u32));
	usleep_range(KTC_EC_DELAY_MIN_US, KTC_EC_DELAY_MAX_US);
	if (rc)
		return rc;
	if (get_unaligned_le32(out.data) == KTC_WMI_FAILURE)
		rc = -EIO;
	else if (!write)
		rc = *(u8 *)out.data;
	kfree(out.data);
	return rc;
}

static int ktc_field_read(enum ktc_field field)
{
	switch (field) {
	case KTC_CPU_C:
	case KTC_GPU_C:
	case KTC_MODE:
		if (ktc_expired())
			return KTC_READ_EXPIRED;
		return ktc_ec_read(board, field);
	case KTC_PWM_A:
	case KTC_PWM_B:
		return ktc_wmi_pwm(field, false, 0);
	default:
		return -EINVAL;
	}
}

static int ktc_field_write(enum ktc_field field, unsigned int value)
{
	union acpi_object arg[] = {
		{ .integer = { .type = ACPI_TYPE_INTEGER, .value = KTC_MODE } },
		{ .integer = { .type = ACPI_TYPE_INTEGER, .value = value } },
	};
	struct acpi_object_list input = { .count = ARRAY_SIZE(arg), .pointer = arg };
	acpi_status status;
	int rc;

	lockdep_assert_held(&ktc_lock);
	if (field == KTC_PWM_A || field == KTC_PWM_B)
		return ktc_wmi_pwm(field, true, value);
	if (field != KTC_MODE || value > U8_MAX)
		return -EINVAL;
	/* Recheck profile bits immediately before changing only the boost bit. */
	rc = ktc_mode_transition(ktc_ec_read(board, KTC_MODE), value);
	if (rc)
		return rc;
	if (ktc_expired())
		return KTC_WRITE_EXPIRED;
	status = acpi_evaluate_object(board->handle, "ECRW", &input, NULL);
	usleep_range(KTC_EC_DELAY_MIN_US, KTC_EC_DELAY_MAX_US);
	return ACPI_FAILURE(status) ? -EIO : 0;
}

static int ktc_checked_rpm(int index, enum ktc_rpm_access access)
{
	if (ktc_expired())
		return -ETIMEDOUT;
	return ktc_rpm_locked(board, index, access);
}

int ktc_observer_rpm_locked(struct ktc_device *sensor, int channel)
{
	lockdep_assert_held(&ktc_lock);
	if (lifecycle != KTC_ONLINE)
		return -EAGAIN;
	/* No EC traffic from a passive reader behind the watchdog. Also
	 * applies while the controller is recovering without a file owner.
	 */
	return ktc_rpm_locked(sensor, channel,
			      policy.claimed ? KTC_RPM_CACHE_ONLY : KTC_RPM_OBSERVE);
}

static void ktc_pwm_fault(enum ktc_field field, int error, int expected, int observed)
{
	lockdep_assert_held(&ktc_lock);
	pr_warn_ratelimited("ktc_xmg: fan %d pwm error=%d expected_raw=%d observed_raw_or_errno=%d\n",
			    field == KTC_PWM_A ? 1 : 2, error, expected, observed);
}

static void ktc_settle_start(void)
{
	lockdep_assert_held(&ktc_lock);
	msleep(KTC_START_SETTLE_MS);
}

static const struct ktc_io io = {
	.read = ktc_field_read,
	.write = ktc_field_write,
	.rpm = ktc_checked_rpm,
	.fault = ktc_pwm_fault,
	.settle_start = ktc_settle_start,
	.expired = ktc_expired,
};

static int ktc_handoff_locked(int reason)
{
	int rc = 0;
	int attempt;

	lockdep_assert_held(&ktc_lock);
	owner = NULL;
	last_error = reason;
	for (attempt = 0; policy.claimed && attempt < KTC_RELEASE_ATTEMPTS; ++attempt)
		rc = ktc_give_back(&policy);
	if (rc)
		last_error = rc;
	ktc_lease_boundary_locked();
	return rc;
}

static int ktc_release_locked(int reason)
{
	int rc = ktc_handoff_locked(reason);

	if (!rc && recovery_pinned) {
		recovery_pinned = false;
		module_put(THIS_MODULE);
	}
	if (rc) {
		if (!recovery_pinned && try_module_get(THIS_MODULE))
			recovery_pinned = true;
		pr_err_ratelimited("ktc_xmg: firmware fan handoff unconfirmed, retrying\n");
		mod_delayed_work(system_dfl_wq, &watchdog, msecs_to_jiffies(KTC_RESTORE_RETRY_MS));
	}
	return rc;
}

static void ktc_expire(struct work_struct *work)
{
	unsigned long now;

	mutex_lock(&ktc_lock);
	now = jiffies;
	if (lifecycle != KTC_SHUTDOWN && board && policy.claimed) {
		if (owner && time_before(now, deadline))
			mod_delayed_work(system_dfl_wq, &watchdog, deadline - now);
		else
			ktc_release_locked(-ETIMEDOUT);
	}
	mutex_unlock(&ktc_lock);
}

static void ktc_query(struct file *file, bool probe, struct ktc_status *s)
{
	int rc;

	lockdep_assert_held(&ktc_lock);
	s->abi = KTC_ABI;
	s->error = last_error;
	s->owner = owner == file;
	ktc_clear_readings(s);
	if (lifecycle == KTC_SHUTDOWN) {
		/* Preserve the final handoff error for existing descriptors. */
		s->mode = KTC_UNAVAILABLE;
		return;
	}
	if (policy.claimed && !owner) {
		/* A last confirmed pair is private to recovery, not a live reading. */
		s->mode = KTC_RECOVERY;
		return;
	}
	if (lifecycle != KTC_ONLINE || !bridge) {
		s->mode = KTC_UNAVAILABLE;
		s->error = -ENODEV;
		return;
	}
	s->mode = owner ? KTC_PROGRAM : KTC_MAINBOARD;
	if (ktc_expired()) {
		if (probe)
			s->mode = KTC_UNAVAILABLE;
		s->error = last_error ? last_error : -ETIMEDOUT;
		return;
	}
	if (!probe) {
		/* A failed CHECK must not become a successful STEP acknowledgement.
		 * Keep the owner for STOP, but expose no stale duty or temperature.
		 */
		if (owner && !policy.recovery_mode) {
			s->error = last_error ? last_error : -ESTALE;
			return;
		}
		s->pwm1 = policy.pwm1;
		s->pwm2 = policy.pwm2;
		ktc_step_temperatures(&policy, s);
	} else {
		rc = ktc_inspect(&policy, s);
		if (rc == -EPIPE) {
			/* The EC already ended the lease. Drop the file owner in
			 * the same critical section. No release write, even when
			 * CHECK came from a different file. The watchdog checks
			 * policy.claimed. Pinned recovery never enters this path.
			 */
			owner = NULL;
			ktc_lease_boundary_locked();
			last_error = rc;
		} else if (owner && !policy.recovery_mode) {
			/* Even a later matching CHECK cannot rearm this lease.
			 * Preserve its first conflict until release or bit loss.
			 */
			if (!last_error)
				last_error = rc ? rc : -ESTALE;
			rc = last_error;
			ktc_clear_readings(s);
		} else if (!rc && ktc_expired()) {
			rc = -ETIMEDOUT;
			ktc_clear_readings(s);
		}
		s->error = rc;
		if (rc)
			s->mode = rc == -EBUSY ? KTC_EXTERNAL : KTC_UNAVAILABLE;
	}
}

static long ktc_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	const atomic64_t *generation = cmd == KTC_STEP ? &step_epoch : &lease_epoch;
	s64 epoch = atomic64_read(generation);
	unsigned long entered = jiffies;
	unsigned long completed;
	struct ktc_status state = {};
	struct ktc_step step = {};
	void __user *user = (void __user *)arg;
	int rc = 0;

	/* The lease fd historically also has O_NONBLOCK set. Its handshakes,
	 * and explicit blocking diagnostics, must retain their serialization.
	 */
	bool writable = file->f_mode & FMODE_WRITE;
	bool observer = !writable && (READ_ONCE(file->f_flags) & O_NONBLOCK);
	bool start = cmd == KTC_START || cmd == KTC_START_QUIET;

	/* This constant describes the ABI, not the state of a device. */
	if (cmd == KTC_QUIET_CAPS) {
		const __u32 caps = KTC_QUIET_V1 | KTC_QUIET_RECOVERY;

		return copy_to_user(user, &caps, sizeof(caps)) ? -EFAULT : 0;
	}
	/* Even an invalid read-only request must not enter expiry handling. */
	if (!writable && cmd != KTC_GET && cmd != KTC_CHECK)
		return -EPERM;
	if (cmd == KTC_STEP && copy_from_user(&step, user, sizeof(step)))
		return -EFAULT;
	/* Never queue a takeover behind a handoff, a probe or another START.
	 * STOP, close and the watchdog retain their blocking safety path.
	 */
	if (observer || start) {
		if (!mutex_trylock(&ktc_lock))
			return start ? -EBUSY : -EAGAIN;
	} else {
		mutex_lock(&ktc_lock);
	}
	if (!board) {
		rc = -ENODEV;
		goto out;
	}
	if (cmd == KTC_GET || cmd == KTC_CHECK) {
		/* Passive polling never starts a firmware transaction while a
		 * lease is active. Recovery reports its state without EC reads.
		 */
		if (observer && cmd == KTC_CHECK && owner) {
			rc = -EBUSY;
			goto out;
		}
		ktc_query(file, cmd == KTC_CHECK, &state);
		mutex_unlock(&ktc_lock);
		return copy_to_user(user, &state, sizeof(state)) ? -EFAULT : 0;
	}
	/* Check before expiry processing: even an overdue replacement lease
	 * must not be released by a stale command.
	 */
	if (cmd != KTC_STOP && cmd != KTC_STEP && !start) {
		rc = -ENOTTY;
		goto out;
	}
	if (epoch != atomic64_read(generation)) {
		rc = start ? -EBUSY : -ESTALE;
		goto out;
	}
	if (owner && time_after_eq(jiffies, deadline)) {
		bool missed_step = cmd == KTC_STEP && owner == file;

		ktc_release_locked(-ETIMEDOUT);
		if (missed_step || start) {
			rc = missed_step ? -ETIMEDOUT : -EBUSY;
			goto out;
		}
	}
	if (cmd == KTC_STOP) {
		rc = owner == file ? ktc_release_locked(0) : -EPERM;
		goto out;
	}
	if (lifecycle != KTC_ONLINE || !bridge) {
		rc = -ENODEV;
		goto out;
	}
	if (start) {
		if (owner || policy.claimed) {
			rc = -EBUSY;
			goto out;
		}
		apply_until = entered + msecs_to_jiffies(KTC_START_TIMEOUT_MS);
	} else {
		if (owner != file) {
			rc = -EPERM;
			goto out;
		}
		apply_until = deadline;
	}
	/* Firmware calls already dispatched cannot be interrupted. Recheck
	 * after blocking reads, just before each write, and before renewal.
	 */
	applying = true;
	if (ktc_expired())
		rc = -ETIMEDOUT;
	else if (start)
		rc = ktc_take(&policy, cmd == KTC_START_QUIET);
	else
		rc = ktc_feed(&policy, &step);
	completed = jiffies;
	applying = false;
	if (time_after_eq(completed, apply_until))
		rc = -ETIMEDOUT;
	if (rc) {
		ktc_release_locked(rc);
		goto out;
	}
	owner = file;
	if (start)
		ktc_lease_boundary_locked();
	else
		atomic64_inc(&step_epoch);
	last_error = 0;
	deadline = completed + msecs_to_jiffies(KTC_WATCHDOG_MS);
	mod_delayed_work(system_dfl_wq, &watchdog, msecs_to_jiffies(KTC_WATCHDOG_MS));
out:
	mutex_unlock(&ktc_lock);
	return rc;
}

static int ktc_close(struct inode *inode, struct file *file)
{
	/* An observer can never become owner. A failed trylock must not
	 * turn into an unbounded wait on close(2).
	 */
	if (!(file->f_mode & FMODE_WRITE))
		return 0;
	mutex_lock(&ktc_lock);
	if (owner == file)
		ktc_release_locked(0);
	mutex_unlock(&ktc_lock);
	return 0;
}

static const struct file_operations ktc_ops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = ktc_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl = compat_ptr_ioctl,
#endif
	.release = ktc_close,
};
static struct miscdevice ktc_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = KTC_DEVICE_NAME,
	.fops = &ktc_ops,
	.mode = 0600,
};

static int ktc_connect(struct wmi_device *wdev, const void *context)
{
	int rc = 0;

	mutex_lock(&ktc_lock);
	if (!board || bridge || lifecycle == KTC_SHUTDOWN)
		rc = -EBUSY;
	else
		bridge = wdev;
	mutex_unlock(&ktc_lock);
	return rc;
}

static void ktc_disconnect(struct wmi_device *wdev)
{
	mutex_lock(&ktc_lock);
	if (bridge == wdev) {
		if (board && policy.claimed)
			ktc_release_locked(-ENODEV);
		bridge = NULL;
		ktc_lease_boundary_locked();
	}
	mutex_unlock(&ktc_lock);
}

/* Whichever shutdown callback arrives first owns the final handoff.
 * Keep both transports bound until it completes. In contrast to a failed
 * suspend, poweroff cannot be cancelled and must never re-arm the timer.
 */
static void ktc_poweroff(struct wmi_device *wdev, struct ktc_device *sensor)
{
	bool pinned;

	mutex_lock(&ktc_lock);
	if (wdev && bridge != wdev) {
		mutex_unlock(&ktc_lock);
		return;
	}
	if (lifecycle != KTC_SHUTDOWN) {
		lifecycle = KTC_SHUTDOWN;
		ktc_handoff_locked(-ESHUTDOWN);
		ktc_drop_claim(&policy);
		/* The platform may have registered only a read-only hwmon. */
		if (board || sensor)
			ktc_clear_cache_locked(board ? board : sensor);
	}
	if (wdev)
		bridge = NULL;
	pinned = recovery_pinned;
	recovery_pinned = false;
	mutex_unlock(&ktc_lock);

	/* A running watchdog may be waiting for ktc_lock. */
	cancel_delayed_work_sync(&watchdog);
	if (pinned)
		module_put(THIS_MODULE);
}

static void ktc_wmi_shutdown(struct wmi_device *wdev)
{
	ktc_poweroff(wdev, NULL);
}

static const struct wmi_device_id ktc_ids[] = {
	{ .guid_string = KTC_WMI_GUID }, {}
};
static struct wmi_driver ktc_wmi = {
	.driver = { .name = "ktc_xmg_fans", .suppress_bind_attrs = true },
	.id_table = ktc_ids,
	.no_singleton = true,
	.probe = ktc_connect,
	.remove = ktc_disconnect,
	.shutdown = ktc_wmi_shutdown,
};

int ktc_control_register(struct ktc_device *sensor)
{
	int rc;

	/* Missing WMI or ECRW must never prevent the read-only hwmon path. */
	if (!acpi_has_method(sensor->handle, "ECRW"))
		return 0;
	mutex_lock(&ktc_lock);
	policy.io = &io;
	lifecycle = KTC_ONLINE;
	board = sensor;
	mutex_unlock(&ktc_lock);
	rc = wmi_driver_register(&ktc_wmi);
	if (rc)
		goto unavailable;
	wmi_registered = true;
	rc = misc_register(&ktc_misc);
	if (!rc)
		return 0;
	wmi_driver_unregister(&ktc_wmi);
	wmi_registered = false;
unavailable:
	pr_warn("ktc_xmg: control unavailable (%d), hwmon only\n", rc);
	mutex_lock(&ktc_lock);
	board = NULL;
	mutex_unlock(&ktc_lock);
	return 0;
}

static int ktc_pause(struct device *dev)
{
	int rc = 0;

	mutex_lock(&ktc_lock);
	if (lifecycle == KTC_SHUTDOWN) {
		mutex_unlock(&ktc_lock);
		return -ESHUTDOWN;
	}
	lifecycle = KTC_SUSPENDED;
	ktc_lease_boundary_locked();
	if (board && policy.claimed)
		rc = ktc_release_locked(-ECANCELED);
	if (rc)
		lifecycle = KTC_ONLINE;
	else
		ktc_clear_cache_locked(dev_get_drvdata(dev));
	mutex_unlock(&ktc_lock);
	return rc;
}
static int ktc_resume(struct device *dev)
{
	struct ktc_device *sensor = dev_get_drvdata(dev);

	mutex_lock(&ktc_lock);
	if (lifecycle == KTC_SHUTDOWN) {
		mutex_unlock(&ktc_lock);
		return -ESHUTDOWN;
	}
	ktc_clear_cache_locked(sensor);
	ktc_lease_boundary_locked();
	lifecycle = KTC_ONLINE;
	mutex_unlock(&ktc_lock);
	return 0;
}
DEFINE_SIMPLE_DEV_PM_OPS(ktc_pm, ktc_pause, ktc_resume);

void ktc_shutdown(struct platform_device *pdev)
{
	ktc_poweroff(NULL, dev_get_drvdata(&pdev->dev));
}

void ktc_control_remove(struct platform_device *pdev)
{
	bool pinned;

	if (wmi_registered)
		misc_deregister(&ktc_misc);
	/* This one-shot platform device is going away permanently. Try the
	 * handoff while WMI is still bound. Do not schedule another retry
	 * against a device which can no longer be addressed.
	 */
	mutex_lock(&ktc_lock);
	if (board && policy.claimed && ktc_handoff_locked(-ENODEV))
		pr_err_ratelimited("ktc_xmg: firmware fan handoff unconfirmed at removal\n");
	ktc_drop_claim(&policy);
	board = NULL;
	pinned = recovery_pinned;
	recovery_pinned = false;
	mutex_unlock(&ktc_lock);
	cancel_delayed_work_sync(&watchdog);
	if (wmi_registered) {
		wmi_driver_unregister(&ktc_wmi);
		wmi_registered = false;
	}
	if (pinned)
		module_put(THIS_MODULE);
}
