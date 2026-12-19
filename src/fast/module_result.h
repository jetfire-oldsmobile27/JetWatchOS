// module_result.h — C++23 error-code foundation for std::expected.
//
// Modules return ModuleResult (void) or ModuleExpected<T> instead of a bare
// bool/string.  The UI can then show a stable code plus a Russian message
// without parsing human-readable log text.
#pragma once

#include <cstdint>
#include <expected>

namespace jw::result {

enum class ModuleError : std::uint8_t {
  Ok = 0,
  InsufficientMemory,
  PowerSaveEnabled,
  ScreenOff,
  Busy,
  NotAvailable,
  Timeout,
  Internal,
};

using Result = std::expected<void, ModuleError>;
template <class T>
using Expected = std::expected<T, ModuleError>;

[[nodiscard]] constexpr const char *code(ModuleError e) noexcept {
  switch (e) {
    case ModuleError::Ok: return "OK";
    case ModuleError::InsufficientMemory: return "E-MEM";
    case ModuleError::PowerSaveEnabled: return "E-PWR";
    case ModuleError::ScreenOff: return "E-DISP";
    case ModuleError::Busy: return "E-BUSY";
    case ModuleError::NotAvailable: return "E-N/A";
    case ModuleError::Timeout: return "E-TIME";
    case ModuleError::Internal: return "E-INT";
  }
  return "E-INT";
}

[[nodiscard]] constexpr const char *text(ModuleError e) noexcept {
  switch (e) {
    case ModuleError::Ok: return "";
    case ModuleError::InsufficientMemory: return "недостаточно памяти";
    case ModuleError::PowerSaveEnabled: return "включено энергосбережение";
    case ModuleError::ScreenOff: return "экран выключен";
    case ModuleError::Busy: return "модуль занят";
    case ModuleError::NotAvailable: return "модуль недоступен";
    case ModuleError::Timeout: return "таймаут";
    case ModuleError::Internal: return "внутренняя ошибка";
  }
  return "внутренняя ошибка";
}

}  // namespace jw::result
