# west build -b nrf52840dk/nrf52840 ports/zephyr/example -- -DZEPHYR_EXTRA_MODULES=$PWD
#   USB console instead of the UART: add -DEXTRA_CONF_FILE=overlay-usb.conf -DEXTRA_DTC_OVERLAY_FILE=usb.overlay
#   (boards/<board>.overlay is picked up automatically for ADC / PWM / I2S / CAN wiring)
# Options: Kconfig (prj.conf), and MCS_* options in a mcs_user_config.h next to this file or in
#   src/ (template: MicroCS/config/mcs_user_config.h), used automatically.
cmake_minimum_required(VERSION 3.20.0)

# native_sim: console UART on stdin/stdout (tests/zephyr/smoke.py drives it through a pipe).
# Zephyr 4.2 renamed the option (NATIVE_UART_0_ON_STDINOUT -> UART_NATIVE_PTY_0_ON_STDINOUT) and
# a conf file naming a symbol this Zephyr lacks aborts the build, so pick the file by which
# driver this Zephyr has. -DMICROCS_NATIVE_STDINOUT=OFF keeps the pseudo-terminal.
if("${BOARD}" MATCHES "^native_sim" OR "$ENV{BOARD}" MATCHES "^native_sim")
  option(MICROCS_NATIVE_STDINOUT "native_sim: console UART on stdin/stdout" ON)
  if(MICROCS_NATIVE_STDINOUT)
    set(_mcs_stdinout "")
    foreach(_mcs_zb "$ENV{ZEPHYR_BASE}" "${ZEPHYR_BASE}" "${WEST_TOPDIR}/zephyr"
                    "${CMAKE_CURRENT_LIST_DIR}/../../../../zephyr")
      if(_mcs_stdinout OR "${_mcs_zb}" STREQUAL "" OR "${_mcs_zb}" STREQUAL "/zephyr")
        continue()
      endif()
      if(EXISTS "${_mcs_zb}/drivers/serial/Kconfig.native_pty")
        set(_mcs_stdinout "${CMAKE_CURRENT_LIST_DIR}/native-stdinout.conf")
      elseif(EXISTS "${_mcs_zb}/drivers/serial/Kconfig.native_posix")
        set(_mcs_stdinout "${CMAKE_CURRENT_LIST_DIR}/native-stdinout-legacy.conf")
      endif()
    endforeach()
    if(_mcs_stdinout)
      list(APPEND EXTRA_CONF_FILE "${_mcs_stdinout}")
    else()
      message(WARNING "MicroCS: Zephyr not found before find_package(Zephyr); native_sim keeps "
                      "its console on a pseudo-terminal (set ZEPHYR_BASE)")
    endif()
  endif()
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(microcs_zephyr)
target_sources(app PRIVATE src/main.c)
