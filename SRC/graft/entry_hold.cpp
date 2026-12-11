// Copyright (C) 2025-2026 6wingSerap
// SPDX-License-Identifier: GPL-3.0-or-later
#include "graft/entry_hold.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cstring>
#include <format>

#include "graft/engine.hpp"

// Почему стоянка на точке входа и что исполняется, пока главный поток ждёт, — в entry_hold.hpp.
namespace graft::entry_hold {
namespace {

constexpr std::size_t kJumpSize    = 14;    // jmp [rip+0] + адрес
constexpr DWORD       kWaitMs      = 30000; // поток установки повис — игра идёт, как шла бы без стоянки
constexpr UINT        kBrokenEntry = 0x6E;

std::array<std::uint8_t, kJumpSize> g_saved{};
std::uint8_t*                       g_entry = nullptr;
HANDLE                              g_ready = nullptr;
std::atomic<bool>                   g_armed{false};

bool write_code(std::uint8_t* at, const void* bytes, std::size_t n) {
    DWORD old{};
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) {
        return false;
    }
    std::memcpy(at, bytes, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return true;
}

// Сюда прыгает главный поток вместо точки входа exe. Пришёл — значит, загрузчик закончил и лока
// не держит: поток установки грузит плагины, мы ждём его конца.
DWORD WINAPI held(void* peb) {
    std::uint8_t* const entry = g_entry;
    if (!write_code(entry, g_saved.data(), g_saved.size())) {
        // Байты не вернулись — идти в exe нечем, а на прыжке сюда — вечный круг.
        log("! entry hold: cannot restore the exe entry point - terminating");
        TerminateProcess(GetCurrentProcess(), kBrokenEntry);
    }
    const ULONGLONG since = GetTickCount64();
    const DWORD     wait  = WaitForSingleObject(g_ready, kWaitMs);
    CloseHandle(g_ready);
    g_ready = nullptr;
    g_entry = nullptr;
    g_armed.store(false, std::memory_order_release);
    if (wait == WAIT_OBJECT_0) {
        log(std::format("exe entry held {} ms: plugins loaded before the engine", GetTickCount64() - since));
    } else {
        log(std::format("! exe entry held {} ms, install still running ({}) - the engine starts alongside it",
                        GetTickCount64() - since,
                        wait == WAIT_TIMEOUT ? "timeout" : "wait failed"));
    }
    return reinterpret_cast<DWORD(WINAPI*)(void*)>(entry)(peb);
}

} // namespace

bool known_entry(std::span<const std::uint8_t> code) {
    constexpr std::uint8_t sub[] = {0x48, 0x83, 0xEC, 0x28};
    constexpr std::uint8_t add[] = {0x48, 0x83, 0xC4, 0x28};
    return code.size() >= 18 && std::memcmp(code.data(), sub, 4) == 0 && code[4] == 0xE8 &&
           std::memcmp(code.data() + 9, add, 4) == 0 && code[13] == 0xE9;
}

bool arm(void* entry, void* ready) {
    auto* const at = static_cast<std::uint8_t*>(entry);
    if (!at || !ready || g_armed.load(std::memory_order_acquire) || !known_entry({at, 18})) {
        return false;
    }
    std::array<std::uint8_t, kJumpSize> jump{0xFF, 0x25, 0, 0, 0, 0};
    const auto                          target = reinterpret_cast<std::uintptr_t>(&held);
    std::memcpy(jump.data() + 6, &target, sizeof target);
    std::memcpy(g_saved.data(), at, kJumpSize);
    g_entry = at;
    g_ready = static_cast<HANDLE>(ready);
    g_armed.store(true, std::memory_order_release);
    if (!write_code(at, jump.data(), jump.size())) {
        g_armed.store(false, std::memory_order_release);
        g_entry = nullptr;
        g_ready = nullptr;
        return false;
    }
    return true;
}

bool armed() {
    return g_armed.load(std::memory_order_acquire);
}

} // namespace graft::entry_hold
