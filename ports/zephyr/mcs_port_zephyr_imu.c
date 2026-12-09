/* C# `Imu` class for the board's accelerometer/gyroscope - a board-specific native extension
 * (ports/zephyr/mcs_port_zephyr_imu.c), not part of MicroCS's portable HAL (include/mcs_hal.h).
 * Wire it into a VM with cfg.setup (include/mcs_runtime.h):
 *
 *   #include "mcs_port_zephyr_imu.h"
 *   mcs_zephyr_imu_register();   // e.g. from mcs_zephyr_hal_init() - see MCS_Z_IMU
 *
 * Needs CONFIG_SENSOR=y and a devicetree alias `imu0` on a node with status "okay"; alias
 * `mcs-imu1` names a second candidate chip at the same place (boards that shipped with two
 * different parts). Works with any Zephyr sensor driver that reports SENSOR_CHAN_ACCEL_XYZ /
 * SENSOR_CHAN_GYRO_XYZ through the generic sensor API - not specific to one chip.
 *
 * Power-up: a sensor on a switchable rail (alias `mcs-imu-power`, a regulator - the XIAO
 * nRF54LM20A's nPM1300 LDO1) must not be probed before the rail is on. Such nodes are marked
 * `zephyr,deferred-init`; registration enables the rail, waits MCS_ZEPHYR_IMU_POWER_MS for the
 * supply and the sensor's boot, then initializes the candidates in order and keeps the first
 * that answers (the wrong chip fails its WHO_AM_I check). Without the alias, nothing is switched.
 *
 * Default rate: drivers with "ODR selected at runtime" (Zephyr's LSM6DSL with
 * CONFIG_LSM6DSL_ACCEL_ODR=0, LSM6DSV16X) leave the sensor powered down after init, and every
 * reading is 0. Registration sets +-4 g / +-500 dps at 104 Hz (120 Hz on parts without 104) -
 * or, with CONFIG_MICROCS_IMU_AUTOSTART=n, the first Imu call does.
 *
 * Power (the chip's own modes, the supply stays on; settings are kept):
 *   Imu.Sleep()                 accelerometer + gyro powered down (a few uA), tap detection off
 *   Imu.Wake()                  back to the last range / rate; the next reading waits for a
 *                               fresh sample (gyro turn-on ~70 ms)
 *   Imu.SetPower(accel, gyro)   each sensor on its own: SetPower(true, false) keeps the
 *                               accelerometer (and tap detection) and switches the gyro off
 *   Imu.AccelOn / Imu.GyroOn    current state; reading a sensor that is off throws
 * Power.DeepSleep / Power.Shutdown power the IMU down first (mcs_zephyr_on_sleep) - except the
 * accelerometer while tap detection is on before a DeepSleep, so a tap can wake the board.
 *
 * Taps (LSM6DS3TR-C / LSM6DSL, WHO_AM_I 0x6A, and LSM6DSV16X, 0x70 - both have a hardware tap
 * engine; the same scheme as Seeed's XIAO samples): the
 * chip's single-tap detector (latched, also routed to INT1) is polled every
 * MCS_ZEPHYR_IMU_TAP_POLL_MS on the system work queue; two single taps within the double-tap
 * window form a double tap in software (with SINGLE_DOUBLE_TAP the chip would latch only the
 * double-tap flag). Events queue up until the script reads them:
 *   Imu.Tap(mode[, thresholdG[, windowMs]])  mode Imu.TapSingle | Imu.TapDouble, 0 = off;
 *                               0.75 g / 500 ms by default; runs the accelerometer at >= 416 Hz
 *                               (LSM6DSV16X: 480 Hz)
 *   Imu.ReadTap()               0 = none, Imu.TapSingle, Imu.TapDouble (oldest first)
 *   Imu.TapDirection            "+X" .. "-Z" of the tap ReadTap returned last
 *   Imu.TapPin                  the INT1 pin (P0.06 = 6 on the XIAO): Power.SetWakePin(Imu.TapPin,
 *                               true) + Power.DeepSleep() wakes the board on a tap
 *
 * Sample stream (same chips; every sample, no gaps, through the IMU's FIFO - see the stream
 * section below):
 *   Imu.StartStream(rateHz)     both sensors at the chip's first rate >= rateHz (returns it);
 *                               not together with Tap; Configure / Sleep stop or refuse it
 *   Imu.ReadSamples([max])      double[6 * n]: ax ay az gx gy gz per sample, oldest first
 *   Imu.StreamAvailable / StreamDropped / StreamRate / StreamTime / Streaming / StopStream()
 */
#include "mcs_port_zephyr_imu.h"
#include <zephyr/kernel.h>
#include <zephyr/drivers/sensor.h>
#if defined(CONFIG_REGULATOR)
#include <zephyr/drivers/regulator.h>
#endif
#include "mcs_driver.h"
#include "mcs_hal.h"
#include "mcs_port_zephyr.h"

/* Local native-function glue (include/mcs_hal_internal.h is private to modules/hal/) */
#define NATIVE(name) static mcs_value_t name(mcs_vm_t* vm, mcs_value_t self, int argc, mcs_value_t* argv)

#ifndef MCS_ZEPHYR_IMU_BOOT_MS
#define MCS_ZEPHYR_IMU_BOOT_MS 50       /* longest wait for the chip to answer after power-up */
#endif
#ifndef MCS_ZEPHYR_IMU_BOOT_MIN_MS
#define MCS_ZEPHYR_IMU_BOOT_MIN_MS 15   /* LSM6DSx boot (trimming load) after power-up: the I2C
                                         * port can answer before it ends, writes would be lost */
#endif
#ifndef MCS_ZEPHYR_IMU_TAP_POLL_MS
#define MCS_ZEPHYR_IMU_TAP_POLL_MS 20   /* TAP_SRC poll period when INT1 is not wired */
#endif
#ifndef MCS_ZEPHYR_IMU_TAP_WATCHDOG_MS
#define MCS_ZEPHYR_IMU_TAP_WATCHDOG_MS 250   /* TAP_SRC safety read with INT1 (a missed edge) */
#endif
#ifndef MCS_ZEPHYR_IMU_TAP_MARGIN_MS
#define MCS_ZEPHYR_IMU_TAP_MARGIN_MS 50 /* a held single tap is reported this long after its window */
#endif
#ifndef MCS_ZEPHYR_IMU_TAP_MIN_GAP_MS
#define MCS_ZEPHYR_IMU_TAP_MIN_GAP_MS 90 /* a detection closer than this to the last one is the same
                                          * tap ringing on (shock + quiet at 416 Hz is ~90 ms) */
#endif
#ifndef MCS_ZEPHYR_IMU_TAP_EVENT
#define MCS_ZEPHYR_IMU_TAP_EVENT 200    /* Hal user event of Imu.OnTap (Hal.OnEvent(200, ...) too) */
#endif
#ifndef MCS_ZEPHYR_IMU_THREAD_STACK
#define MCS_ZEPHYR_IMU_THREAD_STACK 1536
#endif
#ifndef MCS_ZEPHYR_IMU_TAP_QUEUE
#define MCS_ZEPHYR_IMU_TAP_QUEUE 8      /* taps kept until Imu.ReadTap */
#endif
#ifndef MCS_ZEPHYR_IMU_POWER_MS
#define MCS_ZEPHYR_IMU_POWER_MS 20      /* fixed wait when the chip cannot be polled (not on I2C) */
#endif

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(imu0)) || DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(mcs_imu1))
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/gpio.h>
/* Timing without fixed sleeps: on I2C the chip itself says when it is ready. WHO_AM_I (0x0F)
 * answers once it has booted after power-up, and STATUS (0x1E: XLDA bit 0, GDA bit 1 - the same
 * on the LSM6DS3TR-C / LSM6DSL and the LSM6DSV16X) flags each new sample. Chips this does not
 * know (whoami 0, or not on I2C) fall back to the fixed waits. */
#define IMU_REG_WHOAMI 0x0F
#define IMU_REG_STATUS 0x1E
#define IMU_XLDA 0x01
#define IMU_GDA 0x02
#define IMU_WHOAMI(n) COND_CODE_1(DT_NODE_HAS_COMPAT(n, st_lsm6dsl), (0x6A), \
    (COND_CODE_1(DT_NODE_HAS_COMPAT(n, st_lsm6dsv16x), (0x70), (0))))
typedef struct {
    const struct device* dev;
    struct i2c_dt_spec bus;
    bool on_i2c;
    uint8_t whoami;                     /* expected WHO_AM_I, 0 = not known */
    int16_t int1_pin;                   /* C# pin number of INT1 (port * 32 + pin), -1 = none */
    struct gpio_dt_spec int1;           /* INT1 line (tap interrupt), port NULL = none */
} imu_cand_t;
#define IMU_GPIO_PIN(n, prop) (DT_PROP_OR(DT_GPIO_CTLR(n, prop), port, 0) * 32 + DT_GPIO_PIN(n, prop))
#define IMU_INT1_PIN(n) COND_CODE_1(DT_NODE_HAS_PROP(n, irq_gpios), (IMU_GPIO_PIN(n, irq_gpios)), \
    (COND_CODE_1(DT_NODE_HAS_PROP(n, int1_gpios), (IMU_GPIO_PIN(n, int1_gpios)), (-1))))
#define IMU_INT1_SPEC(n) COND_CODE_1(DT_NODE_HAS_PROP(n, irq_gpios), (GPIO_DT_SPEC_GET(n, irq_gpios)), \
    (COND_CODE_1(DT_NODE_HAS_PROP(n, int1_gpios), (GPIO_DT_SPEC_GET(n, int1_gpios)), ({ 0 }))))
#define IMU_CAND_N(n) { DEVICE_DT_GET(n), COND_CODE_1(DT_ON_BUS(n, i2c), (I2C_DT_SPEC_GET(n)), ({ 0 })), \
                        DT_ON_BUS(n, i2c), IMU_WHOAMI(n), IMU_INT1_PIN(n), IMU_INT1_SPEC(n) },
#define IMU_CAND(a) COND_CODE_1(DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(a)), (IMU_CAND_N(DT_ALIAS(a))), ())
static const imu_cand_t imu_candidates[] = { IMU_CAND(imu0) IMU_CAND(mcs_imu1) };
/* one register over the candidate's I2C bus (-ENOTSUP without I2C: the fixed waits apply) */
static int imu_reg(const imu_cand_t* c, uint8_t reg, uint8_t* v) {
#if defined(CONFIG_I2C)
    if (c->on_i2c) return i2c_reg_read_byte_dt(&c->bus, reg, v);
#else
    (void)reg; (void)v;
#endif
    (void)c;
    return -ENOTSUP;
}
static int imu_reg_update(const imu_cand_t* c, uint8_t reg, uint8_t mask, uint8_t v) {
#if defined(CONFIG_I2C)
    if (c->on_i2c) return i2c_reg_update_byte_dt(&c->bus, reg, mask, v);
#else
    (void)reg; (void)mask; (void)v;
#endif
    (void)c;
    return -ENOTSUP;
}
static const imu_cand_t* imu_cand;      /* the candidate that initialized */
static const struct device* imu_dev;
static bool imu_defaults_done;          /* default range / rate applied (or Configure called) */
static int imu_accel_hz = 104, imu_gyro_hz = 104;   /* rates last set (kept while a sensor is off) */
static int imu_accel_range_g = 4;       /* accelerometer range last set (tap threshold scale) */
static bool imu_accel_on, imu_gyro_on;  /* sensor running (not powered down) */
static bool imu_user_off;               /* Sleep / SetPower before first use: no lazy start */
static int64_t imu_changed_at;          /* uptime (ms) of a range / rate change not settled yet, 0 = none */
static bool imu_gyro_changed;           /* that change touched the gyro */

static int imu_status(uint8_t* st) {
    return imu_cand && imu_cand->whoami ? imu_reg(imu_cand, IMU_REG_STATUS, st) : -ENOTSUP;
}

/* After a range or rate change the output registers still hold a sample taken with the old
 * setting, which the driver would scale with the new sensitivity (+-2 g after +-4 g read half
 * the true value). Configure returns at once; the next reading waits here, only as long as the
 * chip needs: the sample in progress during the change is dropped (plus a few more for the
 * gyro's filters at high rates), the next one is used. 104 Hz: ~20 ms (accelerometer), ~30 ms
 * (gyro); 833 Hz: a few ms. Never longer than the fixed bound the old code always slept. */
static void imu_wait_fresh(void) {
    if (!imu_changed_at) return;
    int hz = imu_accel_on && imu_gyro_on ? MIN(imu_accel_hz, imu_gyro_hz) : imu_gyro_on ? imu_gyro_hz : imu_accel_hz;
    if (hz <= 0) hz = 1;
    int period_ms = 1000 / hz + 1;
    int64_t deadline = imu_changed_at + (imu_gyro_changed ? 70 : 10) + 3 * period_ms;
    uint8_t st;
    if (k_uptime_get() < deadline && imu_status(&st) == 0) {
        uint8_t need = (imu_accel_on ? IMU_XLDA : 0) | (imu_gyro_changed && imu_gyro_on ? IMU_GDA : 0);
        if (!need) goto settled;
        int drop = imu_gyro_changed ? 2 + hz / 208 : 1;
        int32_t poll_us = CLAMP(250000 / hz, 100, 1000);
        (void)sensor_sample_fetch(imu_dev);          /* clears the flags of the stale sample */
        for (int k = 0; k <= drop && k_uptime_get() < deadline; k++) {
            while (k_uptime_get() < deadline && (imu_status(&st) != 0 || (st & need) != need)) k_usleep(poll_us);
            if (k < drop) (void)sensor_sample_fetch(imu_dev);   /* straddled the change: drop it */
        }
    } else {
        int64_t left = deadline - k_uptime_get();
        if (left > 0) k_msleep((int32_t)left);
    }
settled:
    imu_changed_at = 0;
    imu_gyro_changed = false;
}
static void imu_changed(bool gyro) {
    imu_changed_at = k_uptime_get();
    if (!imu_changed_at) imu_changed_at = 1;
    imu_gyro_changed |= gyro;
}

/* Zephyr's FULL_SCALE attributes are in SI units: m/s^2 for the accelerometer, rad/s for the
 * gyro. Round the rad/s value up, so a driver that converts back to dps with truncation
 * (sensor_rad_to_degrees) still lands on 500 and not on the invalid 499. */
static void g_to_value(double g, struct sensor_value* v) {
    sensor_value_from_double(v, g * SENSOR_G / 1000000.0);
}
static void dps_to_value(double dps, struct sensor_value* v) {
    int64_t urad = (int64_t)((dps * SENSOR_PI + 179.0) / 180.0);
    v->val1 = (int32_t)(urad / 1000000);
    v->val2 = (int32_t)(urad % 1000000);
}

/* Sampling rate of one sensor; 0 Hz = powered down (both Zephyr drivers map 0 to ODR "off") */
static int imu_set_rate(enum sensor_channel ch, int hz) {
    struct sensor_value v = { .val1 = hz, .val2 = 0 };
    return sensor_attr_set(imu_dev, ch, SENSOR_ATTR_SAMPLING_FREQUENCY, &v);
}

/* +-4 g / +-500 dps at 104 Hz (120 Hz on the LSM6DSV16X). Applied at boot, right after the chip
 * starts: it settles while the firmware boots, so the first Imu call does not wait. */
static void imu_defaults(void) {
    if (imu_defaults_done || !imu_dev) return;
    imu_defaults_done = true;
    struct sensor_value v;
    g_to_value(4, &v);
    (void)sensor_attr_set(imu_dev, SENSOR_CHAN_ACCEL_XYZ, SENSOR_ATTR_FULL_SCALE, &v);
    dps_to_value(500, &v);
    (void)sensor_attr_set(imu_dev, SENSOR_CHAN_GYRO_XYZ, SENSOR_ATTR_FULL_SCALE, &v);
    static const int rates[] = { 104, 120, 52, 60 };   /* LSM6DSL ladder, then LSM6DSV16X */
    for (int c = 0; c < 2; c++) {
        enum sensor_channel ch = c ? SENSOR_CHAN_GYRO_XYZ : SENSOR_CHAN_ACCEL_XYZ;
        for (size_t i = 0; i < ARRAY_SIZE(rates); i++) {
            v.val1 = rates[i]; v.val2 = 0;
            if (sensor_attr_set(imu_dev, ch, SENSOR_ATTR_SAMPLING_FREQUENCY, &v) == 0) {
                *(c ? &imu_gyro_hz : &imu_accel_hz) = rates[i];
                *(c ? &imu_gyro_on : &imu_accel_on) = true;
                break;
            }
        }
    }
    imu_changed(true);
}

/* ------------------------------------------------------------ tap detection */
/* LSM6DS3TR-C / LSM6DSL (WHO_AM_I 0x6A) */
#define REG_TAP_SRC     0x1C
#define REG_TAP_CFG     0x58    /* INTERRUPTS_ENABLE b7, TAP_X/Y/Z_EN b3..1, LIR b0 */
#define REG_TAP_THS_6D  0x59    /* TAP_THS b4..0: full scale / 32 */
#define REG_INT_DUR2    0x5A    /* DUR b7..4, QUIET b3..2, SHOCK b1..0 */
#define REG_WAKE_UP_THS 0x5B    /* SINGLE_DOUBLE_TAP b7 (both chips) */
#define REG_MD1_CFG     0x5E    /* INT1_SINGLE_TAP b6 (both chips) */
#define TAP_CFG_BITS    0x8F
/* LSM6DSV16X (WHO_AM_I 0x70): the same tap engine, its thresholds per axis and its interrupt
 * enable in FUNCTIONS_ENABLE (ST's lsm6dsv16x_reg.h) */
#define DSV_TAP_SRC     0x46
#define DSV_FUNCS_EN    0x50    /* INTERRUPTS_ENABLE b7 */
#define DSV_TAP_CFG0    0x56    /* TAP_X/Y/Z_EN b3..1, LIR b0 */
#define DSV_TAP_CFG1    0x57    /* TAP_THS_X b4..0 */
#define DSV_TAP_CFG2    0x58    /* TAP_THS_Y b4..0 */
#define DSV_TAP_THS_6D  0x59    /* TAP_THS_Z b4..0 */
#define DSV_TAP_DUR     0x5A    /* DUR b7..4, QUIET b3..2, SHOCK b1..0 */
#define WHOAMI_DSL      0x6A
#define WHOAMI_DSV      0x70
#define TAP_SRC_IA      0x40
#define TAP_SRC_SINGLE  0x20
#define TAP_SRC_SIGN    0x08
#define TAP_SRC_X       0x04
#define TAP_SRC_Y       0x02
#define TAP_SRC_Z       0x01
#define MD1_SINGLE_TAP  0x40
#define TAP_SINGLE      1       /* Imu.TapSingle */
#define TAP_DOUBLE      2       /* Imu.TapDouble */
#define TAP_ODR_HZ      416     /* ST's tap settings assume 416 Hz (LSM6DSV16X: 480 Hz) */

static int imu_tap_mode;                /* TAP_SINGLE | TAP_DOUBLE, 0 = off */
static int imu_tap_window_ms = 500;
static int imu_tap_threshold_mg = 750;
static int imu_tap_saved_hz;            /* accelerometer rate before Tap raised it, 0 = not raised */
static struct k_spinlock imu_tap_lock;
static struct { uint8_t type, dir; } imu_tap_q[MCS_ZEPHYR_IMU_TAP_QUEUE];
static uint8_t imu_tap_head, imu_tap_count;
static uint8_t imu_tap_last_dir;        /* TAP_SRC sign/axis bits of the tap ReadTap returned */
/* IMU thread state (tap service, as Seeed's tap_service) */
static bool imu_tap_first_valid;        /* the first tap of a possible double tap */
static int64_t imu_tap_first_ms;
static uint8_t imu_tap_first_dir;
static int64_t imu_tap_last_hw_ms;      /* last hardware detection (ringing filter) */
static volatile int64_t imu_tap_irq_ms; /* uptime of the INT1 edge, 0 = none pending */
static bool imu_tap_irq_on;             /* INT1 interrupt armed */
static struct gpio_callback imu_int1_cb;

/* The IMU thread: a work queue of its own (taps, the sample stream), as Seeed's imu_thread.
 * Cooperative and above every preemptible thread, so a busy C# loop never delays a tap; every
 * job is a few I2C transfers. */
static struct k_work_q imu_q;
static K_THREAD_STACK_DEFINE(imu_q_stack, MCS_ZEPHYR_IMU_THREAD_STACK);
static bool imu_q_started;
static struct k_work_delayable imu_tap_work;
static void imu_q_start(void) {
    if (imu_q_started) return;
    k_work_queue_init(&imu_q);
    k_work_queue_start(&imu_q, imu_q_stack, K_THREAD_STACK_SIZEOF(imu_q_stack),
                       K_PRIO_COOP(CONFIG_NUM_COOP_PRIORITIES - 1), NULL);
    k_thread_name_set(&imu_q.thread, "imu");
    imu_q_started = true;
}
static void imu_tap_kick(k_timeout_t when) {
    if (imu_q_started) (void)k_work_reschedule_for_queue(&imu_q, &imu_tap_work, when);
}

static bool imu_is_dsv(void) { return imu_cand && imu_cand->whoami == WHOAMI_DSV; }
static bool imu_tap_capable(void) {
    return imu_cand && imu_cand->on_i2c && (imu_cand->whoami == WHOAMI_DSL || imu_cand->whoami == WHOAMI_DSV);
}
static int imu_tap_odr(void) { return imu_is_dsv() ? 480 : TAP_ODR_HZ; }
static uint8_t imu_tap_src_reg(void) { return imu_is_dsv() ? DSV_TAP_SRC : REG_TAP_SRC; }

/* TAP_SRC sign/axis bits -> +1 / -1 (X), +-2 (Y), +-3 (Z), 0 = none: the Imu.OnTap argument */
static int imu_tap_dir_code(uint8_t d) {
    int axis = d & TAP_SRC_X ? 1 : d & TAP_SRC_Y ? 2 : d & TAP_SRC_Z ? 3 : 0;
    return d & TAP_SRC_SIGN ? -axis : axis;
}
/* a finished tap: queued for Imu.ReadTap and posted to Imu.OnTap (a Hal user event: the C#
 * callback runs on the script's thread at its next wait, like a GPIO interrupt) */
static void imu_tap_push(uint8_t type, uint8_t dir) {
    k_spinlock_key_t k = k_spin_lock(&imu_tap_lock);
    if (imu_tap_count == MCS_ZEPHYR_IMU_TAP_QUEUE) {           /* full: drop the oldest */
        imu_tap_head = (imu_tap_head + 1) % MCS_ZEPHYR_IMU_TAP_QUEUE; imu_tap_count--;
    }
    uint8_t i = (imu_tap_head + imu_tap_count) % MCS_ZEPHYR_IMU_TAP_QUEUE;
    imu_tap_q[i].type = type; imu_tap_q[i].dir = dir; imu_tap_count++;
    k_spin_unlock(&imu_tap_lock, k);
    (void)mcs_hal_post(MCS_HAL_EV_USER + MCS_ZEPHYR_IMU_TAP_EVENT, type, imu_tap_dir_code(dir));
}
/* INT1 (latched by LIR until TAP_SRC is read): only wake the IMU thread */
static void imu_int1_isr(const struct device* port, struct gpio_callback* cb, gpio_port_pins_t pins) {
    ARG_UNUSED(port); ARG_UNUSED(cb); ARG_UNUSED(pins);
    int64_t now = k_uptime_get();
    imu_tap_irq_ms = now ? now : 1;
    imu_tap_kick(K_NO_WAIT);
}
static void imu_int1_arm(bool on) {
    const struct gpio_dt_spec* g = imu_cand ? &imu_cand->int1 : NULL;
    if (!g || !g->port || !device_is_ready(g->port)) { imu_tap_irq_on = false; return; }
    if (on && !imu_tap_irq_on) {
        if (gpio_pin_configure_dt(g, GPIO_INPUT) == 0) {
            gpio_init_callback(&imu_int1_cb, imu_int1_isr, BIT(g->pin));
            (void)gpio_add_callback(g->port, &imu_int1_cb);
            imu_tap_irq_on = gpio_pin_interrupt_configure_dt(g, GPIO_INT_EDGE_TO_ACTIVE) == 0;
            if (!imu_tap_irq_on) (void)gpio_remove_callback(g->port, &imu_int1_cb);
        }
    } else if (!on && imu_tap_irq_on) {
        (void)gpio_pin_interrupt_configure_dt(g, GPIO_INT_DISABLE);
        (void)gpio_remove_callback(g->port, &imu_int1_cb);
        imu_tap_irq_on = false;
    }
}
/* The tap service: runs on INT1, on the end of a double-tap window, and as a fallback every
 * MCS_ZEPHYR_IMU_TAP_WATCHDOG_MS (MCS_ZEPHYR_IMU_TAP_POLL_MS without INT1). Seeed's scheme:
 * the chip's single-tap detector (TAP_SRC SINGLE_TAP or TAP_IA - TAP_IA alone is not reliable
 * for single taps); two taps within the window make a double tap with the first tap's
 * direction; with both modes a single tap is reported only once the window passed without a
 * second one. Times are the INT1 edges, not when the thread got to them. */
static void imu_tap_service(struct k_work* w) {
    ARG_UNUSED(w);
    if (!imu_tap_mode) { imu_tap_first_valid = false; return; }
    int64_t irq = imu_tap_irq_ms;
    imu_tap_irq_ms = 0;
    int64_t now = k_uptime_get();
    int64_t at = irq ? irq : now;
    uint8_t src = 0;
    int rc = imu_reg(imu_cand, imu_tap_src_reg(), &src);   /* also releases a latched INT1 */
    bool both = (imu_tap_mode & TAP_SINGLE) && (imu_tap_mode & TAP_DOUBLE);
    /* the window of an earlier first tap passed without a second tap */
    if (imu_tap_first_valid && now > imu_tap_first_ms + imu_tap_window_ms + MCS_ZEPHYR_IMU_TAP_MARGIN_MS &&
        !(rc == 0 && (src & (TAP_SRC_SINGLE | TAP_SRC_IA)) && at - imu_tap_first_ms <= imu_tap_window_ms)) {
        if (both) imu_tap_push(TAP_SINGLE, imu_tap_first_dir);
        imu_tap_first_valid = false;
    }
    bool tapped = rc == 0 && (src & (TAP_SRC_SINGLE | TAP_SRC_IA)) != 0;
    if (tapped && imu_tap_last_hw_ms && at - imu_tap_last_hw_ms < MCS_ZEPHYR_IMU_TAP_MIN_GAP_MS) tapped = false;
    if (tapped) {
        uint8_t dir = src & (TAP_SRC_SIGN | TAP_SRC_X | TAP_SRC_Y | TAP_SRC_Z);
        imu_tap_last_hw_ms = at;
        if ((imu_tap_mode & TAP_DOUBLE) && imu_tap_first_valid && at - imu_tap_first_ms <= imu_tap_window_ms) {
            imu_tap_push(TAP_DOUBLE, imu_tap_first_dir);
            imu_tap_first_valid = false;
        } else {
            if (imu_tap_mode & TAP_DOUBLE) {
                imu_tap_first_valid = true; imu_tap_first_ms = at; imu_tap_first_dir = dir;
            }
            if ((imu_tap_mode & TAP_SINGLE) && !both) imu_tap_push(TAP_SINGLE, dir);
        }
    }
    /* next visit: the end of a pending window, else the fallback read */
    int64_t next = now + (imu_tap_irq_on ? MCS_ZEPHYR_IMU_TAP_WATCHDOG_MS : MCS_ZEPHYR_IMU_TAP_POLL_MS);
    if (imu_tap_first_valid) next = MIN(next, imu_tap_first_ms + imu_tap_window_ms + MCS_ZEPHYR_IMU_TAP_MARGIN_MS + 1);
    if (!imu_tap_irq_ms) imu_tap_kick(K_MSEC(MAX(next - k_uptime_get(), 1)));
}
/* ST's reference values at 416 Hz: SHOCK 3 (~58 ms), QUIET 3 (~29 ms); single-tap detector only.
 * The LSM6DSV16X has the same engine (480 Hz: ~50 / ~25 ms) with one threshold per axis. */
static int imu_tap_regs_dsv(bool on, int ths) {
    int rc;
    if (on) {
        rc = imu_reg_update(imu_cand, DSV_TAP_CFG0, 0x0F, 0x0F);
        if (!rc) rc = imu_reg_update(imu_cand, DSV_TAP_CFG1, 0x1F, (uint8_t)ths);
        if (!rc) rc = imu_reg_update(imu_cand, DSV_TAP_CFG2, 0x1F, (uint8_t)ths);
        if (!rc) rc = imu_reg_update(imu_cand, DSV_TAP_THS_6D, 0x1F, (uint8_t)ths);
        if (!rc) rc = imu_reg_update(imu_cand, DSV_TAP_DUR, 0x0F, (3 << 2) | 3);
        if (!rc) rc = imu_reg_update(imu_cand, REG_WAKE_UP_THS, 0x80, 0);
        if (!rc) rc = imu_reg_update(imu_cand, REG_MD1_CFG, MD1_SINGLE_TAP, MD1_SINGLE_TAP);
        if (!rc) rc = imu_reg_update(imu_cand, DSV_FUNCS_EN, 0x80, 0x80);
    } else {
        rc = imu_reg_update(imu_cand, REG_MD1_CFG, MD1_SINGLE_TAP, 0);
        int r2 = imu_reg_update(imu_cand, DSV_TAP_CFG0, 0x0F, 0);
        int r3 = imu_reg_update(imu_cand, DSV_FUNCS_EN, 0x80, 0);
        if (!rc) rc = r2 ? r2 : r3;
    }
    return rc;
}
static int imu_tap_regs(bool on) {
    uint8_t src;
    int rc = 0;
    int ths = (imu_tap_threshold_mg * 32 + imu_accel_range_g * 500) / (imu_accel_range_g * 1000);
    ths = CLAMP(ths, 1, 31);
    if (imu_is_dsv()) {
        rc = imu_tap_regs_dsv(on, ths);
    } else if (on) {
        rc = imu_reg_update(imu_cand, REG_TAP_CFG, TAP_CFG_BITS, TAP_CFG_BITS);
        if (!rc) rc = imu_reg_update(imu_cand, REG_TAP_THS_6D, 0x1F, (uint8_t)ths);
        if (!rc) rc = imu_reg_update(imu_cand, REG_INT_DUR2, 0x0F, (3 << 2) | 3);
        if (!rc) rc = imu_reg_update(imu_cand, REG_WAKE_UP_THS, 0x80, 0);
        if (!rc) rc = imu_reg_update(imu_cand, REG_MD1_CFG, MD1_SINGLE_TAP, MD1_SINGLE_TAP);
    } else {
        rc = imu_reg_update(imu_cand, REG_MD1_CFG, MD1_SINGLE_TAP, 0);
        int r2 = imu_reg_update(imu_cand, REG_TAP_CFG, TAP_CFG_BITS, 0);
        if (!rc) rc = r2;
    }
    (void)imu_reg(imu_cand, imu_tap_src_reg(), &src);   /* drop a stale latched tap */
    return rc;
}
static void imu_tap_off(void) {
    if (!imu_tap_mode) return;
    imu_tap_mode = 0;
    imu_int1_arm(false);
    k_work_cancel_delayable(&imu_tap_work);
    (void)imu_tap_regs(false);
    imu_tap_first_valid = false;
    if (imu_tap_saved_hz && imu_accel_on) {             /* back to the rate the script had */
        if (imu_set_rate(SENSOR_CHAN_ACCEL_XYZ, imu_tap_saved_hz) == 0) imu_accel_hz = imu_tap_saved_hz;
        imu_changed(false);
    }
    imu_tap_saved_hz = 0;
}

/* ------------------------------------------------------------ sample stream (the chip's FIFO) */
/* Imu.StartStream(rateHz): accelerometer and gyroscope both at the chip's first rate >= rateHz,
 * every sample batched in the IMU's own FIFO (LSM6DS3TR-C / LSM6DSL: 4 KB, LSM6DSV16X: 3 KB);
 * a thread empties it every MCS_ZEPHYR_IMU_STREAM_POLL_MS into a buffer of
 * CONFIG_MICROCS_IMU_STREAM_SAMPLES. Imu.ReadSamples hands them out in order, with no gaps:
 * Imu.StreamDropped counts the ones lost because the script fell behind the buffer. Register
 * layout from ST's lsm6dsl_reg.h / lsm6dsv16x_reg.h; the FIFO is read in bursts. */
#ifndef CONFIG_MICROCS_IMU_STREAM_SAMPLES
#define CONFIG_MICROCS_IMU_STREAM_SAMPLES 512
#endif
#ifndef MCS_ZEPHYR_IMU_STREAM_POLL_MS
#define MCS_ZEPHYR_IMU_STREAM_POLL_MS 20
#endif
#ifndef MCS_ZEPHYR_IMU_STREAM_READ_MAX
#define MCS_ZEPHYR_IMU_STREAM_READ_MAX 64     /* samples per Imu.ReadSamples call */
#endif
#define DSL_CTRL1_XL     0x10   /* ODR_XL b7..4, FS_XL b3..2 */
#define DSL_CTRL2_G      0x11   /* ODR_G b7..4, FS_G b3..2, FS_125 b1 */
#define DSL_FIFO_CTRL2   0x07
#define DSL_FIFO_CTRL3   0x08   /* DEC_FIFO_GYRO b5..3, DEC_FIFO_XL b2..0 (1 = every sample) */
#define DSL_FIFO_CTRL4   0x09
#define DSL_FIFO_CTRL5   0x0A   /* ODR_FIFO b6..3, FIFO_MODE b2..0 (6 = continuous) */
#define DSL_FIFO_STATUS1 0x3A   /* DIFF_FIFO (16-bit words), STATUS2 b2..0, OVER_RUN b6; STATUS3/4 pattern */
#define DSL_FIFO_DATA    0x3E
#define DSV_CTRL1        0x10   /* ODR_XL b3..0 */
#define DSV_CTRL2        0x11   /* ODR_G b3..0 */
#define DSV_CTRL6        0x15   /* FS_G b3..0 */
#define DSV_CTRL8        0x17   /* FS_XL b1..0 */
#define DSV_FIFO_CTRL2   0x08
#define DSV_FIFO_CTRL3   0x09   /* BDR_GY b7..4, BDR_XL b3..0 */
#define DSV_FIFO_CTRL4   0x0A   /* FIFO_MODE b2..0 (6 = continuous) */
#define DSV_FIFO_STATUS1 0x1B   /* DIFF_FIFO (slots), STATUS2 b0 = bit 8, FIFO_OVR_IA b6 */
#define DSV_FIFO_DATA    0x78   /* TAG (sensor b7..3) + 6 data bytes per slot */
#define DSV_TAG_GY       0x01
#define DSV_TAG_XL       0x02
typedef struct { int16_t a[3], g[3]; } imu_raw_t;
static imu_raw_t imu_sq[CONFIG_MICROCS_IMU_STREAM_SAMPLES];
static uint32_t imu_sq_head, imu_sq_count;     /* ring buffer */
static uint32_t imu_sq_total;                  /* samples ever queued in this stream */
static uint32_t imu_sq_dropped;
static int64_t imu_sq_last_us;                 /* uptime of the newest queued sample */
static struct k_spinlock imu_sq_lock;
static volatile bool imu_streaming;
static uint16_t imu_stream_x10;                /* rate x 10 (12.5 Hz) */
static int imu_stream_saved_a, imu_stream_saved_g;   /* rates to go back to after the stream */
static double imu_sq_ascale, imu_sq_gscale;    /* LSB -> m/s^2, rad/s */
static double imu_sq_read_newest_ms;           /* uptime of the newest sample ReadSamples returned */
static struct k_work_delayable imu_stream_work;
static imu_raw_t imu_dsv_pend;
static uint8_t imu_dsv_have;                   /* b0 accelerometer, b1 gyro slot read */

static void imu_sq_push(const imu_raw_t* r) {
    k_spinlock_key_t k = k_spin_lock(&imu_sq_lock);
    if (imu_sq_count == CONFIG_MICROCS_IMU_STREAM_SAMPLES) {        /* full: drop the oldest */
        imu_sq_head = (imu_sq_head + 1) % CONFIG_MICROCS_IMU_STREAM_SAMPLES; imu_sq_count--;
        imu_sq_dropped++;
    }
    imu_sq[(imu_sq_head + imu_sq_count) % CONFIG_MICROCS_IMU_STREAM_SAMPLES] = *r;
    imu_sq_count++; imu_sq_total++;
    k_spin_unlock(&imu_sq_lock, k);
}
static int16_t le16(const uint8_t* b) { return (int16_t)((uint16_t)b[0] | (uint16_t)b[1] << 8); }
#if defined(CONFIG_I2C)
static void imu_stream_poll(struct k_work* w) {
    ARG_UNUSED(w);
    if (!imu_streaming) return;
    const struct i2c_dt_spec* bus = &imu_cand->bus;
    uint8_t buf[252];
    if (imu_is_dsv()) {
        uint8_t st[2];
        if (i2c_burst_read_dt(bus, DSV_FIFO_STATUS1, st, 2) == 0) {
            unsigned n = st[0] | (unsigned)(st[1] & 0x01) << 8;
            if (st[1] & 0x40) imu_sq_dropped++;                    /* the chip's FIFO overran */
            while (n && imu_streaming) {
                unsigned k = MIN(n, sizeof buf / 7);
                if (i2c_burst_read_dt(bus, DSV_FIFO_DATA, buf, k * 7) != 0) break;
                for (unsigned i = 0; i < k; i++) {
                    const uint8_t* e = buf + i * 7;
                    uint8_t tag = e[0] >> 3;
                    int16_t* dst = tag == DSV_TAG_XL ? imu_dsv_pend.a : tag == DSV_TAG_GY ? imu_dsv_pend.g : NULL;
                    if (!dst) continue;                            /* timestamp, config change ... */
                    for (int j = 0; j < 3; j++) dst[j] = le16(e + 1 + 2 * j);
                    imu_dsv_have |= tag == DSV_TAG_XL ? 1 : 2;
                    if (imu_dsv_have == 3) { imu_sq_push(&imu_dsv_pend); imu_dsv_have = 0; }
                }
                n -= k;
            }
        }
    } else {
        uint8_t st[4];
        if (i2c_burst_read_dt(bus, DSL_FIFO_STATUS1, st, 4) == 0) {
            unsigned words = st[0] | (unsigned)(st[1] & 0x07) << 8;
            unsigned pattern = (st[2] | (unsigned)(st[3] & 0x03) << 8) % 6;
            if (st[1] & 0x40) imu_sq_dropped++;
            /* a set is Gx Gy Gz Ax Ay Az; FIFO_PATTERN = the word read next: start on a set */
            if (pattern) {
                unsigned skip = 6 - pattern;
                if (words < skip || i2c_burst_read_dt(bus, DSL_FIFO_DATA, buf, skip * 2) != 0) goto again;
                words -= skip;
            }
            unsigned sets = words / 6;
            while (sets && imu_streaming) {
                unsigned k = MIN(sets, sizeof buf / 12);
                if (i2c_burst_read_dt(bus, DSL_FIFO_DATA, buf, k * 12) != 0) break;
                for (unsigned i = 0; i < k; i++) {
                    imu_raw_t r;
                    for (int j = 0; j < 3; j++) { r.g[j] = le16(buf + i * 12 + 2 * j); r.a[j] = le16(buf + i * 12 + 6 + 2 * j); }
                    imu_sq_push(&r);
                }
                sets -= k;
            }
        }
    }
    imu_sq_last_us = k_ticks_to_us_floor64(k_uptime_ticks());
again:
    if (imu_streaming) k_work_reschedule_for_queue(&imu_q, &imu_stream_work, K_MSEC(MCS_ZEPHYR_IMU_STREAM_POLL_MS));
}
#endif
static void imu_stream_poll_entry(struct k_work* w) {
#if defined(CONFIG_I2C)
    imu_stream_poll(w);
#else
    ARG_UNUSED(w);
#endif
}
static void imu_fifo_off(void) {
    if (imu_is_dsv()) {
        (void)imu_reg_update(imu_cand, DSV_FIFO_CTRL4, 0x07, 0);
        (void)imu_reg_update(imu_cand, DSV_FIFO_CTRL3, 0xFF, 0);
    } else {
        (void)imu_reg_update(imu_cand, DSL_FIFO_CTRL5, 0x7F, 0);
        (void)imu_reg_update(imu_cand, DSL_FIFO_CTRL3, 0x3F, 0);
    }
}
/* FIFO off, the chip back to the rates the script had */
static void imu_stream_stop(void) {
    if (!imu_streaming) return;
    imu_streaming = false;
    if (imu_q_started) k_work_cancel_delayable(&imu_stream_work);
    imu_fifo_off();
    if (imu_set_rate(SENSOR_CHAN_ACCEL_XYZ, imu_accel_on ? imu_stream_saved_a : 0) == 0) imu_accel_hz = imu_stream_saved_a;
    if (imu_set_rate(SENSOR_CHAN_GYRO_XYZ, imu_gyro_on ? imu_stream_saved_g : 0) == 0) imu_gyro_hz = imu_stream_saved_g;
    imu_changed(true);
}
static double imu_dsl_xl_mg(uint8_t ctrl1) {            /* FS_XL: 2, 16, 4, 8 g */
    static const double mg[] = { 0.061, 0.488, 0.122, 0.244 };
    return mg[(ctrl1 >> 2) & 3];
}
static double imu_dsl_g_mdps(uint8_t ctrl2) {           /* FS_125, else FS_G: 250, 500, 1000, 2000 dps */
    static const double md[] = { 8.75, 17.5, 35.0, 70.0 };
    return (ctrl2 & 0x02) ? 4.375 : md[(ctrl2 >> 2) & 3];
}
static double imu_dsv_xl_mg(uint8_t ctrl8) {
    static const double mg[] = { 0.061, 0.122, 0.244, 0.488 };
    return mg[ctrl8 & 3];
}
static double imu_dsv_g_mdps(uint8_t ctrl6) {           /* 125, 250, 500, 1000, 2000, (12) 4000 dps */
    uint8_t v = ctrl6 & 0x0F;
    static const double md[] = { 4.375, 8.75, 17.5, 35.0, 70.0 };
    return v == 12 ? 140.0 : md[MIN(v, 4)];
}
/* start the FIFO stream at the first rate >= hz the chip has; returns 0 or -errno */
static int imu_stream_start(int hz) {
#if defined(CONFIG_I2C)
    /* rate x10 per ODR code (index = code): LSM6DSL 12.5 .. 1666 Hz, LSM6DSV16X 7.5 .. 1920 Hz */
    static const uint16_t dsl[] = { 0, 125, 260, 520, 1040, 2080, 4160, 8330, 16660 };
    static const uint16_t dsv[] = { 0, 0, 75, 150, 300, 600, 1200, 2400, 4800, 9600, 19200 };
    bool v = imu_is_dsv();
    const uint16_t* t = v ? dsv : dsl;
    size_t nt = v ? ARRAY_SIZE(dsv) : ARRAY_SIZE(dsl);
    size_t code = nt - 1;
    for (size_t i = 1; i < nt; i++) if (t[i] && t[i] >= (uint32_t)hz * 10u) { code = i; break; }
    uint8_t c1, c2;
    imu_stream_saved_a = imu_accel_hz; imu_stream_saved_g = imu_gyro_hz;
    int rc;
    if (v) {
        rc = imu_reg_update(imu_cand, DSV_FIFO_CTRL4, 0x07, 0);              /* bypass: empty it */
        if (!rc) rc = imu_reg_update(imu_cand, DSV_CTRL1, 0x0F, (uint8_t)code);
        if (!rc) rc = imu_reg_update(imu_cand, DSV_CTRL2, 0x0F, (uint8_t)code);
        if (!rc) rc = imu_reg_update(imu_cand, DSV_FIFO_CTRL2, 0xFF, 0);     /* no compression */
        if (!rc) rc = imu_reg_update(imu_cand, DSV_FIFO_CTRL3, 0xFF, (uint8_t)(code << 4 | code));
        if (!rc) rc = imu_reg_update(imu_cand, DSV_FIFO_CTRL4, 0xFF, 6);     /* continuous */
        if (!rc) rc = imu_reg(imu_cand, DSV_CTRL8, &c1);
        if (!rc) rc = imu_reg(imu_cand, DSV_CTRL6, &c2);
        if (rc) return rc;
        imu_sq_ascale = imu_dsv_xl_mg(c1) * SENSOR_G / 1e9;   /* SENSOR_G: micro m/s^2 per g */
        imu_sq_gscale = imu_dsv_g_mdps(c2) * SENSOR_PI / 180e9;
    } else {
        rc = imu_reg_update(imu_cand, DSL_FIFO_CTRL5, 0x7F, 0);
        if (!rc) rc = imu_reg_update(imu_cand, DSL_CTRL1_XL, 0xF0, (uint8_t)(code << 4));
        if (!rc) rc = imu_reg_update(imu_cand, DSL_CTRL2_G, 0xF0, (uint8_t)(code << 4));
        if (!rc) rc = imu_reg_update(imu_cand, DSL_FIFO_CTRL2, 0xFF, 0);
        if (!rc) rc = imu_reg_update(imu_cand, DSL_FIFO_CTRL4, 0xFF, 0);
        if (!rc) rc = imu_reg_update(imu_cand, DSL_FIFO_CTRL3, 0x3F, (1 << 3) | 1);
        if (!rc) rc = imu_reg_update(imu_cand, DSL_FIFO_CTRL5, 0x7F, (uint8_t)(code << 3 | 6));
        if (!rc) rc = imu_reg(imu_cand, DSL_CTRL1_XL, &c1);
        if (!rc) rc = imu_reg(imu_cand, DSL_CTRL2_G, &c2);
        if (rc) return rc;
        imu_sq_ascale = imu_dsl_xl_mg(c1) * SENSOR_G / 1e9;
        imu_sq_gscale = imu_dsl_g_mdps(c2) * SENSOR_PI / 180e9;
    }
    imu_stream_x10 = t[code];
    imu_accel_on = imu_gyro_on = true;
    imu_accel_hz = imu_gyro_hz = MAX(1, t[code] / 10);
    k_spinlock_key_t k = k_spin_lock(&imu_sq_lock);
    imu_sq_head = imu_sq_count = imu_sq_total = imu_sq_dropped = 0;
    k_spin_unlock(&imu_sq_lock, k);
    imu_dsv_have = 0;
    imu_sq_last_us = k_ticks_to_us_floor64(k_uptime_ticks());
    imu_sq_read_newest_ms = 0;
    imu_streaming = true;
    k_work_reschedule_for_queue(&imu_q, &imu_stream_work, K_MSEC(MCS_ZEPHYR_IMU_STREAM_POLL_MS));
    return 0;
#else
    ARG_UNUSED(hz);
    return -ENOTSUP;
#endif
}

/* the sensors this reading needs must be running */
#define NEED_ACCEL 1
#define NEED_GYRO 2
static int imu_fetch_need(mcs_vm_t* vm, const char* what, int need) {
    if (!imu_defaults_done && !imu_user_off) imu_defaults();   /* CONFIG_MICROCS_IMU_AUTOSTART=n */
    if (((need & NEED_ACCEL) && !imu_accel_on) || ((need & NEED_GYRO) && !imu_gyro_on) ||
        (!need && !imu_accel_on && !imu_gyro_on)) {
        mcs_raise(vm, "InvalidOperationException", "Imu.%s: the %s is off (Imu.Wake() or Imu.SetPower)", what,
                  (need & NEED_ACCEL) && !imu_accel_on ? "accelerometer" : (need & NEED_GYRO) ? "gyroscope" : "IMU");
        return -EPERM;
    }
    imu_wait_fresh();
    int rc = sensor_sample_fetch(imu_dev);
    if (rc == -ENOTSUP) { mcs_raise(vm, "NotSupportedException", "Imu.%s: not supported", what); return rc; }
    if (rc < 0) { mcs_raise(vm, "IOException", "Imu.%s: fetch failed (%d)", what, rc); return rc; }
    return 0;
}
#define imu_fetch(vm, what) imu_fetch_need(vm, what, 0)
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
    if (imu_fetch_need(vm, "Accel", NEED_ACCEL) < 0) return mcs_null();
    return axis_array(vm, "Accel", SENSOR_CHAN_ACCEL_XYZ);
}
NATIVE(imu_gyro) {    /* double[3]: gx, gy, gz in rad/s */
    if (imu_fetch_need(vm, "Gyro", NEED_GYRO) < 0) return mcs_null();
    return axis_array(vm, "Gyro", SENSOR_CHAN_GYRO_XYZ);
}
NATIVE(imu_read) {    /* double[6]: ax, ay, az, gx, gy, gz - one fetch for both */
    if (imu_fetch_need(vm, "Read", NEED_ACCEL | NEED_GYRO) < 0) return mcs_null();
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
    if (attr == SENSOR_ATTR_FULL_SCALE && chan == SENSOR_CHAN_ACCEL_XYZ) g_to_value(value, &v);   /* g */
    else if (attr == SENSOR_ATTR_FULL_SCALE && chan == SENSOR_CHAN_GYRO_XYZ) dps_to_value(value, &v);  /* dps */
    else sensor_value_from_double(&v, value);                                                     /* Hz */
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
    imu_defaults();     /* the arguments <= 0 keep these */
    if (imu_tap_mode && accel_rate > 0 && accel_rate < imu_tap_odr()) {
        mcs_raise(vm, "ArgumentException", "Imu.Configure: tap detection needs the accelerometer at >= %d Hz (Imu.Tap(0) first)", imu_tap_odr());
        return mcs_null();
    }
    if (imu_streaming && (accel_range > 0 || accel_rate > 0 || gyro_range > 0 || gyro_rate > 0)) {
        mcs_raise(vm, "InvalidOperationException", "Imu.Configure: a sample stream is running (Imu.StopStream() first)");
        return mcs_null();
    }
    bool changed = false, gyro = false;
    /* stop at the first rejected value, but let whatever was already applied settle */
    if (accel_range > 0 && !mcs_has_exception(vm)) {
        imu_set_attr(vm, "accelRangeG", SENSOR_CHAN_ACCEL_XYZ, SENSOR_ATTR_FULL_SCALE, accel_range);
        if (!mcs_has_exception(vm)) {
            changed = true;
            imu_accel_range_g = (int)(accel_range + 0.5);
            if (imu_tap_mode) (void)imu_tap_regs(true);     /* the threshold scales with the range */
        }
    }
    if (accel_rate > 0 && !mcs_has_exception(vm)) {
        imu_set_attr(vm, "accelRateHz", SENSOR_CHAN_ACCEL_XYZ, SENSOR_ATTR_SAMPLING_FREQUENCY, accel_rate);
        if (!mcs_has_exception(vm)) { changed = true; imu_accel_hz = (int)accel_rate; imu_accel_on = true; imu_tap_saved_hz = 0; }
    }
    if (gyro_range > 0 && !mcs_has_exception(vm)) {
        imu_set_attr(vm, "gyroRangeDps", SENSOR_CHAN_GYRO_XYZ, SENSOR_ATTR_FULL_SCALE, gyro_range);
        if (!mcs_has_exception(vm)) changed = gyro = true;
    }
    if (gyro_rate > 0 && !mcs_has_exception(vm)) {
        imu_set_attr(vm, "gyroRateHz", SENSOR_CHAN_GYRO_XYZ, SENSOR_ATTR_SAMPLING_FREQUENCY, gyro_rate);
        if (!mcs_has_exception(vm)) { changed = gyro = true; imu_gyro_hz = (int)gyro_rate; imu_gyro_on = true; }
    }
    if (changed) imu_changed(gyro);  /* returns now; the next reading waits for a fresh sample */
return mcs_null();
}

NATIVE(imu_name) {    /* the devicetree node of the chip that answered, e.g. "lsm6ds3tr-c@6a" */
    return mcs_string(vm, imu_dev->name);
}

/* ------------------------------------------------------------ power */
/* switch each sensor on (last rate) or off (power-down, settings kept) */
static int imu_power(bool accel, bool gyro) {
    int rc = 0;
    if (!accel || !gyro) imu_stream_stop();             /* the stream needs both */
    if (!accel) imu_tap_off();                          /* taps need the accelerometer */
    if (accel != imu_accel_on) {
        rc = imu_set_rate(SENSOR_CHAN_ACCEL_XYZ, accel ? imu_accel_hz : 0);
        if (!rc) { imu_accel_on = accel; if (accel) imu_changed(false); }
    }
    if (!rc && gyro != imu_gyro_on) {
        rc = imu_set_rate(SENSOR_CHAN_GYRO_XYZ, gyro ? imu_gyro_hz : 0);
        if (!rc) { imu_gyro_on = gyro; if (gyro) imu_changed(true); }
    }
    return rc;
}
static mcs_value_t imu_power_rc(mcs_vm_t* vm, const char* what, int rc) {
    if (rc) mcs_raise(vm, "IOException", "Imu.%s: failed (%d)", what, rc);
    return mcs_null();
}
NATIVE(imu_sleep) {   /* both sensors powered down (a few uA); tap detection off */
    if (!imu_defaults_done) { imu_user_off = true; return mcs_null(); }   /* never started */
    return imu_power_rc(vm, "Sleep", imu_power(false, false));
}
NATIVE(imu_wake) {    /* both back to their last range / rate */
    imu_user_off = false;
    if (!imu_defaults_done) { imu_defaults(); return mcs_null(); }
    return imu_power_rc(vm, "Wake", imu_power(true, true));
}
NATIVE(imu_set_power) {   /* SetPower(accel, gyro) */
    if (argc < 2) { mcs_raise(vm, "ArgumentException", "Imu.SetPower: expected 2 arguments"); return mcs_null(); }
    bool a = mcs_to_bool(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    bool g = mcs_to_bool(vm, argv[1]); if (mcs_has_exception(vm)) return mcs_null();
    if (!imu_defaults_done) {
        if (!a && !g) { imu_user_off = true; return mcs_null(); }
        imu_user_off = false;
        imu_defaults();
    }
    return imu_power_rc(vm, "SetPower", imu_power(a, g));
}
NATIVE(imu_accel_on_get) { return mcs_bool(imu_accel_on); }
NATIVE(imu_gyro_on_get) { return mcs_bool(imu_gyro_on); }

/* ------------------------------------------------------------ taps */
NATIVE(imu_tap) {     /* Tap(mode[, thresholdG[, windowMs]]) */
    if (argc < 1 || argc > 3) { mcs_raise(vm, "ArgumentException", "Imu.Tap: expected 1 to 3 arguments"); return mcs_null(); }
    int mode = (int)mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    double ths = argc > 1 ? (double)mcs_to_float(vm, argv[1]) : 0.75;
    if (mcs_has_exception(vm)) return mcs_null();
    int window = argc > 2 ? (int)mcs_to_int(vm, argv[2]) : 500;
    if (mcs_has_exception(vm)) return mcs_null();
    if (mode == 0) { imu_tap_off(); return mcs_null(); }
    if (!imu_tap_capable()) {
        mcs_raise(vm, "NotSupportedException", "Imu.Tap: tap detection needs an LSM6DS3TR-C / LSM6DSL / LSM6DSV16X on I2C (this IMU: %s)", imu_dev->name);
        return mcs_null();
    }
    if (imu_streaming) {
        mcs_raise(vm, "InvalidOperationException", "Imu.Tap: a sample stream is running (Imu.StopStream() first)");
        return mcs_null();
    }
    if (mode < 0 || mode > (TAP_SINGLE | TAP_DOUBLE)) { mcs_raise(vm, "ArgumentOutOfRangeException", "Imu.Tap: mode is Imu.TapSingle | Imu.TapDouble, or 0"); return mcs_null(); }
    if (!(ths >= 0.05 && ths <= 16.0)) { mcs_raise(vm, "ArgumentOutOfRangeException", "Imu.Tap: thresholdG 0.05 .. 16"); return mcs_null(); }
    if (window < 100 || window > 2000) { mcs_raise(vm, "ArgumentOutOfRangeException", "Imu.Tap: windowMs 100 .. 2000"); return mcs_null(); }
    imu_user_off = false;
    imu_defaults();
    int rc = 0;
    if (!imu_accel_on) rc = imu_power(true, imu_gyro_on);
    if (!rc && imu_accel_hz < imu_tap_odr()) {
        rc = imu_set_rate(SENSOR_CHAN_ACCEL_XYZ, imu_tap_odr());
        if (!rc) {
            if (!imu_tap_saved_hz) imu_tap_saved_hz = imu_accel_hz;
            imu_accel_hz = imu_tap_odr();
            imu_changed(false);
        }
    }
    imu_tap_threshold_mg = (int)(ths * 1000 + 0.5);
    imu_tap_window_ms = window;
    if (!rc) rc = imu_tap_regs(true);
    if (rc) { mcs_raise(vm, "IOException", "Imu.Tap: failed (%d)", rc); return mcs_null(); }
    k_spinlock_key_t k = k_spin_lock(&imu_tap_lock);
    imu_tap_count = 0; imu_tap_head = 0;
    k_spin_unlock(&imu_tap_lock, k);
    imu_tap_first_valid = false;
    imu_tap_last_hw_ms = 0;
    imu_tap_irq_ms = 0;
    imu_tap_mode = mode;
    imu_int1_arm(true);
    imu_tap_kick(K_MSEC(MCS_ZEPHYR_IMU_TAP_POLL_MS));
    return mcs_null();
}
NATIVE(imu_read_tap) {   /* oldest queued tap: 0 none, TapSingle, TapDouble */
    uint8_t type = 0, dir = 0;
    k_spinlock_key_t k = k_spin_lock(&imu_tap_lock);
    if (imu_tap_count) {
        type = imu_tap_q[imu_tap_head].type; dir = imu_tap_q[imu_tap_head].dir;
        imu_tap_head = (imu_tap_head + 1) % MCS_ZEPHYR_IMU_TAP_QUEUE; imu_tap_count--;
    }
    k_spin_unlock(&imu_tap_lock, k);
    if (type) imu_tap_last_dir = dir;
    return mcs_int(type);
}
NATIVE(imu_tap_direction) {   /* "+X" .. "-Z" (the axis the chip saw the tap on), "" before any */
    uint8_t d = imu_tap_last_dir;
    char axis = d & TAP_SRC_X ? 'X' : d & TAP_SRC_Y ? 'Y' : d & TAP_SRC_Z ? 'Z' : 0;
    if (!axis) return mcs_string(vm, "");
    char buf[3] = { d & TAP_SRC_SIGN ? '-' : '+', axis, 0 };
    return mcs_string(vm, buf);
}
NATIVE(imu_tap_pin) { return mcs_int(imu_cand ? imu_cand->int1_pin : -1); }
/* OnTap((type, dir) => ...): type Imu.TapSingle / Imu.TapDouble, dir +-1 X, +-2 Y, +-3 Z (the
 * sign is the direction; Imu.DirectionName(dir) = "+X" ...). Runs on the script's thread at its
 * next wait (Thread.Sleep, Hal.Run ...), like GPIO interrupt callbacks; null removes it. */
NATIVE(imu_on_tap) {
    if (argc != 1) { mcs_raise(vm, "ArgumentException", "Imu.OnTap: expected 1 argument (callback or null)"); return mcs_null(); }
    return mcs_hal_on_user_event(vm, MCS_ZEPHYR_IMU_TAP_EVENT, argv[0]);
}
NATIVE(imu_direction_name) {
    if (argc != 1) { mcs_raise(vm, "ArgumentException", "Imu.DirectionName: expected 1 argument"); return mcs_null(); }
    mcs_int_t d = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    if (d < -3 || d > 3 || d == 0) return mcs_string(vm, "");
    char buf[3] = { d < 0 ? '-' : '+', (char)("XYZ"[(d < 0 ? -d : d) - 1]), 0 };
    return mcs_string(vm, buf);
}
NATIVE(imu_tap_event) { return mcs_int(MCS_ZEPHYR_IMU_TAP_EVENT); }
NATIVE(imu_tap_single) { return mcs_int(TAP_SINGLE); }
NATIVE(imu_tap_double) { return mcs_int(TAP_DOUBLE); }

/* ------------------------------------------------------------ sample stream natives */
NATIVE(imu_start_stream) {   /* StartStream(rateHz): returns the rate the chip runs at */
    if (argc != 1) { mcs_raise(vm, "ArgumentException", "Imu.StartStream: expected 1 argument (rateHz)"); return mcs_null(); }
    mcs_int_t hz = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    if (hz < 1 || hz > 2000) { mcs_raise(vm, "ArgumentOutOfRangeException", "Imu.StartStream: rateHz 1 .. 2000"); return mcs_null(); }
    if (!imu_tap_capable()) {
        mcs_raise(vm, "NotSupportedException", "Imu.StartStream: needs an LSM6DS3TR-C / LSM6DSL / LSM6DSV16X on I2C (this IMU: %s)", imu_dev->name);
        return mcs_null();
    }
    if (imu_tap_mode) { mcs_raise(vm, "InvalidOperationException", "Imu.StartStream: tap detection is on (Imu.Tap(0) first)"); return mcs_null(); }
    imu_user_off = false;
    imu_defaults();
    imu_stream_stop();
    int rc = imu_stream_start((int)hz);
    if (rc == -ENOTSUP) { mcs_raise(vm, "NotSupportedException", "Imu.StartStream: not supported"); return mcs_null(); }
    if (rc) { mcs_raise(vm, "IOException", "Imu.StartStream: failed (%d)", rc); return mcs_null(); }
    return mcs_float((mcs_float_t)(imu_stream_x10 / 10.0));
}
NATIVE(imu_stop_stream) { imu_stream_stop(); return mcs_null(); }
NATIVE(imu_streaming_get) { return mcs_bool(imu_streaming); }
NATIVE(imu_stream_rate) { return mcs_float((mcs_float_t)(imu_streaming ? imu_stream_x10 / 10.0 : 0.0)); }
NATIVE(imu_stream_available) {
    k_spinlock_key_t k = k_spin_lock(&imu_sq_lock);
    uint32_t n = imu_sq_count;
    k_spin_unlock(&imu_sq_lock, k);
    return mcs_int((mcs_int_t)n);
}
NATIVE(imu_stream_dropped) { return mcs_int((mcs_int_t)imu_sq_dropped); }
NATIVE(imu_stream_time) { return mcs_float((mcs_float_t)imu_sq_read_newest_ms); }
/* ReadSamples([max]) -> double[6 * n], oldest first: ax ay az (m/s^2) gx gy gz (rad/s) per sample;
 * empty when nothing new arrived. Imu.StreamTime = uptime (ms) of the last sample returned; the
 * one before it is 1000 / Imu.StreamRate ms older, and so on. */
NATIVE(imu_read_samples) {
    mcs_int_t max = argc > 0 ? mcs_to_int(vm, argv[0]) : MCS_ZEPHYR_IMU_STREAM_READ_MAX;
    if (mcs_has_exception(vm)) return mcs_null();
    if (max < 1 || max > MCS_ZEPHYR_IMU_STREAM_READ_MAX) {
        mcs_raise(vm, "ArgumentOutOfRangeException", "Imu.ReadSamples: max 1 .. %d", MCS_ZEPHYR_IMU_STREAM_READ_MAX);
        return mcs_null();
    }
    imu_raw_t tmp[MCS_ZEPHYR_IMU_STREAM_READ_MAX];
    k_spinlock_key_t k = k_spin_lock(&imu_sq_lock);
    if (!imu_streaming && !imu_sq_count) {
        k_spin_unlock(&imu_sq_lock, k);
        mcs_raise(vm, "InvalidOperationException", "Imu.ReadSamples: no sample stream (Imu.StartStream)");
        return mcs_null();
    }
    uint32_t n = MIN((uint32_t)max, imu_sq_count);
    for (uint32_t i = 0; i < n; i++) tmp[i] = imu_sq[(imu_sq_head + i) % CONFIG_MICROCS_IMU_STREAM_SAMPLES];
    imu_sq_head = (imu_sq_head + n) % CONFIG_MICROCS_IMU_STREAM_SAMPLES;
    imu_sq_count -= n;
    uint32_t newer = imu_sq_count;                 /* samples still queued after the last one returned */
    int64_t last_us = imu_sq_last_us;
    k_spin_unlock(&imu_sq_lock, k);
    if (n && imu_stream_x10) imu_sq_read_newest_ms = (double)last_us / 1000.0 - (double)newer * 10000.0 / imu_stream_x10;
    mcs_value_t out = mcs_new_array(vm, 6 * n);
    for (uint32_t i = 0; i < n; i++)
        for (int j = 0; j < 3; j++) {
            mcs_set_index(out, 6 * i + (uint32_t)j, mcs_float((mcs_float_t)(tmp[i].a[j] * imu_sq_ascale)));
            mcs_set_index(out, 6 * i + 3 + (uint32_t)j, mcs_float((mcs_float_t)(tmp[i].g[j] * imu_sq_gscale)));
        }
    return out;
}

/* Power.DeepSleep / Power.Shutdown: power the chip down - but with tap detection on before a
 * DeepSleep, keep the accelerometer and the tap engine (INT1 wakes the board) and switch only
 * the gyro off. The script-visible state is kept, so `enter = false` (System OFF refused) puts
 * the hardware back. */
static void imu_sleep_hook(bool enter, int mode) {
    if (!imu_dev) return;
    bool keep_tap = imu_tap_mode && mode == MCS_POWER_DEEP;
    if (enter) {
        imu_stream_stop();
        k_work_cancel_delayable(&imu_tap_work);
        if (keep_tap) imu_int1_arm(false);            /* SENSE (Power.SetWakePin) owns the pin now */
        if (imu_gyro_on) (void)imu_set_rate(SENSOR_CHAN_GYRO_XYZ, 0);
        if (keep_tap) { uint8_t src; (void)imu_reg(imu_cand, imu_tap_src_reg(), &src); }   /* release INT1 */
        else {
            if (imu_tap_mode) (void)imu_tap_regs(false);
            if (imu_accel_on) (void)imu_set_rate(SENSOR_CHAN_ACCEL_XYZ, 0);
        }
    } else {
        if (imu_accel_on && !keep_tap) (void)imu_set_rate(SENSOR_CHAN_ACCEL_XYZ, imu_accel_hz);
        if (imu_gyro_on) (void)imu_set_rate(SENSOR_CHAN_GYRO_XYZ, imu_gyro_hz);
        if (imu_tap_mode && !keep_tap) (void)imu_tap_regs(true);
        if (imu_tap_mode) { imu_int1_arm(true); imu_tap_kick(K_MSEC(MCS_ZEPHYR_IMU_TAP_POLL_MS)); }
        imu_changed(imu_gyro_on);
    }
}

static const mcs_reg_t imu_fns[] = {
    MCS_FN("Accel", imu_accel, 0), MCS_FN("Gyro", imu_gyro, 0), MCS_FN("Read", imu_read, 0),
    MCS_GET("Temperature", imu_temperature), MCS_FN("Configure", imu_configure, 4),
    MCS_GET("Name", imu_name),
    MCS_FN("Sleep", imu_sleep, 0), MCS_FN("Wake", imu_wake, 0), MCS_FN("SetPower", imu_set_power, 2),
    MCS_GET("AccelOn", imu_accel_on_get), MCS_GET("GyroOn", imu_gyro_on_get),
    MCS_FN("Tap", imu_tap, -1), MCS_FN("ReadTap", imu_read_tap, 0), MCS_GET("TapDirection", imu_tap_direction),
    MCS_GET("TapPin", imu_tap_pin), MCS_GET("TapSingle", imu_tap_single), MCS_GET("TapDouble", imu_tap_double),
    MCS_FN("OnTap", imu_on_tap, 1), MCS_FN("DirectionName", imu_direction_name, 1), MCS_GET("TapEvent", imu_tap_event),
    MCS_FN("StartStream", imu_start_stream, 1), MCS_FN("StopStream", imu_stop_stream, 0),
    MCS_GET("Streaming", imu_streaming_get), MCS_GET("StreamRate", imu_stream_rate),
    MCS_FN("ReadSamples", imu_read_samples, -1), MCS_GET("StreamAvailable", imu_stream_available),
    MCS_GET("StreamDropped", imu_stream_dropped), MCS_GET("StreamTime", imu_stream_time),
    MCS_REG_END
};

static void imu_driver_open(mcs_vm_t* vm, const mcs_driver_t* drv) {
    (void)drv;
    mcs_register_module(vm, "Imu", imu_fns);
}
static const mcs_driver_t imu_driver = { "imu", "Imu", imu_driver_open, NULL, NULL };

static bool imu_try_init(const imu_cand_t* c) {
    /* zephyr,deferred-init nodes start here, after the rail; -EALREADY = done at boot */
    if (!device_is_ready(c->dev)) (void)device_init(c->dev);
    if (!device_is_ready(c->dev)) return false;
    imu_cand = c; imu_dev = c->dev;
    return true;
}

void mcs_zephyr_imu_register(void) {
    bool polled = false;
    int64_t powered_at = 0;                       /* when this switched the rail on, 0 = it was on */
#if defined(CONFIG_I2C)
    for (size_t i = 0; i < ARRAY_SIZE(imu_candidates); i++) polled |= imu_candidates[i].on_i2c;
#endif
#if defined(CONFIG_REGULATOR) && DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(mcs_imu_power))
    /* reference counted: the microphone may share the rail (XIAO nRF54LM20A: LDO1) */
    const struct device* rail = DEVICE_DT_GET(DT_ALIAS(mcs_imu_power));
    static bool rail_on;
    if (!rail_on && device_is_ready(rail) && regulator_enable(rail) == 0) {
        rail_on = true;
        powered_at = k_uptime_get();
        if (!polled) k_msleep(MCS_ZEPHYR_IMU_POWER_MS);
    }
#endif
    /* Poll WHO_AM_I until the chip answers (~10-15 ms after power-up instead of a fixed wait),
     * then initialize only the candidate it names: the other part is never probed. */
    if (polled) {
        int64_t deadline = k_uptime_get() + MCS_ZEPHYR_IMU_BOOT_MS;
        do {
            uint8_t id;
            for (size_t i = 0; i < ARRAY_SIZE(imu_candidates) && !imu_dev; i++) {
                const imu_cand_t* c = &imu_candidates[i];
                if (imu_reg(c, IMU_REG_WHOAMI, &id) != 0) continue;
                /* answering: wait out the rest of its boot before the driver configures it */
                int64_t left = powered_at ? powered_at + MCS_ZEPHYR_IMU_BOOT_MIN_MS - k_uptime_get() : 0;
                if (left > 0) k_msleep((int32_t)left);
                for (size_t j = 0; j < ARRAY_SIZE(imu_candidates) && !imu_dev; j++)
                    if (imu_candidates[j].whoami == id) (void)imu_try_init(&imu_candidates[j]);
                if (!imu_dev) break;              /* answered, but not a known ID: try each below */
            }
            if (imu_dev) break;
            k_msleep(1);
        } while (k_uptime_get() < deadline);
    }
    for (size_t i = 0; i < ARRAY_SIZE(imu_candidates) && !imu_dev; i++) (void)imu_try_init(&imu_candidates[i]);
    if (!imu_dev) return;
    imu_q_start();
    k_work_init_delayable(&imu_tap_work, imu_tap_service);
    k_work_init_delayable(&imu_stream_work, imu_stream_poll_entry);
    /* a tap that woke the board from DeepSleep left the tap engine armed and INT1 latched (and
     * the chip kept its FIFO mode through System OFF) */
    if (imu_tap_capable()) { (void)imu_tap_regs(false); imu_fifo_off(); }
#if defined(CONFIG_MICROCS_IMU_AUTOSTART)
    imu_defaults();                               /* settles while the firmware boots */
#else
    /* off until the first Imu call (after a DeepSleep wake the chip may still be running) */
    (void)imu_set_rate(SENSOR_CHAN_ACCEL_XYZ, 0);
    (void)imu_set_rate(SENSOR_CHAN_GYRO_XYZ, 0);
#endif
    (void)mcs_zephyr_on_sleep(imu_sleep_hook);
    mcs_driver_register_default(&imu_driver);
}

#else /* no `imu0` / `mcs-imu1` alias */

void mcs_zephyr_imu_register(void) {}

#endif
