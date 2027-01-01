# ESP-IDF uses the checkout directory as the component name. Do not require
# consumers to name their checkout EEPROM24Cxx (archive and package names vary).
get_filename_component(EEPROM24CXX_COMPONENT_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
get_filename_component(EEPROM24CXX_COMPONENT_NAME "${EEPROM24CXX_COMPONENT_DIR}" NAME)
set(COMMON "../../../common")
idf_component_register(
  SRCS "main.cpp" "${COMMON}/Eeprom24CxxConsole.cpp" "${COMMON}/testkit/testkit_console.cpp"
  INCLUDE_DIRS "${COMMON}" "../../../../include"
  REQUIRES ${EEPROM24CXX_COMPONENT_NAME} esp_driver_i2c esp_timer esp_driver_gpio esp_driver_uart esp_driver_usb_serial_jtag
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)

# The console tells the commit. Asked in every build, because a commit changes no source file. A package has no script.
set(VERSION_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/../../../../scripts/generate_version.py")
if(EXISTS "${VERSION_SCRIPT}")
  idf_build_get_property(python PYTHON)
  add_custom_target(git_info COMMAND ${python} "${VERSION_SCRIPT}" header "${CMAKE_CURRENT_BINARY_DIR}/git_info.h"
    BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/git_info.h")
  add_dependencies(${COMPONENT_LIB} git_info)
  target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endif()
