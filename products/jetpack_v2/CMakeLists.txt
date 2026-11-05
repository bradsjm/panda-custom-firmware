# Panda Jetpack v2 light firmware. ESP-IDF v5.5.5, target esp32c3. Shared code lives in ../../components.
cmake_minimum_required(VERSION 3.16)
# App version stored in the image header. It is the only firmware version source.
set(PROJECT_VER "0.2.6")
# Product family: light selects the light extension, power selects the power extension.
set(PD_FAMILY light)
# Shared components of all Panda products.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(panda_jetpack_open)
