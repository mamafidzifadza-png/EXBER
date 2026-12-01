#pragma once
#include <Windows.h>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace Rbx {

// Thin wrapper over a target process handle. Nt* is preferred because it skips
// the Win32 layer; ReadProcessMemory is only the fallback.
class Memory {
public:
    explicit Memory(HANDLE process) : process_(process) {}

    bool Read(uintptr_t address, void* out, size_t size) const;
    bool Write(uintptr_t address, const void* data, size_t size) const;

    template <typename T>
    bool Read(uintptr_t address, T& out) const {
        static_assert(std::is_trivially_copyable_v<T>, "T must be trivially copyable");
        return Read(address, &out, sizeof(T));
    }

    template <typename T>
    bool Write(uintptr_t address, const T& value) const {
        static_assert(std::is_trivially_copyable_v<T>, "T must be trivially copyable");
        return Write(address, &value, sizeof(T));
    }

    template <typename T>
    std::optional<T> ReadOpt(uintptr_t address) const {
        T value{};
        if (!Read(address, value)) return std::nullopt;
        return value;
    }

    // Reads a NUL-terminated string, stopping after maxLen bytes.
    std::optional<std::string> ReadString(uintptr_t address, size_t maxLen = 260) const;

    uintptr_t Allocate(size_t size, DWORD protect = PAGE_READWRITE) const;
    bool      Free(uintptr_t address) const;
    bool      Protect(uintptr_t address, size_t size, DWORD newProtect,
                      DWORD* oldProtect = nullptr) const;

    bool IsValid() const { return process_ != nullptr; }
    HANDLE Handle() const { return process_; }

private:
    HANDLE process_ = nullptr;
};

} // namespace Rbx
