// Стоянка на точке входа exe — на своей точке входа той же формы, что у MSVC, без игры: «главный
// поток» не входит в неё, пока не кончилась «установка»; байты возвращены, ответ — её собственный.
// Что исполняется у exe, пока главный поток стоит (TLS), здесь не проверить — это замер на DayZ
// (graft/entry_hold.hpp); порядок «плагины раньше движка» видно только в журнале живой игры.
#include <gtest/gtest.h>

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

#include "graft/entry_hold.hpp"

namespace {

namespace hold = graft::entry_hold;

// sub rsp,28h; call stub; add rsp,28h; jmp tail  |  stub: ret  |  tail: lea eax,[rcx+1]; ret
constexpr std::array<std::uint8_t, 44> kEntry = {
    0x48,
    0x83,
    0xEC,
    0x28,
    0xE8,
    0x17,
    0x00,
    0x00,
    0x00,
    0x48,
    0x83,
    0xC4,
    0x28,
    0xE9,
    0x16,
    0x00,
    0x00,
    0x00, // 0..17
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC, // 18..31
    0xC3,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC,
    0xCC, // 32..39
    0x8D,
    0x41,
    0x01,
    0xC3, // 40..43
};

using entry_fn = DWORD(WINAPI*)(void*);

std::uint8_t* code_page(const std::uint8_t* bytes, std::size_t n) {
    auto* page = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    std::memset(page, 0xCC, 4096);
    std::memcpy(page, bytes, n);
    DWORD old{};
    VirtualProtect(page, 4096, PAGE_EXECUTE_READ, &old);
    return page;
}

TEST(EntryHold, KnowsTheMsvcStartupShape) {
    EXPECT_TRUE(hold::known_entry(kEntry));
    EXPECT_FALSE(hold::known_entry(std::span{kEntry}.first(17)));
    auto other = kEntry;
    other[13]  = 0xC3; // ret вместо jmp: функция кончилась бы раньше 14 байт прыжка
    EXPECT_FALSE(hold::known_entry(other));
}

TEST(EntryHold, HoldsTheEntryUntilInstallEnds) {
    std::uint8_t* const entry = code_page(kEntry.data(), kEntry.size());
    ASSERT_EQ(reinterpret_cast<entry_fn>(entry)(reinterpret_cast<void*>(41)), 42u); // форма исполнима

    const HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE       ready{};
    ASSERT_TRUE(DuplicateHandle(GetCurrentProcess(), done, GetCurrentProcess(), &ready, 0, FALSE, DUPLICATE_SAME_ACCESS));
    ASSERT_TRUE(hold::arm(entry, ready));
    EXPECT_TRUE(hold::armed());
    EXPECT_NE(std::memcmp(entry, kEntry.data(), 14), 0);
    EXPECT_FALSE(hold::arm(entry, ready)) << "стоянка одна на процесс";

    std::atomic<DWORD> answer{0};
    std::thread        main_thread{[&] { answer = reinterpret_cast<entry_fn>(entry)(reinterpret_cast<void*>(41)); }};
    std::this_thread::sleep_for(std::chrono::milliseconds{150});
    EXPECT_EQ(answer.load(), 0u) << "точка входа прошла, не дождавшись установки";
    EXPECT_EQ(std::memcmp(entry, kEntry.data(), kEntry.size()), 0) << "байты точки входа не вернулись";

    SetEvent(done);
    main_thread.join();
    EXPECT_EQ(answer.load(), 42u);
    EXPECT_FALSE(hold::armed());
    EXPECT_EQ(std::memcmp(entry, kEntry.data(), kEntry.size()), 0);
    CloseHandle(done);
    VirtualFree(entry, 0, MEM_RELEASE);
}

TEST(EntryHold, LeavesAnUnknownEntryAlone) {
    constexpr std::array<std::uint8_t, 4> tiny  = {0x8D, 0x41, 0x01, 0xC3}; // lea eax,[rcx+1]; ret — за ним чужое
    std::uint8_t* const                   entry = code_page(tiny.data(), tiny.size());
    const HANDLE                          ready = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    EXPECT_FALSE(hold::arm(entry, ready));
    EXPECT_FALSE(hold::armed());
    EXPECT_EQ(std::memcmp(entry, tiny.data(), tiny.size()), 0);
    EXPECT_EQ(entry[4], 0xCC);
    EXPECT_EQ(reinterpret_cast<entry_fn>(entry)(reinterpret_cast<void*>(1)), 2u);
    CloseHandle(ready); // не встала — дескриптор у зовущего
    VirtualFree(entry, 0, MEM_RELEASE);
}

} // namespace
