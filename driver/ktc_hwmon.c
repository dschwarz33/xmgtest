// SPDX-License-Identifier: GPL-2.0-only
/* Read-only hwmon. Fan control has a separate, opt-in file interface. */
#include <linux/acpi.h>
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/hwmon.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include "ktc_private.h"

DEFINE_MUTEX(ktc_lock);

int ktc_ec_read(struct ktc_device *sensor, u16 address)
{
	union acpi_object arg = { .integer = {
		.type = ACPI_TYPE_INTEGER, .value = address,
	} };
	struct acpi_object_list args = { .count = 1, .pointer = &arg };
	unsigned long long value;
	acpi_status status;

	lockdep_assert_held(&ktc_lock);
	status = acpi_evaluate_integer(sensor->handle, "ECRR", &args, &value);
	usleep_range(KTC_EC_DELAY_MIN_US, KTC_EC_DELAY_MAX_US);
	if (ACPI_FAILURE(status) || value > U8_MAX)
		return -EIO;
	return (int)value;
}

static int ktc_read_ec(void *ctx, enum ktc_sensor address)
{
	/* Guard every byte, including a fresh triple after rollover. */
	if (ktc_expired())
		return -ETIMEDOUT;
	return ktc_ec_read(ctx, address);
}

static bool ktc_cache_hit(const struct ktc_reading *sample, enum ktc_rpm_access access)
{
	return ktc_rpm_hit(sample, jiffies, msecs_to_jiffies(KTC_CACHE_MS),
			   msecs_to_jiffies(KTC_CONTROL_REFRESH_MS), access);
}

void ktc_clear_cache_locked(struct ktc_device *sensor)
{
	lockdep_assert_held(&ktc_lock);
	mutex_lock(&sensor->cache_lock);
	ktc_invalidate_readings(sensor->readings);
	mutex_unlock(&sensor->cache_lock);
}

int ktc_rpm_locked(struct ktc_device *sensor, int channel, enum ktc_rpm_access access)
{
	struct ktc_reading *sample;
	struct ktc_reading next = {};

	lockdep_assert_held(&ktc_lock);
	if (channel < 0 || channel >= KTC_FAN_COUNT)
		return -EINVAL;
	sample = &sensor->readings[channel];
	/* Every writer holds ktc_lock. Recheck after a concurrent refresh. */
	if (ktc_cache_hit(sample, access))
		return sample->result;
	if (access == KTC_RPM_CACHE_ONLY)
		return -EAGAIN;

	/* Age from the first read, including retries and EC delays. Never
	 * publish a value as fresh after a long firmware stall.
	 */
	next.updated = jiffies;
	next.result = ktc_fan_read(channel, ktc_read_ec, sensor);
	/* A cancelled read is not a failed tachometer sample. */
	if (ktc_expired())
		return -ETIMEDOUT;
	next.initialized = true;
	mutex_lock(&sensor->cache_lock);
	if (!ktc_cache_hit(&next, KTC_RPM_OBSERVE)) {
		mutex_unlock(&sensor->cache_lock);
		return -ETIME;
	}
	*sample = next;
	mutex_unlock(&sensor->cache_lock);
	return next.result;
}

/* A cache hit never needs the controller lock, even if a different reader
 * is stuck in firmware. Drop cache_lock before trying ktc_lock. Only the
 * writer nests the two locks, always ktc_lock before cache_lock.
 */
static int ktc_read_rpm(struct ktc_device *sensor, int channel)
{
	const struct ktc_reading *sample = &sensor->readings[channel];
	int result;

	if (!mutex_trylock(&sensor->cache_lock))
		return -EAGAIN;
	if (ktc_cache_hit(sample, KTC_RPM_OBSERVE)) {
		result = sample->result;
		mutex_unlock(&sensor->cache_lock);
		return result;
	}
	mutex_unlock(&sensor->cache_lock);

	if (!mutex_trylock(&ktc_lock))
		return -EAGAIN;
	result = ktc_observer_rpm_locked(sensor, channel);
	mutex_unlock(&ktc_lock);
	return result;
}

static int ktc_read(struct device *dev, enum hwmon_sensor_types type,
		    u32 attr, int channel, long *value)
{
	struct ktc_device *sensor = dev_get_drvdata(dev);
	int result;

	if (type != hwmon_fan || attr != hwmon_fan_input ||
	    channel < 0 || channel >= KTC_FAN_COUNT)
		return -EOPNOTSUPP;

	result = ktc_read_rpm(sensor, channel);

	if (result < 0)
		return result;
	*value = result;
	return 0;
}

static const struct hwmon_ops ktc_ops = {
	.visible = 0444,
	.read = ktc_read,
};

static const struct hwmon_channel_info * const ktc_channels[] = {
	HWMON_CHANNEL_INFO(fan, HWMON_F_INPUT, HWMON_F_INPUT),
	NULL,
};

static const struct hwmon_chip_info ktc_chip = {
	.ops = &ktc_ops,
	.info = ktc_channels,
};

static int __init ktc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	acpi_handle handle = ACPI_HANDLE(dev);
	struct ktc_device *sensor;
	struct device *hwmon;

	if (strcmp(dev_name(dev), KTC_PLATFORM) ||
	    !dmi_match(DMI_PRODUCT_SKU, KTC_PRODUCT_SKU) ||
	    !dmi_match(DMI_SYS_VENDOR, KTC_SYS_VENDOR) ||
	    !dmi_match(DMI_BOARD_VENDOR, KTC_BOARD_VENDOR) ||
	    !dmi_match(DMI_BOARD_NAME, KTC_BOARD_NAME) ||
	    !dmi_match(DMI_BIOS_VERSION, KTC_BIOS) ||
	    !dmi_match(DMI_EC_FIRMWARE_RELEASE, KTC_EC) ||
	    !handle || !acpi_has_method(handle, "ECRR"))
		return -ENODEV;

	sensor = devm_kzalloc(dev, sizeof(*sensor), GFP_KERNEL);
	if (!sensor)
		return -ENOMEM;
	mutex_init(&sensor->cache_lock);
	sensor->handle = handle;
	hwmon = devm_hwmon_device_register_with_info(dev, KTC_DRIVER, sensor,
						    &ktc_chip, NULL);
	if (IS_ERR(hwmon))
		return PTR_ERR(hwmon);
	/* Also needed on resume if only the hwmon path was registered. */
	dev_set_drvdata(dev, sensor);
	return ktc_control_register(sensor);
}

static const struct acpi_device_id ktc_match[] = {
	{ KTC_HID, 0 }, {}
};

/* A one-shot probe fails module insertion unless this exact unclaimed ACPI
 * device binds. The platform core excludes competing drivers on this node.
 */
static struct platform_driver ktc_driver = {
	.remove = ktc_control_remove,
	.shutdown = ktc_shutdown,
	.driver = {
		.name = KTC_DRIVER,
		.pm = &ktc_pm,
		.acpi_match_table = ktc_match,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver_probe(ktc_driver, ktc_probe);

MODULE_DESCRIPTION("XMG NEO 16 A25 ACPI tachometers and opt-in fan control");
MODULE_VERSION("0.3.11");
MODULE_LICENSE("GPL");
