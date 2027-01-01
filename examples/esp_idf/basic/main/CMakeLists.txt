# ESP-IDF uses the checkout directory as the component name. Do not require
# consumers to name their checkout EEPROM24Cxx (archive and package names vary).
get_filename_component(EEPROM24CXX_COMPONENT_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
get_filename_component(EEPROM24CXX_COMPONENT_NAME "${EEPROM24CXX_COMPONENT_DIR}" NAME)
set(COMMON "../../../common")
if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
  set(USB_CDC esp_usb_cdc_rom_console)  # in ESP-IDF 5 a part of esp_system
endif()
idf_component_register(
  SRCS "main.cpp" "${COMMON}/Eeprom24CxxConsole.cpp" "${COMMON}/testkit/testkit_console.cpp"
  INCLUDE_DIRS "${COMMON}" "../../../../include"
  REQUIRES ${EEPROM24CXX_COMPONENT_NAME} esp_driver_i2c esp_timer esp_driver_gpio esp_driver_uart esp_driver_usb_serial_jtag ${USB_CDC}
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)

# The console tells the commit. PlatformIO runs no CMake targets, there version_metadata.py does it.
if(NOT EEPROM24CXX_PLATFORMIO)
  include(${COMMON}/testkit/testkit_git.cmake)
  testkit_git(${COMPONENT_LIB} EEPROM24CXX)
endif()
