/* C# `Radio` class: the nRF radio's own 2.4 GHz modes (Nordic proprietary, 250 kbit/s .. 4 Mbit/s),
 * raw packets or Enhanced ShockBurst (ESB) with acknowledgements and retransmissions - a
 * board-specific MicroCS driver (include/mcs_driver.h), not part of the portable HAL: query it
 * with `Drivers.Has("radio")` (`Hal.Has("Radio")` is also true). Register it once, before any VM
 * starts:
 *
 *   #include "mcs_port_zephyr_radio.h"
 *   mcs_zephyr_radio_register();     // mcs_zephyr_hal_init() does it with CONFIG_MICROCS_RADIO=y
 *
 * The radio is shared with Bluetooth LE one at a time: Radio.Open throws while Ble is enabled,
 * Ble.Enable fails while the radio is open (Ble.Disable() / Radio.Close() switch between them in
 * the same firmware). See mcs_port_zephyr_radio.c for the C# API and the packet formats.
 */
#ifndef MCS_PORT_ZEPHYR_RADIO_H
#define MCS_PORT_ZEPHYR_RADIO_H
#include "mcs.h"
#ifdef __cplusplus
extern "C" {
#endif

void mcs_zephyr_radio_register(void);
/* true while a script has the radio open (the Bluetooth backend refuses to start then) */
bool mcs_zephyr_radio_active(void);

#ifdef __cplusplus
}
#endif
#endif
