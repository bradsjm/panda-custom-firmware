# Shared code of all Panda products: a core (settings, state, network, button, Home Assistant, diagnostics, web, boot guard)
# and the light extension (light, printer, relay, DDP, audio). Both are linked statically into every product.

# Core sources: shared by every product family.
set(PD_CORE_SRCS
    "pd_state.c"
    "pd_settings.c"
    "pd_settings_codec.c"
    "pd_net.c"
    "pd_button.c"
    "pd_ha.c"
    "pd_diag.c"
    "pd_web.c"
    "pd_app.c"
    "pd_bootguard.c"
    "pd_bootguard_esp.c"
    "pd_ota_check.c"
)

# Light extension sources: the extension hooks, light settings, the light engine, and the printer, relay, DDP, and audio
# modules that feed it. The core calls none of the printer modules directly: it reaches them only through the pd_ext.h hooks.
set(PD_LIGHT_SRCS
    "pd_light_names.c"
    "pd_printer_names.c"
    "pd_light_ext.c"
    "pd_light_settings.c"
    "pd_light_web.c"
    "pd_light_ha.c"
    "pd_fx.c"
    "pd_light.c"
    "pd_fan.c"
    "pd_printer.c"
    "pd_bambu.c"
    "pd_bambu_parse.c"
    "pd_ssdp.c"
    "pd_relay.c"
    "pd_relay_logic.c"
    "pd_ddp.c"
    "pd_ddp_parse.c"
    "pd_audio.c"
    "pd_audio_dsp.c"
)

idf_component_register(
    SRCS
        ${PD_CORE_SRCS}
        ${PD_LIGHT_SRCS}
    INCLUDE_DIRS "."
    REQUIRES
        esp_wifi esp_netif esp_event nvs_flash esp_http_server mqtt esp_timer
        app_update esp_partition driver json esp_app_format lwip spi_flash
        efuse bootloader_support esp_hw_support
    EMBED_FILES "www/index.html.gz"
)
