# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Shared code of all Panda products: a core (settings, state, network, button, Home Assistant, diagnostics, web, boot guard)
# and the light extension (light, printer, relay, DDP, audio). The core links into every product. The light extension
# links into the light family only. A power or heater product supplies its own extension in its main component.
# Each product CMakeLists.txt sets PD_FAMILY to light, power, or heater before it includes the ESP-IDF project file.

# ESP-IDF reads every component CMakeLists.txt once in an early expansion pass that runs without the project
# variables. The family is checked and used only in the real configuration pass.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT DEFINED PD_FAMILY)
        message(FATAL_ERROR "PD_FAMILY is not set. Add set(PD_FAMILY light), set(PD_FAMILY power), or set(PD_FAMILY heater) before the project include.")
    endif()
    if(NOT (PD_FAMILY STREQUAL "light" OR PD_FAMILY STREQUAL "power" OR PD_FAMILY STREQUAL "heater"))
        message(FATAL_ERROR "PD_FAMILY is '${PD_FAMILY}'. It must be exactly 'light', 'power', or 'heater'.")
    endif()
endif()

# Core sources: shared by every product family.
set(PD_CORE_SRCS
    "pd_state.c"
    "pd_settings.c"
    "pd_settings_codec.c"
    "pd_net.c"
    "pd_net_dns.c"
    "pd_ha.c"
    "pd_ha_owed.c"
    "pd_web.c"
    "pd_web_ws.c"
    "pd_app.c"
    "pd_bootguard.c"
    "pd_bootguard_esp.c"
    "pd_ota_check.c"
)

# Shared printer sources: the parser, Bambu client, SSDP discovery, relay, relay logic, and the printer settings
# helpers. They link into the light and heater families, never into power. The core reaches them only through the
# pd_ext.h hooks and the printer owner.
set(PD_PRINTER_SRCS
    "pd_printer_names.c"
    "pd_printer_settings.c"
    "pd_printer.c"
    "pd_bambu.c"
    "pd_bambu_parse.c"
    "pd_ssdp.c"
    "pd_relay.c"
    "pd_relay_logic.c"
)

# Light extension sources: the extension hooks, the BOOT button, light settings, the light engine, and the DDP, audio, and fan-input
# modules that feed it. The printer sources come from PD_PRINTER_SRCS.
set(PD_LIGHT_SRCS
    "pd_light_names.c"
    "pd_light_ext.c"
    "pd_button.c"
    "pd_light_settings.c"
    "pd_light_web.c"
    "pd_light_ha.c"
    "pd_fx.c"
    "pd_light_logic.c"
    "pd_light.c"
    "pd_fan.c"
    "pd_fan_logic.c"
    "pd_ddp.c"
    "pd_ddp_parse.c"
)

# Sources, family, and embedded UI asset of the selected family. The early expansion pass takes the light set, which
# has the same REQUIRES as the power set.
set(PD_SRCS ${PD_CORE_SRCS})
# Each family embeds its own UI page. The early expansion pass runs before PD_FAMILY is set, so it names the light page,
# whose REQUIRES match the power page. build.sh builds both pages before every firmware build.
if(CMAKE_BUILD_EARLY_EXPANSION)
    set(PD_EMBED_FILES "www/light/index.html.gz")
else()
    set(PD_EMBED_FILES "www/${PD_FAMILY}/index.html.gz")
endif()
if(CMAKE_BUILD_EARLY_EXPANSION OR PD_FAMILY STREQUAL "light")
    # The light family builds the pure background-join rule of pd_net.c: every family shares it.
    list(APPEND PD_SRCS ${PD_LIGHT_SRCS} ${PD_PRINTER_SRCS} "pd_net_policy.c")
elseif(PD_FAMILY STREQUAL "power")
    # Pure Touch channel and access-point policy of pd_net.c. Every family builds the shared background-join rule.
    list(APPEND PD_SRCS "pd_net_policy.c")
elseif(PD_FAMILY STREQUAL "heater")
    # The heater network code reuses the quiet background-join rule from this pure policy file, without the Touch manager.
    # The heater family links the shared printer set and no light engine, DDP, audio, or fan-input source.
    list(APPEND PD_SRCS "pd_net_policy.c" ${PD_PRINTER_SRCS})
endif()

# Audio capture links into the light family only when the product sets PD_AUDIO. The early
# expansion pass takes it unconditionally, so its REQUIRES match the real pass either way.
if(CMAKE_BUILD_EARLY_EXPANSION OR (PD_FAMILY STREQUAL "light" AND PD_AUDIO))
    list(APPEND PD_SRCS "pd_audio.c" "pd_audio_dsp.c")
endif()

# Read-only device diagnostics link into the image only when the product sets PD_DIAG. The early
# expansion pass takes them unconditionally, so the REQUIRES match the real pass either way.
if(CMAKE_BUILD_EARLY_EXPANSION OR PD_DIAG)
    list(APPEND PD_SRCS "pd_diag.c")
endif()

idf_component_register(
    SRCS ${PD_SRCS}
    INCLUDE_DIRS "."
    REQUIRES
        esp_wifi esp_netif esp_event nvs_flash esp_http_server mqtt esp_timer
        app_update esp_partition driver json esp_app_format lwip spi_flash
        efuse bootloader_support esp_hw_support
    EMBED_FILES ${PD_EMBED_FILES}
)

# Exactly one family macro for every source that includes pd.h. The power and heater families also put the product
# main directory on the include path, because pd.h includes pwr_types.h or breath_types.h from it.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(PD_FAMILY STREQUAL "light")
        target_compile_definitions(${COMPONENT_LIB} PUBLIC PD_FAMILY_LIGHT=1)
        if(PD_AUDIO)
            target_compile_definitions(${COMPONENT_LIB} PUBLIC PD_HAS_AUDIO=1)
        endif()
    elseif(PD_FAMILY STREQUAL "heater")
        idf_build_get_property(project_dir PROJECT_DIR)
        target_compile_definitions(${COMPONENT_LIB} PUBLIC PD_FAMILY_HEATER=1)
        target_include_directories(${COMPONENT_LIB} PUBLIC "${project_dir}/main")
    else()
        idf_build_get_property(project_dir PROJECT_DIR)
        target_compile_definitions(${COMPONENT_LIB} PUBLIC PD_FAMILY_POWER=1)
        target_include_directories(${COMPONENT_LIB} PUBLIC "${project_dir}/main")
    endif()
    if(PD_DIAG)
        target_compile_definitions(${COMPONENT_LIB} PUBLIC PD_HAS_DIAG=1)
    endif()
endif()
