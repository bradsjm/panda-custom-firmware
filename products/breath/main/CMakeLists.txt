# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Panda Breath main component: entry point, extension hooks, probe route, output owner, ESP adapters, and the pure
# probe and control units. The shared core calls the pd_ext_* functions of this component, but the core library links
# after this one and does not require it, so the linker would not pull those objects. WHOLE_ARCHIVE keeps every
# object of this component, which resolves the hooks without a circular component dependency. Unused functions still
# go away at section collection.
idf_component_register(
    SRCS
        "app_main.c"
        "breath_ext.c"
        "breath_web.c"
        "breath_control.c"
        "breath_control_logic.c"
        "breath_outputs.c"
        "breath_inputs.c"
        "breath_inventory.c"
        "breath_probe_logic.c"
        "breath_probe_json.c"
        "breath_policy.c"
        "breath_thermostat.c"
        "breath_safety.c"
        "breath_panel_logic.c"
        "breath_history.c"
        "breath_native_json.c"
        "breath_persist.c"
        "breath_store.c"
        "breath_legacy.c"
        "breath_printer.c"
        "breath_settings.c"
        "breath_ha.c"
    INCLUDE_DIRS "."
    REQUIRES
        pd_common
        driver
        nvs_flash
        esp_timer
        esp_wifi
        json
        bootloader_support
        esp_partition
        spi_flash
        app_update
        esp_system
        esp_adc
        efuse
        esp_http_server
    WHOLE_ARCHIVE
)
