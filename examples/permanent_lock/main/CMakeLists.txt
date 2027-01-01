# ESP-IDF names the component of the library after its folder.
get_filename_component(EEPROM24CXX_COMPONENT_DIR "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
get_filename_component(EEPROM24CXX_COMPONENT_NAME "${EEPROM24CXX_COMPONENT_DIR}" NAME)
set(COMMON "../../common")
idf_component_register(
  SRCS "main.cpp" "PermanentLock.cpp" "${COMMON}/testkit/testkit_console.cpp"
  INCLUDE_DIRS "${COMMON}" "../../../include"
  REQUIRES ${EEPROM24CXX_COMPONENT_NAME} esp_driver_i2c esp_timer esp_driver_gpio esp_driver_uart esp_driver_usb_serial_jtag
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
include(${COMMON}/testkit/testkit_git.cmake)
testkit_git(${COMPONENT_LIB} EEPROM24CXX)
