#pragma once

// SDK constants supplied by the native adapter keep this error/effect policy
// directly testable without importing ESP-IDF into the host or library core.
#include <climits>
#include <cstdint>
#include "EEPROM24Cxx/Types.h"
#include "RtosTimeout.h"

namespace eeprom24cxx_cli {
// i2c_master_* calls take int milliseconds and wait in whole RTOS ticks. Pass
// configTICK_RATE_HZ so a requested timeout never expires early (see RtosTimeout.h).
// The cap also keeps pdMS_TO_TICKS's 32-bit multiplication from wrapping.
inline int idfTimeoutMs(uint32_t requestedMs, uint32_t tickRateHz) {
  const uint32_t intLimit = static_cast<uint32_t>(INT_MAX);
  const uint32_t tickLimit = tickRateHz ? UINT32_MAX / tickRateHz : intLimit;
  return static_cast<int>(rtosTimeoutMs(requestedMs, tickRateHz,
                                        tickLimit < intLimit ? tickLimit : intLimit));
}

struct IdfResultMapper {
  int32_t ok;
  int32_t timeout;
  int32_t invalidArgument;
  int32_t invalidResponse;
  int32_t notFound;

  EEPROM24Cxx::TransportResult transaction(int32_t error, size_t tx, size_t rx,
                                            bool memoryWrite) const {
    using namespace EEPROM24Cxx;
    if (error == ok) return TransportResult::Ok(tx, rx);
    // Ordinary transfers cannot identify which byte NACKed. Only the
    // address-only probe may report the NACK_ADDRESS required by ACK polling.
    const auto code = error == timeout ? TransportCode::TIMEOUT :
        error == invalidResponse || error == notFound ? TransportCode::NACK_UNSPECIFIED :
        TransportCode::IO_ERROR;
    return TransportResult::Error(code, error, !memoryWrite ? WriteCommit::NOT_APPLICABLE :
        error == invalidArgument ? WriteCommit::NOT_COMMITTED : WriteCommit::INDETERMINATE);
  }
  EEPROM24Cxx::TransportResult probe(int32_t error) const {
    using namespace EEPROM24Cxx;
    if (error == ok) return TransportResult::Ok(0, 0);
    return TransportResult::Error(error == notFound ? TransportCode::NACK_ADDRESS :
        error == timeout ? TransportCode::TIMEOUT : TransportCode::IO_ERROR,
        error, WriteCommit::NOT_APPLICABLE);
  }
};

template <class Device, class Receive, class WriteRead>
int32_t idfReadTransaction(Device device, const uint8_t* tx, size_t txLength,
    uint8_t* rx, size_t rxLength, int timeoutMs, Receive receive, WriteRead writeRead) {
  if (txLength == 0) return receive(device, rx, rxLength, timeoutMs);
  return writeRead(device, tx, txLength, rx, rxLength, timeoutMs);
}
} // namespace eeprom24cxx_cli
