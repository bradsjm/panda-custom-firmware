# Panda PWR extension: owner task, meter, protection, persistence, settings codec, API, and Home Assistant parts.
# The pure units (pwr_*_logic.c, pwr_protect.c, pwr_persist.c, pwr_settings.c) run in the host tests too.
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
        "pwr_persist.c"
    INCLUDE_DIRS "."
    REQUIRES pd_common driver nvs_flash esp_timer json
    WHOLE_ARCHIVE
)
