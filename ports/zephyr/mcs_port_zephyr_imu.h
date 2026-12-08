/* C# `Imu` class for the board's accelerometer/gyroscope - a board-specific MicroCS driver
 * (include/mcs_driver.h), not part of the portable HAL (include/mcs_hal.h) or the fixed
 * capability vocabulary (include/mcs_capabilities.def): query it with `Drivers.Has("imu")`
 * (also true for `Hal.Has("Imu")` - the HAL library recognizes a registered driver's class
 * names too, see mcs_driver_t::classes). Register it once, before any VM starts:
 *
 *   #include "mcs_port_zephyr_imu.h"
 *   mcs_zephyr_imu_register();   // e.g. from mcs_zephyr_hal_init() - see MCS_Z_IMU
 *
 * Needs CONFIG_SENSOR=y and a devicetree alias `imu0` on a node with status "okay" (Seeed Studio
 * XIAO nRF54LM20A: already there, the on-board LSM6DS3TR-C). Works with any Zephyr sensor driver
 * that reports SENSOR_CHAN_ACCEL_XYZ / SENSOR_CHAN_GYRO_XYZ - not specific to one chip. Without
 * the alias, mcs_zephyr_imu_register() registers nothing.
 */
#ifndef MCS_PORT_ZEPHYR_IMU_H
#define MCS_PORT_ZEPHYR_IMU_H
#include "mcs.h"
#ifdef __cplusplus
extern "C" {
#endif

void mcs_zephyr_imu_register(void);

#ifdef __cplusplus
}
#endif
#endif
