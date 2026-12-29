/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KTC_PRIVATE_H
#define KTC_PRIVATE_H
#include <linux/acpi.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include "xne16a25.h"

enum {
	KTC_EC_DELAY_MIN_US = 6000,
	KTC_EC_DELAY_MAX_US = 12000,
};
struct ktc_device {
	acpi_handle handle;
	/* Readers only try this lock. Writers always hold ktc_lock first.
	 * Never call firmware, sleep or acquire ktc_lock inside this lock.
	 */
	struct mutex cache_lock;
	struct ktc_reading readings[KTC_FAN_COUNT];
};
extern struct mutex ktc_lock;
bool ktc_expired(void);
int ktc_ec_read(struct ktc_device *sensor, u16 address);
int ktc_rpm_locked(struct ktc_device *sensor, int channel, enum ktc_rpm_access access);
int ktc_observer_rpm_locked(struct ktc_device *sensor, int channel);
void ktc_clear_cache_locked(struct ktc_device *sensor);
int ktc_control_register(struct ktc_device *sensor);
void ktc_control_remove(struct platform_device *pdev);
void ktc_shutdown(struct platform_device *pdev);
extern const struct dev_pm_ops ktc_pm;
#endif
