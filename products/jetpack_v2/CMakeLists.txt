# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Panda Jetpack v2 light firmware. ESP-IDF v5.5.5, target esp32c3. Shared code lives in ../../components.
cmake_minimum_required(VERSION 3.16)
# App version stored in the image header. It is the only firmware version source.
# x-release-please-start-version
set(PROJECT_VER "0.3.1")
# x-release-please-end
# Product family: light selects the light extension, power selects the power extension.
set(PD_FAMILY light)
# Audio capture: the Jetpack has no microphone, so the audio modules are not linked.
set(PD_AUDIO OFF)
# Read-only diagnostics: the Jetpack serves GET /api/diagnostics. Every other product leaves it off.
set(PD_DIAG ON)
# Shared components of all Panda products.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Limit cJSON nesting to 16 levels. The default of 1000 can overflow the 6144-byte HTTP task stack.
idf_build_set_property(COMPILE_OPTIONS "-DCJSON_NESTING_LIMIT=16" APPEND)
project(panda_jetpack_open)
