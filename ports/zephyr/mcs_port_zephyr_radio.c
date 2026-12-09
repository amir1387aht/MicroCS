/* C# `Radio` class: the nRF radio's own 2.4 GHz modes - see mcs_port_zephyr_radio.h.
 *
 *   Radio.Open(channel[, kbps[, mode]])   channel 0..100 (2400 + channel MHz), kbps Radio.Rate1M
 *                                         (default Radio.Rate2M), Radio.Rate4M, Radio.Rate250K
 *                                         where the chip has them; mode Radio.Esb (default) or
 *                                         Radio.Raw. Throws while Bluetooth LE is enabled.
 *   Radio.Close()                         radio off, clock released (Ble.Enable works again)
 *   Radio.Send(data) -> bool              ESB: true once the receiver acknowledged it (Retries
 *                                         retransmissions, RetryDelay us apart); Raw: sent
 *   Radio.SendNoAck(data)                 ESB: send once, no acknowledgement awaited; Raw: Send
 *   Radio.Receive([timeoutMs]) -> byte[]  the oldest received packet, null after the timeout
 *                                         (0 = do not wait); starts listening if needed
 *   Radio.StartListening() / StopListening() / Listening / Available / Dropped
 *   Radio.SetAckPayload(data)             ESB receiver: payload carried by the next
 *                                         acknowledgement (max 32 bytes; null clears)
 *   Radio.AckData                         ESB sender: payload of the last acknowledgement, or null
 *   Radio.Attempts / Rssi / ChannelRssi(channel) / MaxPayload / IsOpen / Mode
 *   Radio.Channel, Bitrate, TxPower (dBm), Address (byte[3..5]), Crc (0, 1, 2 bytes), Retries,
 *   RetryDelay (us)                       settable before or after Open
 *
 * ESB (Enhanced ShockBurst, dynamic payload length) is the packet format of Nordic's nRF24L01+
 * and of the nRF Connect SDK `esb` library: preamble, 3..5 address bytes, a 9-bit header (6-bit
 * length, 2-bit packet ID, no-ack bit), 0..32 payload bytes, CRC-16 (CCITT, init 0xFFFF, over the
 * address). Radio.Address = the SDK's base address 0 bytes (esb_set_base_address_0) followed
 * by the pipe-0 prefix (esb_set_prefixes), converted to the radio's order the way the SDK does it;
 * the default E7 E7 E7 E7 E7 is also the nRF24L01+ default. Defaults as the SDK library: 3 retransmissions 600 us apart, 130 us
 * ramp-up (no fast ramp-up, so nRF24L01+ parts keep up). The receiver acknowledges every packet
 * (the SDK's default, selective auto-ack off), drops a retransmission it already has (same
 * packet ID and CRC) but acknowledges it again, and with its queue full does not acknowledge,
 * so the sender retries later.
 * Raw: preamble, address, an 8-bit length, 0..MCS_ZEPHYR_RADIO_MAX_RAW bytes, CRC - no
 * acknowledgements, no retransmissions (broadcasts, other proprietary formats).
 *
 * Receiving runs on the radio interrupt with hardware shortcuts: the acknowledgement leaves
 * 130 us after the packet, as an nRF24L01+ sends it, whatever the script is doing; packets wait
 * in a queue of MCS_ZEPHYR_RADIO_QUEUE. The interrupt line is the Bluetooth controller's when BLE
 * is on: both are connected at run time (CONFIG_DYNAMIC_INTERRUPTS, and for Zephyr's controller
 * CONFIG_BT_CTLR_DYNAMIC_INTERRUPTS + CONFIG_DYNAMIC_DIRECT_INTERRUPTS - selected by
 * CONFIG_MICROCS_RADIO). Sending is polled on the calling thread with interrupts masked for one
 * attempt at a time (packet + acknowledgement window, ~1 ms).
 * Power.DeepSleep / Shutdown / Pmic.Hibernate close the radio first.
 */
#include "mcs_port_zephyr_radio.h"
#include <zephyr/kernel.h>
#include <zephyr/irq.h>
#include <zephyr/devicetree.h>
#include <string.h>
#include "mcs_driver.h"
#include "mcs_port_zephyr.h"

#define NATIVE(name) static mcs_value_t name(mcs_vm_t* vm, mcs_value_t self, int argc, mcs_value_t* argv)

#if DT_NODE_EXISTS(DT_NODELABEL(radio)) && defined(CONFIG_DYNAMIC_INTERRUPTS) && \
    (!defined(CONFIG_BT_LL_SW_SPLIT) || !defined(CONFIG_BT) || \
     (defined(CONFIG_BT_CTLR_DYNAMIC_INTERRUPTS) && defined(CONFIG_DYNAMIC_DIRECT_INTERRUPTS)))

#include <hal/nrf_radio.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>
#if !defined(CONFIG_CLOCK_CONTROL_NRF)
#include <hal/nrf_clock.h>
#endif
#if defined(CONFIG_BT)
#include <zephyr/bluetooth/bluetooth.h>
#endif
#if defined(CONFIG_NRF_SYS_EVENT)
#include <nrf_sys_event.h>
#endif

#ifndef MCS_ZEPHYR_RADIO_QUEUE
#define MCS_ZEPHYR_RADIO_QUEUE 8         /* received packets waiting for Radio.Receive */
#endif
#ifndef MCS_ZEPHYR_RADIO_MAX_RAW
#define MCS_ZEPHYR_RADIO_MAX_RAW 252     /* largest Raw payload (8-bit length field) */
#endif
#ifndef MCS_ZEPHYR_RADIO_IRQ_PRIO
#define MCS_ZEPHYR_RADIO_IRQ_PRIO 1
#endif
#define ESB_MAX 32                       /* 6-bit length: nRF24L01+ / SDK default */
#define R_IRQN DT_IRQN(DT_NODELABEL(radio))
#define RAMP_US 140                      /* legacy TX / RX ramp-up (129 / 124 us) + margin */

#if defined(CONFIG_SOC_SERIES_NRF54L) || defined(CONFIG_SOC_SERIES_NRF54LX) || defined(CONFIG_SOC_COMPATIBLE_NRF54LX)
#define R_54L 1
#else
#define R_54L 0
#endif
/* nRF54L: PHYEND marks the last bit on air (END is the end of the RAM access) */
#if R_54L && defined(RADIO_SHORTS_PHYEND_DISABLE_Msk)
#define R_EVENT_END NRF_RADIO_EVENT_PHYEND
#define R_SHORT_END_DISABLE NRF_RADIO_SHORT_PHYEND_DISABLE_MASK
#else
#define R_EVENT_END NRF_RADIO_EVENT_END
#define R_SHORT_END_DISABLE NRF_RADIO_SHORT_END_DISABLE_MASK
#endif
#if defined(RADIO_SHORTS_DISABLED_RSSISTOP_Msk)
#define R_SHORTS_RSSI (NRF_RADIO_SHORT_ADDRESS_RSSISTART_MASK | NRF_RADIO_SHORT_DISABLED_RSSISTOP_MASK)
#else
#define R_SHORTS_RSSI NRF_RADIO_SHORT_ADDRESS_RSSISTART_MASK
#endif
#if defined(RADIO_INTENSET_RSSIEND_Msk) || defined(RADIO_INTENSET00_RSSIEND_Msk)
#define R_HAS_RSSIEND 1
#else
#define R_HAS_RSSIEND 0
#endif

enum { MODE_ESB = 0, MODE_RAW = 1 };
enum { ST_RX = 0, ST_ACK = 1 };

typedef struct { uint8_t len; int8_t rssi; uint8_t data[MCS_ZEPHYR_RADIO_MAX_RAW]; } r_pkt_t;

static struct {
    bool open, clk_on;
    volatile bool listening;
    uint8_t mode, crc, addr_len, retries, pid;
    volatile uint8_t isr_state;
    uint8_t addr[5];
    uint16_t channel, kbps, retry_us;
    int8_t txpower, rssi;
    /* ESB receiver: duplicate filter, payload for the next acknowledgement */
    bool have_last;
    uint8_t last_pid;
    uint32_t last_crc;
    volatile uint8_t ack_len;
    volatile bool ack_sent;
    /* last Send */
    int attempts;
    int16_t ack_data_len;                /* -1 = no payload */
    volatile uint32_t dropped;
} g_r = {
    .crc = 2, .addr_len = 5, .addr = { 0xE7, 0xE7, 0xE7, 0xE7, 0xE7 },
    .retries = 3, .channel = 2, .kbps = 2000, .retry_us = 600, .txpower = 0,
    .ack_data_len = -1,
};
static uint8_t g_ack_payload[ESB_MAX];
static uint8_t g_ack_data[ESB_MAX];
static uint8_t g_rxbuf[2 + MCS_ZEPHYR_RADIO_MAX_RAW] __aligned(4);
static uint8_t g_txbuf[2 + MCS_ZEPHYR_RADIO_MAX_RAW] __aligned(4);
static uint8_t g_ackbuf[2 + ESB_MAX] __aligned(4);
static r_pkt_t g_q[MCS_ZEPHYR_RADIO_QUEUE];
static volatile uint8_t g_q_head, g_q_count;
static K_SEM_DEFINE(g_rx_sem, 0, MCS_ZEPHYR_RADIO_QUEUE);
static K_MUTEX_DEFINE(g_r_lock);

bool mcs_zephyr_radio_active(void) { return g_r.open; }

/* ------------------------------------------------------------ clock, constant latency */
/* The radio needs the HFXO; requested the way Zephyr's own Bluetooth controller does it */
struct r_clk_req { struct onoff_client cli; struct k_sem sem; };
static struct r_clk_req g_clk;
#if !defined(CONFIG_CLOCK_CONTROL_NRF)
#if DT_HAS_COMPAT_STATUS_OKAY(nordic_nrf_clock_hfclk) || DT_HAS_COMPAT_STATUS_OKAY(nordic_nrf_clock_xo)
#define R_CLK_DEV DEVICE_DT_GET_ONE(COND_CODE_1(NRF_CLOCK_HAS_HFCLK, (nordic_nrf_clock_hfclk), (nordic_nrf_clock_xo)))
#endif
#endif
static void r_clk_ready(struct onoff_manager* mgr, struct onoff_client* cli, uint32_t state, int res) {
    ARG_UNUSED(mgr); ARG_UNUSED(state); ARG_UNUSED(res);
    struct r_clk_req* r = CONTAINER_OF(cli, struct r_clk_req, cli);
    k_sem_give(&r->sem);
}
static int r_hfclk_on(void) {
    if (g_r.clk_on) return 0;
    k_sem_init(&g_clk.sem, 0, 1);
    sys_notify_init_callback(&g_clk.cli.notify, r_clk_ready);
#if defined(CONFIG_CLOCK_CONTROL_NRF)
    struct onoff_manager* mgr = z_nrf_clock_control_get_onoff(CLOCK_CONTROL_NRF_SUBSYS_HF);
    int err = onoff_request(mgr, &g_clk.cli);
    if (err < 0) return err;
    if (k_sem_take(&g_clk.sem, K_MSEC(50)) != 0) { (void)onoff_cancel_or_release(mgr, &g_clk.cli); return -ETIMEDOUT; }
#elif defined(R_CLK_DEV)
    if (!device_is_ready(R_CLK_DEV)) return -ENODEV;
    int err = nrf_clock_control_request(R_CLK_DEV, NULL, &g_clk.cli);
    if (err < 0) return err;
    if (k_sem_take(&g_clk.sem, K_MSEC(50)) != 0) { (void)nrf_clock_control_cancel_or_release(R_CLK_DEV, NULL, &g_clk.cli); return -ETIMEDOUT; }
#else
    return -ENOTSUP;
#endif
    g_r.clk_on = true;
    return 0;
}
static void r_hfclk_off(void) {
    if (!g_r.clk_on) return;
    g_r.clk_on = false;
#if defined(CONFIG_CLOCK_CONTROL_NRF)
    (void)onoff_release(z_nrf_clock_control_get_onoff(CLOCK_CONTROL_NRF_SUBSYS_HF));
#elif defined(R_CLK_DEV)
    (void)nrf_clock_control_release(R_CLK_DEV, NULL);
#endif
}
/* nRF54L: the radio runs in constant-latency mode (as the Bluetooth controller sets it) */
static void r_constlat(bool on) {
#if R_54L
#if defined(CONFIG_NRF_SYS_EVENT)
    if (on) (void)nrf_sys_event_request_global_constlat();
    else (void)nrf_sys_event_release_global_constlat();
#else
    if (on) NRF_POWER->TASKS_CONSTLAT = 1U;
    else NRF_POWER->TASKS_LOWPWR = 1U;
#endif
#else
    ARG_UNUSED(on);
#endif
}

/* ------------------------------------------------------------ register setup */
static uint8_t bitrev8(uint8_t b) {
    b = (uint8_t)((b & 0xF0) >> 4 | (b & 0x0F) << 4);
    b = (uint8_t)((b & 0xCC) >> 2 | (b & 0x33) << 2);
    return (uint8_t)((b & 0xAA) >> 1 | (b & 0x55) << 1);
}
static int r_mode_reg(uint16_t kbps, uint32_t* out) {
    switch (kbps) {
    case 1000: *out = RADIO_MODE_MODE_Nrf_1Mbit; return 0;
    case 2000: *out = RADIO_MODE_MODE_Nrf_2Mbit; return 0;
#if defined(RADIO_MODE_MODE_Nrf_250Kbit)
    case 250: *out = RADIO_MODE_MODE_Nrf_250Kbit; return 0;
#endif
#if defined(RADIO_MODE_MODE_Nrf_4Mbit_0BT6)
    case 4000: *out = RADIO_MODE_MODE_Nrf_4Mbit_0BT6; return 0;
#elif defined(RADIO_MODE_MODE_Nrf_4Mbit0_5)
    case 4000: *out = RADIO_MODE_MODE_Nrf_4Mbit0_5; return 0;
#endif
    default: return -EINVAL;
    }
}
/* TX power steps of this chip, strongest first */
static const struct { int8_t dbm; uint32_t reg; } g_txp[] = {
#if defined(RADIO_TXPOWER_TXPOWER_Pos10dBm)
    { 10, RADIO_TXPOWER_TXPOWER_Pos10dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos9dBm)
    { 9, RADIO_TXPOWER_TXPOWER_Pos9dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos8dBm)
    { 8, RADIO_TXPOWER_TXPOWER_Pos8dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos7dBm)
    { 7, RADIO_TXPOWER_TXPOWER_Pos7dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos6dBm)
    { 6, RADIO_TXPOWER_TXPOWER_Pos6dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos5dBm)
    { 5, RADIO_TXPOWER_TXPOWER_Pos5dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos4dBm)
    { 4, RADIO_TXPOWER_TXPOWER_Pos4dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos3dBm)
    { 3, RADIO_TXPOWER_TXPOWER_Pos3dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos2dBm)
    { 2, RADIO_TXPOWER_TXPOWER_Pos2dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Pos1dBm)
    { 1, RADIO_TXPOWER_TXPOWER_Pos1dBm },
#endif
    { 0, RADIO_TXPOWER_TXPOWER_0dBm },
#if defined(RADIO_TXPOWER_TXPOWER_Neg1dBm)
    { -1, RADIO_TXPOWER_TXPOWER_Neg1dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg2dBm)
    { -2, RADIO_TXPOWER_TXPOWER_Neg2dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg3dBm)
    { -3, RADIO_TXPOWER_TXPOWER_Neg3dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg4dBm)
    { -4, RADIO_TXPOWER_TXPOWER_Neg4dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg5dBm)
    { -5, RADIO_TXPOWER_TXPOWER_Neg5dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg6dBm)
    { -6, RADIO_TXPOWER_TXPOWER_Neg6dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg7dBm)
    { -7, RADIO_TXPOWER_TXPOWER_Neg7dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg8dBm)
    { -8, RADIO_TXPOWER_TXPOWER_Neg8dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg9dBm)
    { -9, RADIO_TXPOWER_TXPOWER_Neg9dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg10dBm)
    { -10, RADIO_TXPOWER_TXPOWER_Neg10dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg12dBm)
    { -12, RADIO_TXPOWER_TXPOWER_Neg12dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg14dBm)
    { -14, RADIO_TXPOWER_TXPOWER_Neg14dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg16dBm)
    { -16, RADIO_TXPOWER_TXPOWER_Neg16dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg18dBm)
    { -18, RADIO_TXPOWER_TXPOWER_Neg18dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg20dBm)
    { -20, RADIO_TXPOWER_TXPOWER_Neg20dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg22dBm)
    { -22, RADIO_TXPOWER_TXPOWER_Neg22dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg28dBm)
    { -28, RADIO_TXPOWER_TXPOWER_Neg28dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg30dBm)
    { -30, RADIO_TXPOWER_TXPOWER_Neg30dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg40dBm)
    { -40, RADIO_TXPOWER_TXPOWER_Neg40dBm },
#endif
#if defined(RADIO_TXPOWER_TXPOWER_Neg46dBm)
    { -46, RADIO_TXPOWER_TXPOWER_Neg46dBm },
#endif
};
/* the strongest step not above `dbm` (the weakest one below the range) */
static size_t r_txp_index(int dbm) {
    for (size_t i = 0; i < ARRAY_SIZE(g_txp); i++) if (g_txp[i].dbm <= dbm) return i;
    return ARRAY_SIZE(g_txp) - 1;
}
static void r_apply_packet(void) {
    nrf_radio_packet_conf_t pc;
    memset(&pc, 0, sizeof pc);
    if (g_r.mode == MODE_ESB) { pc.lflen = 6; pc.s1len = 3; pc.maxlen = ESB_MAX; }
    else { pc.lflen = 8; pc.s1len = 0; pc.maxlen = MCS_ZEPHYR_RADIO_MAX_RAW; }
    pc.s0len = 0;
    pc.statlen = 0;
    pc.balen = (uint8_t)(g_r.addr_len - 1);
    pc.big_endian = true;
    pc.whiteen = false;
#if defined(RADIO_PCNF0_PLEN_Msk)
    pc.plen = g_r.kbps >= 2000 ? NRF_RADIO_PREAMBLE_LENGTH_16BIT : NRF_RADIO_PREAMBLE_LENGTH_8BIT;
#endif
    nrf_radio_packet_configure(NRF_RADIO, &pc);
}
static void r_apply_crc(void) {
    if (g_r.crc == 2) {
        nrf_radio_crcinit_set(NRF_RADIO, 0xFFFFUL);
        nrf_radio_crc_configure(NRF_RADIO, 2, NRF_RADIO_CRC_ADDR_INCLUDE, 0x11021UL);   /* x^16+x^12+x^5+1 */
    } else if (g_r.crc == 1) {
        nrf_radio_crcinit_set(NRF_RADIO, 0xFFUL);
        nrf_radio_crc_configure(NRF_RADIO, 1, NRF_RADIO_CRC_ADDR_INCLUDE, 0x107UL);     /* x^8+x^2+x+1 */
    } else {
        nrf_radio_crcinit_set(NRF_RADIO, 0);
        nrf_radio_crc_configure(NRF_RADIO, 0, NRF_RADIO_CRC_ADDR_INCLUDE, 0);
    }
}
/* nRF24L01+ byte and bit order, as the SDK's ESB: base address bytes first (most significant
 * BASE0 byte = address[0]), the prefix last, every byte bit-reversed (nRF24 sends MSB first) */
static void r_apply_address(void) {
    uint8_t n = g_r.addr_len;
    uint32_t base = 0;
    for (int i = 0; i < n - 1; i++) base |= (uint32_t)bitrev8(g_r.addr[i]) << (24 - 8 * i);
    nrf_radio_base0_set(NRF_RADIO, base);
    nrf_radio_prefix0_set(NRF_RADIO, bitrev8(g_r.addr[n - 1]));
    nrf_radio_txaddress_set(NRF_RADIO, 0);
    nrf_radio_rxaddresses_set(NRF_RADIO, 1);
}
static void r_apply_txpower(void) {
    nrf_radio_txpower_set(NRF_RADIO, (nrf_radio_txpower_t)g_txp[r_txp_index(g_r.txpower)].reg);
}
static void r_configure(void) {
    uint32_t m = RADIO_MODE_MODE_Nrf_2Mbit;
    (void)r_mode_reg(g_r.kbps, &m);
    nrf_radio_mode_set(NRF_RADIO, (nrf_radio_mode_t)m);
#if defined(RADIO_MODECNF0_RU_Msk) || defined(RADIO_TIMING_RU_Msk)
    nrf_radio_fast_ramp_up_enable_set(NRF_RADIO, false);   /* the Bluetooth controller sets fast */
#endif
    r_apply_packet();
    r_apply_crc();
    r_apply_address();
    nrf_radio_frequency_set(NRF_RADIO, (uint16_t)(2400 + g_r.channel));
    r_apply_txpower();
}

/* ------------------------------------------------------------ radio states */
static void r_disable(void) {
    nrf_radio_shorts_set(NRF_RADIO, 0);
    if (nrf_radio_state_get(NRF_RADIO) != NRF_RADIO_STATE_DISABLED) {
        nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_DISABLED);
        nrf_radio_task_trigger(NRF_RADIO, NRF_RADIO_TASK_DISABLE);
        for (int i = 0; i < 1000 && !nrf_radio_event_check(NRF_RADIO, NRF_RADIO_EVENT_DISABLED); i++) k_busy_wait(1);
    }
    nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_DISABLED);
}
static bool r_wait(nrf_radio_event_t ev, int32_t us) {
    while (!nrf_radio_event_check(NRF_RADIO, ev)) {
        if (us <= 0) return false;
        k_busy_wait(2);
        us -= 2;
    }
    return true;
}
/* time on air of a packet with `bytes` payload bytes (2-byte preamble, 2-byte header at most) */
static uint32_t r_air_us(size_t bytes) {
    uint32_t bits = (uint32_t)(2 + g_r.addr_len + 2 + bytes + g_r.crc) * 8u;
    return bits * 1000u / g_r.kbps + 1u;
}
static uint32_t r_rx_shorts(void) {
    return NRF_RADIO_SHORT_READY_START_MASK | R_SHORT_END_DISABLE | R_SHORTS_RSSI |
           (g_r.mode == MODE_ESB ? NRF_RADIO_SHORT_DISABLED_TXEN_MASK : NRF_RADIO_SHORT_DISABLED_RXEN_MASK);
}

/* ------------------------------------------------------------ receiving (interrupt) */
static void r_queue_push(const uint8_t* d, uint8_t n, int8_t rssi) {
    if (g_q_count >= MCS_ZEPHYR_RADIO_QUEUE) { g_r.dropped++; return; }
    r_pkt_t* p = &g_q[(g_q_head + g_q_count) % MCS_ZEPHYR_RADIO_QUEUE];
    p->len = n; p->rssi = rssi;
    memcpy(p->data, d, n);
    g_q_count++;
    k_sem_give(&g_rx_sem);
}
/* ESB receiver: drop the acknowledgement the shortcut started and listen again */
static void r_rx_restart(void) {
    r_disable();
    nrf_radio_packetptr_set(NRF_RADIO, g_rxbuf);
    nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_ADDRESS);
    nrf_radio_event_clear(NRF_RADIO, R_EVENT_END);
    nrf_radio_shorts_set(NRF_RADIO, r_rx_shorts());
    g_r.isr_state = ST_RX;
    nrf_radio_task_trigger(NRF_RADIO, NRF_RADIO_TASK_RXEN);
}
static void r_isr(const void* arg) {
    ARG_UNUSED(arg);
    if (!nrf_radio_event_check(NRF_RADIO, NRF_RADIO_EVENT_DISABLED)) return;
    nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_DISABLED);
    if (!g_r.listening) return;
    if (g_r.isr_state == ST_ACK) {            /* acknowledgement sent; DISABLED_RXEN ramps up RX */
        nrf_radio_packetptr_set(NRF_RADIO, g_rxbuf);
        nrf_radio_shorts_set(NRF_RADIO, r_rx_shorts());
        g_r.isr_state = ST_RX;
        return;
    }
    bool end = nrf_radio_event_check(NRF_RADIO, R_EVENT_END);
    nrf_radio_event_clear(NRF_RADIO, R_EVENT_END);
    bool ok = end && (g_r.crc == 0 || nrf_radio_crc_status_check(NRF_RADIO));
    int8_t rssi = (int8_t)-(int)nrf_radio_rssi_sample_get(NRF_RADIO);
    if (g_r.mode == MODE_RAW) {               /* DISABLED_RXEN: already listening again */
        if (ok && g_rxbuf[0] <= MCS_ZEPHYR_RADIO_MAX_RAW) r_queue_push(g_rxbuf + 1, g_rxbuf[0], rssi);
        return;
    }
    /* ESB: DISABLED_TXEN is ramping up the transmitter for the acknowledgement (~130 us) */
    uint8_t n = g_rxbuf[0] & 0x3F, s1 = g_rxbuf[1];
    uint8_t pid = (s1 >> 1) & 3;
    if (!ok || n > ESB_MAX) { r_rx_restart(); return; }
    uint32_t crc = nrf_radio_rxcrc_get(NRF_RADIO);
    bool dup = g_r.have_last && pid == g_r.last_pid && crc == g_r.last_crc;
    if (!dup && g_q_count >= MCS_ZEPHYR_RADIO_QUEUE) {   /* no room: no ACK, the sender retries */
        g_r.dropped++;
        r_rx_restart();
        return;
    }
    g_r.have_last = true; g_r.last_pid = pid; g_r.last_crc = crc;
    if (!dup) r_queue_push(g_rxbuf + 2, n, rssi);     /* before the buffer is reused */
    /* every packet is acknowledged, as the SDK's ESB does by default (selective_auto_ack off):
     * nRF24L01+ senders use the opposite polarity of the no-ack bit */
    {
        /* a new packet means the sender has the payload of the previous acknowledgement */
        if (!dup && g_r.ack_sent) { g_r.ack_sent = false; g_r.ack_len = 0; }
        uint8_t al = g_r.ack_len;
        if (al) memcpy(g_ackbuf + 2, g_ack_payload, al);
        g_ackbuf[0] = al;
        g_ackbuf[1] = (uint8_t)((pid << 1) | (s1 & 1u));
        nrf_radio_packetptr_set(NRF_RADIO, g_ackbuf);
        nrf_radio_shorts_set(NRF_RADIO, NRF_RADIO_SHORT_READY_START_MASK | R_SHORT_END_DISABLE |
                                        NRF_RADIO_SHORT_DISABLED_RXEN_MASK);
        if (al) g_r.ack_sent = true;
        g_r.isr_state = ST_ACK;
    }
}
static void r_listen_start(void) {
    if (g_r.listening) return;
    r_disable();
    nrf_radio_int_disable(NRF_RADIO, 0xFFFFFFFFUL);
    nrf_radio_packetptr_set(NRF_RADIO, g_rxbuf);
    nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_ADDRESS);
    nrf_radio_event_clear(NRF_RADIO, R_EVENT_END);
    nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_DISABLED);
    nrf_radio_shorts_set(NRF_RADIO, r_rx_shorts());
    g_r.isr_state = ST_RX;
    g_r.listening = true;
    nrf_radio_int_enable(NRF_RADIO, NRF_RADIO_INT_DISABLED_MASK);
    NVIC_ClearPendingIRQ((IRQn_Type)R_IRQN);
    irq_enable(R_IRQN);
    nrf_radio_task_trigger(NRF_RADIO, NRF_RADIO_TASK_RXEN);
}
static void r_listen_stop(void) {
    if (!g_r.listening) return;
    irq_disable(R_IRQN);
    g_r.listening = false;
    nrf_radio_int_disable(NRF_RADIO, 0xFFFFFFFFUL);
    r_disable();
    NVIC_ClearPendingIRQ((IRQn_Type)R_IRQN);
}
static int r_pop(uint8_t* out, int8_t* rssi) {
    unsigned int key = irq_lock();
    if (!g_q_count) { irq_unlock(key); return -1; }
    r_pkt_t* p = &g_q[g_q_head];
    int n = p->len;
    memcpy(out, p->data, (size_t)n);
    *rssi = p->rssi;
    g_q_head = (uint8_t)((g_q_head + 1) % MCS_ZEPHYR_RADIO_QUEUE);
    g_q_count--;
    irq_unlock(key);
    return n;
}

/* ------------------------------------------------------------ sending (polled) */
/* 0 = sent (and acknowledged), -EAGAIN = no acknowledgement after every attempt, -EIO = stuck */
static int r_tx(const uint8_t* data, size_t n, bool ack) {
    size_t hdr = g_r.mode == MODE_ESB ? 2 : 1;
    bool want = g_r.mode == MODE_ESB && ack;
    g_txbuf[0] = (uint8_t)n;
    if (hdr == 2) g_txbuf[1] = (uint8_t)((g_r.pid << 1) | (want ? 1u : 0u));
    memcpy(g_txbuf + hdr, data, n);
    bool was = g_r.listening;
    r_listen_stop();
    int tries = want ? g_r.retries + 1 : 1, a, rc = -EAGAIN;
    int32_t tx_us = (int32_t)(RAMP_US + r_air_us(n) + 100u);
    int32_t ack_wait = (int32_t)(RAMP_US + (g_r.kbps >= 2000 ? 160u : 300u) + 13u + r_air_us(0));
    int32_t ack_air = (int32_t)(r_air_us(ESB_MAX) + 50u);
    g_r.ack_data_len = -1;
    for (a = 1; a <= tries; a++) {
        uint32_t t0 = k_cycle_get_32();
        unsigned int key = irq_lock();          /* one attempt: packet + acknowledgement window */
        nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_READY);
        nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_ADDRESS);
        nrf_radio_event_clear(NRF_RADIO, R_EVENT_END);
        nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_DISABLED);
        nrf_radio_packetptr_set(NRF_RADIO, g_txbuf);
        nrf_radio_shorts_set(NRF_RADIO, NRF_RADIO_SHORT_READY_START_MASK | R_SHORT_END_DISABLE |
                                        (want ? NRF_RADIO_SHORT_DISABLED_RXEN_MASK : 0));
        nrf_radio_task_trigger(NRF_RADIO, NRF_RADIO_TASK_TXEN);
        if (!r_wait(NRF_RADIO_EVENT_DISABLED, tx_us)) { r_disable(); irq_unlock(key); rc = -EIO; break; }
        if (!want) { irq_unlock(key); rc = 0; break; }
        /* DISABLED_RXEN is ramping up the receiver: the acknowledgement lands in g_rxbuf */
        nrf_radio_packetptr_set(NRF_RADIO, g_rxbuf);
        nrf_radio_shorts_set(NRF_RADIO, NRF_RADIO_SHORT_READY_START_MASK | R_SHORT_END_DISABLE | R_SHORTS_RSSI);
        nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_DISABLED);
        nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_ADDRESS);
        nrf_radio_event_clear(NRF_RADIO, R_EVENT_END);
        bool got = false;
        if (r_wait(NRF_RADIO_EVENT_ADDRESS, ack_wait) && r_wait(NRF_RADIO_EVENT_DISABLED, ack_air))
            got = nrf_radio_event_check(NRF_RADIO, R_EVENT_END) && (g_r.crc == 0 || nrf_radio_crc_status_check(NRF_RADIO));
        if (!got) r_disable();
        irq_unlock(key);
        if (got) {
            uint8_t al = g_rxbuf[0] & 0x3F;
            if (al > ESB_MAX) al = ESB_MAX;
            memcpy(g_ack_data, g_rxbuf + 2, al);
            g_r.ack_data_len = al ? (int16_t)al : -1;
            g_r.rssi = (int8_t)-(int)nrf_radio_rssi_sample_get(NRF_RADIO);
            rc = 0;
            break;
        }
        if (a < tries) {                        /* the delay runs from the start of each attempt */
            uint32_t el = k_cyc_to_us_floor32(k_cycle_get_32() - t0);
            if (el < g_r.retry_us) k_busy_wait(g_r.retry_us - el);
        }
    }
    if (hdr == 2) g_r.pid = (uint8_t)((g_r.pid + 1) & 3);   /* a new packet ID per packet */
    g_r.attempts = a > tries ? tries : a;
    if (was) r_listen_start();
    return rc;
}

/* noise / signal on a channel: the strongest of 8 RSSI samples over ~200 us */
static int r_channel_rssi(int ch) {
    bool was = g_r.listening;
    r_listen_stop();
    nrf_radio_frequency_set(NRF_RADIO, (uint16_t)(2400 + ch));
    nrf_radio_shorts_set(NRF_RADIO, NRF_RADIO_SHORT_READY_START_MASK);
    nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_READY);
    nrf_radio_task_trigger(NRF_RADIO, NRF_RADIO_TASK_RXEN);
    int best = -127;
    if (r_wait(NRF_RADIO_EVENT_READY, 400)) {
        k_busy_wait(10);
        for (int i = 0; i < 8; i++) {
#if R_HAS_RSSIEND
            nrf_radio_event_clear(NRF_RADIO, NRF_RADIO_EVENT_RSSIEND);
            nrf_radio_task_trigger(NRF_RADIO, NRF_RADIO_TASK_RSSISTART);
            (void)r_wait(NRF_RADIO_EVENT_RSSIEND, 50);
#else
            nrf_radio_task_trigger(NRF_RADIO, NRF_RADIO_TASK_RSSISTART);
            k_busy_wait(20);
#endif
            int v = -(int)nrf_radio_rssi_sample_get(NRF_RADIO);
            if (v > best) best = v;
            k_busy_wait(5);
        }
    }
    r_disable();
    nrf_radio_frequency_set(NRF_RADIO, (uint16_t)(2400 + g_r.channel));
    if (was) r_listen_start();
    return best;
}

/* ------------------------------------------------------------ open / close */
static void r_close(void) {
    if (!g_r.open) return;
    r_listen_stop();
    irq_disable(R_IRQN);
#if defined(CONFIG_SHARED_INTERRUPTS)
    (void)irq_disconnect_dynamic(R_IRQN, MCS_ZEPHYR_RADIO_IRQ_PRIO, r_isr, NULL, 0);
#endif
    nrf_radio_int_disable(NRF_RADIO, 0xFFFFFFFFUL);
    r_disable();
    r_constlat(false);
    r_hfclk_off();
    g_r.open = false;
}
static void r_queue_clear(void) {
    unsigned int key = irq_lock();
    g_q_head = g_q_count = 0;
    irq_unlock(key);
    k_sem_reset(&g_rx_sem);
}
static int r_open(void) {
    int rc = r_hfclk_on();
    if (rc) return rc;
    r_constlat(true);
    irq_disable(R_IRQN);
#if defined(RADIO_POWER_POWER_Msk)
    nrf_radio_power_set(NRF_RADIO, false);    /* nRF52: every register back to its reset value */
    nrf_radio_power_set(NRF_RADIO, true);
#endif
    nrf_radio_int_disable(NRF_RADIO, 0xFFFFFFFFUL);
    r_disable();
#if defined(DPPI_PRESENT)
    /* the Bluetooth controller may have left tasks wired to its timers */
    nrf_radio_subscribe_clear(NRF_RADIO, NRF_RADIO_TASK_TXEN);
    nrf_radio_subscribe_clear(NRF_RADIO, NRF_RADIO_TASK_RXEN);
    nrf_radio_subscribe_clear(NRF_RADIO, NRF_RADIO_TASK_START);
    nrf_radio_subscribe_clear(NRF_RADIO, NRF_RADIO_TASK_DISABLE);
    nrf_radio_subscribe_clear(NRF_RADIO, NRF_RADIO_TASK_RSSISTART);
#endif
    (void)irq_connect_dynamic(R_IRQN, MCS_ZEPHYR_RADIO_IRQ_PRIO, r_isr, NULL, 0);
    r_configure();
    r_queue_clear();
    g_r.have_last = false;
    g_r.pid = 0;
    g_r.ack_len = 0; g_r.ack_sent = false;
    g_r.ack_data_len = -1;
    g_r.attempts = 0;
    g_r.dropped = 0;
    g_r.open = true;
    return 0;
}
/* change a setting: re-apply with the receiver paused */
static void r_reapply(void) {
    if (!g_r.open) return;
    bool was = g_r.listening;
    r_listen_stop();
    r_configure();
    if (was) r_listen_start();
}
static void r_sleep_hook(bool enter, int mode) {
    ARG_UNUSED(mode);
    if (enter) { k_mutex_lock(&g_r_lock, K_FOREVER); r_close(); k_mutex_unlock(&g_r_lock); }
}

/* ------------------------------------------------------------ C# glue */
#define LOCK() k_mutex_lock(&g_r_lock, K_FOREVER)
#define UNLOCK() k_mutex_unlock(&g_r_lock)
#define NEED_OPEN(what) if (!g_r.open) { mcs_raise(vm, "InvalidOperationException", "Radio." what ": the radio is not open (Radio.Open)"); return mcs_null(); }

static bool r_bytes_arg(mcs_vm_t* vm, mcs_value_t v, uint8_t* out, size_t cap, size_t* n, const char* what) {
    *n = 0;
    if (mcs_is_null(v)) return true;
    if (mcs_is_string(v)) {
        size_t l = mcs_strlen(v);
        if (l > cap) goto big;
        memcpy(out, mcs_to_cstr(vm, v), l);
        *n = l;
        return true;
    }
    if (mcs_is_number(v) || mcs_is_bool(v)) {
        mcs_raise(vm, "ArgumentException", "Radio.%s: expected byte[] or string", what);
        return false;
    }
    uint32_t l = mcs_len(v);
    if (l > cap) goto big;
    for (uint32_t i = 0; i < l; i++) {
        mcs_int_t b = mcs_to_int(vm, mcs_index(v, i));
        if (mcs_has_exception(vm)) return false;
        out[i] = (uint8_t)b;
    }
    *n = l;
    return true;
big:
    mcs_raise(vm, "ArgumentOutOfRangeException", "Radio.%s: at most %d bytes", what, (int)cap);
    return false;
}
static mcs_value_t r_bytes_val(mcs_vm_t* vm, const uint8_t* b, size_t n) {
    mcs_value_t a = mcs_new_array(vm, (uint32_t)n);
    for (size_t i = 0; i < n; i++) mcs_set_index(a, (uint32_t)i, mcs_int(b[i]));
    return a;
}
static size_t r_max_payload(void) { return g_r.mode == MODE_ESB ? ESB_MAX : MCS_ZEPHYR_RADIO_MAX_RAW; }

NATIVE(radio_open) {     /* Open(channel[, kbps[, mode]]) */
    if (argc < 1 || argc > 3) { mcs_raise(vm, "ArgumentException", "Radio.Open: expected 1 to 3 arguments (channel[, kbps[, mode]])"); return mcs_null(); }
    mcs_int_t ch = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    mcs_int_t kbps = argc > 1 ? mcs_to_int(vm, argv[1]) : g_r.kbps; if (mcs_has_exception(vm)) return mcs_null();
    mcs_int_t mode = argc > 2 ? mcs_to_int(vm, argv[2]) : MODE_ESB; if (mcs_has_exception(vm)) return mcs_null();
    uint32_t reg;
    if (ch < 0 || ch > 100) { mcs_raise(vm, "ArgumentOutOfRangeException", "Radio.Open: channel 0..100 (2400..2500 MHz)"); return mcs_null(); }
    if (kbps < 0 || kbps > 65535 || r_mode_reg((uint16_t)kbps, &reg)) { mcs_raise(vm, "ArgumentOutOfRangeException", "Radio.Open: %d kbit/s is not a rate this radio has (Radio.Rate1M, Rate2M ...)", (int)kbps); return mcs_null(); }
    if (mode != MODE_ESB && mode != MODE_RAW) { mcs_raise(vm, "ArgumentOutOfRangeException", "Radio.Open: mode is Radio.Esb or Radio.Raw"); return mcs_null(); }
#if defined(CONFIG_BT)
    if (bt_is_ready()) { mcs_raise(vm, "InvalidOperationException", "Radio.Open: Bluetooth LE is on and owns the radio - Ble.Disable() first"); return mcs_null(); }
#endif
    LOCK();
    if (g_r.open) r_close();
    g_r.channel = (uint16_t)ch; g_r.kbps = (uint16_t)kbps; g_r.mode = (uint8_t)mode;
    int rc = r_open();
    UNLOCK();
    if (rc == -ENOTSUP || rc == -ENODEV) mcs_raise(vm, "NotSupportedException", "Radio.Open: no high-frequency clock driver (%d)", rc);
    else if (rc) mcs_raise(vm, "IOException", "Radio.Open: the crystal oscillator did not start (%d)", rc);
    return mcs_null();
}
NATIVE(radio_close) { LOCK(); r_close(); UNLOCK(); return mcs_null(); }
NATIVE(radio_is_open) { return mcs_bool(g_r.open); }
NATIVE(radio_mode_get) { return mcs_int(g_r.mode); }

static mcs_value_t r_send(mcs_vm_t* vm, int argc, mcs_value_t* argv, bool ack, const char* what) {
    if (argc != 1) { mcs_raise(vm, "ArgumentException", "Radio.%s: expected 1 argument (data)", what); return mcs_null(); }
    if (!g_r.open) { mcs_raise(vm, "InvalidOperationException", "Radio.%s: the radio is not open (Radio.Open)", what); return mcs_null(); }
    uint8_t buf[MCS_ZEPHYR_RADIO_MAX_RAW];
    size_t n;
    if (!r_bytes_arg(vm, argv[0], buf, r_max_payload(), &n, what)) return mcs_null();
    LOCK();
    int rc = g_r.open ? r_tx(buf, n, ack) : -ENODEV;
    UNLOCK();
    if (rc == -EIO) { mcs_raise(vm, "IOException", "Radio.%s: the radio did not finish sending", what); return mcs_null(); }
    if (rc == -ENODEV) { mcs_raise(vm, "InvalidOperationException", "Radio.%s: the radio was closed", what); return mcs_null(); }
    return mcs_bool(rc == 0);
}
NATIVE(radio_send) { return r_send(vm, argc, argv, true, "Send"); }
NATIVE(radio_send_noack) { r_send(vm, argc, argv, false, "SendNoAck"); return mcs_null(); }

NATIVE(radio_receive) {  /* Receive([timeoutMs]) -> byte[] or null */
    mcs_int_t t = argc > 0 ? mcs_to_int(vm, argv[0]) : 0; if (mcs_has_exception(vm)) return mcs_null();
    NEED_OPEN("Receive");
    LOCK();
    r_listen_start();
    UNLOCK();
    uint8_t buf[MCS_ZEPHYR_RADIO_MAX_RAW];
    int8_t rssi = 0;
    int64_t deadline = k_uptime_get() + (t > 0 ? t : 0);
    for (;;) {
        int n = r_pop(buf, &rssi);
        if (n >= 0) { g_r.rssi = rssi; return r_bytes_val(vm, buf, (size_t)n); }
        int64_t left = deadline - k_uptime_get();
        if (left <= 0 || !g_r.open) return mcs_null();
        /* 1 ms steps: on Zephyr's controller the radio vector does not reschedule on exit */
        (void)k_sem_take(&g_rx_sem, K_MSEC(1));
    }
}
NATIVE(radio_start_listening) { NEED_OPEN("StartListening"); LOCK(); r_listen_start(); UNLOCK(); return mcs_null(); }
NATIVE(radio_stop_listening) { LOCK(); if (g_r.open) r_listen_stop(); UNLOCK(); return mcs_null(); }
NATIVE(radio_listening) { return mcs_bool(g_r.listening); }
NATIVE(radio_available) { return mcs_int(g_q_count); }
NATIVE(radio_dropped) { return mcs_int((mcs_int_t)g_r.dropped); }
NATIVE(radio_rssi) { return mcs_int(g_r.rssi); }
NATIVE(radio_attempts) { return mcs_int(g_r.attempts); }
NATIVE(radio_max_payload) { return mcs_int((mcs_int_t)r_max_payload()); }
NATIVE(radio_ack_data) {
    return g_r.ack_data_len < 0 ? mcs_null() : r_bytes_val(vm, g_ack_data, (size_t)g_r.ack_data_len);
}
NATIVE(radio_set_ack_payload) {   /* SetAckPayload(data or null) */
    if (argc != 1) { mcs_raise(vm, "ArgumentException", "Radio.SetAckPayload: expected 1 argument"); return mcs_null(); }
    uint8_t buf[ESB_MAX];
    size_t n;
    if (!r_bytes_arg(vm, argv[0], buf, ESB_MAX, &n, "SetAckPayload")) return mcs_null();
    unsigned int key = irq_lock();
    memcpy(g_ack_payload, buf, n);
    g_r.ack_len = (uint8_t)n;
    g_r.ack_sent = false;
    irq_unlock(key);
    return mcs_null();
}
NATIVE(radio_channel_rssi) {      /* ChannelRssi(channel) -> dBm */
    if (argc != 1) { mcs_raise(vm, "ArgumentException", "Radio.ChannelRssi: expected 1 argument (channel)"); return mcs_null(); }
    mcs_int_t ch = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    if (ch < 0 || ch > 100) { mcs_raise(vm, "ArgumentOutOfRangeException", "Radio.ChannelRssi: channel 0..100"); return mcs_null(); }
    NEED_OPEN("ChannelRssi");
    LOCK();
    int v = g_r.open ? r_channel_rssi((int)ch) : -127;
    UNLOCK();
    return mcs_int(v);
}

/* settings (kept while closed, applied by Open) */
#define INT_SETTER(name, field, lo, hi, what) \
    NATIVE(name) { \
        mcs_int_t v = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null(); \
        if (v < (lo) || v > (hi)) { mcs_raise(vm, "ArgumentOutOfRangeException", "Radio." what ": %d .. %d", (int)(lo), (int)(hi)); return mcs_null(); } \
        LOCK(); g_r.field = (__typeof__(g_r.field))v; r_reapply(); UNLOCK(); \
        return mcs_null(); \
    }
NATIVE(radio_channel_get) { return mcs_int(g_r.channel); }
INT_SETTER(radio_channel_set, channel, 0, 100, "Channel")
NATIVE(radio_crc_get) { return mcs_int(g_r.crc); }
INT_SETTER(radio_crc_set, crc, 0, 2, "Crc")
NATIVE(radio_retries_get) { return mcs_int(g_r.retries); }
INT_SETTER(radio_retries_set, retries, 0, 15, "Retries")
NATIVE(radio_retry_delay_get) { return mcs_int(g_r.retry_us); }
INT_SETTER(radio_retry_delay_set, retry_us, 250, 10000, "RetryDelay")
NATIVE(radio_bitrate_get) { return mcs_int(g_r.kbps); }
NATIVE(radio_bitrate_set) {
    mcs_int_t v = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    uint32_t reg;
    if (v < 0 || v > 65535 || r_mode_reg((uint16_t)v, &reg)) { mcs_raise(vm, "ArgumentOutOfRangeException", "Radio.Bitrate: %d kbit/s is not a rate this radio has", (int)v); return mcs_null(); }
    LOCK(); g_r.kbps = (uint16_t)v; r_reapply(); UNLOCK();
    return mcs_null();
}
NATIVE(radio_txpower_get) { return mcs_int(g_txp[r_txp_index(g_r.txpower)].dbm); }
NATIVE(radio_txpower_set) {       /* dBm, rounded down to a step the chip has */
    mcs_int_t v = mcs_to_int(vm, argv[0]); if (mcs_has_exception(vm)) return mcs_null();
    if (v < -100 || v > 20) { mcs_raise(vm, "ArgumentOutOfRangeException", "Radio.TxPower: -100 .. 20 dBm"); return mcs_null(); }
    LOCK(); g_r.txpower = (int8_t)v; if (g_r.open) r_apply_txpower(); UNLOCK();
    return mcs_null();
}
NATIVE(radio_address_get) { return r_bytes_val(vm, g_r.addr, g_r.addr_len); }
NATIVE(radio_address_set) {       /* byte[3..5]: base address bytes, then the pipe prefix */
    uint8_t a[5];
    size_t n;
    if (!r_bytes_arg(vm, argv[0], a, sizeof a, &n, "Address")) return mcs_null();
    if (n < 3) { mcs_raise(vm, "ArgumentOutOfRangeException", "Radio.Address: 3 to 5 bytes"); return mcs_null(); }
    /* as ESB: a base address that starts with zero bytes is refused by the radio */
    if (a[0] == 0 && (n < 5 || a[1] == 0)) { mcs_raise(vm, "ArgumentException", "Radio.Address: the first byte(s) must not be 0"); return mcs_null(); }
    LOCK();
    memcpy(g_r.addr, a, n);
    g_r.addr_len = (uint8_t)n;
    g_r.have_last = false;
    r_reapply();
    UNLOCK();
    return mcs_null();
}
static const mcs_reg_t radio_fns[] = {
    MCS_FN("Open", radio_open, -1), MCS_FN("Close", radio_close, 0), MCS_GET("IsOpen", radio_is_open),
    MCS_GET("Mode", radio_mode_get),
    MCS_FN("Send", radio_send, 1), MCS_FN("SendNoAck", radio_send_noack, 1),
    MCS_FN("Receive", radio_receive, -1),
    MCS_FN("StartListening", radio_start_listening, 0), MCS_FN("StopListening", radio_stop_listening, 0),
    MCS_GET("Listening", radio_listening), MCS_GET("Available", radio_available), MCS_GET("Dropped", radio_dropped),
    MCS_GET("Rssi", radio_rssi), MCS_GET("Attempts", radio_attempts), MCS_GET("MaxPayload", radio_max_payload),
    MCS_GET("AckData", radio_ack_data), MCS_FN("SetAckPayload", radio_set_ack_payload, 1),
    MCS_FN("ChannelRssi", radio_channel_rssi, 1),
    MCS_GET("Channel", radio_channel_get), MCS_SET("Channel", radio_channel_set),
    MCS_GET("Bitrate", radio_bitrate_get), MCS_SET("Bitrate", radio_bitrate_set),
    MCS_GET("TxPower", radio_txpower_get), MCS_SET("TxPower", radio_txpower_set),
    MCS_GET("Address", radio_address_get), MCS_SET("Address", radio_address_set),
    MCS_GET("Crc", radio_crc_get), MCS_SET("Crc", radio_crc_set),
    MCS_GET("Retries", radio_retries_get), MCS_SET("Retries", radio_retries_set),
    MCS_GET("RetryDelay", radio_retry_delay_get), MCS_SET("RetryDelay", radio_retry_delay_set),
    MCS_REG_END
};
static const mcs_const_t radio_consts[] = {
    MCS_CONST("Esb", MODE_ESB), MCS_CONST("Raw", MODE_RAW),
    MCS_CONST("Rate1M", 1000), MCS_CONST("Rate2M", 2000),
#if defined(RADIO_MODE_MODE_Nrf_4Mbit_0BT6) || defined(RADIO_MODE_MODE_Nrf_4Mbit0_5)
    MCS_CONST("Rate4M", 4000),
#endif
#if defined(RADIO_MODE_MODE_Nrf_250Kbit)
    MCS_CONST("Rate250K", 250),
#endif
    MCS_CONST_END
};

static void radio_driver_open(mcs_vm_t* vm, const mcs_driver_t* drv) {
    (void)drv;
    mcs_register_module(vm, "Radio", radio_fns);
    mcs_register_consts(vm, "Radio", radio_consts);
}
static const mcs_driver_t radio_driver = { "radio", "Radio", radio_driver_open, NULL, NULL };

void mcs_zephyr_radio_register(void) {
    (void)mcs_zephyr_on_sleep(r_sleep_hook);
    mcs_driver_register_default(&radio_driver);
}

#else /* no radio, or Bluetooth without run-time interrupt connection */

bool mcs_zephyr_radio_active(void) { return false; }
void mcs_zephyr_radio_register(void) {}

#endif
