/* C# `Charger` class for the nPM1300/nPM1304 PMIC's battery charger - see
 * mcs_port_zephyr_npm1300.h. Uses Zephyr's generic sensor API on the charger's own device
 * (drivers/sensor/nordic/npm13xx_charger), not direct register access: SENSOR_CHAN_GAUGE_VOLTAGE,
 * SENSOR_CHAN_GAUGE_AVG_CURRENT, SENSOR_CHAN_DIE_TEMP, and three custom channels
 * (zephyr/drivers/sensor/npm13xx_charger.h) carrying the raw BCHGCHARGESTATUS, BCHGERRREASON
 * and VBUSINSTATUS register bytes for this file to decode.
 *
 * Controls: Charger.Enabled (charging allowed), VBusLimit (USB input limit, mA), VBusAvailable
 * (what the USB port offers, mA), BatteryPercent (voltage estimate), ChargeCurrent (mA, nPM1300).
 * Pmic: Hibernate(ms), Led(n, on), LedMode(n, mode) / GetLedMode(n) for the three LED drivers.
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

/* ------------------------------------------------------------ charger controls */
/* Charger.Enabled: charging allowed (BCHGENABLESET; turning it on also clears a charger error) -
 * through the driver's SENSOR_ATTR_CONFIGURATION on SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT */
NATIVE(charger_enabled_get) {
    NEED_CHG("Enabled");
    struct sensor_value v;
    int rc = sensor_attr_get(charger_dev, SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT, SENSOR_ATTR_CONFIGURATION, &v);
    if (rc < 0) { mcs_raise(vm, "IOException", "Charger.Enabled: read failed (%d)", rc); return mcs_null(); }
    return mcs_bool((v.val1 & 1) != 0);
}
NATIVE(charger_enabled_set) {
    NEED_CHG("Enabled");
    bool on = mcs_to_bool(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    struct sensor_value v = { .val1 = on ? 1 : 0, .val2 = 0 };
    int rc = sensor_attr_set(charger_dev, SENSOR_CHAN_GAUGE_DESIRED_CHARGING_CURRENT, SENSOR_ATTR_CONFIGURATION, &v);
    if (rc < 0) mcs_raise(vm, "IOException", "Charger.Enabled: write failed (%d)", rc);
    return mcs_null();
}
/* Charger.VBusLimit (mA): the USB input current limit, 100 .. 1500 in 100 mA steps (until USB is
 * unplugged; then the devicetree's vbus-limit-microamp again). Charger.VBusAvailable (mA): what
 * the USB port advertises on CC - 0 (nothing / no USB), 500 (default USB) or 1500 (USB-C 1.5 / 3 A). */
static int32_t g_vbus_limit_ma = DT_PROP_OR(MCS_Z_NPM1300_NODE, vbus_limit_microamp, 0) / 1000;
NATIVE(charger_vbus_limit_get) { return mcs_int(g_vbus_limit_ma); }
NATIVE(charger_vbus_limit_set) {
    NEED_CHG("VBusLimit");
    mcs_int_t ma = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    if (ma < 100 || ma > 1500 || ma % 100) { mcs_raise(vm, "ArgumentOutOfRangeException", "Charger.VBusLimit: 100 .. 1500 mA in 100 mA steps"); return mcs_null(); }
    struct sensor_value v;
    sensor_value_from_micro(&v, (int64_t)ma * 1000);
    int rc = sensor_attr_set(charger_dev, SENSOR_CHAN_CURRENT, SENSOR_ATTR_CONFIGURATION, &v);
    if (rc < 0) { mcs_raise(vm, "IOException", "Charger.VBusLimit: write failed (%d)", rc); return mcs_null(); }
    g_vbus_limit_ma = (int32_t)ma;
    return mcs_null();
}
NATIVE(charger_vbus_available) {
    NEED_CHG("VBusAvailable");
    struct sensor_value v;
    int rc = sensor_attr_get(charger_dev, SENSOR_CHAN_CURRENT, SENSOR_ATTR_UPPER_THRESH, &v);
    if (rc < 0) { mcs_raise(vm, "IOException", "Charger.VBusAvailable: read failed (%d)", rc); return mcs_null(); }
    return mcs_int((mcs_int_t)(sensor_value_to_micro(&v) / 1000));
}
/* Charger.BatteryPercent: a voltage-based estimate (0 .. 100) from a typical single-cell LiPo
 * discharge curve, scaled to the devicetree's term-microvolt (4.2 V on the XIAO). Without a fuel
 * gauge this is approximate: read it at rest - charging raises and heavy loads lower the
 * terminal voltage. Charger.IsCharging tells which. */
static int lipo_percent(int32_t mv, int32_t full_mv) {
    static const struct { int16_t mv; int8_t pct; } curve[] = {   /* 4.2 V cell, open circuit */
        { 4200, 100 }, { 4150, 95 }, { 4110, 90 }, { 4080, 85 }, { 4020, 80 }, { 3980, 75 },
        { 3950, 70 }, { 3910, 65 }, { 3870, 60 }, { 3850, 55 }, { 3840, 50 }, { 3820, 45 },
        { 3800, 40 }, { 3790, 35 }, { 3770, 30 }, { 3750, 25 }, { 3730, 20 }, { 3710, 15 },
        { 3690, 10 }, { 3610, 5 }, { 3300, 0 },
    };
    if (full_mv > 3500 && full_mv != 4200) mv = (int32_t)((int64_t)mv * 4200 / full_mv);
    if (mv >= curve[0].mv) return 100;
    for (size_t i = 1; i < ARRAY_SIZE(curve); i++) {
        if (mv >= curve[i].mv) {
            int span = curve[i - 1].mv - curve[i].mv;
            return curve[i].pct + (curve[i - 1].pct - curve[i].pct) * (mv - curve[i].mv) / span;
        }
    }
    return 0;
}
NATIVE(charger_percent) {
    NEED_CHG("BatteryPercent");
    if (charger_fetch(vm, "BatteryPercent") < 0) return mcs_null();
    struct sensor_value v;
    int rc = sensor_channel_get(charger_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &v);
    if (rc < 0) { mcs_raise(vm, "IOException", "Charger.BatteryPercent: read failed (%d)", rc); return mcs_null(); }
    int32_t mv = (int32_t)(sensor_value_to_micro(&v) / 1000);
    return mcs_int(lipo_percent(mv, DT_PROP_OR(MCS_Z_NPM1300_NODE, term_microvolt, 4200000) / 1000));
}
/* Charger.ChargeCurrent (mA, nPM1300): 32 .. 800 in 2 mA steps (the devicetree's current-microamp
 * at boot). Not part of Zephyr's charger API: written to BCHGISETMSB/LSB (the register pair the
 * driver itself programs at init), with charging paused while it changes. */
#if defined(CONFIG_MFD_NPM13XX) && DT_NODE_HAS_STATUS_OKAY(DT_PARENT(MCS_Z_NPM1300_NODE)) && \
    DT_NODE_HAS_COMPAT(MCS_Z_NPM1300_NODE, nordic_npm1300_charger)
#define MCS_Z_CHG_ISET 1
#define CHGR_BASE 0x03U
#define CHGR_EN_SET 0x04U
#define CHGR_EN_CLR 0x05U
#define CHGR_ISET 0x08U
static int32_t g_iset_ma = DT_PROP_OR(MCS_Z_NPM1300_NODE, current_microamp, 0) / 1000;
NATIVE(charger_iset_get) { return mcs_int(g_iset_ma); }
NATIVE(charger_iset_set) {
    NEED_CHG("ChargeCurrent");
    const struct device* mfd = DEVICE_DT_GET(DT_PARENT(MCS_Z_NPM1300_NODE));
    mcs_int_t ma = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    if (ma < 32 || ma > 800 || (ma & 1)) { mcs_raise(vm, "ArgumentOutOfRangeException", "Charger.ChargeCurrent: 32 .. 800 mA in 2 mA steps"); return mcs_null(); }
    if (!device_is_ready(mfd)) { mcs_raise(vm, "NotSupportedException", "Charger.ChargeCurrent: PMIC not ready"); return mcs_null(); }
    uint8_t en = 0;
    int rc = mfd_npm13xx_reg_read(mfd, CHGR_BASE, CHGR_EN_SET, &en);
    uint16_t idx = (uint16_t)(ma / 2);                   /* 2 mA per step (linear range 32 mA @ 16) */
    if (!rc && (en & 1)) rc = mfd_npm13xx_reg_write(mfd, CHGR_BASE, CHGR_EN_CLR, 1U);
    uint8_t iset[2] = { (uint8_t)(idx / 2U), (uint8_t)(idx & 1U) };   /* MSB, LSB */
    if (!rc) rc = mfd_npm13xx_reg_write_burst(mfd, CHGR_BASE, CHGR_ISET, iset, sizeof iset);
    if (en & 1) { int r2 = mfd_npm13xx_reg_write(mfd, CHGR_BASE, CHGR_EN_SET, 1U); if (!rc) rc = r2; }
    if (rc) { mcs_raise(vm, "IOException", "Charger.ChargeCurrent: write failed (%d)", rc); return mcs_null(); }
    g_iset_ma = (int32_t)ma;
    return mcs_null();
}
#endif

/* ------------------------------------------------------------ Pmic.Led */
/* The nPM1300's three LED drivers (open drain, up to 5 mA): Pmic.Led(n, on) for a driver in host
 * mode, Pmic.LedMode(n, mode) / Pmic.GetLedMode(n): Pmic.LedError (charger error), Pmic.LedCharging
 * (lit while charging), Pmic.LedHost (the script switches it). The XIAO's board files set
 * LED0 = error, LED1 / LED2 = host; whether a pin has an LED fitted depends on the board. Same
 * registers as Zephyr's led_npm13xx driver (LEDDRV base 0x0A: mode 0x00 + n, set 0x03 + 2n,
 * clear 0x04 + 2n); a mode set here lasts until the next reset. */
#if defined(CONFIG_MFD_NPM13XX) && DT_NODE_HAS_STATUS_OKAY(DT_PARENT(MCS_Z_NPM1300_NODE))
#define MCS_Z_PMIC_LED 1
#define LED_BASE 0x0AU
NATIVE(pmic_led) {          /* Led(n, on) */
    if (argc != 2) { mcs_raise(vm, "ArgumentException", "Pmic.Led: expected 2 arguments (index, on)"); return mcs_null(); }
    mcs_int_t n = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    bool on = mcs_to_bool(vm, argv[1]); if (mcs_has_exception(vm)) return mcs_null();
    if (n < 0 || n > 2) { mcs_raise(vm, "ArgumentOutOfRangeException", "Pmic.Led: index 0 .. 2"); return mcs_null(); }
    const struct device* mfd = DEVICE_DT_GET(DT_PARENT(MCS_Z_NPM1300_NODE));
    if (!device_is_ready(mfd)) { mcs_raise(vm, "NotSupportedException", "Pmic.Led: PMIC not ready"); return mcs_null(); }
    uint8_t mode;
    int rc = mfd_npm13xx_reg_read(mfd, LED_BASE, (uint8_t)n, &mode);
    if (!rc && mode != 2) { mcs_raise(vm, "InvalidOperationException", "Pmic.Led: LED%d is not in host mode (Pmic.LedMode(%d, Pmic.LedHost))", (int)n, (int)n); return mcs_null(); }
    if (!rc) rc = mfd_npm13xx_reg_write(mfd, LED_BASE, (uint8_t)((on ? 0x03U : 0x04U) + 2U * (uint8_t)n), 1U);
    if (rc) mcs_raise(vm, "IOException", "Pmic.Led: failed (%d)", rc);
    return mcs_null();
}
NATIVE(pmic_led_mode) {     /* LedMode(n, mode) */
    if (argc != 2) { mcs_raise(vm, "ArgumentException", "Pmic.LedMode: expected 2 arguments (index, mode)"); return mcs_null(); }
    mcs_int_t n = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    mcs_int_t m = mcs_to_int(vm, argv[1]); if (mcs_has_exception(vm)) return mcs_null();
    if (n < 0 || n > 2) { mcs_raise(vm, "ArgumentOutOfRangeException", "Pmic.LedMode: index 0 .. 2"); return mcs_null(); }
    if (m < 0 || m > 2) { mcs_raise(vm, "ArgumentOutOfRangeException", "Pmic.LedMode: Pmic.LedError, Pmic.LedCharging or Pmic.LedHost"); return mcs_null(); }
    const struct device* mfd = DEVICE_DT_GET(DT_PARENT(MCS_Z_NPM1300_NODE));
    if (!device_is_ready(mfd)) { mcs_raise(vm, "NotSupportedException", "Pmic.LedMode: PMIC not ready"); return mcs_null(); }
    int rc = mfd_npm13xx_reg_write(mfd, LED_BASE, (uint8_t)n, (uint8_t)m);
    if (!rc && m == 2) rc = mfd_npm13xx_reg_write(mfd, LED_BASE, (uint8_t)(0x04U + 2U * (uint8_t)n), 1U);  /* host: start off */
    if (rc) mcs_raise(vm, "IOException", "Pmic.LedMode: failed (%d)", rc);
    return mcs_null();
}
NATIVE(pmic_get_led_mode) { /* GetLedMode(n) */
    if (argc != 1) { mcs_raise(vm, "ArgumentException", "Pmic.GetLedMode: expected 1 argument (index)"); return mcs_null(); }
    mcs_int_t n = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    if (n < 0 || n > 2) { mcs_raise(vm, "ArgumentOutOfRangeException", "Pmic.GetLedMode: index 0 .. 2"); return mcs_null(); }
    const struct device* mfd = DEVICE_DT_GET(DT_PARENT(MCS_Z_NPM1300_NODE));
    uint8_t mode = 0;
    int rc = device_is_ready(mfd) ? mfd_npm13xx_reg_read(mfd, LED_BASE, (uint8_t)n, &mode) : -ENODEV;
    if (rc) { mcs_raise(vm, "IOException", "Pmic.GetLedMode: failed (%d)", rc); return mcs_null(); }
    return mcs_int(mode);
}
NATIVE(pmic_led_error) { return mcs_int(0); }
NATIVE(pmic_led_charging) { return mcs_int(1); }
NATIVE(pmic_led_host) { return mcs_int(2); }
#endif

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
#endif
#if defined(MCS_Z_PMIC_HIBERNATE) || defined(MCS_Z_PMIC_LED)
#define MCS_Z_PMIC 1
static const mcs_reg_t pmic_fns[] = {
#ifdef MCS_Z_PMIC_HIBERNATE
    MCS_FN("Hibernate", pmic_hibernate, 1),
#endif
#ifdef MCS_Z_PMIC_LED
    MCS_FN("Led", pmic_led, 2), MCS_FN("LedMode", pmic_led_mode, 2), MCS_FN("GetLedMode", pmic_get_led_mode, 1),
    MCS_GET("LedError", pmic_led_error), MCS_GET("LedCharging", pmic_led_charging), MCS_GET("LedHost", pmic_led_host),
#endif
    MCS_REG_END
};
#endif

static const mcs_reg_t charger_fns[] = {
    MCS_GET("Status", charger_status), MCS_GET("IsCharging", charger_is_charging),
    MCS_GET("VBusPresent", charger_vbus_present), MCS_GET("BatteryVoltage", charger_voltage),
    MCS_GET("BatteryCurrent", charger_current), MCS_GET("DieTemperature", charger_dietemp),
    MCS_GET("Error", charger_error),
    MCS_GET("Enabled", charger_enabled_get), MCS_SET("Enabled", charger_enabled_set),
    MCS_GET("VBusLimit", charger_vbus_limit_get), MCS_SET("VBusLimit", charger_vbus_limit_set),
    MCS_GET("VBusAvailable", charger_vbus_available), MCS_GET("BatteryPercent", charger_percent),
#ifdef MCS_Z_CHG_ISET
    MCS_GET("ChargeCurrent", charger_iset_get), MCS_SET("ChargeCurrent", charger_iset_set),
#endif
    MCS_REG_END
};

static void charger_driver_open(mcs_vm_t* vm, const mcs_driver_t* drv) {
    (void)drv;
    mcs_register_module(vm, "Charger", charger_fns);
#ifdef MCS_Z_PMIC
    mcs_register_module(vm, "Pmic", pmic_fns);
#endif
}
#ifdef MCS_Z_PMIC
#define MCS_Z_CHARGER_CLASSES "Charger Pmic"
#else
#define MCS_Z_CHARGER_CLASSES "Charger"
#endif
static const mcs_driver_t charger_driver = { "charger", MCS_Z_CHARGER_CLASSES, charger_driver_open, NULL, NULL };

void mcs_zephyr_npm1300_register(void) {
    if (device_is_ready(charger_dev)) mcs_driver_register_default(&charger_driver);
}

#else /* no nPM1300/nPM1304 charger node */

void mcs_zephyr_npm1300_register(void) {}

#endif
