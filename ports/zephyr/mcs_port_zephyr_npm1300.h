/* C# `Charger` class for the nPM1300/nPM1304 PMIC's battery charger - a board-specific MicroCS
 * driver (include/mcs_driver.h), not part of the portable HAL (include/mcs_hal.h) or the fixed
 * capability vocabulary (include/mcs_capabilities.def): query it with `Drivers.Has("charger")`
 * (also true for `Hal.Has("Charger")` - the HAL library recognizes a registered driver's class
 * names too, see mcs_driver_t::classes). Register it once, before any VM starts:
 *
 *   #include "mcs_port_zephyr_npm1300.h"
 *   mcs_zephyr_npm1300_register();   // e.g. from mcs_zephyr_hal_init() - see MCS_Z_NPM1300_CHARGER
 *
 * Needs CONFIG_SENSOR=y and a devicetree node `compatible = "nordic,npm1300-charger"` or
 * "nordic,npm1304-charger" with status "okay" (Seeed Studio XIAO nRF54LM20A: already there,
 * node `pmic_charger`). Without one, mcs_zephyr_npm1300_register() registers nothing.
 */
#ifndef MCS_PORT_ZEPHYR_NPM1300_H
#define MCS_PORT_ZEPHYR_NPM1300_H
#include "mcs.h"
#ifdef __cplusplus
extern "C" {
#endif

void mcs_zephyr_npm1300_register(void);

#ifdef __cplusplus
}
#endif
#endif
