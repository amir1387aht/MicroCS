/* C# `Charger` class for the nPM1300/nPM1304 PMIC's battery charger - see
 * mcs_port_zephyr_npm1300.h. Uses Zephyr's generic sensor API on the charger's own device
 * (drivers/sensor/nordic/npm13xx_charger), not direct register access: SENSOR_CHAN_GAUGE_VOLTAGE,
 * SENSOR_CHAN_GAUGE_AVG_CURRENT, SENSOR_CHAN_DIE_TEMP, and three custom channels
 * (zephyr/drivers/sensor/npm13xx_charger.h) carrying the raw BCHGCHARGESTATUS, BCHGERRREASON
 * and VBUSINSTATUS register bytes for this file to decode.
 *
 * BCHGCHARGESTATUS / VBUSINSTATUS / NTCSTATUS bit layout: Nordic's nPM1300 driver exposes these
 * registers only as opaque bytes (the charger decides the exact meaning on-chip); the bit
 * positions below come from Nordic's own nPM1300 Product Specification and are cross-checked
 * against an independent, unrelated open-source driver for the same chip (ESPHome's npm1300
 * component): VBUS present = bit 0 on both; BCHGCHARGESTATUS Complete = bit 1, Trickle = bit 2,
 * Constant Current = bit 3, Constant Voltage = bit 4, Die Temp High = bit 6 (bit 0, "battery
 * detected", is reserved/unreliable since chip revision C00 and is not used here).
 */
#include "mcs_port_zephyr_npm1300.h"
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/sensor/npm13xx_charger.h>
#include "mcs_driver.h"
#include "mcs_port_zephyr.h"
#include <string.h>
#include <zephyr/kernel.h>
#if defined(CONFIG_MFD_NPM13XX)
#include <zephyr/drivers/mfd/npm13xx.h>
#endif

/* Local native-function glue (include/mcs_hal_internal.h is private to modules/hal/) */
#define NATIVE(name) static mcs_value_t name(mcs_vm_t* vm, mcs_value_t self, int argc, mcs_value_t* argv)

#if DT_HAS_COMPAT_STATUS_OKAY(nordic_npm1300_charger)
#define MCS_Z_NPM1300_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(nordic_npm1300_charger)
#elif DT_HAS_COMPAT_STATUS_OKAY(nordic_npm1304_charger)
#define MCS_Z_NPM1300_NODE DT_COMPAT_GET_ANY_STATUS_OKAY(nordic_npm1304_charger)
#endif

#ifdef MCS_Z_NPM1300_NODE

#define NEED_CHG(what) if (!charger_dev || !device_is_ready(charger_dev)) \
    { mcs_raise(vm, "NotSupportedException", "Charger: " what ": device not ready"); return mcs_null(); }

/* VBUSINSTATUS */
#define VBUS_PRESENT_BIT 0x01
/* BCHGCHARGESTATUS (bit 0, "battery detected", is unreliable - not used) */
#define CHG_COMPLETED_BIT      0x02
#define CHG_TRICKLE_BIT        0x04
#define CHG_CONSTANT_CUR_BIT   0x08
#define CHG_CONSTANT_VOLT_BIT  0x10
#define CHG_DIE_TEMP_HIGH_BIT  0x40

static const struct device* charger_dev = DEVICE_DT_GET(MCS_Z_NPM1300_NODE);

/* Fetches every channel this file reads at once: cheaper than one I2C round trip per property,
 * and keeps Status/IsCharging/BatteryVoltage ... consistent with each other within one call. */
static int charger_fetch(mcs_vm_t* vm, const char* what) {
    int rc = sensor_sample_fetch(charger_dev);
    if (rc < 0) { mcs_raise(vm, "IOException", "Charger: %s: fetch failed (%d)", what, rc); return rc; }
    return 0;
}
static int charger_get_raw(mcs_vm_t* vm, const char* what, enum sensor_channel chan, int32_t* out) {
    struct sensor_value v;
    int rc = sensor_channel_get(charger_dev, chan, &v);
    if (rc < 0) { mcs_raise(vm, "IOException", "Charger: %s: read failed (%d)", what, rc); return rc; }
    *out = v.val1;
    return 0;
}
static mcs_value_t charger_get_double(mcs_vm_t* vm, const char* what, enum sensor_channel chan) {
    struct sensor_value v;
    int rc = sensor_channel_get(charger_dev, chan, &v);
    if (rc == -ENOTSUP) { mcs_raise(vm, "NotSupportedException", "Charger.%s: not supported", what); return mcs_null(); }
    if (rc < 0) { mcs_raise(vm, "IOException", "Charger.%s: read failed (%d)", what, rc); return mcs_null(); }
    return mcs_float((mcs_float_t)sensor_value_to_double(&v));
}
/* Priority order matches the charger's own state machine (highest first); the first bit that
 * is set, or fallback status, decides the name. */
static const char* charger_status_name(int32_t vbus, int32_t chg, int32_t err) {
    if (!(vbus & VBUS_PRESENT_BIT)) return "Discharging";
    if (err) return "Error";
    if (chg & CHG_DIE_TEMP_HIGH_BIT) return "TooHot";
    if (chg & CHG_COMPLETED_BIT) return "Complete";
    if (chg & CHG_TRICKLE_BIT) return "Trickle";
    if (chg & CHG_CONSTANT_CUR_BIT) return "ConstantCurrent";
    if (chg & CHG_CONSTANT_VOLT_BIT) return "ConstantVoltage";
    return "NotCharging";          /* VBUS present, no error, charger not (yet) regulating */
}

NATIVE(charger_status) {
    NEED_CHG("Status");
    if (charger_fetch(vm, "Status") < 0) return mcs_null();
    int32_t vbus, chg, err;
    if (charger_get_raw(vm, "Status", SENSOR_CHAN_NPM13XX_CHARGER_VBUS_STATUS, &vbus) < 0) return mcs_null();
    if (charger_get_raw(vm, "Status", SENSOR_CHAN_NPM13XX_CHARGER_STATUS, &chg) < 0) return mcs_null();
    if (charger_get_raw(vm, "Status", SENSOR_CHAN_NPM13XX_CHARGER_ERROR, &err) < 0) return mcs_null();
    return mcs_string(vm, charger_status_name(vbus, chg, err));
}
NATIVE(charger_is_charging) {
    NEED_CHG("IsCharging");
    if (charger_fetch(vm, "IsCharging") < 0) return mcs_null();
    int32_t chg;
    if (charger_get_raw(vm, "IsCharging", SENSOR_CHAN_NPM13XX_CHARGER_STATUS, &chg) < 0) return mcs_null();
    return mcs_bool((chg & (CHG_TRICKLE_BIT | CHG_CONSTANT_CUR_BIT | CHG_CONSTANT_VOLT_BIT)) != 0);
}
NATIVE(charger_vbus_present) {
    NEED_CHG("VBusPresent");
    if (charger_fetch(vm, "VBusPresent") < 0) return mcs_null();
    int32_t vbus;
    if (charger_get_raw(vm, "VBusPresent", SENSOR_CHAN_NPM13XX_CHARGER_VBUS_STATUS, &vbus) < 0) return mcs_null();
    return mcs_bool((vbus & VBUS_PRESENT_BIT) != 0);
}
NATIVE(charger_voltage) {
    NEED_CHG("BatteryVoltage");
    if (charger_fetch(vm, "BatteryVoltage") < 0) return mcs_null();
    return charger_get_double(vm, "BatteryVoltage", SENSOR_CHAN_GAUGE_VOLTAGE);
}
NATIVE(charger_current) {
    NEED_CHG("BatteryCurrent");
    if (charger_fetch(vm, "BatteryCurrent") < 0) return mcs_null();
    return charger_get_double(vm, "BatteryCurrent", SENSOR_CHAN_GAUGE_AVG_CURRENT);
}
NATIVE(charger_dietemp) {
    NEED_CHG("DieTemperature");
    if (charger_fetch(vm, "DieTemperature") < 0) return mcs_null();
    return charger_get_double(vm, "DieTemperature", SENSOR_CHAN_DIE_TEMP);
}
NATIVE(charger_error) {
    NEED_CHG("Error");
    if (charger_fetch(vm, "Error") < 0) return mcs_null();
    int32_t err;
    if (charger_get_raw(vm, "Error", SENSOR_CHAN_NPM13XX_CHARGER_ERROR, &err) < 0) return mcs_null();
    return mcs_int(err);
}

/* ------------------------------------------------------------ Pmic.Hibernate */
/* The nPM1300's hibernate: every regulator off - the nRF54, the IMU, the microphone, the flash
 * and (XIAO V1) the on-board USB debugger lose power; only the PMIC's own timer runs (~1 uA
 * from the battery). It powers the board up again after `ms` - a full reset, like a new boot;
 * plugging USB in (VBUS) or the PMIC's SHPHLD input wake it too. With VBUS present the PMIC
 * cannot hibernate, so this refuses. Lower than Power.DeepSleep, which keeps the rails on. */
#if defined(CONFIG_MFD_NPM13XX) && DT_NODE_HAS_STATUS_OKAY(DT_PARENT(MCS_Z_NPM1300_NODE))
#define MCS_Z_PMIC_HIBERNATE 1
NATIVE(pmic_hibernate) {
    if (argc != 1) { mcs_raise(vm, "ArgumentException", "Pmic.Hibernate: expected 1 argument (milliseconds)"); return mcs_null(); }
    mcs_int_t ms = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    if (ms < 1) { mcs_raise(vm, "ArgumentOutOfRangeException", "Pmic.Hibernate: milliseconds must be > 0"); return mcs_null(); }
    const struct device* pmic = DEVICE_DT_GET(DT_PARENT(MCS_Z_NPM1300_NODE));
    NEED_CHG("Hibernate");
    if (!device_is_ready(pmic)) { mcs_raise(vm, "NotSupportedException", "Pmic.Hibernate: PMIC not ready"); return mcs_null(); }
    if (charger_fetch(vm, "Hibernate") < 0) return mcs_null();
    int32_t vbus;
    if (charger_get_raw(vm, "Hibernate", SENSOR_CHAN_NPM13XX_CHARGER_VBUS_STATUS, &vbus) < 0) return mcs_null();
    if (vbus & VBUS_PRESENT_BIT) {
        mcs_raise(vm, "InvalidOperationException", "Pmic.Hibernate: USB power (VBUS) is connected - the PMIC only hibernates on battery");
        return mcs_null();
    }
    mcs_zephyr_sleep_hooks(true, MCS_POWER_SHUTDOWN);
    int rc = mfd_npm13xx_hibernate(pmic, (uint32_t)ms);
    if (rc == 0) k_msleep(1000);                       /* the rails go down within milliseconds */
    mcs_zephyr_sleep_hooks(false, MCS_POWER_SHUTDOWN); /* still here: refused (or VBUS appeared) */
    if (rc == -EINVAL) mcs_raise(vm, "ArgumentOutOfRangeException", "Pmic.Hibernate: %d ms is longer than the PMIC timer", (int)ms);
    else if (rc) mcs_raise(vm, "IOException", "Pmic.Hibernate: failed (%d)", rc);
    else mcs_raise(vm, "IOException", "Pmic.Hibernate: the PMIC did not hibernate");
    return mcs_null();
}
static const mcs_reg_t pmic_fns[] = { MCS_FN("Hibernate", pmic_hibernate, 1), MCS_REG_END };
#endif

static const mcs_reg_t charger_fns[] = {
    MCS_GET("Status", charger_status), MCS_GET("IsCharging", charger_is_charging),
    MCS_GET("VBusPresent", charger_vbus_present), MCS_GET("BatteryVoltage", charger_voltage),
    MCS_GET("BatteryCurrent", charger_current), MCS_GET("DieTemperature", charger_dietemp),
    MCS_GET("Error", charger_error), MCS_REG_END
};

static void charger_driver_open(mcs_vm_t* vm, const mcs_driver_t* drv) {
    (void)drv;
    mcs_register_module(vm, "Charger", charger_fns);
#ifdef MCS_Z_PMIC_HIBERNATE
    mcs_register_module(vm, "Pmic", pmic_fns);
#endif
}
static const mcs_driver_t charger_driver = { "charger", "Charger", charger_driver_open, NULL, NULL };

void mcs_zephyr_npm1300_register(void) {
    if (device_is_ready(charger_dev)) mcs_driver_register_default(&charger_driver);
}

#else /* no nPM1300/nPM1304 charger node */

void mcs_zephyr_npm1300_register(void) {}

#endif
