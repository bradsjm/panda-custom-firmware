# Panda PWR experimental firmware. ESP-IDF v5.5.5, target esp32c2. Shared code lives in ../../components.
cmake_minimum_required(VERSION 3.16)
# App version stored in the image header. It is the only firmware version source.
set(PROJECT_VER "0.1.12")
# Product family of the shared core: power builds no light, printer, or audio code. tools/build.sh reads this line.
set(PD_FAMILY power)
# Shared components of all Panda products.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(panda_pwr_open)
