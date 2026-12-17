idf_component_register(
    SRCS "main.c" "radio.c" "dsp.c" "display.c" "font.c" "ui.c" "button.c" "console.c" "node.c" "rh.c" "laprf.c" "scanner.c" "recog.c" "power.c"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi esp_phy esp_hw_support esp_timer nvs_flash esp_lcd esp_app_format
             esp_driver_gpio esp_driver_spi esp_driver_usb_serial_jtag esp_driver_uart)

# The radio's sample-dump bank must stay free of code and data (radio.c).
target_link_options(${COMPONENT_LIB} INTERFACE "-T${CMAKE_CURRENT_LIST_DIR}/radio_bank.ld")
# Redirect the PHY's internal retune while we measure DC at our own LO.
target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=phy_chip_set_chan_ana")
