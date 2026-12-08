/* MicroCS - simulated board. Deterministic so tests can assert on it. */
#include "mcs_hal.h"
#include "mcs_driver.h"
#if MCS_ENABLE_HAL
#include <string.h>
#include <stdio.h>

#define SIM ((mcs_hal_sim_t*)ctx)
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif

static void logf_(mcs_hal_sim_t* s, const char* fmt, int a, int b, int c) {
    if (!s->log) return;
    char line[96];
    int n = snprintf(line, sizeof line, fmt, a, b, c);
    if (n > 0) s->log(s->log_ud, line, (size_t)n < sizeof line ? (size_t)n : sizeof line - 1);
}
static uint32_t now_us(mcs_hal_sim_t* s) { return s->clock_us ? s->clock_us(s->clock_ud) : s->virt_us; }

/* ---------------------------------------------------------------- GPIO */
static int level(mcs_hal_sim_t* s, int pin) {
    switch (s->mode[pin]) {
    case MCS_GPIO_OUTPUT: case MCS_GPIO_OPEN_DRAIN: return s->out[pin];
    case MCS_GPIO_INPUT_PULLUP: return s->inputs[pin] == 2 ? 0 : 1;   /* 2 = driven low */
    default: return s->inputs[pin] == 1;
    }
}
static void edge(mcs_hal_sim_t* s, int pin, int before) {
    int after = level(s, pin);
    if (after == before || !s->irq[pin]) return;
    if ((after && (s->irq[pin] & MCS_GPIO_EDGE_RISING)) || (!after && (s->irq[pin] & MCS_GPIO_EDGE_FALLING)))
        if (!mcs_hal_gpio_edge(s, pin)) mcs_hal_post(MCS_HAL_EV_GPIO, pin, after);
}
static int g_mode(void* ctx, int pin, int mode) {
    if (pin < 0 || pin >= 64 || mode < 0 || mode > MCS_GPIO_ANALOG) return MCS_HAL_ENOTSUP;
    SIM->mode[pin] = (uint8_t)mode;
    logf_(SIM, "[sim] gpio %d mode %d\n", pin, mode, 0);
    return 0;
}
static int g_write(void* ctx, int pin, int v) {
    if (pin < 0 || pin >= 64) return MCS_HAL_ENOTSUP;
    int before = level(SIM, pin);
    SIM->out[pin] = (uint8_t)(v != 0);
    logf_(SIM, "[sim] gpio %d <- %d\n", pin, v != 0, 0);
    edge(SIM, pin, before);
    return 0;
}
static int g_read(void* ctx, int pin) {
    if (pin < 0 || pin >= 64) return MCS_HAL_ENOTSUP;
    return level(SIM, pin);
}
static int g_irq(void* ctx, int pin, int e) {
    if (pin < 0 || pin >= 64 || e < 0 || e > 3) return MCS_HAL_ENOTSUP;
    SIM->irq[pin] = (uint8_t)e;
    logf_(SIM, "[sim] gpio %d irq %d\n", pin, e, 0);
    return 0;
}
void mcs_hal_sim_set_input(mcs_hal_sim_t* s, int pin, int lv) {
    if (pin < 0 || pin >= 64) return;
    int before = level(s, pin);
    s->inputs[pin] = lv ? 1 : 2;
    edge(s, pin, before);
}
static int g_lookup(void* ctx, const char* name) {
    if (!strcmp(name, "LED")) return 13;
    if (!strcmp(name, "BUTTON")) return 0;
    return -1;
}

/* ---------------------------------------------------------------- UART */
static int u_open(void* ctx, int port, uint32_t baud) {
    if (port < 0 || port >= 4) return MCS_HAL_ENOTSUP;
    SIM->uart_baud[port] = baud;
    return 0;
}
static int u_config(void* ctx, int port, const mcs_uart_cfg_t* c) {
    if (port < 0 || port >= 4 || c->data_bits < 7 || c->data_bits > 9) return MCS_HAL_ENOTSUP;
    SIM->uart_baud[port] = c->baud;
    SIM->uart_cfg[port] = *c;
    return 0;
}
static int u_write(void* ctx, int port, const uint8_t* d, size_t n) {
    if (port < 0 || port >= 4) return MCS_HAL_ENOTSUP;
    size_t i = 0;
    for (; i < n; i++) {
        uint16_t next = (uint16_t)((SIM->uart_head[port] + 1) % 256);
        if (next == SIM->uart_tail[port]) break;   /* RX FIFO full: bytes dropped, like hardware */
        SIM->uart_buf[port][SIM->uart_head[port]] = d[i];
        SIM->uart_head[port] = next;
    }
    logf_(SIM, "[sim] uart%d tx %d bytes\n", port, (int)n, 0);
    if (i) mcs_hal_post(MCS_HAL_EV_UART, port, (int32_t)i);
    return (int)i;
}
static int u_avail(void* ctx, int port) {
    if (port < 0 || port >= 4) return MCS_HAL_ENOTSUP;
    return (SIM->uart_head[port] - SIM->uart_tail[port] + 256) % 256;
}
static int u_read(void* ctx, int port, uint8_t* b, size_t n, uint32_t timeout) {
    int avail = u_avail(ctx, port);
    if (avail < 0) return avail;
    size_t k = 0;
    while (k < n && SIM->uart_tail[port] != SIM->uart_head[port]) {
        b[k++] = SIM->uart_buf[port][SIM->uart_tail[port]];
        SIM->uart_tail[port] = (uint16_t)((SIM->uart_tail[port] + 1) % 256);
    }
    if (k == 0 && n && timeout) return MCS_HAL_ETIMEOUT;
    return (int)k;
}

/* ---------------------------------------------------------------- I2C OLED (SSD1306 / SH1106) */
static int oled_args(uint8_t c) {          /* argument bytes after command c */
    switch (c) {
    case 0x20: case 0x81: case 0x8D: case 0xA8: case 0xD3: case 0xD5: case 0xD9: case 0xDA: case 0xDB: case 0xAD: case 0xD6: return 1;
    case 0x21: case 0x22: case 0xA3: return 2;
    case 0x29: case 0x2A: return 5;
    case 0x26: case 0x27: return 6;
    default: return 0;
    }
}
static int oled_ramw(const mcs_sim_oled_t* o) { return o->sh1106 ? 132 : 128; }
static void oled_cmd(mcs_sim_oled_t* o) {
    uint8_t c = o->cmd[0];
    if (c <= 0x0F) { o->col = (uint8_t)((o->col & 0xF0) | c); return; }
    if (c >= 0x10 && c <= 0x1F) { o->col = (uint8_t)((o->col & 0x0F) | (c & 0x0F) << 4); return; }
    if (c >= 0xB0 && c <= 0xB7) { o->page = c & 7; return; }
    switch (c) {
    case 0x20: o->mode = o->cmd[1] & 3; break;
    case 0x21: o->col_lo = o->cmd[1] & 0x7F; o->col_hi = o->cmd[2] & 0x7F; o->col = o->col_lo; break;
    case 0x22: o->page_lo = o->cmd[1] & 7; o->page_hi = o->cmd[2] & 7; o->page = o->page_lo; break;
    case 0x81: o->contrast = o->cmd[1]; break;
    case 0xA0: case 0xA1: o->seg_remap = c & 1; break;
    case 0xA4: case 0xA5: o->all_on = c & 1; break;
    case 0xA6: case 0xA7: o->invert = c & 1; break;
    case 0xAE: case 0xAF: o->on = c & 1; break;
    case 0xC0: case 0xC8: o->com_rev = c == 0xC8; break;
    default: break;                         /* timing, charge pump, scrolling, ...: accepted, not modelled */
    }
}
static void oled_data(mcs_sim_oled_t* s, uint8_t b) {
    int ramw = oled_ramw(s);
    if (s->col < ramw && s->page < 8) s->ram[s->page][s->col] = b;
    s->bytes++;
    int last_col = (ramw - s->width) / 2 + s->width - 1, last_page = (s->height + 7) / 8 - 1;
    int frame = s->col == last_col && s->page == last_page;
    if (s->sh1106 || s->mode == 2) { if (s->col < ramw - 1) s->col++; }
    else if (s->mode == 0) {                /* horizontal: column, then page */
        if (s->col >= s->col_hi) { s->col = s->col_lo; s->page = s->page >= s->page_hi ? s->page_lo : (uint8_t)(s->page + 1); }
        else s->col++;
    } else {                                /* vertical: page, then column */
        if (s->page >= s->page_hi) { s->page = s->page_lo; s->col = s->col >= s->col_hi ? s->col_lo : (uint8_t)(s->col + 1); }
        else s->page++;
    }
    if (frame) { s->frames++; if (s->on_frame) s->on_frame(s->ud, s); }
}
static void oled_write(mcs_sim_oled_t* o, const uint8_t* d, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint8_t ctrl = d[i++];
        int single = ctrl & 0x80, data = ctrl & 0x40;
        size_t end = single ? (i + 1 < n ? i + 1 : n) : n;
        for (; i < end; i++) {
            if (data) { oled_data(o, d[i]); continue; }
            if (o->cmd_need) { o->cmd[o->cmd_n++] = d[i]; if (--o->cmd_need == 0) oled_cmd(o); continue; }
            o->cmd[0] = d[i]; o->cmd_n = 1;
            o->cmd_need = (uint8_t)oled_args(d[i]);
            if (!o->cmd_need) oled_cmd(o);
        }
        if (!single) break;
    }
}
void mcs_hal_sim_attach_oled(mcs_hal_sim_t* sim, mcs_sim_oled_t* o) {
    if (!o->addr) o->addr = 0x3C;
    if (!o->width) o->width = 128;
    if (!o->height) o->height = 64;
    memset(o->ram, 0, sizeof o->ram);
    o->col = o->page = o->col_lo = o->page_lo = 0;
    o->col_hi = (uint8_t)(oled_ramw(o) - 1 > 127 ? 127 : oled_ramw(o) - 1); o->page_hi = 7;
    o->mode = 2; o->on = 0; o->invert = 0; o->all_on = 0; o->seg_remap = 0; o->com_rev = 0; o->contrast = 0x7F;
    o->cmd_n = o->cmd_need = 0; o->frames = o->bytes = 0;
    sim->oled = o;
}
int mcs_sim_oled_pixel(const mcs_sim_oled_t* o, int x, int y) {
    if (x < 0 || y < 0 || x >= o->width || y >= o->height || !o->on) return 0;
    int ramw = oled_ramw(o), off = (ramw - o->width) / 2;
    int col = o->seg_remap ? off + x : ramw - 1 - off - x;
    int row = o->com_rev ? y : o->height - 1 - y;
    int v = o->all_on ? 1 : o->ram[row / 8][col] >> (row & 7) & 1;
    return v ^ o->invert;
}
size_t mcs_sim_oled_render(const mcs_sim_oled_t* o, char* buf, size_t cap) {
    static const char* const blk[4] = { " ", "\xE2\x96\x80", "\xE2\x96\x84", "\xE2\x96\x88" };
    size_t k = 0;
#define PUT(str) do { size_t _l = strlen(str); if (k + _l < cap) { memcpy(buf + k, str, _l); k += _l; } } while (0)
    PUT("+"); for (int x = 0; x < o->width; x++) PUT("-"); PUT("+\n");
    for (int y = 0; y < o->height; y += 2) {
        PUT("|");
        for (int x = 0; x < o->width; x++) PUT(blk[mcs_sim_oled_pixel(o, x, y) | mcs_sim_oled_pixel(o, x, y + 1) << 1]);
        PUT("|\n");
    }
    PUT("+"); for (int x = 0; x < o->width; x++) PUT("-"); PUT("+\n");
#undef PUT
    if (k < cap) buf[k] = 0;
    return k;
}

/* ---------------------------------------------------------------- I2C */
static int i_open(void* ctx, int bus, uint32_t f) { if (bus != 0) return MCS_HAL_ENOTSUP; SIM->i2c_freq = f; return 0; }
static int i_write(void* ctx, int bus, int addr, const uint8_t* d, size_t n) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    logf_(SIM, "[sim] i2c 0x%02x write %d bytes\n", addr, (int)n, 0);
    if (SIM->oled && addr == SIM->oled->addr) { oled_write(SIM->oled, d, n); return 0; }
    if (addr == 0x48) { if (n) SIM->temp_ptr = d[0]; return 0; }
    if (addr == 0x50) {
        if (!n) return 0;
        SIM->eeprom_ptr = d[0];
        for (size_t i = 1; i < n; i++) SIM->eeprom[SIM->eeprom_ptr++] = d[i];
        return 0;
    }
    if (addr == 0x68) {
        if (!n) return 0;
        SIM->reg_ptr = d[0] & 0x7F;
        for (size_t i = 1; i < n; i++) { if (SIM->reg_ptr != 0x75) SIM->regs[SIM->reg_ptr] = d[i]; SIM->reg_ptr = (SIM->reg_ptr + 1) & 0x7F; }
        return 0;
    }
    return MCS_HAL_ENODEV;
}
static int i_read(void* ctx, int bus, int addr, uint8_t* b, size_t n) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (addr == 0x48) {
        /* TMP102 layout: 12-bit two's complement, 0.0625 C/LSB, left aligned */
        int raw = (SIM->temp_centi * 16) / 100;
        uint8_t r[2] = { (uint8_t)(raw >> 4), (uint8_t)((raw & 0xF) << 4) };
        for (size_t i = 0; i < n; i++) b[i] = SIM->temp_ptr == 0 && i < 2 ? r[i] : 0;
        return 0;
    }
    if (SIM->oled && addr == SIM->oled->addr) { for (size_t i = 0; i < n; i++) b[i] = SIM->oled->on ? 0x03 : 0x43; return 0; }   /* status byte */
    if (addr == 0x50) { for (size_t i = 0; i < n; i++) b[i] = SIM->eeprom[SIM->eeprom_ptr++]; return 0; }
    if (addr == 0x68) { for (size_t i = 0; i < n; i++) { b[i] = SIM->regs[SIM->reg_ptr]; SIM->reg_ptr = (SIM->reg_ptr + 1) & 0x7F; } return 0; }
    return MCS_HAL_ENODEV;
}
static int i_probe(void* ctx, int bus, int addr) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (SIM->oled && addr == SIM->oled->addr) return 0;
    return addr == 0x48 || addr == 0x50 || addr == 0x68 ? 0 : MCS_HAL_ENODEV;
}

/* ---------------------------------------------------------------- SPI */
static int s_open(void* ctx, int bus, const mcs_spi_cfg_t* c) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    SIM->spi_cfg = *c;
    logf_(SIM, "[sim] spi%d %d Hz mode %d\n", bus, (int)c->freq_hz, c->mode);
    return 0;
}
static int s_xfer(void* ctx, int bus, const uint8_t* tx, uint8_t* rx, size_t n) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (rx && tx) memcpy(rx, tx, n);
    else if (rx) memset(rx, 0xFF, n);
    logf_(SIM, "[sim] spi%d %d bytes\n", bus, (int)n, 0);
    return 0;
}

/* ---------------------------------------------------------------- ADC / DAC / PWM */
static int a_read(void* ctx, int ch) { return ch >= 0 && ch < 16 ? SIM->adc[ch] : MCS_HAL_ENOTSUP; }
static int d_write(void* ctx, int ch, uint32_t v) {
    if (ch < 0 || ch >= 4) return MCS_HAL_ENOTSUP;
    SIM->dac[ch] = (uint16_t)v;
    logf_(SIM, "[sim] dac%d <- %d\n", ch, (int)v, 0);
    return 0;
}
static int p_set(void* ctx, int ch, uint32_t f, uint16_t d) {
    if (ch < 0 || ch >= 8) return MCS_HAL_ENOTSUP;
    SIM->pwm_freq[ch] = f; SIM->pwm_duty[ch] = d;
    SIM->pwm_duty16[ch] = (uint16_t)((uint32_t)d * 65535u / 1000u);
    logf_(SIM, "[sim] pwm%d %d Hz duty %d/1000\n", ch, (int)f, d);
    return 0;
}
static int p_set16(void* ctx, int ch, uint32_t f, uint16_t d) {
    if (ch < 0 || ch >= 8) return MCS_HAL_ENOTSUP;
    SIM->pwm_freq[ch] = f; SIM->pwm_duty16[ch] = d;
    SIM->pwm_duty[ch] = (uint16_t)(((uint32_t)d * 1000u + 32767u) / 65535u);
    logf_(SIM, "[sim] pwm%d %d Hz duty %d/65535\n", ch, (int)f, d);
    return 0;
}
#if MCS_ENABLE_WS2812
static int l_write(void* ctx, int pin, const uint8_t* d, size_t n, int order) {
    if (pin < 0 || pin >= 64) return MCS_HAL_EINVAL;
    int bpp = order == MCS_LED_GRBW ? 4 : 3;
    int first = n >= 3 ? (order == MCS_LED_RGB ? (d[0] << 16 | d[1] << 8 | d[2]) : (d[1] << 16 | d[0] << 8 | d[2])) : 0;
    logf_(SIM, "[sim] ledstrip gpio %d: %d LEDs, first #%06X\n", pin, (int)n / bpp, first);
    return 0;
}
#endif
static int p_stop(void* ctx, int ch) {
    if (ch < 0 || ch >= 8) return MCS_HAL_ENOTSUP;
    SIM->pwm_duty[ch] = SIM->pwm_duty16[ch] = 0;
    return 0;
}

/* ---------------------------------------------------------------- timers */
static int t_start(void* ctx, int id, uint32_t us, int periodic) {
    if (id < 0 || id >= 4) return MCS_HAL_ENOTSUP;
    SIM->timer_period[id] = us; SIM->timer_periodic[id] = (uint8_t)(periodic != 0);
    SIM->timer_next[id] = now_us(SIM) + us; SIM->timer_on[id] = 1; SIM->timer_fired[id] = 0;
    return 0;
}
static int t_stop(void* ctx, int id) {
    if (id < 0 || id >= 4) return MCS_HAL_ENOTSUP;
    SIM->timer_on[id] = 0;
    return 0;
}
/* timers are evaluated whenever the VM polls for events */
static void uart_rx_check(mcs_hal_sim_t* s);
static int sim_poll(void* ctx, mcs_hal_event_t* ev) {
    (void)ev;
    uart_rx_check(SIM);
    if (!SIM->clock_us) SIM->virt_us += 1000;
    uint32_t t = now_us(SIM);
    for (int i = 0; i < 4; i++) {
        if (!SIM->timer_on[i] || (int32_t)(t - SIM->timer_next[i]) < 0) continue;
        uint32_t n = 1;
        if (SIM->timer_periodic[i]) {
            n += (t - SIM->timer_next[i]) / SIM->timer_period[i];
            SIM->timer_next[i] += n * SIM->timer_period[i];
        } else SIM->timer_on[i] = 0;
        SIM->timer_fired[i] += n;
        mcs_hal_post(MCS_HAL_EV_TIMER, i, (int32_t)SIM->timer_fired[i]);
    }
    return 0;   /* events went through the shared queue */
}
/* virtual clock: each read advances it by 1 us, so busy-waits on Micros (GPIO.PulseIn, polling loops) end */
static uint32_t sim_micros(void* ctx) { return SIM->clock_us ? now_us(SIM) : SIM->virt_us++; }
static void sim_delay_us(void* ctx, uint32_t us) { if (!SIM->clock_us) SIM->virt_us += us; else { uint32_t t0 = now_us(SIM); while (now_us(SIM) - t0 < us) {} } }

/* ---------------------------------------------------------------- I2S (loopback) */
static int s2_open(void* ctx, int bus, const mcs_i2s_cfg_t* c) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    SIM->i2s_cfg = *c; SIM->i2s_len = 0;
    logf_(SIM, "[sim] i2s%d %d Hz %d bit\n", bus, (int)c->sample_rate, c->bits);
    return 0;
}
static int s2_write(void* ctx, int bus, const uint8_t* d, size_t n, uint32_t to) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    /* the simulated codec "plays" (drops) the oldest samples when the FIFO is full,
     * like a DMA stream that keeps draining; the newest data stays for loopback reads */
    size_t cap = sizeof SIM->i2s_buf, k = n < cap ? n : cap;
    if (SIM->i2s_len + k > cap) {
        size_t drop = SIM->i2s_len + k - cap;
        memmove(SIM->i2s_buf, SIM->i2s_buf + drop, SIM->i2s_len - drop);
        SIM->i2s_len = (uint16_t)(SIM->i2s_len - drop);
    }
    memcpy(SIM->i2s_buf + SIM->i2s_len, d, k);
    SIM->i2s_len = (uint16_t)(SIM->i2s_len + k);
    (void)to;
    return (int)k;
}
static int s2_read(void* ctx, int bus, uint8_t* b, size_t n, uint32_t to) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    size_t k = n < SIM->i2s_len ? n : SIM->i2s_len;
    memcpy(b, SIM->i2s_buf, k);
    memmove(SIM->i2s_buf, SIM->i2s_buf + k, SIM->i2s_len - k);
    SIM->i2s_len = (uint16_t)(SIM->i2s_len - k);
    return (int)k;
}

/* ---------------------------------------------------------------- microphone (tone) */
/* 1 kHz square-ish tone from a 16-entry table, +100 DC like a real PDM mic, exact and repeatable */
static const int16_t mic_wave[16] = { 0, 3061, 5657, 7391, 8000, 7391, 5657, 3061,
                                      0, -3061, -5657, -7391, -8000, -7391, -5657, -3061 };
static int m_open(void* ctx, int mic, const mcs_mic_cfg_t* c) {
    if (mic != 0) return MCS_HAL_ENOTSUP;
    SIM->mic_cfg = *c; SIM->mic_on = 1; SIM->mic_pos = 0;
    logf_(SIM, "[sim] mic%d %d Hz %d ch\n", mic, (int)c->sample_rate, c->channels);
    return 0;
}
static int m_read(void* ctx, int mic, uint8_t* b, size_t n, uint32_t to) {
    (void)to;
    if (mic != 0) return MCS_HAL_ENOTSUP;
    if (!SIM->mic_on) return MCS_HAL_ERR;
    size_t samples = n / 2;
    for (size_t i = 0; i < samples; i++) {
        uint32_t frame = SIM->mic_pos / SIM->mic_cfg.channels;
        /* 16 table steps per period at 16 kHz = 1 kHz; other rates scale the step */
        uint32_t idx = (uint32_t)((uint64_t)frame * 16000u / SIM->mic_cfg.sample_rate) & 15u;
        int32_t v = mic_wave[idx] + 100;
        if (SIM->mic_cfg.channels == 2 && (SIM->mic_pos & 1)) v = -v / 2;   /* right channel differs */
        b[2 * i] = (uint8_t)(v & 255); b[2 * i + 1] = (uint8_t)((v >> 8) & 255);
        SIM->mic_pos++;
    }
    return (int)(samples * 2);
}
static int m_close(void* ctx, int mic) {
    if (mic != 0) return MCS_HAL_ENOTSUP;
    SIM->mic_on = 0;
    return 0;
}

/* ---------------------------------------------------------------- QSPI NOR flash */
static int q_open(void* ctx, int bus, uint32_t f) { return bus == 0 ? 0 : MCS_HAL_ENOTSUP; }
static int q_cmd(void* ctx, int bus, const mcs_qspi_cmd_t* c, const uint8_t* tx, uint8_t* rx, size_t n) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    uint32_t a = c->address % MCS_HAL_SIM_FLASH;
    switch (c->instruction) {
    case 0x9F: { static const uint8_t id[3] = { 0xEF, 0x40, 0x16 }; for (size_t i = 0; i < n; i++) rx[i] = i < 3 ? id[i] : 0; return 0; }
    case 0x05: for (size_t i = 0; i < n; i++) rx[i] = (uint8_t)(SIM->flash_wel << 1); return 0;
    case 0x06: SIM->flash_wel = 1; return 0;
    case 0x04: SIM->flash_wel = 0; return 0;
    case 0x03: case 0x0B: case 0x3B: case 0x6B: case 0xBB: case 0xEB:
        if (!rx) return MCS_HAL_EINVAL;
        for (size_t i = 0; i < n; i++) rx[i] = SIM->flash[(a + i) % MCS_HAL_SIM_FLASH];
        return 0;
    case 0x02: case 0x32:
        if (!SIM->flash_wel || !tx) return MCS_HAL_ERR;
        for (size_t i = 0; i < n && i < 256; i++) SIM->flash[(a & ~0xFFu) + ((a + i) & 0xFF)] &= tx[i];   /* page wrap, NOR AND */
        SIM->flash_wel = 0; return 0;
    case 0x20:
        if (!SIM->flash_wel) return MCS_HAL_ERR;
        memset(SIM->flash + (a & ~0xFFFu) % MCS_HAL_SIM_FLASH, 0xFF, MCS_HAL_SIM_FLASH < 4096 ? MCS_HAL_SIM_FLASH : 4096);
        SIM->flash_wel = 0; return 0;
    default: return MCS_HAL_ENOTSUP;
    }
}

/* ---------------------------------------------------------------- CAN (loopback) */
static int c_open(void* ctx, int bus, uint32_t rate) { return bus == 0 ? 0 : MCS_HAL_ENOTSUP; }
static int c_configure(void* ctx, int bus, const mcs_can_config_t* cfg) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (cfg->tx != -1 || cfg->rx != -1 || cfg->opts.n) return MCS_HAL_ENOTSUP;
    if (!cfg->bitrate || cfg->bitrate > 1000000 || cfg->mode > MCS_CAN_LOOPBACK) return MCS_HAL_EINVAL;
    SIM->can_head = SIM->can_count = 0; return 0;
}
static int c_close(void* ctx, int bus) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    SIM->can_head = SIM->can_count = 0; return 0;
}
static int c_send(void* ctx, int bus, const mcs_can_frame_t* f, uint32_t to) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (SIM->can_count >= 8) return MCS_HAL_EBUSY;
    SIM->can_q[(SIM->can_head + SIM->can_count) % 8] = *f;
    SIM->can_count++;
    return 0;
}
static int c_recv(void* ctx, int bus, mcs_can_frame_t* f, uint32_t to) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (!SIM->can_count) return MCS_HAL_ETIMEOUT;
    *f = SIM->can_q[SIM->can_head];
    SIM->can_head = (uint8_t)((SIM->can_head + 1) % 8); SIM->can_count--;
    return 0;
}

/* ---------------------------------------------------------------- v3: configuration */
static const mcs_hal_option_t sim_options[] = {
    { "GPIO", "slew_boost", 0, 1, "faster edges (simulated)" },
    { "UART", "fifo_threshold", 1, 127, "RX interrupt level in bytes" },
    { "I2C", "timing", 0, 0x7FFFFFFF, "raw timing register value (like STM32 TIMINGR)" },
    { "SPI", "queue_size", 1, 16, "transactions queued in the driver" },
    { "QSPI", "prescaler", 0, 255, "clock divider instead of Frequency" },
    { "PWM", "timer", 0, 3, "hardware timer feeding the channel" },
    { "ADC", "channel_gain", 1, 8, "programmable gain" },
    { NULL, NULL, 0, 0, NULL }
};
static int bad(const char* why) { mcs_hal_error(why); return MCS_HAL_EINVAL; }
static int gc_configure(void* ctx, int pin, const mcs_gpio_config_t* c) {
    if (pin < 0 || pin >= 64 || c->mode > MCS_GPIO_ANALOG) return MCS_HAL_ENOTSUP;
    if (c->drive_ma && c->drive_ma != 2 && c->drive_ma != 4 && c->drive_ma != 8 && c->drive_ma != 12) return bad("DriveMilliamps: 2, 4, 8 or 12");
    if (c->alternate > 15) return bad("Alternate: 0..15");
    if (c->pull == MCS_PULL_BOTH) { mcs_hal_error("Pull = Both"); return MCS_HAL_ENOTSUP; }
    int mode = c->mode;
    if (mode == MCS_GPIO_INPUT && c->pull == MCS_PULL_UP) mode = MCS_GPIO_INPUT_PULLUP;
    if (mode == MCS_GPIO_INPUT && c->pull == MCS_PULL_DOWN) mode = MCS_GPIO_INPUT_PULLDOWN;
    if ((mode == MCS_GPIO_INPUT_PULLUP || mode == MCS_GPIO_INPUT_PULLDOWN) && c->pull == MCS_PULL_NONE) mode = MCS_GPIO_INPUT;
    SIM->gpio_cfg = *c; SIM->gpio_cfg_pin = pin;
    if (c->initial >= 0) SIM->out[pin] = (uint8_t)c->initial;
    SIM->mode[pin] = (uint8_t)mode;
    logf_(SIM, "[sim] gpio %d configure mode %d drive %d\n", pin, mode, c->drive_ma);
    return 0;
}
static int uc_configure(void* ctx, int port, const mcs_uart_config_t* c) {
    if (port < 0 || port >= 4) return MCS_HAL_ENOTSUP;
    if (c->frame.data_bits < 7) return bad("DataBits: 7, 8 or 9");
    SIM->uart_full[port] = *c;
    SIM->uart_cfg[port] = c->frame;
    SIM->uart_baud[port] = c->frame.baud;
    logf_(SIM, "[sim] uart%d configure %d baud tx %d\n", port, (int)c->frame.baud, c->tx);
    return 0;
}
static int ic_configure(void* ctx, int bus, const mcs_i2c_config_t* c) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (c->freq_hz > 1000000) return bad("Frequency: up to 1 MHz");
    SIM->i2c_cfg = *c;
    SIM->i2c_freq = c->freq_hz;
    logf_(SIM, "[sim] i2c%d configure %d Hz sda %d\n", bus, (int)c->freq_hz, c->sda);
    return 0;
}
static int sc_configure(void* ctx, int bus, const mcs_spi_config_t* c) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (c->bus.bits != 8 && c->bus.bits != 16) return bad("Bits: 8 or 16");
    SIM->spi_full = *c;
    SIM->spi_cfg = c->bus;
    logf_(SIM, "[sim] spi%d configure %d Hz sck %d\n", bus, (int)c->bus.freq_hz, c->sck);
    return 0;
}
static int qc_configure(void* ctx, int bus, const mcs_qspi_config_t* c) {
    if (bus != 0) return MCS_HAL_ENOTSUP;
    if (c->mode != 0 && c->mode != 3) return bad("Mode: 0 or 3");
    SIM->qspi_cfg = *c;
    return 0;
}
static int pc_configure(void* ctx, int ch, const mcs_pwm_config_t* c) {
    if (ch < 0 || ch >= 8) return MCS_HAL_ENOTSUP;
    if (c->resolution_bits > 16) return bad("ResolutionBits: up to 16");
    SIM->pwm_cfg = *c;
    if (c->freq_hz) SIM->pwm_freq[ch] = c->freq_hz;
    return 0;
}
static int ac_configure(void* ctx, int ch, const mcs_adc_config_t* c) {
    if (ch < 0 || ch >= 16) return MCS_HAL_ENOTSUP;
    if (c->resolution_bits && c->resolution_bits != 12) { mcs_hal_error("ResolutionBits: 12 only"); return MCS_HAL_ENOTSUP; }
    SIM->adc_cfg = *c;
    return 0;
}

/* ---------------------------------------------------------------- v3: DMA (completes at the next event poll) */
static void dma_done(mcs_hal_sim_t* s, int id, int rc) {
    s->dma_started++;
    if (rc > 0) s->dma_bytes += (uint32_t)rc;
    logf_(s, "[sim] dma %d done %d\n", id, rc, 0);
    mcs_hal_post(MCS_HAL_EV_DMA, id, rc);
}
static int sa_xfer(void* ctx, int bus, const uint8_t* tx, uint8_t* rx, size_t n, int id) {
    int rc = s_xfer(ctx, bus, tx, rx, n);
    if (rc < 0) return rc;
    dma_done(SIM, id, (int)n);
    return 0;
}
static int ia_xfer(void* ctx, int bus, int addr, const uint8_t* tx, size_t tn, uint8_t* rx, size_t rn, int id) {
    int rc = 0;
    if (tn || !rn) rc = i_write(ctx, bus, addr, tx, tn);
    if (rc >= 0 && rn) rc = i_read(ctx, bus, addr, rx, rn);
    if (rc == MCS_HAL_ENOTSUP) return rc;
    dma_done(SIM, id, rc < 0 ? rc : (int)(tn + rn));   /* a NACK arrives with the completion, like hardware */
    return 0;
}
static int ua_write(void* ctx, int port, const uint8_t* d, size_t n, int id) {
    int rc = u_write(ctx, port, d, n);
    if (rc < 0) return rc;
    dma_done(SIM, id, rc);
    return 0;
}
static void uart_rx_check(mcs_hal_sim_t* s) {
    if (!s->uart_rx_buf) return;
    while (s->uart_rx_got < s->uart_rx_len && s->uart_tail[s->uart_rx_port] != s->uart_head[s->uart_rx_port]) {
        int p = s->uart_rx_port;
        s->uart_rx_buf[s->uart_rx_got++] = s->uart_buf[p][s->uart_tail[p]];
        s->uart_tail[p] = (uint16_t)((s->uart_tail[p] + 1) % 256);
    }
    if (s->uart_rx_got == s->uart_rx_len) { s->uart_rx_buf = NULL; dma_done(s, s->uart_rx_id, (int)s->uart_rx_len); }
}
static int ua_read(void* ctx, int port, uint8_t* b, size_t n, int id) {
    if (port < 0 || port >= 4) return MCS_HAL_ENOTSUP;
    if (SIM->uart_rx_buf) return MCS_HAL_EBUSY;
    SIM->uart_rx_buf = b; SIM->uart_rx_len = (uint32_t)n; SIM->uart_rx_got = 0;
    SIM->uart_rx_port = port; SIM->uart_rx_id = id;
    uart_rx_check(SIM);
    return 0;
}
static int qa_cmd(void* ctx, int bus, const mcs_qspi_cmd_t* c, const uint8_t* tx, uint8_t* rx, size_t n, int id) {
    int rc = q_cmd(ctx, bus, c, tx, rx, n);
    if (rc < 0) return rc;
    dma_done(SIM, id, (int)n);
    return 0;
}
static int dm_copy(void* ctx, void* dst, const void* src, size_t n, unsigned flags, int id) {
    if (flags & MCS_DMA_SRC_FIXED) memset(dst, *(const uint8_t*)src, n);
    else memmove(dst, src, n);
    dma_done(SIM, id, (int)n);
    return 0;
}
static int dm_abort(void* ctx, int id) {
    if (SIM->uart_rx_buf && SIM->uart_rx_id == id) { SIM->uart_rx_buf = NULL; return 0; }
    return MCS_HAL_ERR;          /* everything else has already finished */
}

/* ---------------------------------------------------------------- system */
static int w_start(void* ctx, uint32_t ms) { SIM->wdt_timeout = ms; return 0; }
static int w_feed(void* ctx) { SIM->wdt_feeds++; return 0; }
static int r_get(void* ctx, uint32_t* t) { *t = SIM->rtc_base + now_us(SIM) / 1000000u; return 0; }
static int r_set(void* ctx, uint32_t t) { SIM->rtc_base = t - now_us(SIM) / 1000000u; return 0; }
static int sys_reset(void* ctx) { SIM->reset_requested = 1; logf_(SIM, "[sim] reset\n", 0, 0, 0); return 0; }
static int sys_uid(void* ctx, uint8_t* b, size_t cap) {
    static const uint8_t id[8] = { 0x4D, 0x43, 0x53, 0x2D, 0x53, 0x49, 0x4D, 0x31 };
    size_t n = cap < 8 ? cap : 8;
    memcpy(b, id, n);
    return (int)n;
}

static int sim_power_validate(void* ctx, int mode, uint32_t ms, int pin, int high) {
    (void)ctx; (void)mode; (void)ms; (void)high;
    return pin >= -1 && pin < 64 ? 0 : MCS_HAL_EINVAL;
}
static int sim_power_enter(void* ctx, int mode, uint32_t ms, int pin, int high) {
    SIM->power_mode = mode; SIM->power_ms = ms;
    SIM->power_pin = pin; SIM->power_high = high; SIM->power_calls++;
    SIM->virt_us += ms * 1000u;
    return 0; /* simulation deliberately returns even for deep/shutdown */
}

void mcs_hal_sim_init(mcs_hal_t* h, mcs_hal_sim_t* s) {
    mcs_write_fn log = s->log; void* lud = s->log_ud;
    uint32_t (*clk)(void*) = s->clock_us; void* cud = s->clock_ud;
    memset(s, 0, sizeof *s);
    s->log = log; s->log_ud = lud; s->clock_us = clk; s->clock_ud = cud;
    s->temp_centi = 2500;
    s->regs[0x75] = 0x68;
    for (int i = 0; i < 16; i++) s->adc[i] = (uint16_t)(i * 256 + 100);
    memset(s->flash, 0xFF, sizeof s->flash);
    memset(h, 0, sizeof *h);
    h->board = "sim";
    h->power_modes = h->power_pin_modes = MCS_POWER_LIGHT | MCS_POWER_DEEP | MCS_POWER_SHUTDOWN;
    h->power_timer_modes = MCS_POWER_LIGHT | MCS_POWER_DEEP;
    h->power_validate = sim_power_validate; h->power_enter = sim_power_enter;
    h->ctx = s;
    h->gpio_capture = true;
    h->gpio_mode = g_mode; h->gpio_write = g_write; h->gpio_read = g_read; h->gpio_irq = g_irq; h->pin_lookup = g_lookup;
    h->uart_open = u_open; h->uart_config = u_config; h->uart_write = u_write; h->uart_read = u_read; h->uart_available = u_avail;
    h->i2c_open = i_open; h->i2c_write = i_write; h->i2c_read = i_read; h->i2c_probe = i_probe;
    h->spi_open = s_open; h->spi_transfer = s_xfer;
    h->adc_read = a_read; h->adc_bits = 12; h->adc_vref_mv = 3300;
    h->dac_write = d_write; h->dac_bits = 12;
    h->pwm_set = p_set; h->pwm_set16 = p_set16; h->pwm_stop = p_stop;
    h->timer_start = t_start; h->timer_stop = t_stop;
    h->i2s_open = s2_open; h->i2s_write = s2_write; h->i2s_read = s2_read;
    h->mic_open = m_open; h->mic_read = m_read; h->mic_close = m_close; h->mic_count = 1;
    h->qspi_open = q_open; h->qspi_command = q_cmd;
    h->can_configure = c_configure; h->can_close = c_close; h->can_open = c_open; h->can_send = c_send; h->can_recv = c_recv;
    h->wdt_start = w_start; h->wdt_feed = w_feed;
    h->rtc_get = r_get; h->rtc_set = r_set;
#if MCS_ENABLE_WS2812
    static const mcs_ws2812_ops_t ws_ops = { l_write };
    static mcs_driver_t ws = MCS_WS2812_DRIVER(&ws_ops, NULL);
    ws.ctx = s;                                   /* the "ws2812" driver logs frames */
    mcs_driver_register(&ws);
#endif
    h->micros = sim_micros; h->delay_us = sim_delay_us; h->reset = sys_reset; h->unique_id = sys_uid;
    h->cpu_hz = 160000000u;
    h->poll_event = sim_poll;
    /* v3 */
    h->gpio_configure = gc_configure; h->uart_configure = uc_configure; h->i2c_configure = ic_configure;
    h->spi_configure = sc_configure; h->qspi_configure = qc_configure; h->pwm_configure = pc_configure;
    h->adc_configure = ac_configure; h->options = sim_options;
    h->dma_channels = 4; h->dma_align = 4;
    h->dma_copy = dm_copy; h->dma_abort = dm_abort;
    h->spi_transfer_async = sa_xfer; h->i2c_transfer_async = ia_xfer; h->uart_write_async = ua_write;
    h->uart_read_async = ua_read; h->qspi_command_async = qa_cmd;
}
#endif
