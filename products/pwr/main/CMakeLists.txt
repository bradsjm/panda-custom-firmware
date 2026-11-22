# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Panda PWR extension: owner task, meter, protection, persistence, settings codec, API, and Home Assistant parts.
# The pure units (pwr_*_logic.c, pwr_protect.c, pwr_persist.c, pwr_settings.c, pwr_history.c) run in the host tests too.
# pwr_touch.c is the ESP-NOW adapter of the Panda Touch link; pwr_touch_logic.c is its pure link logic. pwr_indicator.c
# drives the status LED (SPI2, called from the owner task); pwr_indicator_logic.c is its pure state, colour, and encoding logic.
# The shared core calls the pd_ext_* functions of this component, but the core library links after this one and the core
# does not require it, so the linker would not pull those objects. WHOLE_ARCHIVE links every object of this component,
# which resolves the hooks without a circular component dependency. Unused functions still go away at section collection.
idf_component_register(
    SRCS
        "app_main.c"
        "pwr_ext.c"
        "pwr_settings.c"
        "pwr_web.c"
        "pwr_ha.c"
        "pwr_control.c"
        "pwr_control_logic.c"
        "pwr_protect.c"
        "pwr_meter.c"
        "pwr_meter_logic.c"
        "pwr_history.c"
        "pwr_persist.c"
        "pwr_touch.c"
        "pwr_touch_logic.c"
        "pwr_button.c"
        "pwr_button_logic.c"
        "pwr_indicator.c"
        "pwr_indicator_logic.c"
    INCLUDE_DIRS "."
    REQUIRES pd_common driver nvs_flash esp_timer esp_wifi json
    WHOLE_ARCHIVE
)
