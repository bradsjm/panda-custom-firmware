# Shared code of all Panda products: settings, state, network, button, light, printer, Home Assistant, diagnostics, web.
idf_component_register(
    SRCS
        "pd_state.c"
        "pd_settings.c"
        "pd_net.c"
        "pd_button.c"
        "pd_fx.c"
        "pd_light.c"
        "pd_printer.c"
        "pd_bambu.c"
        "pd_bambu_parse.c"
        "pd_ssdp.c"
        "pd_relay.c"
        "pd_relay_logic.c"
        "pd_ddp.c"
        "pd_ddp_parse.c"
        "pd_ha.c"
        "pd_diag.c"
        "pd_hwprobe.c"
        "pd_web.c"
        "pd_app.c"
        "pd_bootguard.c"
        "pd_bootguard_esp.c"
        "pd_ota_check.c"
        "pd_audio.c"
        "pd_audio_dsp.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_wifi esp_netif esp_event nvs_flash esp_http_server mqtt esp_timer
        app_update esp_partition driver json esp_app_format lwip spi_flash
        efuse bootloader_support esp_hw_support
    EMBED_FILES "www/index.html.gz"
)
