#include <Windows.h>
#include <MinHook.h>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include "EngineEntries.h"

#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)
using Call = std::uintptr_t (*)();
Call previous{};
std::uintptr_t Replacement() { return 0xA16E1170; }
std::uintptr_t Chained() { return previous() + 1; }
int main() {
    try {
        CHECK(MH_Initialize() == MH_OK);
        auto page = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        CHECK(page != nullptr);
        for (const auto& fixture : fixtures) {
            std::memset(page, 0xCC, 4096);
            std::memcpy(page, fixture.code.data(), fixture.code.size());
            void* trampoline{};
            CHECK(MH_CreateHook(page, reinterpret_cast<void*>(Replacement), &trampoline) == MH_OK);
            CHECK(trampoline != nullptr);
            CHECK(MH_QueueEnableHook(page) == MH_OK);
            CHECK(MH_ApplyQueued() == MH_OK);
            // Execute only the detour, never the engine function body.
            CHECK(reinterpret_cast<Call>(page)() == 0xA16E1170);
            CHECK(MH_DisableHook(page) == MH_OK);
            CHECK(std::memcmp(page, fixture.code.data(), fixture.code.size()) == 0);
            CHECK(MH_RemoveHook(page) == MH_OK);
            std::cout << "PASS: ID=" << fixture.id << " relocation, detour dispatch, exact rollback\n";
        }
        // Existing hook test: E9 -> mov eax,41; ret. Original chaining must keep
        // the preceding replacement instead of jumping behind it.
        std::memset(page, 0xCC, 4096);
        page[0] = 0xE9;
        const std::int32_t delta = 128 - 5;
        std::memcpy(page + 1, &delta, 4);
        const unsigned char target[]{0xB8,41,0,0,0,0xC3};
        std::memcpy(page + 128, target, sizeof(target));
        FlushInstructionCache(GetCurrentProcess(), page, 4096);
        CHECK(MH_CreateHook(page, reinterpret_cast<void*>(Chained), reinterpret_cast<void**>(&previous)) == MH_OK);
        CHECK(MH_EnableHook(page) == MH_OK);
        CHECK(reinterpret_cast<Call>(page)() == 42);
        CHECK(MH_DisableHook(page) == MH_OK);
        CHECK(reinterpret_cast<Call>(page)() == 41);
        CHECK(MH_RemoveHook(page) == MH_OK);
        CHECK(MH_Uninitialize() == MH_OK);
        VirtualFree(page, 0, MEM_RELEASE);
        std::cout << "PASS: pre-existing E9 hook preserved\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
