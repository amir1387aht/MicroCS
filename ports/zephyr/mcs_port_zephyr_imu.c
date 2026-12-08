/* C# `Imu` class for the board's accelerometer/gyroscope - a board-specific native extension
 * (ports/zephyr/mcs_port_zephyr_imu.c), not part of MicroCS's portable HAL (include/mcs_hal.h).
 * Wire it into a VM with cfg.setup (include/mcs_runtime.h):
 *
 *   #include "mcs_port_zephyr_imu.h"
 *   mcs_zephyr_imu_register();   // e.g. from mcs_zephyr_hal_init() - see MCS_Z_IMU
 *
 * Needs CONFIG_SENSOR=y and a devicetree alias `imu0` on a node with status "okay" (Seeed Studio
 * XIAO nRF54LM20A: already there, the on-board LSM6DS3TR-C at i2c30). Works with any Zephyr sensor
 * driver that reports SENSOR_CHAN_ACCEL_XYZ / SENSOR_CHAN_GYRO_XYZ through the generic sensor API -
 * not specific to one chip. Without the alias, mcs_zephyr_imu_open_lib() registers nothing.
 */
#include "mcs_port_zephyr_imu.h"
#include <zephyr/drivers/sensor.h>
#include "mcs_driver.h"

/* Local native-function glue (include/mcs_hal_internal.h is private to modules/hal/) */
#define NATIVE(name) static mcs_value_t name(mcs_vm_t* vm, mcs_value_t self, int argc, mcs_value_t* argv)

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(imu0))
#define MCS_Z_IMU_NODE DT_ALIAS(imu0)

static const struct device* imu_dev = DEVICE_DT_GET(MCS_Z_IMU_NODE);

static int imu_fetch(mcs_vm_t* vm, const char* what) {
    int rc = sensor_sample_fetch(imu_dev);
    if (rc == -ENOTSUP) { mcs_raise(vm, "NotSupportedException", "Imu.%s: not supported", what); return rc; }
    if (rc < 0) { mcs_raise(vm, "IOException", "Imu.%s: fetch failed (%d)", what, rc); return rc; }
    return 0;
}
static mcs_value_t axis_array(mcs_vm_t* vm, const char* what, enum sensor_channel first) {
    struct sensor_value v[3];
    /* SENSOR_CHAN_*_XYZ reads x/y/z in one call where the driver supports it; falls back to one
     * channel per axis (first, first+1, first+2 are always _X, _Y, _Z in Zephyr's channel enum) */
    int rc = sensor_channel_get(imu_dev, first, v);
    if (rc < 0) {
        for (int i = 0; i < 3; i++) {
            rc = sensor_channel_get(imu_dev, (enum sensor_channel)(first + 1 + i), &v[i]);
            if (rc < 0) break;
        }
    }
    if (rc == -ENOTSUP) { mcs_raise(vm, "NotSupportedException", "Imu.%s: not supported", what); return mcs_null(); }
    if (rc < 0) { mcs_raise(vm, "IOException", "Imu.%s: read failed (%d)", what, rc); return mcs_null(); }
    mcs_value_t a = mcs_new_array(vm, 3);
    for (int i = 0; i < 3; i++) mcs_set_index(a, (uint32_t)i, mcs_float((mcs_float_t)sensor_value_to_double(&v[i])));
    return a;
}

NATIVE(imu_accel) {   /* double[3]: ax, ay, az in m/s^2 */
    if (imu_fetch(vm, "Accel") < 0) return mcs_null();
    return axis_array(vm, "Accel", SENSOR_CHAN_ACCEL_XYZ);
}
NATIVE(imu_gyro) {    /* double[3]: gx, gy, gz in rad/s */
    if (imu_fetch(vm, "Gyro") < 0) return mcs_null();
    return axis_array(vm, "Gyro", SENSOR_CHAN_GYRO_XYZ);
}
NATIVE(imu_read) {    /* double[6]: ax, ay, az, gx, gy, gz - one fetch for both */
    if (imu_fetch(vm, "Read") < 0) return mcs_null();
    mcs_value_t accel = axis_array(vm, "Read", SENSOR_CHAN_ACCEL_XYZ);
    if (mcs_has_exception(vm)) return mcs_null();
    mcs_value_t gyro = axis_array(vm, "Read", SENSOR_CHAN_GYRO_XYZ);
    if (mcs_has_exception(vm)) return mcs_null();
    mcs_value_t out = mcs_new_array(vm, 6);
    for (uint32_t i = 0; i < 3; i++) {
        mcs_set_index(out, i, mcs_index(accel, i));
        mcs_set_index(out, 3 + i, mcs_index(gyro, i));
    }
    return out;
}
NATIVE(imu_temperature) {
    if (imu_fetch(vm, "Temperature") < 0) return mcs_null();
    struct sensor_value v;
    int rc = sensor_channel_get(imu_dev, SENSOR_CHAN_DIE_TEMP, &v);
    if (rc == -ENOTSUP) { mcs_raise(vm, "NotSupportedException", "Imu.Temperature: not supported"); return mcs_null(); }
    if (rc < 0) { mcs_raise(vm, "IOException", "Imu.Temperature: read failed (%d)", rc); return mcs_null(); }
    return mcs_float((mcs_float_t)sensor_value_to_double(&v));
}
/* Configure(accelRangeG, accelRateHz, gyroRangeDps, gyroRateHz): any argument <= 0 leaves that
 * attribute at the driver's current setting (its devicetree default, or an earlier Configure).
 * Zephyr's generic SENSOR_ATTR_FULL_SCALE / SENSOR_ATTR_SAMPLING_FREQUENCY: every value this
 * accepts and rejects is entirely the sensor driver's own (not every value every chip supports a
 * continuous range for - e.g. LSM6DSx only takes its documented discrete ODR codes in Hz). */
static mcs_value_t imu_set_attr(mcs_vm_t* vm, const char* what, enum sensor_channel chan,
                                 enum sensor_attribute attr, double value) {
    struct sensor_value v;
    sensor_value_from_double(&v, value);
    int rc = sensor_attr_set(imu_dev, chan, attr, &v);
    if (rc == -ENOTSUP) { mcs_raise(vm, "NotSupportedException", "Imu.Configure: %s not supported", what); return mcs_null(); }
    if (rc < 0) { mcs_raise(vm, "ArgumentException", "Imu.Configure: %s rejected (%d)", what, rc); return mcs_null(); }
    return mcs_null();
}
NATIVE(imu_configure) {
    if (argc < 4) { mcs_raise(vm, "ArgumentException", "Imu.Configure: expected 4 arguments"); return mcs_null(); }
    double accel_range = (double)mcs_to_float(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    double accel_rate = (double)mcs_to_float(vm, argv[1]); if (mcs_has_exception(vm)) return mcs_null();
    double gyro_range = (double)mcs_to_float(vm, argv[2]); if (mcs_has_exception(vm)) return mcs_null();
    double gyro_rate = (double)mcs_to_float(vm, argv[3]); if (mcs_has_exception(vm)) return mcs_null();
    if (accel_range > 0) { imu_set_attr(vm, "accelRangeG", SENSOR_CHAN_ACCEL_XYZ, SENSOR_ATTR_FULL_SCALE, accel_range); if (mcs_has_exception(vm)) return mcs_null(); }
    if (accel_rate > 0) { imu_set_attr(vm, "accelRateHz", SENSOR_CHAN_ACCEL_XYZ, SENSOR_ATTR_SAMPLING_FREQUENCY, accel_rate); if (mcs_has_exception(vm)) return mcs_null(); }
    if (gyro_range > 0) { imu_set_attr(vm, "gyroRangeDps", SENSOR_CHAN_GYRO_XYZ, SENSOR_ATTR_FULL_SCALE, gyro_range); if (mcs_has_exception(vm)) return mcs_null(); }
    if (gyro_rate > 0) { imu_set_attr(vm, "gyroRateHz", SENSOR_CHAN_GYRO_XYZ, SENSOR_ATTR_SAMPLING_FREQUENCY, gyro_rate); if (mcs_has_exception(vm)) return mcs_null(); }
    return mcs_null();
}

static const mcs_reg_t imu_fns[] = {
    MCS_FN("Accel", imu_accel, 0), MCS_FN("Gyro", imu_gyro, 0), MCS_FN("Read", imu_read, 0),
    MCS_GET("Temperature", imu_temperature), MCS_FN("Configure", imu_configure, 4), MCS_REG_END
};

static void imu_driver_open(mcs_vm_t* vm, const mcs_driver_t* drv) {
    (void)drv;
    mcs_register_module(vm, "Imu", imu_fns);
}
static const mcs_driver_t imu_driver = { "imu", "Imu", imu_driver_open, NULL, NULL };

void mcs_zephyr_imu_register(void) {
    if (device_is_ready(imu_dev)) mcs_driver_register_default(&imu_driver);
}

#else /* no `imu0` alias */

void mcs_zephyr_imu_register(void) {}

#endif
