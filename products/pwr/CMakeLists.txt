# SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
# SPDX-License-Identifier: GPL-3.0-or-later
# Panda PWR firmware. ESP-IDF v5.5.5, target esp32c2. Shared code lives in ../../components.
cmake_minimum_required(VERSION 3.16)
# App version stored in the image header. It is the only firmware version source.
# x-release-please-start-version
set(PROJECT_VER "0.1.26")
# x-release-please-end
# Product family of the shared core: power builds no light, printer, or audio code. tools/build.sh reads this line.
set(PD_FAMILY power)
# Shared components of all Panda products.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Limit cJSON nesting to 16 levels. The default of 1000 can overflow the 6144-byte HTTP task stack.
idf_build_set_property(COMPILE_OPTIONS "-DCJSON_NESTING_LIMIT=16" APPEND)
project(panda_pwr_open)
