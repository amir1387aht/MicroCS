/* MicroCS port for Zephyr RTOS - portable driver APIs only. See mcs_port_zephyr.h. */
#include "mcs_port_zephyr.h"
#include "mcs_driver.h"
#ifdef MCS_Z_NPM1300_CHARGER
#include "mcs_port_zephyr_npm1300.h"
#endif
#ifdef MCS_Z_IMU
#include "mcs_port_zephyr_imu.h"
#endif
#ifdef MCS_Z_RADIO
#include "mcs_port_zephyr_radio.h"
#endif
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/version.h>
#if defined(CONFIG_POWEROFF)
#include <zephyr/sys/poweroff.h>
#endif
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/util.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/uart.h>
#if defined(CONFIG_I2C)
#include <zephyr/drivers/i2c.h>
#endif
#if defined(CONFIG_SPI)
#include <zephyr/drivers/spi.h>
#endif
#if defined(CONFIG_ADC)
#include <zephyr/drivers/adc.h>
#endif
#if defined(CONFIG_PWM)
#include <zephyr/drivers/pwm.h>
#endif
#if defined(CONFIG_DAC)
#include <zephyr/drivers/dac.h>
#endif
#if defined(CONFIG_CAN)
#include <zephyr/drivers/can.h>
#endif
#if defined(CONFIG_WATCHDOG)
#include <zephyr/drivers/watchdog.h>
#endif
#if defined(CONFIG_HWINFO)
#include <zephyr/drivers/hwinfo.h>
#endif
#if defined(CONFIG_REBOOT)
#include <zephyr/sys/reboot.h>
#endif
#if defined(CONFIG_I2S)
#include <zephyr/drivers/i2s.h>
#endif
#if defined(CONFIG_RTC)
#include <zephyr/drivers/rtc.h>
#endif
#if MCS_ENABLE_FLASH && defined(CONFIG_FLASH_MAP)
#include <zephyr/storage/flash_map.h>
#include <zephyr/drivers/flash.h>
#endif
#if defined(CONFIG_FILE_SYSTEM) && MCS_ENABLE_FS
#include <zephyr/fs/fs.h>
#include <stdio.h>
#if defined(CONFIG_FILE_SYSTEM_LITTLEFS)
#include <zephyr/fs/littlefs.h>
#include <zephyr/storage/flash_map.h>
#endif
#endif

#define DEV_OR_NULL(node) COND_CODE_1(DT_NODE_HAS_STATUS(node, okay), (DEVICE_DT_GET(node)), (NULL))
#define LBL(l) DEV_OR_NULL(DT_NODELABEL(l))
#define ALIAS_OR(a, fallback) COND_CODE_1(DT_NODE_EXISTS(DT_ALIAS(a)), (DEV_OR_NULL(DT_ALIAS(a))), (fallback))
/* node label l when it is enabled, else `next` (chains pick the first enabled instance) */
#define OK_OR(l, next) COND_CODE_1(DT_NODE_HAS_STATUS(DT_NODELABEL(l), okay), (DEVICE_DT_GET(DT_NODELABEL(l))), (next))

static mcs_zephyr_cfg_t g_cfg;

static int z_rc(int e) {
    if (e >= 0) return e;
    switch (e) {
    case -ENOTSUP: case -ENOSYS: return MCS_HAL_ENOTSUP;
    case -ETIMEDOUT: case -EAGAIN: return MCS_HAL_ETIMEOUT;
    case -EBUSY: return MCS_HAL_EBUSY;
    case -EINVAL: return MCS_HAL_EINVAL;
    case -ENODEV: case -ENXIO: return MCS_HAL_ENODEV;
    default: return MCS_HAL_ERR;
    }
}

/* ------------------------------------------------------------------ GPIO */
#if DT_NODE_EXISTS(DT_NODELABEL(gpioa))
#define LETTER_PORTS 1
static const struct device* const g_ports[] = { LBL(gpioa), LBL(gpiob), LBL(gpioc), LBL(gpiod), LBL(gpioe), LBL(gpiof),
                                                LBL(gpiog), LBL(gpioh), LBL(gpioi), LBL(gpioj), LBL(gpiok) };
#else
#define LETTER_PORTS 0
static const struct device* const g_ports[] = { LBL(gpio0), LBL(gpio1), LBL(gpio2), LBL(gpio3), LBL(gpio4), LBL(gpio5),
                                                LBL(gpio6), LBL(gpio7) };
#endif
#define NPORTS ARRAY_SIZE(g_ports)
/* pins per port from `ngpios` (nRF54L: P0 10, P1 32, P2 11, P3 13; STM32 16) - a pin past
 * the end would reach another port's registers or trip a driver assertion */
#define NPINS(l) DT_PROP_OR(DT_NODELABEL(l), ngpios, 32)
#if LETTER_PORTS
static const uint8_t g_npins[] = { NPINS(gpioa), NPINS(gpiob), NPINS(gpioc), NPINS(gpiod), NPINS(gpioe), NPINS(gpiof),
                                   NPINS(gpiog), NPINS(gpioh), NPINS(gpioi), NPINS(gpioj), NPINS(gpiok) };
#else
static const uint8_t g_npins[] = { NPINS(gpio0), NPINS(gpio1), NPINS(gpio2), NPINS(gpio3), NPINS(gpio4), NPINS(gpio5),
                                   NPINS(gpio6), NPINS(gpio7) };
#endif
static const struct device* port_of(int pin) {
    if (pin < 0 || (unsigned)(pin >> 5) >= NPORTS || (pin & 31) >= g_npins[pin >> 5]) return NULL;
    return g_ports[pin >> 5];
}
/* Board names from the standard devicetree aliases: "LED0".."LED3" (led0..led3, "LED" =
 * "LED_BUILTIN" = LED0) and "SW0".."SW3" / "BUTTON0".."BUTTON3" (sw0..sw3, "BUTTON" = SW0).
 * They name the pin only: levels stay raw (DK buttons and some LEDs are active low). */
typedef struct { const char* name; const struct device* port; uint8_t pin; } zname_t;
#define ZNAME(nm, a) COND_CODE_1(DT_NODE_HAS_PROP(DT_ALIAS(a), gpios), \
    ({ nm, DEV_OR_NULL(DT_GPIO_CTLR(DT_ALIAS(a), gpios)), DT_GPIO_PIN(DT_ALIAS(a), gpios) },), ())
static const zname_t g_names[] = {
    ZNAME("LED0", led0) ZNAME("LED1", led1) ZNAME("LED2", led2) ZNAME("LED3", led3)
    ZNAME("SW0", sw0) ZNAME("SW1", sw1) ZNAME("SW2", sw2) ZNAME("SW3", sw3)
    { NULL, NULL, 0 }
};
static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static bool name_eq(const char* a, const char* b) {      /* b is upper case */
    for (; *a && *b; a++, b++) if (up(*a) != *b) return false;
    return !*a && !*b;
}
static int board_name_pin(const char* s) {
    char want[4] = "SW0";
    if (name_eq(s, "LED") || name_eq(s, "LED_BUILTIN")) s = "LED0";
    else if (name_eq(s, "BUTTON") || name_eq(s, "SW")) s = "SW0";
    else if (strlen(s) == 7 && up(s[0]) == 'B' && up(s[1]) == 'U' && up(s[2]) == 'T' && up(s[3]) == 'T' &&
             up(s[4]) == 'O' && up(s[5]) == 'N') { want[2] = s[6]; s = want; }      /* BUTTONn = SWn */
    for (const zname_t* n = g_names; n->name; n++) {
        if (!name_eq(s, n->name) || !n->port) continue;
        for (unsigned p = 0; p < NPORTS; p++) if (g_ports[p] == n->port) return (int)(p * 32 + n->pin);
    }
    return -1;
}
static int z_pin_lookup(void* ctx, const char* s) {
    (void)ctx;
    int named = board_name_pin(s);
    if (named >= 0) return named;
    /* "PA5" -> port A, "P0.13" -> port 0 (32 pins per port); else generic numbers */
    if ((s[0] == 'P' || s[0] == 'p') && ((s[1] >= 'A' && s[1] <= 'K') || (s[1] >= 'a' && s[1] <= 'k')) && s[2]) {
        int port = (s[1] | 0x20) - 'a', n = 0;
        for (const char* q = s + 2; *q; q++) { if (*q < '0' || *q > '9') return -1; n = n * 10 + (*q - '0'); }
        return n < 32 ? port * 32 + n : -1;
    }
    if ((s[0] == 'P' || s[0] == 'p') && s[1] >= '0' && s[1] <= '9' && s[2] == '.') {
        int n = 0;
        for (const char* q = s + 3; *q; q++) { if (*q < '0' || *q > '9') return -1; n = n * 10 + (*q - '0'); }
        return n < 32 ? (s[1] - '0') * 32 + n : -1;
    }
    return mcs_hal_parse_pin(s);
}
static int z_gpio_mode(void* ctx, int pin, int mode) {
    (void)ctx;
    const struct device* d = port_of(pin);
    if (!d) return MCS_HAL_EINVAL;
    gpio_flags_t f;
    switch (mode) {
    case MCS_GPIO_INPUT: f = GPIO_INPUT; break;
    case MCS_GPIO_INPUT_PULLUP: f = GPIO_INPUT | GPIO_PULL_UP; break;
    case MCS_GPIO_INPUT_PULLDOWN: f = GPIO_INPUT | GPIO_PULL_DOWN; break;
    case MCS_GPIO_OUTPUT: f = GPIO_OUTPUT_LOW | GPIO_INPUT; break;   /* readable output where supported */
    case MCS_GPIO_OPEN_DRAIN: f = GPIO_OUTPUT_HIGH | GPIO_OPEN_DRAIN | GPIO_PULL_UP | GPIO_INPUT; break;
    case MCS_GPIO_ANALOG: f = GPIO_DISCONNECTED; break;
    default: return MCS_HAL_EINVAL;
    }
    int r = gpio_pin_configure(d, (gpio_pin_t)(pin & 31), f);
    if (r == -ENOTSUP && (f & GPIO_OUTPUT)) r = gpio_pin_configure(d, (gpio_pin_t)(pin & 31), f & ~GPIO_INPUT);
    return z_rc(r);
}
static int z_gpio_write(void* ctx, int pin, int v) {
    (void)ctx;
    const struct device* d = port_of(pin);
    return d ? z_rc(gpio_pin_set_raw(d, (gpio_pin_t)(pin & 31), v ? 1 : 0)) : MCS_HAL_EINVAL;
}
static int z_gpio_read(void* ctx, int pin) {
    (void)ctx;
    const struct device* d = port_of(pin);
    return d ? z_rc(gpio_pin_get_raw(d, (gpio_pin_t)(pin & 31))) : MCS_HAL_EINVAL;
}
static struct gpio_callback g_gcb[NPORTS];
static gpio_port_pins_t g_gmask[NPORTS];
static void gpio_isr(const struct device* port, struct gpio_callback* cb, gpio_port_pins_t pins) {
    int p = (int)(cb - g_gcb);
    for (int i = 0; i < 32; i++)
        if ((pins & BIT(i)) && !mcs_hal_gpio_edge(&g_cfg, p * 32 + i)) mcs_hal_post(MCS_HAL_EV_GPIO, p * 32 + i, gpio_pin_get_raw(port, (gpio_pin_t)i));
}
static int z_gpio_irq(void* ctx, int pin, int edge) {
    (void)ctx;
    const struct device* d = port_of(pin);
    if (!d) return MCS_HAL_EINVAL;
    int p = pin >> 5, n = pin & 31;
    gpio_flags_t f = edge == MCS_GPIO_EDGE_RISING ? GPIO_INT_EDGE_RISING : edge == MCS_GPIO_EDGE_FALLING ? GPIO_INT_EDGE_FALLING
                   : edge == MCS_GPIO_EDGE_BOTH ? GPIO_INT_EDGE_BOTH : GPIO_INT_DISABLE;
    gpio_port_pins_t old_mask = g_gmask[p];
    bool added = false;
    if (edge) {
        if (!old_mask) {
            gpio_init_callback(&g_gcb[p], gpio_isr, 0);
            int rc = z_rc(gpio_add_callback(d, &g_gcb[p]));
            if (rc < 0) return rc;
            added = true;
        }
        g_gmask[p] |= BIT(n);
    } else g_gmask[p] &= ~BIT(n);
    g_gcb[p].pin_mask = g_gmask[p];
    int rc = z_rc(gpio_pin_interrupt_configure(d, (gpio_pin_t)n, f));
    if (rc < 0) {
        g_gmask[p] = old_mask; g_gcb[p].pin_mask = old_mask;
        if (added) gpio_remove_callback(d, &g_gcb[p]);
    } else if (!g_gmask[p] && old_mask) gpio_remove_callback(d, &g_gcb[p]);
    return rc;
}

/* ------------------------------------------------------------------ UART */
#ifndef MCS_ZEPHYR_UART_RXBUF
#define MCS_ZEPHYR_UART_RXBUF 256
#endif
#if DT_HAS_CHOSEN(zephyr_console)
#define CONSOLE_DEV DEV_OR_NULL(DT_CHOSEN(zephyr_console))
#else
#define CONSOLE_DEV NULL
#endif
static const struct device* const g_uart[] = { ALIAS_OR(mcs_uart0, CONSOLE_DEV), ALIAS_OR(mcs_uart1, NULL),
                                               ALIAS_OR(mcs_uart2, NULL), ALIAS_OR(mcs_uart3, NULL) };
typedef struct { uint8_t buf[MCS_ZEPHYR_UART_RXBUF]; volatile uint16_t head, tail; bool on, irq; } rxring_t;
static rxring_t g_rx[ARRAY_SIZE(g_uart)];
static const struct device* uart_of(int port) { return port >= 0 && port < (int)ARRAY_SIZE(g_uart) ? g_uart[port] : NULL; }
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
static void uart_isr(const struct device* dev, void* ud) {
    rxring_t* r = (rxring_t*)ud;
    uint8_t c;
    bool was_empty = r->head == r->tail, got = false;
    /* uart_irq_update() returns int up to Zephyr 4.4 and void from 4.5: call it as a statement
     * (its result was always 1 in practice) so the same code builds on every release */
    for (;;) {
        uart_irq_update(dev);
        if (!uart_irq_rx_ready(dev)) break;
        while (uart_fifo_read(dev, &c, 1) == 1) {
            uint16_t next = (uint16_t)((r->head + 1) % MCS_ZEPHYR_UART_RXBUF);
            if (next != r->tail) { r->buf[r->head] = c; r->head = next; got = true; }
        }
    }
    /* UART.OnReceive: one event when data arrives in an empty buffer */
    if (got && was_empty)
        mcs_hal_post(MCS_HAL_EV_UART, (int)(r - g_rx), (int32_t)((r->head + MCS_ZEPHYR_UART_RXBUF - r->tail) % MCS_ZEPHYR_UART_RXBUF));
}
#endif
static int uart_start(int port) {
    const struct device* d = uart_of(port);
    if (!d || !device_is_ready(d)) return MCS_HAL_ENOTSUP;
    if (g_rx[port].on) return 0;
    g_rx[port].head = g_rx[port].tail = 0;
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
    /* drivers without interrupt support (e.g. some USB / emulated UARTs) fall back to polling */
    g_rx[port].irq = uart_irq_callback_user_data_set(d, uart_isr, &g_rx[port]) == 0;
    if (g_rx[port].irq) uart_irq_rx_enable(d);
#endif
    g_rx[port].on = true;
    return 0;
}
static int z_uart_config(void* ctx, int port, const mcs_uart_cfg_t* c) {
    (void)ctx;
    const struct device* d = uart_of(port);
    if (!d || !device_is_ready(d)) return MCS_HAL_ENOTSUP;
#ifdef CONFIG_UART_USE_RUNTIME_CONFIGURE
    struct uart_config u = {
        .baudrate = c->baud,
        .parity = c->parity == MCS_UART_PARITY_ODD ? UART_CFG_PARITY_ODD : c->parity == MCS_UART_PARITY_EVEN ? UART_CFG_PARITY_EVEN : UART_CFG_PARITY_NONE,
        .stop_bits = c->stop_bits == 2 ? UART_CFG_STOP_BITS_2 : UART_CFG_STOP_BITS_1,
        .data_bits = c->data_bits == 5 ? UART_CFG_DATA_BITS_5 : c->data_bits == 6 ? UART_CFG_DATA_BITS_6
                   : c->data_bits == 7 ? UART_CFG_DATA_BITS_7 : c->data_bits == 9 ? UART_CFG_DATA_BITS_9 : UART_CFG_DATA_BITS_8,
        .flow_ctrl = c->flow_control ? UART_CFG_FLOW_CTRL_RTS_CTS : UART_CFG_FLOW_CTRL_NONE,
    };
    int r = uart_configure(d, &u);
    if (r && r != -ENOSYS) return z_rc(r);
#else
    (void)c;      /* settings come from the devicetree (current-speed) */
#endif
    return uart_start(port);
}
static int z_uart_open(void* ctx, int port, uint32_t baud) {
    mcs_uart_cfg_t c = { baud, 8, MCS_UART_PARITY_NONE, 1, 0 };
    return z_uart_config(ctx, port, &c);
}
static int z_uart_close(void* ctx, int port) {
    (void)ctx;
    const struct device* d = uart_of(port);
    if (!d) return MCS_HAL_ENOTSUP;
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
    if (g_rx[port].irq) uart_irq_rx_disable(d);
#endif
    g_rx[port].on = g_rx[port].irq = false;
    return 0;
}
static int z_uart_write(void* ctx, int port, const uint8_t* s, size_t n) {
    (void)ctx;
    const struct device* d = uart_of(port);
    if (!d || !device_is_ready(d)) return MCS_HAL_ENOTSUP;
    for (size_t i = 0; i < n; i++) uart_poll_out(d, s[i]);
    return (int)n;
}
static int z_uart_read(void* ctx, int port, uint8_t* buf, size_t n, uint32_t timeout_ms) {
    (void)ctx;
    const struct device* d = uart_of(port);
    int r = uart_start(port);
    if (r) return r;
    int64_t until = k_uptime_get() + timeout_ms;
    size_t k = 0;
    rxring_t* q = &g_rx[port];
    while (k < n) {
        if (q->irq) {
            if (q->tail != q->head) {
                buf[k++] = q->buf[q->tail];
                q->tail = (uint16_t)((q->tail + 1) % MCS_ZEPHYR_UART_RXBUF);
                continue;
            }
        } else {
            unsigned char c;
            if (uart_poll_in(d, &c) == 0) { buf[k++] = c; continue; }
        }
        if (k || k_uptime_get() >= until) break;
        k_msleep(1);
    }
    return (int)k;
}
static int z_uart_available(void* ctx, int port) {
    (void)ctx;
    int r = uart_start(port);
    if (r) return r;
    if (!g_rx[port].irq) return 0;          /* polled driver: unknown until read */
    return (int)((g_rx[port].head + MCS_ZEPHYR_UART_RXBUF - g_rx[port].tail) % MCS_ZEPHYR_UART_RXBUF);
}

/* ------------------------------------------------------------------ I2C */
#if defined(CONFIG_I2C)
/* bus 0 falls back to the first enabled of i2c0 and the nRF54L instances (i2c20..i2c24, i2c30) */
static const struct device* const g_i2c[] = {
    ALIAS_OR(mcs_i2c0, OK_OR(i2c0, OK_OR(i2c20, OK_OR(i2c21, OK_OR(i2c22, OK_OR(i2c23, OK_OR(i2c24, OK_OR(i2c30, NULL)))))))),
    ALIAS_OR(mcs_i2c1, LBL(i2c1)) };
static const struct device* i2c_of(int bus) {
    const struct device* d = bus >= 0 && bus < (int)ARRAY_SIZE(g_i2c) ? g_i2c[bus] : NULL;
    return d && device_is_ready(d) ? d : NULL;
}
#ifdef I2C_MODE_CONTROLLER
#define MCS_I2C_MODE I2C_MODE_CONTROLLER
#else
#define MCS_I2C_MODE I2C_MODE_MASTER
#endif
static int i2c_rc(int e) { return e == -EIO ? MCS_HAL_ENODEV : z_rc(e); }
static int z_i2c_open(void* ctx, int bus, uint32_t freq) {
    (void)ctx;
    const struct device* d = i2c_of(bus);
    if (!d) return MCS_HAL_ENOTSUP;
    if (!freq) return 0;
    uint32_t sp = freq >= 1000000 ? I2C_SPEED_FAST_PLUS : freq >= 400000 ? I2C_SPEED_FAST : I2C_SPEED_STANDARD;
    int r = i2c_configure(d, MCS_I2C_MODE | I2C_SPEED_SET(sp));
    /* controllers without Fast-mode Plus (or a slower bus clock) take the next speed down */
    while ((r == -EINVAL || r == -ENOTSUP) && sp > I2C_SPEED_STANDARD) {
        sp--;
        r = i2c_configure(d, MCS_I2C_MODE | I2C_SPEED_SET(sp));
    }
    return r == -ENOSYS ? 0 : z_rc(r);
}
static int z_i2c_write(void* ctx, int bus, int addr, const uint8_t* s, size_t n) {
    (void)ctx; const struct device* d = i2c_of(bus);
    return d ? i2c_rc(i2c_write(d, s, (uint32_t)n, (uint16_t)addr)) : MCS_HAL_ENOTSUP;
}
static int z_i2c_read(void* ctx, int bus, int addr, uint8_t* buf, size_t n) {
    (void)ctx; const struct device* d = i2c_of(bus);
    return d ? i2c_rc(i2c_read(d, buf, (uint32_t)n, (uint16_t)addr)) : MCS_HAL_ENOTSUP;
}
static int z_i2c_write_read(void* ctx, int bus, int addr, const uint8_t* tx, size_t tn, uint8_t* rx, size_t rn) {
    (void)ctx; const struct device* d = i2c_of(bus);
    return d ? i2c_rc(i2c_write_read(d, (uint16_t)addr, tx, tn, rx, rn)) : MCS_HAL_ENOTSUP;
}
static int z_i2c_probe(void* ctx, int bus, int addr) {
    uint8_t b;
    return z_i2c_read(ctx, bus, addr, &b, 1);
}
#endif

/* ------------------------------------------------------------------ SPI */
#if defined(CONFIG_SPI)
/* bus 0 falls back to the first enabled of spi1 and the nRF54L instances (spi00, spi20..spi24, spi30) */
static const struct device* const g_spi[] = {
    ALIAS_OR(mcs_spi0, OK_OR(spi1, OK_OR(spi00, OK_OR(spi20, OK_OR(spi21, OK_OR(spi22, OK_OR(spi23, OK_OR(spi24, OK_OR(spi30, NULL))))))))),
    ALIAS_OR(mcs_spi1, LBL(spi2)) };
static struct spi_config g_spicfg[ARRAY_SIZE(g_spi)];
static const struct device* spi_of(int bus) {
    const struct device* d = bus >= 0 && bus < (int)ARRAY_SIZE(g_spi) ? g_spi[bus] : NULL;
    return d && device_is_ready(d) ? d : NULL;
}
static int z_spi_open(void* ctx, int bus, const mcs_spi_cfg_t* c) {
    (void)ctx;
    if (!spi_of(bus)) return MCS_HAL_ENOTSUP;
    struct spi_config* s = &g_spicfg[bus];
    memset(s, 0, sizeof *s);           /* no hardware CS: SpiDevice drives a GPIO */
    s->frequency = c->freq_hz ? c->freq_hz : 1000000;
    s->operation = (spi_operation_t)(SPI_OP_MODE_MASTER | SPI_WORD_SET(c->bits ? c->bits : 8)
                 | (c->lsb_first ? SPI_TRANSFER_LSB : SPI_TRANSFER_MSB)
                 | ((c->mode & 2) ? SPI_MODE_CPOL : 0) | ((c->mode & 1) ? SPI_MODE_CPHA : 0));
    return 0;
}
static int z_spi_transfer(void* ctx, int bus, const uint8_t* tx, uint8_t* rx, size_t n) {
    const struct device* d = spi_of(bus);
    if (!d) return MCS_HAL_ENOTSUP;
    if (!g_spicfg[bus].frequency) { mcs_spi_cfg_t c = { 1000000, 0, 8, 0, 0 }; z_spi_open(ctx, bus, &c); }
    struct spi_buf tb = { .buf = (void*)(uintptr_t)tx, .len = n }, rb = { .buf = rx, .len = n };
    struct spi_buf_set ts = { .buffers = &tb, .count = 1 }, rs = { .buffers = &rb, .count = 1 };
    return z_rc(spi_transceive(d, &g_spicfg[bus], tx ? &ts : NULL, rx ? &rs : NULL));
}
#endif

/* ------------------------------------------------------------------ ADC / PWM / DAC from the devicetree */
#define ZUSER DT_PATH(zephyr_user)
#if defined(CONFIG_ADC) && DT_NODE_HAS_PROP(ZUSER, io_channels)
#define MCS_Z_ADC 1
#define ADC_SPEC(node, prop, idx) ADC_DT_SPEC_GET_BY_IDX(node, idx),
static const struct adc_dt_spec g_adc[] = { DT_FOREACH_PROP_ELEM(ZUSER, io_channels, ADC_SPEC) };
static uint32_t g_adc_ready;
static int adc_sample(int ch, int32_t* raw) {
    if (ch < 0 || ch >= (int)ARRAY_SIZE(g_adc) || !adc_is_ready_dt(&g_adc[ch])) return MCS_HAL_ENOTSUP;
    if (!(g_adc_ready & BIT(ch))) {
        int r = adc_channel_setup_dt(&g_adc[ch]);
        if (r) return z_rc(r);
        g_adc_ready |= BIT(ch);
    }
    int32_t buf = 0;   /* big enough for 16- and 32-bit samples */
    struct adc_sequence seq = { .buffer = &buf, .buffer_size = sizeof buf };
    int r = adc_sequence_init_dt(&g_adc[ch], &seq);
    if (!r) r = adc_read_dt(&g_adc[ch], &seq);
    if (r) return z_rc(r);
    *raw = g_adc[ch].resolution > 16 ? buf : (int32_t)(*(int16_t*)&buf);
    return 0;
}
static int z_adc_read(void* ctx, int ch) {
    (void)ctx; int32_t v; int r = adc_sample(ch, &v);
    return r ? r : (int)v;
}
static int z_adc_read_mv(void* ctx, int ch) {
    (void)ctx; int32_t v; int r = adc_sample(ch, &v);
    if (r) return r;
    r = adc_raw_to_millivolts_dt(&g_adc[ch], &v);
    return r ? z_rc(r) : (int)v;
}
#endif
#if defined(CONFIG_PWM) && DT_NODE_HAS_PROP(ZUSER, pwms)
#define MCS_Z_PWM 1
#define PWM_SPEC(node, prop, idx) PWM_DT_SPEC_GET_BY_IDX(node, idx),
static const struct pwm_dt_spec g_pwm[] = { DT_FOREACH_PROP_ELEM(ZUSER, pwms, PWM_SPEC) };
static int z_pwm_set16(void* ctx, int ch, uint32_t freq, uint16_t duty) {
    (void)ctx;
    if (ch < 0 || ch >= (int)ARRAY_SIZE(g_pwm) || !pwm_is_ready_dt(&g_pwm[ch])) return MCS_HAL_ENOTSUP;
    if (!freq) return MCS_HAL_EINVAL;
    uint32_t period = (uint32_t)(1000000000ull / freq);
    uint32_t pulse = (uint32_t)((uint64_t)period * duty / 65535u);
    return z_rc(pwm_set(g_pwm[ch].dev, g_pwm[ch].channel, period, pulse, g_pwm[ch].flags));
}
static int z_pwm_set(void* ctx, int ch, uint32_t freq, uint16_t permille) {
    return z_pwm_set16(ctx, ch, freq, (uint16_t)((uint32_t)permille * 65535u / 1000u));
}
static int z_pwm_stop(void* ctx, int ch) {
    (void)ctx;
    if (ch < 0 || ch >= (int)ARRAY_SIZE(g_pwm)) return MCS_HAL_ENOTSUP;
    return z_rc(pwm_set(g_pwm[ch].dev, g_pwm[ch].channel, g_pwm[ch].period ? g_pwm[ch].period : 1000000, 0, g_pwm[ch].flags));
}
#endif
#if defined(CONFIG_DAC) && DT_NODE_EXISTS(DT_ALIAS(mcs_dac))
#define MCS_Z_DAC 1
#ifndef MCS_ZEPHYR_DAC_BITS
#define MCS_ZEPHYR_DAC_BITS 12
#endif
static uint8_t g_dac_ready;
static int z_dac_write(void* ctx, int ch, uint32_t v) {
    (void)ctx;
    const struct device* d = DEV_OR_NULL(DT_ALIAS(mcs_dac));
    if (!d || !device_is_ready(d) || ch < 0 || ch > 7) return MCS_HAL_ENOTSUP;
    if (!(g_dac_ready & BIT(ch))) {
        struct dac_channel_cfg c = { .channel_id = (uint8_t)ch, .resolution = MCS_ZEPHYR_DAC_BITS };
        int r = dac_channel_setup(d, &c);
        if (r) return z_rc(r);
        g_dac_ready |= (uint8_t)BIT(ch);
    }
    return z_rc(dac_write_value(d, (uint8_t)ch, v));
}
#endif

/* ------------------------------------------------------------------ timers (k_timer) */
#ifndef MCS_ZEPHYR_TIMERS
#define MCS_ZEPHYR_TIMERS 4
#endif
static struct k_timer g_tim[MCS_ZEPHYR_TIMERS];
static uint32_t g_tcount[MCS_ZEPHYR_TIMERS];
static bool g_tinit[MCS_ZEPHYR_TIMERS];
static void tim_expiry(struct k_timer* t) {
    int i = (int)(t - g_tim);
    mcs_hal_post(MCS_HAL_EV_TIMER, i, (int32_t)++g_tcount[i]);
}
static int z_timer_start(void* ctx, int i, uint32_t period_us, int periodic) {
    (void)ctx;
    if (i < 0 || i >= MCS_ZEPHYR_TIMERS) return MCS_HAL_ENOTSUP;
    if (!period_us) return MCS_HAL_EINVAL;
    if (!g_tinit[i]) { k_timer_init(&g_tim[i], tim_expiry, NULL); g_tinit[i] = true; }
    g_tcount[i] = 0;
    k_timer_start(&g_tim[i], K_USEC(period_us), periodic ? K_USEC(period_us) : K_NO_WAIT);
    return 0;
}
static int z_timer_stop(void* ctx, int i) {
    (void)ctx;
    if (i < 0 || i >= MCS_ZEPHYR_TIMERS) return MCS_HAL_ENOTSUP;
    if (g_tinit[i]) k_timer_stop(&g_tim[i]);
    return 0;
}

/* ------------------------------------------------------------------ CAN */
/* CAN.Open(0) = alias mcs-can0 (fallback: chosen zephyr,canbus), CAN.Open(1) = alias mcs-can1 */
#if DT_NODE_EXISTS(DT_ALIAS(mcs_can0))
#define CAN0_NODE DT_ALIAS(mcs_can0)
#elif DT_HAS_CHOSEN(zephyr_canbus)
#define CAN0_NODE DT_CHOSEN(zephyr_canbus)
#endif
#if DT_NODE_EXISTS(DT_ALIAS(mcs_can1))
#define CAN1_NODE DT_ALIAS(mcs_can1)
#endif
#if defined(CONFIG_CAN) && (defined(CAN0_NODE) || defined(CAN1_NODE))
#define MCS_Z_CAN 1
#ifdef CAN0_NODE
#define CAN0_DEV DEV_OR_NULL(CAN0_NODE)
#define CAN0_LB DT_NODE_HAS_COMPAT(CAN0_NODE, zephyr_can_loopback)
#else
#define CAN0_DEV NULL
#define CAN0_LB 0
#endif
#ifdef CAN1_NODE
#define CAN1_DEV DEV_OR_NULL(CAN1_NODE)
#define CAN1_LB DT_NODE_HAS_COMPAT(CAN1_NODE, zephyr_can_loopback)
#else
#define CAN1_DEV NULL
#define CAN1_LB 0
#endif
static const struct device* const g_can[] = { CAN0_DEV, CAN1_DEV };
static const bool g_can_lb[] = { CAN0_LB, CAN1_LB };   /* the software loopback controller only works in loopback mode */
CAN_MSGQ_DEFINE(g_can_q0, 16);
CAN_MSGQ_DEFINE(g_can_q1, 16);
static struct k_msgq* const g_can_q[] = { &g_can_q0, &g_can_q1 };
static void can_rx_cb(const struct device* dev, struct can_frame* f, void* ud) {   /* ISR context */
    (void)dev;
    int bus = (int)(intptr_t)ud;
    (void)k_msgq_put(g_can_q[bus], f, K_NO_WAIT); /* the HAL polls subscribed buses */
}
static bool g_can_on[2];
static int g_can_filter[2][2] = { { -1, -1 }, { -1, -1 } };
static const struct device* can_of(int bus) { return bus >= 0 && bus < 2 && g_can[bus] && device_is_ready(g_can[bus]) ? g_can[bus] : NULL; }
static int z_can_close(void* ctx, int bus) {
    (void)ctx;
    const struct device* d = can_of(bus);
    if (!d) return MCS_HAL_ENOTSUP;
    if (g_can_on[bus]) {
        int r = can_stop(d);
        if (r && r != -EALREADY) return z_rc(r);
        g_can_on[bus] = false;
    }
    for (int i = 0; i < 2; i++) if (g_can_filter[bus][i] >= 0) {
        can_remove_rx_filter(d, g_can_filter[bus][i]); g_can_filter[bus][i] = -1;
    }
    k_msgq_purge(g_can_q[bus]);
    return 0;
}
static int z_can_configure(void* ctx, int bus, const mcs_can_config_t* cfg) {
    const struct device* d = can_of(bus);
    if (!d) return MCS_HAL_ENOTSUP;
    if (cfg->tx != -1 || cfg->rx != -1 || cfg->opts.n) return MCS_HAL_ENOTSUP; /* devicetree owns pinctrl */
    if (!cfg->bitrate || cfg->bitrate > 1000000 || cfg->mode > MCS_CAN_LOOPBACK) return MCS_HAL_EINVAL;
    int r = z_can_close(ctx, bus);
    if (r) return r;
    can_mode_t mode = cfg->mode == MCS_CAN_LOOPBACK || g_can_lb[bus] ? CAN_MODE_LOOPBACK : cfg->mode == MCS_CAN_LISTEN_ONLY ? CAN_MODE_LISTENONLY : CAN_MODE_NORMAL;
    if ((r = can_set_bitrate(d, cfg->bitrate)) || (r = can_set_mode(d, mode))) return z_rc(r);
    struct can_filter f = { .id = 0, .mask = 0, .flags = 0 };
#ifdef CAN_FILTER_DATA
    f.flags = CAN_FILTER_DATA | CAN_FILTER_RTR;
#endif
    for (int i = 0; i < 2; i++) {
        if (i) f.flags |= CAN_FILTER_IDE;
        r = can_add_rx_filter(d, can_rx_cb, (void*)(intptr_t)bus, &f);
        if (r < 0) { z_can_close(ctx, bus); return z_rc(r); }
        g_can_filter[bus][i] = r;
    }
    r = can_start(d);
    g_can_on[bus] = r == 0 || r == -EALREADY;
    if (!g_can_on[bus]) { z_can_close(ctx, bus); return z_rc(r); }
    return 0;
}
static int z_can_open(void* ctx, int bus, uint32_t rate) {
    mcs_can_config_t cfg; mcs_can_config_init(&cfg, rate); return z_can_configure(ctx, bus, &cfg);
}
static void can_tx_cb(const struct device* dev, int error, void* ud) { (void)dev; (void)error; (void)ud; }
static int z_can_send(void* ctx, int bus, const mcs_can_frame_t* fr, uint32_t timeout_ms) {
    (void)ctx;
    const struct device* d = can_of(bus);
    if (!d || !g_can_on[bus]) return MCS_HAL_ENOTSUP;
    if (fr->len > 8 || fr->id > (fr->extended ? 0x1fffffffu : 0x7ffu)) return MCS_HAL_EINVAL;
    struct can_frame f;
    memset(&f, 0, sizeof f);
    f.id = fr->id;
    f.dlc = fr->len > 8 ? 8 : fr->len;
    f.flags = (fr->extended ? CAN_FRAME_IDE : 0) | (fr->rtr ? CAN_FRAME_RTR : 0);
    memcpy(f.data, fr->data, f.dlc);
    return z_rc(can_send(d, &f, K_MSEC(timeout_ms), can_tx_cb, NULL));
}
static int z_can_recv(void* ctx, int bus, mcs_can_frame_t* fr, uint32_t timeout_ms) {
    (void)ctx;
    if (!can_of(bus) || !g_can_on[bus]) return MCS_HAL_ENOTSUP;
    struct can_frame f;
    if (k_msgq_get(g_can_q[bus], &f, K_MSEC(timeout_ms))) return MCS_HAL_ETIMEOUT;
    if ((f.flags & CAN_FRAME_FDF) || f.dlc > 8) return MCS_HAL_ENOTSUP;
    fr->id = f.id;
    fr->extended = (f.flags & CAN_FRAME_IDE) != 0;
    fr->rtr = (f.flags & CAN_FRAME_RTR) != 0;
    fr->len = f.dlc > 8 ? 8 : f.dlc;
    memcpy(fr->data, f.data, fr->len);
    return 0;
}
#endif

/* ------------------------------------------------------------------ I2S */
/* I2S.Open(0) = alias mcs-i2s0 (fallback: node label i2s0, or the nRF54L TDM block `tdm`, which
 * implements the Zephyr I2S API), I2S.Open(1) = alias mcs-i2s1.
 * Audio moves through a memory slab of MCS_ZEPHYR_I2S_BLOCKS blocks; the stream
 * starts once the first TX block is queued (or on the first read) and drains on Close. */
#if defined(CONFIG_I2S) && (DT_NODE_EXISTS(DT_ALIAS(mcs_i2s0)) || DT_NODE_EXISTS(DT_NODELABEL(i2s0)) || \
                            DT_NODE_EXISTS(DT_NODELABEL(tdm)) || DT_NODE_EXISTS(DT_ALIAS(mcs_i2s1)))
#define MCS_Z_I2S 1
#ifndef MCS_ZEPHYR_I2S_BLOCK
#define MCS_ZEPHYR_I2S_BLOCK 1024      /* bytes per DMA block (a multiple of the frame size) */
#endif
#ifndef MCS_ZEPHYR_I2S_BLOCKS
#define MCS_ZEPHYR_I2S_BLOCKS 4
#endif
static const struct device* const g_i2s[] = { ALIAS_OR(mcs_i2s0, OK_OR(i2s0, OK_OR(tdm, NULL))), ALIAS_OR(mcs_i2s1, NULL) };
K_MEM_SLAB_DEFINE_STATIC(g_i2s_slab0, MCS_ZEPHYR_I2S_BLOCK, MCS_ZEPHYR_I2S_BLOCKS, 4);
K_MEM_SLAB_DEFINE_STATIC(g_i2s_slab1, MCS_ZEPHYR_I2S_BLOCK, MCS_ZEPHYR_I2S_BLOCKS, 4);
static struct k_mem_slab* const g_i2s_slab[] = { &g_i2s_slab0, &g_i2s_slab1 };
static struct {
    uint8_t dir;                  /* MCS_I2S_TX / RX / DUPLEX, 0 = closed */
    bool tx_on, rx_on;
    uint16_t frame;               /* bytes per frame */
    uint8_t txb[MCS_ZEPHYR_I2S_BLOCK]; size_t txn;     /* partial TX block */
    uint8_t rxb[MCS_ZEPHYR_I2S_BLOCK]; size_t rxn, rxp; /* unread part of the last RX block */
} g_i2st[2];
static int i2s_push(const struct device* d, int bus, uint32_t timeout_ms);
static const struct device* i2s_of(int bus) { return bus >= 0 && bus < 2 && g_i2s[bus] && device_is_ready(g_i2s[bus]) ? g_i2s[bus] : NULL; }
static int z_i2s_close(void* ctx, int bus) {
    (void)ctx;
    const struct device* d = i2s_of(bus);
    if (!d) return MCS_HAL_ENOTSUP;
    if (g_i2st[bus].txn) {                         /* pad and send the last partial block */
        memset(g_i2st[bus].txb + g_i2st[bus].txn, 0, MCS_ZEPHYR_I2S_BLOCK - g_i2st[bus].txn);
        g_i2st[bus].txn = MCS_ZEPHYR_I2S_BLOCK;
        i2s_push(d, bus, 1000);
    }
    if (g_i2st[bus].tx_on) i2s_trigger(d, I2S_DIR_TX, I2S_TRIGGER_DRAIN);
    if (g_i2st[bus].rx_on) i2s_trigger(d, I2S_DIR_RX, I2S_TRIGGER_STOP);
    if (g_i2st[bus].rx_on) i2s_trigger(d, I2S_DIR_RX, I2S_TRIGGER_DROP);
    g_i2st[bus].dir = 0; g_i2st[bus].tx_on = g_i2st[bus].rx_on = false;
    g_i2st[bus].txn = g_i2st[bus].rxn = g_i2st[bus].rxp = 0;
    return 0;
}
static int z_i2s_open(void* ctx, int bus, const mcs_i2s_cfg_t* c) {
    const struct device* d = i2s_of(bus);
    if (!d) return MCS_HAL_ENOTSUP;
    if (g_i2st[bus].dir) z_i2s_close(ctx, bus);
    struct i2s_config ic;
    memset(&ic, 0, sizeof ic);
    ic.word_size = c->bits ? c->bits : 16;
    ic.channels = c->channels ? c->channels : 2;
    ic.format = c->format == MCS_I2S_MSB ? I2S_FMT_DATA_FORMAT_LEFT_JUSTIFIED
              : c->format == MCS_I2S_PCM ? I2S_FMT_DATA_FORMAT_PCM_SHORT : I2S_FMT_DATA_FORMAT_I2S;
    ic.options = I2S_OPT_BIT_CLK_MASTER | I2S_OPT_FRAME_CLK_MASTER;
    ic.frame_clk_freq = c->sample_rate;
    ic.mem_slab = g_i2s_slab[bus];
    ic.block_size = MCS_ZEPHYR_I2S_BLOCK;
    ic.timeout = 1000;
    uint8_t dir = c->direction ? c->direction : MCS_I2S_TX;
    int r;
    if (dir == MCS_I2S_DUPLEX) {
        r = i2s_configure(d, I2S_DIR_BOTH, &ic);
        if (r == -ENOSYS || r == -ENOTSUP) {           /* drivers that only configure one direction at a time */
            r = i2s_configure(d, I2S_DIR_TX, &ic);
            if (!r) r = i2s_configure(d, I2S_DIR_RX, &ic);
        }
    } else r = i2s_configure(d, dir == MCS_I2S_RX ? I2S_DIR_RX : I2S_DIR_TX, &ic);
    if (r) return z_rc(r);
    g_i2st[bus].dir = dir;
    g_i2st[bus].frame = (uint16_t)(((ic.word_size + 7) / 8) * ic.channels);
    return 0;
}
static int i2s_push(const struct device* d, int bus, uint32_t timeout_ms) {
    (void)timeout_ms;
    int r = i2s_buf_write(d, g_i2st[bus].txb, g_i2st[bus].txn);
    if (r) return z_rc(r);
    g_i2st[bus].txn = 0;
    if (!g_i2st[bus].tx_on) {
        r = i2s_trigger(d, I2S_DIR_TX, I2S_TRIGGER_START);
        if (r) return z_rc(r);
        g_i2st[bus].tx_on = true;
    }
    return 0;
}
static int z_i2s_write(void* ctx, int bus, const uint8_t* data, size_t n, uint32_t timeout_ms) {
    (void)ctx;
    const struct device* d = i2s_of(bus);
    if (!d || !(g_i2st[bus].dir & MCS_I2S_TX)) return MCS_HAL_ENOTSUP;
    size_t done = 0;
    while (done < n) {
        size_t k = MIN(n - done, (size_t)MCS_ZEPHYR_I2S_BLOCK - g_i2st[bus].txn);
        memcpy(g_i2st[bus].txb + g_i2st[bus].txn, data + done, k);
        g_i2st[bus].txn += k; done += k;
        if (g_i2st[bus].txn == MCS_ZEPHYR_I2S_BLOCK) {
            int r = i2s_push(d, bus, timeout_ms);
            if (r) return done > k ? (int)(done - k) : r;
        }
    }
    return (int)done;
}
static int z_i2s_read(void* ctx, int bus, uint8_t* buf, size_t n, uint32_t timeout_ms) {
    (void)ctx; (void)timeout_ms;
    const struct device* d = i2s_of(bus);
    if (!d || !(g_i2st[bus].dir & MCS_I2S_RX)) return MCS_HAL_ENOTSUP;
    if (!g_i2st[bus].rx_on) {
        int r = i2s_trigger(d, I2S_DIR_RX, I2S_TRIGGER_START);
        if (r) return z_rc(r);
        g_i2st[bus].rx_on = true;
    }
    size_t done = 0;
    while (done < n) {
        if (g_i2st[bus].rxp >= g_i2st[bus].rxn) {
            size_t sz = sizeof g_i2st[bus].rxb;
            int r = i2s_buf_read(d, g_i2st[bus].rxb, &sz);
            if (r) return done ? (int)done : z_rc(r);
            g_i2st[bus].rxn = sz; g_i2st[bus].rxp = 0;
        }
        size_t k = MIN(n - done, g_i2st[bus].rxn - g_i2st[bus].rxp);
        memcpy(buf + done, g_i2st[bus].rxb + g_i2st[bus].rxp, k);
        g_i2st[bus].rxp += k; done += k;
    }
    return (int)done;
}
#endif

/* ------------------------------------------------------------------ microphone (PDM / DMIC) */
/* Microphone 0 = alias mcs-mic0, then dmic0 / dmic20 (XIAO nRF54LM20A: the on-board MSM261 on
 * PDM20, P1.13 CLK / P1.14 DIN, powered from the nPM1300 LDO1), then node labels pdm20 / pdm0;
 * microphone 1 = alias mcs-mic1. Zephyr's DMIC API (CONFIG_AUDIO=y, CONFIG_AUDIO_DMIC=y):
 * 16-bit PCM in blocks of MCS_ZEPHYR_MIC_BLOCK_MS from a memory slab. The PDM clock range
 * MCS_ZEPHYR_MIC_CLK_MIN / _MAX suits common PDM microphones (1.0 .. 3.5 MHz, as Seeed's samples). */
#if defined(CONFIG_AUDIO_DMIC)
#include <zephyr/audio/dmic.h>
#if defined(CONFIG_REGULATOR)
#include <zephyr/drivers/regulator.h>
#endif
#define MIC0_NODE COND_CODE_1(DT_NODE_EXISTS(DT_ALIAS(mcs_mic0)), (DT_ALIAS(mcs_mic0)), \
    (COND_CODE_1(DT_NODE_EXISTS(DT_ALIAS(dmic0)), (DT_ALIAS(dmic0)), \
    (COND_CODE_1(DT_NODE_EXISTS(DT_ALIAS(dmic20)), (DT_ALIAS(dmic20)), \
    (COND_CODE_1(DT_NODE_EXISTS(DT_NODELABEL(pdm20)), (DT_NODELABEL(pdm20)), (DT_NODELABEL(pdm0)))))))))
#if DT_NODE_HAS_STATUS(MIC0_NODE, okay) || \
    (DT_NODE_EXISTS(DT_ALIAS(mcs_mic1)) && DT_NODE_HAS_STATUS(DT_ALIAS(mcs_mic1), okay))
#define MCS_Z_MIC 1
/* Capture runs on its own thread, as in Seeed's XIAO nRF54LM20A samples: it starts the PDM
 * stream, takes every block the DMA finishes (MCS_ZEPHYR_MIC_BLOCK_MS of audio), copies it into
 * a ring buffer of MCS_ZEPHYR_MIC_RING bytes and hands the block straight back, so the driver
 * never runs out of buffers however long the script pauses - the ring just drops its oldest
 * audio (0.5 s at 16 kHz mono by default). Microphone.Read / Level copy from the ring. A stream
 * that delivers nothing for MCS_ZEPHYR_MIC_START_MS raises TimeoutException ("no audio from the
 * PDM driver") instead of returning silence. Power-up as Seeed's mic_init: rail on, 100 ms. */
#ifndef MCS_ZEPHYR_MIC_BLOCK_MS
#define MCS_ZEPHYR_MIC_BLOCK_MS 10            /* ms of audio per DMA block */
#endif
#ifndef MCS_ZEPHYR_MIC_MAX_RATE
#define MCS_ZEPHYR_MIC_MAX_RATE 48000
#endif
#ifndef MCS_ZEPHYR_MIC_BLOCK_BYTES
#define MCS_ZEPHYR_MIC_BLOCK_BYTES (2 * MCS_ZEPHYR_MIC_MAX_RATE * MCS_ZEPHYR_MIC_BLOCK_MS / 1000)  /* mono */
#endif
#ifndef MCS_ZEPHYR_MIC_BLOCKS
#define MCS_ZEPHYR_MIC_BLOCKS (DT_PROP_OR(MIC0_NODE, queue_size, 4) + 3)
#endif
#ifndef MCS_ZEPHYR_MIC_RING
#define MCS_ZEPHYR_MIC_RING 16384             /* captured audio waiting for the script (bytes) */
#endif
#ifndef MCS_ZEPHYR_MIC_START_MS
#define MCS_ZEPHYR_MIC_START_MS 1000          /* first block must arrive within this */
#endif
#ifndef MCS_ZEPHYR_MIC_CLK_MIN
#define MCS_ZEPHYR_MIC_CLK_MIN 1000000
#endif
#ifndef MCS_ZEPHYR_MIC_CLK_MAX
#define MCS_ZEPHYR_MIC_CLK_MAX 3500000        /* Seeed's samples: 1.0 .. 3.5 MHz */
#endif
#ifndef MCS_ZEPHYR_MIC_STACK
#define MCS_ZEPHYR_MIC_STACK 1536
#endif
#define MIC_BLOCK_MAX MCS_ZEPHYR_MIC_BLOCK_BYTES
#ifdef CONFIG_DCACHE_LINE_SIZE
#define MIC_ALIGN MAX(4, CONFIG_DCACHE_LINE_SIZE)
#else
#define MIC_ALIGN 4
#endif
#define MIC_DEV(n) COND_CODE_1(DT_NODE_HAS_STATUS(n, okay), (DEVICE_DT_GET(n)), (NULL))
static const struct device* const g_mic[] = {
    MIC_DEV(MIC0_NODE),
    COND_CODE_1(DT_NODE_EXISTS(DT_ALIAS(mcs_mic1)), (MIC_DEV(DT_ALIAS(mcs_mic1))), (NULL)),
};
K_MEM_SLAB_DEFINE_STATIC(g_mic_slab, MIC_BLOCK_MAX, MCS_ZEPHYR_MIC_BLOCKS, MIC_ALIGN);
static uint8_t g_mic_ring[MCS_ZEPHYR_MIC_RING] __aligned(4);
static struct {
    volatile int active;                     /* microphone being captured, -1 = none */
    volatile bool run;                       /* capture thread: keep going */
    volatile bool running;                   /* capture thread: inside a session */
    uint32_t head, count;                    /* ring: oldest byte, bytes stored */
    uint32_t frame;                          /* bytes per sample frame (2 mono, 4 stereo) */
    uint32_t block_ms;
    volatile uint32_t blocks;                /* blocks received this session */
    volatile uint32_t dropped;               /* bytes overwritten before the script read them */
    volatile int error;                      /* driver error that ended the session */
    int64_t started_at;
} g_mc = { .active = -1 };
static struct k_spinlock g_mic_lock;
static K_SEM_DEFINE(g_mic_data, 0, 1);       /* new audio in the ring */
static K_SEM_DEFINE(g_mic_go, 0, 1);         /* start a session */
static K_SEM_DEFINE(g_mic_done, 0, 1);       /* session ended */
static const struct device* mic_of(int m) {
    return m >= 0 && m < (int)ARRAY_SIZE(g_mic) && g_mic[m] && device_is_ready(g_mic[m]) ? g_mic[m] : NULL;
}
/* microphones that exist in the devicetree (Microphone.Count) */
static uint8_t mic_count(void) {          /* a driver that failed to start counts as absent */
    uint8_t n = 0;
    while (n < ARRAY_SIZE(g_mic) && mic_of(n)) n++;
    return n;
}
static void mic_ring_put(const uint8_t* d, size_t n) {
    k_spinlock_key_t k = k_spin_lock(&g_mic_lock);
    if (n > MCS_ZEPHYR_MIC_RING) { d += n - MCS_ZEPHYR_MIC_RING; g_mc.dropped += n - MCS_ZEPHYR_MIC_RING; n = MCS_ZEPHYR_MIC_RING; }
    uint32_t over = g_mc.count + n > MCS_ZEPHYR_MIC_RING ? g_mc.count + (uint32_t)n - MCS_ZEPHYR_MIC_RING : 0;
    over += (g_mc.frame - over % g_mc.frame) % g_mc.frame;   /* drop whole frames (keep L/R order) */
    if (over > g_mc.count) over = g_mc.count;
    g_mc.head = (g_mc.head + over) % MCS_ZEPHYR_MIC_RING; g_mc.count -= over; g_mc.dropped += over;
    uint32_t tail = (g_mc.head + g_mc.count) % MCS_ZEPHYR_MIC_RING;
    size_t first = MIN(n, (size_t)(MCS_ZEPHYR_MIC_RING - tail));
    memcpy(g_mic_ring + tail, d, first);
    memcpy(g_mic_ring, d + first, n - first);
    g_mc.count += (uint32_t)n;
    k_spin_unlock(&g_mic_lock, k);
}
static size_t mic_ring_get(uint8_t* out, size_t n) {
    k_spinlock_key_t k = k_spin_lock(&g_mic_lock);
    n = MIN(n, (size_t)g_mc.count);
    size_t first = MIN(n, (size_t)(MCS_ZEPHYR_MIC_RING - g_mc.head));
    memcpy(out, g_mic_ring + g_mc.head, first);
    memcpy(out + first, g_mic_ring, n - first);
    g_mc.head = (g_mc.head + (uint32_t)n) % MCS_ZEPHYR_MIC_RING; g_mc.count -= (uint32_t)n;
    k_spin_unlock(&g_mic_lock, k);
    return n;
}
/* hand back every block the driver still holds (after STOP), as Seeed's drain_after_stop */
static void mic_drain(const struct device* d) {
    int64_t deadline = k_uptime_get() + 200;
    void* b; size_t sz;
    do {
        while (dmic_read(d, 0, &b, &sz, 0) == 0) k_mem_slab_free(&g_mic_slab, b);
        if (k_mem_slab_num_used_get(&g_mic_slab) == 0) return;
        k_msleep(5);
    } while (k_uptime_get() < deadline);
}
static void mic_thread(void* p1, void* p2, void* p3) {
    ARG_UNUSED(p1); ARG_UNUSED(p2); ARG_UNUSED(p3);
    for (;;) {
        k_sem_take(&g_mic_go, K_FOREVER);
        int m = g_mc.active;
        const struct device* d = mic_of(m);
        g_mc.running = true;
        int rc = d ? dmic_trigger(d, DMIC_TRIGGER_START) : -ENODEV;
        if (rc) g_mc.error = rc;
        while (!rc && g_mc.run) {
            void* b; size_t sz;
            rc = dmic_read(d, 0, &b, &sz, (int32_t)(g_mc.block_ms + 200));
            if (rc == -EAGAIN || rc == -ETIMEDOUT) {
                /* the driver stopped on its own (it never should with this thread draining
                 * it): start it again, unless no block ever came */
                if (!g_mc.blocks) { rc = 0; if (k_uptime_get() - g_mc.started_at > MCS_ZEPHYR_MIC_START_MS) { g_mc.error = -ETIMEDOUT; k_sem_give(&g_mic_data); } continue; }
                (void)dmic_trigger(d, DMIC_TRIGGER_STOP);
                mic_drain(d);
                rc = dmic_trigger(d, DMIC_TRIGGER_START);
                if (rc) g_mc.error = rc;
                continue;
            }
            if (rc) { g_mc.error = rc; break; }
            if (sz && sz <= MIC_BLOCK_MAX && g_mc.run) {
                mic_ring_put((const uint8_t*)b, sz);
                g_mc.blocks++;
                g_mc.error = 0;
                k_sem_give(&g_mic_data);
            }
            k_mem_slab_free(&g_mic_slab, b);
        }
        if (d) { (void)dmic_trigger(d, DMIC_TRIGGER_STOP); mic_drain(d); }
        g_mc.running = false;
        k_sem_give(&g_mic_data);              /* wake a reader waiting on a dead stream */
        k_sem_give(&g_mic_done);
    }
}
K_THREAD_DEFINE(g_mic_tid, MCS_ZEPHYR_MIC_STACK, mic_thread, NULL, NULL, NULL,
                K_PRIO_COOP(CONFIG_NUM_COOP_PRIORITIES - 1), 0, 0);
static void mic_stop_session(void) {
    if (!g_mc.running && g_mc.active < 0) return;
    g_mc.run = false;
    if (g_mc.running) (void)k_sem_take(&g_mic_done, K_MSEC(g_mc.block_ms + 500));
    k_sem_reset(&g_mic_done);
    g_mc.active = -1;
}
static int z_mic_close(void* ctx, int m);
/* System OFF / hibernate: stop the capture (the PDM clock stops, the microphone sleeps) */
static void mic_sleep_hook(bool enter, int mode) {
    (void)mode;
    if (enter && g_mc.active >= 0) (void)z_mic_close(NULL, g_mc.active);
}
static int z_mic_close(void* ctx, int m) {
    (void)ctx;
    const struct device* d = mic_of(m);
    if (!d) return MCS_HAL_ENOTSUP;
    if (g_mc.active == m) mic_stop_session();
    /* blocks still queued in the driver go back to the slab */
    void* b; size_t n;
    while (dmic_read(d, 0, &b, &n, 0) == 0) k_mem_slab_free(&g_mic_slab, b);
    return 0;
}
#ifndef MCS_ZEPHYR_MIC_POWER_MS
#define MCS_ZEPHYR_MIC_POWER_MS 100           /* supply ramp + PDM microphone start-up (Seeed: 100) */
#endif
/* A microphone on a switchable rail (alias mcs-mic-power, a regulator - the XIAO nRF54LM20A's
 * nPM1300 LDO1): switched on before the first capture and left on (reference counted, shared
 * with the IMU). Seeed's mic_init waits 100 ms after enabling it; so does the first Open here,
 * also when the IMU had switched the rail on already (the microphone's own start-up). */
static void mic_power_on(void) {
#if defined(CONFIG_REGULATOR) && DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(mcs_mic_power))
    static bool on;
    const struct device* rail = DEVICE_DT_GET(DT_ALIAS(mcs_mic_power));
    if (on || !device_is_ready(rail)) return;
    if (regulator_enable(rail) == 0) {
        on = true;
        k_msleep(MCS_ZEPHYR_MIC_POWER_MS);
    }
#endif
}
static int z_mic_open(void* ctx, int m, const mcs_mic_cfg_t* c) {
    const struct device* d = mic_of(m);
    if (!d) return MCS_HAL_ENOTSUP;
    if (g_mc.active >= 0 && g_mc.active != m) return MCS_HAL_EBUSY;   /* one ring: one microphone */
    if (g_mc.active == m) z_mic_close(ctx, m);
    if (c->sample_rate > MCS_ZEPHYR_MIC_MAX_RATE) return MCS_HAL_EINVAL;
    mic_power_on();
    uint32_t frame = 2u * c->channels;                       /* bytes per sample frame */
    uint32_t bytes = frame * c->sample_rate * MCS_ZEPHYR_MIC_BLOCK_MS / 1000u;
    if (bytes > MIC_BLOCK_MAX) bytes = MIC_BLOCK_MAX;
    bytes -= bytes % (frame * 2u);                           /* whole frames, 4-byte aligned */
    if (!bytes) return MCS_HAL_EINVAL;
    struct pcm_stream_cfg stream = {
        .pcm_rate = c->sample_rate, .pcm_width = 16,
        .block_size = (uint16_t)bytes,
        .gain_db = c->gain_db, .mem_slab = &g_mic_slab,
    };
    struct dmic_cfg cfg = {
        .io = { .min_pdm_clk_freq = MCS_ZEPHYR_MIC_CLK_MIN, .max_pdm_clk_freq = MCS_ZEPHYR_MIC_CLK_MAX,
                .min_pdm_clk_dc = 40, .max_pdm_clk_dc = 60 },
        .streams = &stream,
        .channel = { .req_num_streams = 1, .req_num_chan = c->channels },
    };
    cfg.channel.req_chan_map_lo = dmic_build_channel_map(0, 0, PDM_CHAN_LEFT);
    if (c->channels == 2) cfg.channel.req_chan_map_lo |= dmic_build_channel_map(1, 0, PDM_CHAN_RIGHT);
    int r = dmic_configure(d, &cfg);
    if (r) return z_rc(r);
    k_spinlock_key_t k = k_spin_lock(&g_mic_lock);
    g_mc.head = g_mc.count = 0;
    g_mc.frame = frame;
    k_spin_unlock(&g_mic_lock, k);
    g_mc.block_ms = (uint32_t)((uint64_t)bytes * 1000u / (frame * c->sample_rate)) + 1u;
    g_mc.blocks = 0; g_mc.dropped = 0; g_mc.error = 0;
    g_mc.started_at = k_uptime_get();
    k_sem_reset(&g_mic_data);
    g_mc.active = m;
    g_mc.run = true;
    k_sem_give(&g_mic_go);
    return 0;
}
static int z_mic_read(void* ctx, int m, uint8_t* buf, size_t n, uint32_t timeout_ms) {
    (void)ctx;
    if (!mic_of(m)) return MCS_HAL_ENOTSUP;
    if (g_mc.active != m) return MCS_HAL_ERR;           /* not open */
    n &= ~(size_t)1;
    int64_t deadline = k_uptime_get() + timeout_ms;
    for (;;) {
        size_t got = mic_ring_get(buf, n);
        if (got) return (int)got;
        if (g_mc.error) return g_mc.error == -ETIMEDOUT ? MCS_HAL_ETIMEOUT : z_rc(g_mc.error);
        int64_t left = deadline - k_uptime_get();
        if (left <= 0) return g_mc.blocks ? 0 : MCS_HAL_ETIMEOUT;   /* nothing ever arrived */
        (void)k_sem_take(&g_mic_data, K_MSEC(MIN(left, 50)));
    }
}
#endif
#endif

/* ------------------------------------------------------------------ watchdog / clock / system */
/* Watchdog: alias watchdog0 (fallback: node labels wdt0, wdt, iwdg) */
#if DT_NODE_EXISTS(DT_ALIAS(watchdog0))
#define WDT_NODE DT_ALIAS(watchdog0)
#elif DT_NODE_EXISTS(DT_NODELABEL(wdt0))
#define WDT_NODE DT_NODELABEL(wdt0)
#elif DT_NODE_EXISTS(DT_NODELABEL(wdt))
#define WDT_NODE DT_NODELABEL(wdt)
#elif DT_NODE_EXISTS(DT_NODELABEL(iwdg))
#define WDT_NODE DT_NODELABEL(iwdg)
#endif
#if defined(CONFIG_WATCHDOG) && defined(WDT_NODE)
#define MCS_Z_WDT 1
static int g_wdt_ch = -1;
static int z_wdt_start(void* ctx, uint32_t ms) {
    (void)ctx;
    const struct device* d = DEV_OR_NULL(WDT_NODE);
    if (!d || !device_is_ready(d)) return MCS_HAL_ENOTSUP;
    if (g_wdt_ch >= 0) return MCS_HAL_EBUSY;     /* most watchdogs cannot be changed once running */
    struct wdt_timeout_cfg c = { .window = { .min = 0, .max = ms }, .callback = NULL, .flags = WDT_FLAG_RESET_SOC };
    int ch = wdt_install_timeout(d, &c);
    if (ch < 0) return z_rc(ch);
    int r = wdt_setup(d, WDT_OPT_PAUSE_HALTED_BY_DBG);
    if (r) return z_rc(r);
    g_wdt_ch = ch;
    return 0;
}
static int z_wdt_feed(void* ctx) {
    (void)ctx;
    if (g_wdt_ch < 0) return MCS_HAL_ERR;
    return z_rc(wdt_feed(DEV_OR_NULL(WDT_NODE), g_wdt_ch));
}
#endif
/* RTC: a real clock (alias rtc, CONFIG_RTC=y) when the board has one, else a software clock from uptime */
static int64_t g_rtc_offset;
#if defined(CONFIG_RTC) && DT_NODE_EXISTS(DT_ALIAS(rtc))
#include <time.h>
static int64_t days_from_civil(int y, unsigned m, unsigned d) {   /* H. Hinnant's algorithm */
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
static int z_rtc_get(void* ctx, uint32_t* s) {
    (void)ctx;
    const struct device* d = DEV_OR_NULL(DT_ALIAS(rtc));
    struct rtc_time t;
    if (d && device_is_ready(d) && rtc_get_time(d, &t) == 0) {
        *s = (uint32_t)(days_from_civil(t.tm_year + 1900, (unsigned)t.tm_mon + 1, (unsigned)t.tm_mday) * 86400
                        + t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec);
        return 0;
    }
    *s = (uint32_t)(g_rtc_offset + k_uptime_get() / 1000);
    return 0;
}
static int z_rtc_set(void* ctx, uint32_t s) {
    (void)ctx;
    g_rtc_offset = (int64_t)s - k_uptime_get() / 1000;
    const struct device* d = DEV_OR_NULL(DT_ALIAS(rtc));
    if (!d || !device_is_ready(d)) return 0;
    time_t tt = (time_t)s;
    struct tm tm;
    gmtime_r(&tt, &tm);
    struct rtc_time t;
    memset(&t, 0, sizeof t);
    t.tm_sec = tm.tm_sec; t.tm_min = tm.tm_min; t.tm_hour = tm.tm_hour; t.tm_mday = tm.tm_mday;
    t.tm_mon = tm.tm_mon; t.tm_year = tm.tm_year; t.tm_wday = tm.tm_wday; t.tm_yday = tm.tm_yday; t.tm_isdst = -1;
    return z_rc(rtc_set_time(d, &t));
}
#else
static int z_rtc_get(void* ctx, uint32_t* s) { (void)ctx; *s = (uint32_t)(g_rtc_offset + k_uptime_get() / 1000); return 0; }
static int z_rtc_set(void* ctx, uint32_t s) { (void)ctx; g_rtc_offset = (int64_t)s - k_uptime_get() / 1000; return 0; }
#endif
static uint32_t z_micros(void* ctx) {
    (void)ctx;
#ifdef CONFIG_TIMER_HAS_64BIT_CYCLE_COUNTER
    return (uint32_t)k_cyc_to_us_floor64(k_cycle_get_64());
#else
    return (uint32_t)k_ticks_to_us_floor64(k_uptime_ticks());
#endif
}
static void z_delay_us(void* ctx, uint32_t us) { (void)ctx; k_busy_wait(us); }
/* Hal.CpuHz: the CPU clock from the devicetree (cpu@0 clock-frequency, or the rate of the clock
 * it is fed from - nRF54L: hfpll, 128 MHz); the system timer rate only as a last resort, since
 * it is the CPU clock only for SysTick (nRF52/53 count the 32768 Hz RTC, nRF54L the 1 MHz GRTC). */
#define Z_CPU0 DT_PATH(cpus, cpu_0)
static uint32_t z_cpu_hz(void) {
#if DT_NODE_HAS_PROP(Z_CPU0, clock_frequency)
    return DT_PROP(Z_CPU0, clock_frequency);
#elif DT_NODE_HAS_PROP(Z_CPU0, clocks) && DT_NODE_HAS_PROP(DT_CLOCKS_CTLR(Z_CPU0), clock_frequency)
    return DT_PROP(DT_CLOCKS_CTLR(Z_CPU0), clock_frequency);
#else
    return (uint32_t)sys_clock_hw_cycles_per_sec();
#endif
}
static int z_reset(void* ctx) {
    (void)ctx;
#if defined(CONFIG_REBOOT)
    sys_reboot(SYS_REBOOT_COLD);
#endif
    return MCS_HAL_ENOTSUP;
}
/* Hal.Bootloader(): ask MCUboot for serial recovery through Zephyr's boot-mode retention
 * (CONFIG_RETENTION_BOOT_MODE + chosen zephyr,boot-mode, MCUboot CONFIG_BOOT_SERIAL_BOOT_MODE) -
 * the XIAO nRF54LM20A V2 release firmware, whose USB serial port the Web Flasher cannot keep
 * across a reset. A warm reset keeps the retained byte (GPREGRET on the nRF54L). */
#if defined(CONFIG_RETENTION_BOOT_MODE) && defined(CONFIG_REBOOT)
#include <zephyr/retention/bootmode.h>
#define MCS_Z_BOOTLOADER 1
static int z_bootloader(void* ctx) {
    (void)ctx;
    if (bootmode_set(BOOT_MODE_TYPE_BOOTLOADER) != 0) return MCS_HAL_ERR;
    k_msleep(20);                                 /* let the console flush the answer */
    sys_reboot(SYS_REBOOT_WARM);
    return MCS_HAL_ERR;
}
#endif
/* ------------------------------------------------------------------ WS2812 / NeoPixel
 * Through Zephyr's led_strip API on the devicetree node aliased `led-strip`
 * (worldsemi,ws2812-spi / -gpio / -i2s / -rpi_pico-pio, ...; CONFIG_LED_STRIP=y).
 * The strip's pin comes from the devicetree, so LedStrip's pin argument is not used. */
#if MCS_ENABLE_WS2812 && defined(CONFIG_LED_STRIP) && DT_NODE_EXISTS(DT_ALIAS(led_strip))
#include <zephyr/drivers/led_strip.h>
#define Z_STRIP_LEN DT_PROP_OR(DT_ALIAS(led_strip), chain_length, 64)
static int z_ledstrip_write(void* ctx, int pin, const uint8_t* d, size_t n, int order) {
    (void)ctx; (void)pin;
    static struct led_rgb px[Z_STRIP_LEN];
    const struct device* dev = DEVICE_DT_GET(DT_ALIAS(led_strip));
    if (!device_is_ready(dev)) return MCS_HAL_ENODEV;
    size_t bpp = order == MCS_LED_GRBW ? 4 : 3, count = n / bpp;
    if (count > Z_STRIP_LEN) count = Z_STRIP_LEN;
    memset(px, 0, sizeof px);
    for (size_t i = 0; i < count; i++, d += bpp) {       /* back from wire order: the driver applies its color-mapping */
        if (order == MCS_LED_RGB) { px[i].r = d[0]; px[i].g = d[1]; px[i].b = d[2]; }
        else { px[i].g = d[0]; px[i].r = d[1]; px[i].b = d[2]; }
    }
    return led_strip_update_rgb(dev, px, count) ? MCS_HAL_ERR : 0;
}
static const mcs_ws2812_ops_t z_ws2812_ops = { z_ledstrip_write };
static const mcs_driver_t z_ws2812 = MCS_WS2812_DRIVER(&z_ws2812_ops, NULL);
#define Z_HAS_LEDSTRIP 1
#endif
static int z_unique_id(void* ctx, uint8_t* buf, size_t cap) {
    (void)ctx;
#if defined(CONFIG_HWINFO)
    ssize_t n = hwinfo_get_device_id(buf, cap);
    return n < 0 ? z_rc((int)n) : (int)n;
#else
    (void)buf; (void)cap;
    return MCS_HAL_ENOTSUP;
#endif
}

/* ------------------------------------------------------------------ filesystem */
#if defined(CONFIG_FILE_SYSTEM) && MCS_ENABLE_FS
#ifndef MCS_ZEPHYR_FS_FILES
#define MCS_ZEPHYR_FS_FILES 4               /* files C# may keep open at the same time */
#endif
static struct { struct fs_file_t f; bool used; } g_files[MCS_ZEPHYR_FS_FILES];

static int fs_err(int e) {
    switch (e) {
    case -ENOENT: return MCS_VFS_ENOENT;
    case -EEXIST: return MCS_VFS_EEXIST;
    case -ENOTDIR: return MCS_VFS_ENOTDIR;
    case -EISDIR: return MCS_VFS_EISDIR;
    case -ENOSPC: return MCS_VFS_ENOSPC;
    case -EACCES: case -EPERM: case -EROFS: return MCS_VFS_EACCES;
    case -ENOTEMPTY: return MCS_VFS_ENOTEMPTY;
    case -ENOMEM: return MCS_VFS_ENOMEM;
    case -ENAMETOOLONG: return MCS_VFS_ENAMETOOLONG;
    case -EINVAL: return MCS_VFS_EINVAL;
    default: return e < 0 ? MCS_VFS_EIO : MCS_VFS_OK;
    }
}
static int zpath(void* ctx, const char* path, char* out, size_t cap) {
    const mcs_zephyr_fs_t* fs = (const mcs_zephyr_fs_t*)ctx;
    int n = snprintf(out, cap, "%s%s", fs->root, strcmp(path, "/") ? path : "");
    return n < 0 || (size_t)n >= cap ? MCS_VFS_ENAMETOOLONG : MCS_VFS_OK;
}
#define ZP(p) char zp[MCS_VFS_PATH_MAX + 40]; { int e_ = zpath(ctx, p, zp, sizeof zp); if (e_) return e_; }

static int zf_open(void* ctx, const char* path, int flags, void** fh) {
    ZP(path);
    struct fs_dirent st;
    int stat_rc = fs_stat(zp, &st);
    if (!stat_rc && st.type == FS_DIR_ENTRY_DIR) return MCS_VFS_EISDIR;
    if (!stat_rc && (flags & MCS_VFS_EXCL)) return MCS_VFS_EEXIST;
    if (stat_rc && !(flags & (MCS_VFS_WRITE | MCS_VFS_APPEND | MCS_VFS_CREATE))) return fs_err(stat_rc);
    int slot = -1;
    for (int i = 0; i < MCS_ZEPHYR_FS_FILES; i++) if (!g_files[i].used) { slot = i; break; }
    if (slot < 0) return MCS_VFS_ENOMEM;
    struct fs_file_t* f = &g_files[slot].f;
    fs_file_t_init(f);
    fs_mode_t m = (flags & MCS_VFS_WRITABLE) ? FS_O_WRITE : FS_O_READ;
    if (flags & MCS_VFS_READ) m |= FS_O_READ;
    if (flags & (MCS_VFS_WRITE | MCS_VFS_APPEND | MCS_VFS_CREATE)) m |= FS_O_CREATE;
    if (flags & MCS_VFS_APPEND) m |= FS_O_APPEND;
    int r = fs_open(f, zp, m);
    if (r) return fs_err(r);
    if ((flags & (MCS_VFS_WRITE | MCS_VFS_TRUNC)) && !(flags & MCS_VFS_APPEND) && (r = fs_truncate(f, 0)) != 0) { fs_close(f); return fs_err(r); }
    g_files[slot].used = true;
    *fh = f;
    return MCS_VFS_OK;
}
static int zf_read(void* ctx, void* fh, void* buf, size_t n) {
    (void)ctx;
    ssize_t r = fs_read((struct fs_file_t*)fh, buf, n > 0x7fffffff ? 0x7fffffff : n);
    return r < 0 ? fs_err((int)r) : (int)r;
}
static int zf_write(void* ctx, void* fh, const void* buf, size_t n) {
    (void)ctx;
    ssize_t r = fs_write((struct fs_file_t*)fh, buf, n > 0x7fffffff ? 0x7fffffff : n);
    return r < 0 ? fs_err((int)r) : (int)r;
}
static int zf_close(void* ctx, void* fh) {
    (void)ctx;
    int r = fs_close((struct fs_file_t*)fh);
    for (int i = 0; i < MCS_ZEPHYR_FS_FILES; i++) if (&g_files[i].f == fh) g_files[i].used = false;
    return fs_err(r);
}
#if MCS_ENABLE_FILE_STREAMS
static int zf_seek(void* ctx, void* fh, int32_t off, int origin, int32_t* out) {
    (void)ctx; struct fs_file_t* f = (struct fs_file_t*)fh;
    off_t old = fs_tell(f);
    int rc = fs_seek(f, off, origin == 0 ? FS_SEEK_SET : origin == 1 ? FS_SEEK_CUR : FS_SEEK_END);
    if (rc) return fs_err(rc);
    off_t p = fs_tell(f);
    if (p < 0 || (uint64_t)p > 0x7fffffff) { (void)fs_seek(f, old, FS_SEEK_SET); return MCS_VFS_EINVAL; }
    *out = (int32_t)p; return 0;
}
static int zf_flush(void* ctx, void* fh) { (void)ctx; return fs_err(fs_sync((struct fs_file_t*)fh)); }
#endif
static int zf_stat(void* ctx, const char* path, mcs_vfs_stat_t* out) {
    if (!strcmp(path, "/")) { out->is_dir = true; out->size = 0; return MCS_VFS_OK; }   /* mount points have no dirent */
    ZP(path);
    struct fs_dirent st;
    int r = fs_stat(zp, &st);
    if (r) return fs_err(r);
    out->is_dir = st.type == FS_DIR_ENTRY_DIR;
    out->size = out->is_dir ? 0 : (uint32_t)st.size;
    return MCS_VFS_OK;
}
static int zf_remove(void* ctx, const char* path) { ZP(path); return fs_err(fs_unlink(zp)); }
static int zf_mkdir(void* ctx, const char* path) { ZP(path); return fs_err(fs_mkdir(zp)); }
static int zf_rename(void* ctx, const char* from, const char* to) {
    char zp2[MCS_VFS_PATH_MAX + 40];
    if (zpath(ctx, to, zp2, sizeof zp2)) return MCS_VFS_ENAMETOOLONG;
    ZP(from);
    struct fs_dirent st;
    if (fs_stat(zp2, &st) == 0) return MCS_VFS_EEXIST;
    return fs_err(fs_rename(zp, zp2));
}
static int zf_list(void* ctx, const char* path, mcs_vfs_list_cb cb, void* ud) {
    ZP(path);
    struct fs_dir_t d;
    fs_dir_t_init(&d);
    int r = fs_opendir(&d, zp);
    if (r) return fs_err(r);
    struct fs_dirent e;
    while (fs_readdir(&d, &e) == 0 && e.name[0]) {
        if (!strcmp(e.name, ".") || !strcmp(e.name, "..")) continue;
        mcs_vfs_stat_t vs = { e.type == FS_DIR_ENTRY_DIR ? 0 : (uint32_t)e.size, e.type == FS_DIR_ENTRY_DIR };
        if (cb(ud, e.name, &vs)) break;
    }
    fs_closedir(&d);
    return MCS_VFS_OK;
}
static int zf_statfs(void* ctx, mcs_vfs_statfs_t* st) {
    const mcs_zephyr_fs_t* fs = (const mcs_zephyr_fs_t*)ctx;
    struct fs_statvfs v;
    int r = fs_statvfs(fs->root, &v);
    if (r) return fs_err(r);
    st->total = (uint64_t)v.f_blocks * v.f_frsize;
    st->free = (uint64_t)v.f_bfree * v.f_frsize;
    st->format = fs->format ? fs->format : "zephyr";
    return MCS_VFS_OK;
}
const mcs_vfs_ops_t mcs_zephyr_fs_ops = { zf_open, zf_read, zf_write, zf_close, zf_stat, zf_remove, zf_mkdir, zf_rename, zf_list, zf_statfs,
#if MCS_ENABLE_FILE_STREAMS
    zf_seek, zf_flush
#else
    NULL, NULL
#endif
};

int mcs_zephyr_fs_init(mcs_zephyr_fs_t* fs, const char* mount_point, const char* format) {
    size_t n = strlen(mount_point);
    while (n > 1 && mount_point[n - 1] == '/') n--;
    if (n + 1 >= sizeof fs->root) return MCS_VFS_ENAMETOOLONG;
    memcpy(fs->root, mount_point, n); fs->root[n] = 0;
    fs->format = format;
    struct fs_statvfs v;
    return fs_statvfs(fs->root, &v) ? MCS_VFS_ENOENT : MCS_VFS_OK;
}

#if defined(CONFIG_FILE_SYSTEM_LITTLEFS) && MCS_Z_PARTITION_EXISTS(storage_partition)
FS_LITTLEFS_DECLARE_DEFAULT_CONFIG(g_lfs_cfg);
static struct fs_mount_t g_lfs_mnt = {
    .type = FS_LITTLEFS,
    .fs_data = &g_lfs_cfg,
    .storage_dev = (void*)MCS_Z_PARTITION_ID(storage_partition),
    .mnt_point = MCS_ZEPHYR_FS_MOUNT,
};
#endif
int mcs_zephyr_fs_mount(mcs_zephyr_fs_t* fs) {
#if defined(CONFIG_FILE_SYSTEM_LITTLEFS) && MCS_Z_PARTITION_EXISTS(storage_partition)
    struct fs_statvfs v;
    if (fs_statvfs(MCS_ZEPHYR_FS_MOUNT, &v) != 0) {       /* not mounted yet (no fstab automount) */
        int r = fs_mount(&g_lfs_mnt);                      /* formats the partition on first use */
        if (r && r != -EBUSY) return fs_err(r);
    }
    return mcs_zephyr_fs_init(fs, MCS_ZEPHYR_FS_MOUNT, "littlefs");
#else
    (void)fs;
    return MCS_VFS_ENOENT;          /* no `storage` partition or CONFIG_FILE_SYSTEM_LITTLEFS=n */
#endif
}

#if defined(CONFIG_FILE_SYSTEM_LITTLEFS) && MCS_Z_PARTITION_EXISTS(ext_storage_partition)
/* An SPI-NOR chip pays a command + address + wait for every access: with LittleFS's Kconfig
 * defaults (16-byte reads / programs, 64-byte caches) a 1 MB file took tens of thousands of
 * transfers. 4 KB caches read and program in 4 KB bursts (the driver splits programs into
 * 256-byte pages). Each open file on it takes one cache from the LittleFS file-cache heap:
 * CONFIG_FS_LITTLEFS_FC_HEAP_SIZE must hold FS_LITTLEFS_NUM_FILES of them. */
#ifndef MCS_ZEPHYR_FS_EXT_CACHE
#define MCS_ZEPHYR_FS_EXT_CACHE 4096
#endif
#ifndef MCS_ZEPHYR_FS_EXT_LOOKAHEAD
#define MCS_ZEPHYR_FS_EXT_LOOKAHEAD 64        /* bitmap of 512 blocks: a whole 16 MB chip in 64 KB blocks */
#endif
FS_LITTLEFS_DECLARE_CUSTOM_CONFIG(g_lfs_ext_cfg, 4, 16, 16, MCS_ZEPHYR_FS_EXT_CACHE, MCS_ZEPHYR_FS_EXT_LOOKAHEAD);
static struct fs_mount_t g_lfs_ext_mnt = {
    .type = FS_LITTLEFS,
    .fs_data = &g_lfs_ext_cfg,
    .storage_dev = (void*)MCS_Z_PARTITION_ID(ext_storage_partition),
    .mnt_point = MCS_ZEPHYR_FS_MOUNT_EXT,
};
#endif
int mcs_zephyr_fs_mount_ext(mcs_zephyr_fs_t* fs) {
#if defined(CONFIG_FILE_SYSTEM_LITTLEFS) && MCS_Z_PARTITION_EXISTS(ext_storage_partition)
    struct fs_statvfs v;
    if (fs_statvfs(MCS_ZEPHYR_FS_MOUNT_EXT, &v) != 0) {
        const struct flash_area* fa;
        /* a chip that did not answer at boot (SPI NOR JEDEC-ID check) has no usable area */
        if (flash_area_open(MCS_Z_PARTITION_ID(ext_storage_partition), &fa)) return MCS_VFS_ENOENT;
        bool ok = flash_area_device_is_ready(fa);
        flash_area_close(fa);
        if (!ok) return MCS_VFS_ENOENT;
        int r = fs_mount(&g_lfs_ext_mnt);                  /* formats the chip on first use */
        if (r && r != -EBUSY) return fs_err(r);
    }
    return mcs_zephyr_fs_init(fs, MCS_ZEPHYR_FS_MOUNT_EXT, "littlefs");
#else
    (void)fs;
    return MCS_VFS_ENOENT;          /* no `ext_storage_partition` */
#endif
}
#endif

/* Native stack guard (CONFIG_THREAD_STACK_INFO): the compiler checks it at every nesting
 * level and the VM before nested script calls, so deeply nested C# fails with "code is nested
 * too deeply" instead of an MPU stack-guard fault (HW_STACK_PROTECTION, default on nRF54L). */
#if defined(CONFIG_THREAD_STACK_INFO)
#ifndef MCS_ZEPHYR_STACK_RESERVE
#define MCS_ZEPHYR_STACK_RESERVE 3072        /* bytes kept free; capped at half the thread stack */
#endif
bool mcs_port_native_stack_low(void) {
    char marker;
    const struct k_thread* t = k_current_get();
    uintptr_t low = (uintptr_t)t->stack_info.start, size = (uintptr_t)t->stack_info.size;
    uintptr_t sp = (uintptr_t)&marker;
    if (!low || !size || sp < low || sp - low >= size) return false;   /* unknown bounds: do not guess */
    uintptr_t reserve = MCS_ZEPHYR_STACK_RESERVE;
    if (reserve > size / 2) reserve = size / 2;
    return sp - low < reserve;
}
#endif

uint32_t mcs_zephyr_ticks(void* ud) { (void)ud; return k_uptime_get_32(); }
void mcs_zephyr_delay(void* ud, uint32_t ms) { (void)ud; k_msleep((int32_t)ms); }

static int con_read(void* ud, uint8_t* b, size_t n, uint32_t t) { (void)ud; return z_uart_read(NULL, 0, b, n, t); }
static void con_write(void* ud, const char* s, size_t n) { (void)ud; z_uart_write(NULL, 0, (const uint8_t*)s, n); }
mcs_transport_t mcs_zephyr_console(void) {
    uart_start(0);
    mcs_transport_t t = { con_read, con_write, NULL };
    return t;
}

/* ------------------------------------------------------------------ low-power hooks */
#ifndef MCS_ZEPHYR_SLEEP_HOOKS
#define MCS_ZEPHYR_SLEEP_HOOKS 6
#endif
static mcs_zephyr_sleep_hook_t g_sleep_hooks[MCS_ZEPHYR_SLEEP_HOOKS];
int mcs_zephyr_on_sleep(mcs_zephyr_sleep_hook_t hook) {
    for (int i = 0; i < MCS_ZEPHYR_SLEEP_HOOKS; i++)
        if (!g_sleep_hooks[i] || g_sleep_hooks[i] == hook) { g_sleep_hooks[i] = hook; return 0; }
    return -ENOMEM;
}
void mcs_zephyr_sleep_hooks(bool enter, int mode) {
    if (enter) { for (int i = 0; i < MCS_ZEPHYR_SLEEP_HOOKS; i++) if (g_sleep_hooks[i]) g_sleep_hooks[i](true, mode); }
    else { for (int i = MCS_ZEPHYR_SLEEP_HOOKS - 1; i >= 0; i--) if (g_sleep_hooks[i]) g_sleep_hooks[i](false, mode); }
}
/* The external SPI-NOR flash ("/ext"): deep power-down (~1 uA instead of the standby current)
 * before System OFF, through the driver's PM action (has-dpd in the devicetree, CONFIG_PM_DEVICE).
 * Files are already on the chip: LittleFS writes are synchronous and every C# file is closed
 * by then. After a wake (a reset) the driver leaves deep power-down at init. */
#if defined(CONFIG_PM_DEVICE) && DT_NODE_EXISTS(DT_NODELABEL(ext_storage_partition)) && \
    DT_NODE_HAS_STATUS_OKAY(DT_GPARENT(DT_NODELABEL(ext_storage_partition)))
#include <zephyr/pm/device.h>
#define MCS_Z_EXT_FLASH_PM 1
static void ext_flash_sleep_hook(bool enter, int mode) {
    (void)mode;
    const struct device* d = DEVICE_DT_GET(DT_GPARENT(DT_NODELABEL(ext_storage_partition)));
    if (device_is_ready(d)) (void)pm_device_action_run(d, enter ? PM_DEVICE_ACTION_SUSPEND : PM_DEVICE_ACTION_RESUME);
}
#endif

/* ------------------------------------------------------------------ power
 * Nordic SoCs (nRF52/53/54L):
 *   LightSleep  System ON idle: the thread blocks, the kernel idles the CPU (WFI; tickless
 *               GRTC / RTC), RAM and peripherals stay on. Wake: timeout and/or a GPIO edge
 *               to the active level (GPIOTE - nRF54L P2 has none, so P2 pins are refused).
 *   DeepSleep   System OFF (CONFIG_POWEROFF): wake resets the chip. Wake: GPIO level (SENSE)
 *               on a GPIOTE port, and on nRF54L the GRTC timer (needs a running SYSCOUNTER,
 *               CONFIG_NRF_GRTC_START_SYSCOUNTER - the DK defconfig sets it).
 *   Shutdown    System OFF without a wake source (reset / power cycle only).
 * Other SoCs: Shutdown only, through sys_poweroff() (CONFIG_POWEROFF). */
#if (defined(CONFIG_SOC_FAMILY_NORDIC_NRF) || defined(CONFIG_SOC_FAMILY_NRF)) && !LETTER_PORTS
#define MCS_Z_NRF_POWER 1
#define Z_GTE(n) DT_NODE_HAS_PROP(DT_NODELABEL(gpio##n), gpiote_instance)
#define Z_ANY_GTE (Z_GTE(0) || Z_GTE(1) || Z_GTE(2) || Z_GTE(3) || Z_GTE(4) || Z_GTE(5) || Z_GTE(6) || Z_GTE(7))
#if defined(CONFIG_POWEROFF) && defined(CONFIG_NRF_GRTC_TIMER) && defined(CONFIG_NRF_GRTC_START_SYSCOUNTER)
#include <zephyr/drivers/timer/nrf_grtc_timer.h>
#define Z_GRTC_WAKE 1
#else
#define Z_GRTC_WAKE 0
#endif
/* a pin whose port can raise interrupts / SENSE: with `gpiote-instance` properties (nRF54L and
 * newer devicetrees) exactly those ports, else every enabled port */
static bool nrf_wake_pin_ok(int pin) {
    if (!port_of(pin) || !device_is_ready(port_of(pin))) return false;
#if Z_ANY_GTE
    static const bool irq[] = { Z_GTE(0), Z_GTE(1), Z_GTE(2), Z_GTE(3), Z_GTE(4), Z_GTE(5), Z_GTE(6), Z_GTE(7) };
    return (unsigned)(pin >> 5) < ARRAY_SIZE(irq) && irq[pin >> 5];
#else
    return true;
#endif
}
static struct gpio_callback g_wake_cb;
static K_SEM_DEFINE(g_wake_sem, 0, 1);
static void wake_isr(const struct device* port, struct gpio_callback* cb, gpio_port_pins_t pins) {
    (void)port; (void)pins;
    cb->pin_mask = 0;                       /* one wake is enough; the thread disarms the pin */
    k_sem_give(&g_wake_sem);
}
static int nrf_light_sleep(uint32_t ms, int pin, int high) {
    const struct device* d = pin >= 0 ? port_of(pin) : NULL;
    gpio_pin_t n = (gpio_pin_t)(pin & 31);
    k_sem_reset(&g_wake_sem);
    if (d) {
        gpio_init_callback(&g_wake_cb, wake_isr, BIT(n));
        int r = gpio_add_callback(d, &g_wake_cb);
        if (r) return z_rc(r);
        /* an edge (GPIOTE IN event), not a level: a held level would re-raise the interrupt
         * until the thread runs; the level check after arming covers an input already active */
        r = gpio_pin_interrupt_configure(d, n, high ? GPIO_INT_EDGE_RISING : GPIO_INT_EDGE_FALLING);
        if (r) { gpio_remove_callback(d, &g_wake_cb); return z_rc(r); }
        if (gpio_pin_get_raw(d, n) == (high ? 1 : 0)) k_sem_give(&g_wake_sem);
    }
    (void)k_sem_take(&g_wake_sem, ms ? K_MSEC(ms) : K_FOREVER);
    if (d) {
        (void)gpio_pin_interrupt_configure(d, n, GPIO_INT_DISABLE);
        (void)gpio_remove_callback(d, &g_wake_cb);
    }
    return 0;
}
#if defined(CONFIG_POWEROFF)
static int nrf_system_off(uint32_t ms, int pin, int high) {
    const struct device* d = pin >= 0 ? port_of(pin) : NULL;
    gpio_pin_t n = (gpio_pin_t)(pin & 31);
    int mode = ms || pin >= 0 ? MCS_POWER_DEEP : MCS_POWER_SHUTDOWN;
    /* chips on the board to their lowest state first (IMU, microphone, external flash); a tap
     * wake source releases its latched INT1 here, before the level check below */
    mcs_zephyr_sleep_hooks(true, mode);
    /* an input already at the wake level would wake (reset) the chip at once */
    if (d && gpio_pin_get_raw(d, n) == (high ? 1 : 0)) { mcs_zephyr_sleep_hooks(false, mode); return MCS_HAL_EBUSY; }
    unsigned key = irq_lock();              /* no level-interrupt storm before System OFF */
    if (d) {
        int r = gpio_pin_interrupt_configure(d, n, high ? GPIO_INT_LEVEL_HIGH : GPIO_INT_LEVEL_LOW);
        if (r) { irq_unlock(key); mcs_zephyr_sleep_hooks(false, mode); return z_rc(r); }
    }
#if Z_GRTC_WAKE
    if (ms) {
        int r = z_nrf_grtc_wakeup_prepare((uint64_t)ms * 1000u);
        if (r) {
            if (d) (void)gpio_pin_interrupt_configure(d, n, GPIO_INT_DISABLE);
            irq_unlock(key);
            mcs_zephyr_sleep_hooks(false, mode);
            return r == -EINVAL ? MCS_HAL_EINVAL : z_rc(r);    /* -EINVAL: shorter than the wake latency */
        }
    }
#else
    (void)ms;
#endif
#if defined(CONFIG_HWINFO)
    (void)hwinfo_clear_reset_cause();       /* the next boot reports the wake, not an old reset */
#endif
    sys_poweroff();                         /* does not return */
    irq_unlock(key);
    return MCS_HAL_ERR;
}
#endif
static int z_power_validate(void* ctx, int mode, uint32_t ms, int pin, int high) {
    (void)ctx; (void)high;
    if (pin < -1) return MCS_HAL_EINVAL;
    if (pin >= 0 && !nrf_wake_pin_ok(pin)) return MCS_HAL_EINVAL;
    switch (mode) {
    case 0: case MCS_POWER_LIGHT: return 0;
#if defined(CONFIG_POWEROFF)
    case MCS_POWER_DEEP: return ms && !Z_GRTC_WAKE ? MCS_HAL_ENOTSUP : 0;
    case MCS_POWER_SHUTDOWN: return !ms && pin < 0 ? 0 : MCS_HAL_ENOTSUP;
#endif
    default: return MCS_HAL_ENOTSUP;
    }
}
static int z_power_enter(void* ctx, int mode, uint32_t ms, int pin, int high) {
    int rc = z_power_validate(ctx, mode, ms, pin, high);
    if (rc < 0) return rc;
    if (mode == MCS_POWER_LIGHT) return nrf_light_sleep(ms, pin, high);
#if defined(CONFIG_POWEROFF)
    if (mode == MCS_POWER_DEEP) return nrf_system_off(ms, pin, high);
    if (mode == MCS_POWER_SHUTDOWN) return nrf_system_off(0, -1, 0);
#endif
    return MCS_HAL_ENOTSUP;
}
#elif defined(CONFIG_POWEROFF)
static int z_power_validate(void* ctx, int mode, uint32_t ms, int pin, int high) {
    (void)ctx; (void)high;
    return mode == MCS_POWER_SHUTDOWN && !ms && pin < 0 ? 0 : MCS_HAL_ENOTSUP;
}
static int z_power_enter(void* ctx, int mode, uint32_t ms, int pin, int high) {
    int rc = z_power_validate(ctx, mode, ms, pin, high);
    if (rc < 0) return rc;
    mcs_zephyr_sleep_hooks(true, MCS_POWER_SHUTDOWN);
    sys_poweroff(); /* board-specific reset/wake; no portable GPIO setup */
    return MCS_HAL_ERR;
}
#endif

void mcs_zephyr_hal_init(mcs_hal_t* hal, const mcs_zephyr_cfg_t* cfg) {
    if (cfg) g_cfg = *cfg;
    memset(hal, 0, sizeof *hal);
#if defined(MCS_Z_NRF_POWER)
    hal->power_modes = hal->power_timer_modes = hal->power_pin_modes = MCS_POWER_LIGHT;
#if defined(CONFIG_POWEROFF)
    hal->power_modes |= MCS_POWER_DEEP | MCS_POWER_SHUTDOWN;
    hal->power_pin_modes |= MCS_POWER_DEEP;
    if (Z_GRTC_WAKE) hal->power_timer_modes |= MCS_POWER_DEEP;
#endif
    hal->power_validate = z_power_validate; hal->power_enter = z_power_enter;
#elif defined(CONFIG_POWEROFF)
    hal->power_modes = MCS_POWER_SHUTDOWN;
    hal->power_validate = z_power_validate; hal->power_enter = z_power_enter;
#endif
    hal->board = g_cfg.name ? g_cfg.name : CONFIG_BOARD;
    hal->ctx = &g_cfg;
    hal->pin_lookup = z_pin_lookup;
    hal->gpio_capture = true;
    hal->gpio_mode = z_gpio_mode;
    hal->gpio_write = z_gpio_write;
    hal->gpio_read = z_gpio_read;
    hal->gpio_irq = z_gpio_irq;
    hal->uart_open = z_uart_open;
    hal->uart_config = z_uart_config;
    hal->uart_close = z_uart_close;
    hal->uart_write = z_uart_write;
    hal->uart_read = z_uart_read;
    hal->uart_available = z_uart_available;
#if defined(CONFIG_I2C)
    hal->i2c_open = z_i2c_open;
    hal->i2c_write = z_i2c_write;
    hal->i2c_read = z_i2c_read;
    hal->i2c_write_read = z_i2c_write_read;
    hal->i2c_probe = z_i2c_probe;
#endif
#if defined(CONFIG_SPI)
    hal->spi_open = z_spi_open;
    hal->spi_transfer = z_spi_transfer;
#endif
#ifdef MCS_Z_ADC
    hal->adc_read = z_adc_read;
    hal->adc_read_mv = z_adc_read_mv;
    hal->adc_bits = g_adc[0].resolution ? g_adc[0].resolution : 12;
#endif
#ifdef MCS_Z_PWM
    hal->pwm_set = z_pwm_set;
    hal->pwm_set16 = z_pwm_set16;
    hal->pwm_stop = z_pwm_stop;
    /* Every channel starts at its inactive level (0 % duty with the devicetree polarity): the
     * driver leaves an unused pin wherever pinctrl put it, which lights an active-low LED. */
    for (int ch = 0; ch < (int)ARRAY_SIZE(g_pwm); ch++)
        if (pwm_is_ready_dt(&g_pwm[ch])) (void)z_pwm_stop(NULL, ch);
#endif
#ifdef MCS_Z_DAC
    hal->dac_write = z_dac_write;
    hal->dac_bits = MCS_ZEPHYR_DAC_BITS;
#endif
    hal->timer_start = z_timer_start;
    hal->timer_stop = z_timer_stop;
#ifdef MCS_Z_CAN
    hal->can_configure = z_can_configure;
    hal->can_close = z_can_close;
    hal->can_open = z_can_open;
    hal->can_send = z_can_send;
    hal->can_recv = z_can_recv;
#endif
#ifdef MCS_Z_I2S
    hal->i2s_open = z_i2s_open;
    hal->i2s_write = z_i2s_write;
    hal->i2s_read = z_i2s_read;
    hal->i2s_close = z_i2s_close;
#endif
#ifdef MCS_Z_MIC
    hal->mic_open = z_mic_open;
    hal->mic_read = z_mic_read;
    hal->mic_close = z_mic_close;
    hal->mic_count = mic_count();
    (void)mcs_zephyr_on_sleep(mic_sleep_hook);
#endif
#ifdef MCS_Z_EXT_FLASH_PM
    (void)mcs_zephyr_on_sleep(ext_flash_sleep_hook);
#endif
#ifdef MCS_Z_WDT
    hal->wdt_start = z_wdt_start;
    hal->wdt_feed = z_wdt_feed;
#endif
    hal->rtc_get = z_rtc_get;
    hal->rtc_set = z_rtc_set;
    hal->micros = z_micros;
    hal->delay_us = z_delay_us;
    hal->reset = z_reset;
#ifdef MCS_Z_BOOTLOADER
    hal->bootloader = z_bootloader;
#endif
    hal->unique_id = z_unique_id;
#ifdef Z_HAS_LEDSTRIP
    mcs_driver_register_default(&z_ws2812);       /* "ws2812" driver on the led-strip alias */
#endif
    hal->cpu_hz = z_cpu_hz();
#ifdef MCS_Z_NPM1300_CHARGER
    mcs_zephyr_npm1300_register();                /* "charger" driver (not part of MicroCS's HAL) */
#endif
#ifdef MCS_Z_IMU
    mcs_zephyr_imu_register();                    /* "imu" driver (not part of MicroCS's HAL) */
#endif
#ifdef MCS_Z_RADIO
    mcs_zephyr_radio_register();                  /* "radio" driver: C# Radio (proprietary 2.4 GHz / ESB) */
#endif
#if MCS_ENABLE_BLE
    mcs_ble_set(mcs_zephyr_ble());                /* C# Ble ... on the Zephyr host (CONFIG_MICROCS_BLE) */
#endif
}

/* ------------------------------------------------------------------ raw flash partition */
#if MCS_ENABLE_FLASH && defined(CONFIG_FLASH_MAP)
static int zfl_read(mcs_flash_t* f, uint32_t addr, void* buf, uint32_t n) {
    return flash_area_read((const struct flash_area*)((mcs_zephyr_flash_t*)f->ctx)->fa, addr, buf, n) ? MCS_FLASH_EIO : 0;
}
static int zfl_prog(mcs_flash_t* f, uint32_t addr, const void* buf, uint32_t n) {
    return flash_area_write((const struct flash_area*)((mcs_zephyr_flash_t*)f->ctx)->fa, addr, buf, n) ? MCS_FLASH_EPROG : 0;
}
static int zfl_erase(mcs_flash_t* f, uint32_t block) {
    const struct flash_area* fa = (const struct flash_area*)((mcs_zephyr_flash_t*)f->ctx)->fa;
#if ZEPHYR_VERSION_CODE >= ZEPHYR_VERSION(3, 7, 0)
    /* flatten = erase on NOR flash, fill with the erase value (0xFF) on memories that have no
     * erase operation (nRF54L RRAM, MRAM, FRAM) - TinyFS / YAFFS2 expect erased blocks */
    return flash_area_flatten(fa, block * f->block_size, f->block_size) ? MCS_FLASH_EPROG : 0;
#else
    return flash_area_erase(fa, block * f->block_size, f->block_size) ? MCS_FLASH_EPROG : 0;
#endif
}
int mcs_zephyr_flash_area_init(mcs_zephyr_flash_t* d, int area_id) {
    const struct flash_area* fa;
    if (flash_area_open((uint8_t)area_id, &fa) != 0) return MCS_FLASH_ENODEV;
    uint32_t bs = 4096;
#if defined(CONFIG_FLASH_PAGE_LAYOUT)
    struct flash_pages_info info;
    if (flash_get_page_info_by_offs(flash_area_get_device(fa), fa->fa_off, &info) == 0 && info.size) bs = info.size;
#endif
    while (bs < 4096 && fa->fa_size % (bs * 2) == 0) bs *= 2;     /* small pages: group to 4 KB blocks */
    if (fa->fa_size / bs < 2) { flash_area_close(fa); return MCS_FLASH_EINVAL; }
    memset(d, 0, sizeof *d);
    d->fa = fa;
    d->flash.type = MCS_FLASH_NOR;
    d->flash.page_size = 256;
    d->flash.block_size = bs;
    d->flash.block_count = fa->fa_size / bs;
    d->flash.write_size = flash_area_align(fa) > 1 ? flash_area_align(fa) : 0;
    if (d->flash.write_size > d->flash.page_size) d->flash.page_size = d->flash.write_size;
    d->flash.read = zfl_read;
    d->flash.prog = zfl_prog;
    d->flash.erase = zfl_erase;
    d->flash.ctx = d;
    return 0;
}
#endif
