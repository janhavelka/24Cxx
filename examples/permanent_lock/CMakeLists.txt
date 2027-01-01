cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../..")
# Board settings are those of the normal example, also the file for each target beside it.
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/../esp_idf/basic/sdkconfig.defaults")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(eeprom24cxx_permanent_lock)
