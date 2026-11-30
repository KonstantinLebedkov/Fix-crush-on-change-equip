#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <MinHook.h>
#include <Windows.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <array>
#include <atomic>
#include <filesystem>
#include "Lifetime.h"

namespace {
constexpr REL::Version Runtime{1, 7, 104, 0};
constexpr auto Name = "InventoryExtraDataGuard";
Lifetime::Cache cache;
thread_local RE::ItemList* buildingList{};
thread_local Lifetime::Clearing clearing;
std::atomic<unsigned> retireLogs{}, previewLogs{}, rebuildLogs{};
bool diagnostics{}; // Read once, before any hook is installed.

using DestroyFn = void (*)(void*);
using AddFn = RE::ItemList::Item* (*)(RE::ItemList*, RE::InventoryEntryData*, const RE::RefHandle*);
using ClearFn = void (*)(RE::ItemList*);
using SelectFn = RE::ItemList::Item* (*)(RE::ItemList*);
using PreviewFn = void (*)(RE::Inventory3DManager*, RE::InventoryEntryData*);
using RefreshFn = void (*)(RE::InventoryMenu*);
DestroyFn originalDestroy{};
AddFn originalAdd{};
ClearFn originalClear{};
SelectFn originalSelect{};
PreviewFn originalPreview{};
RefreshFn originalRefresh{};

static_assert(offsetof(RE::InventoryEntryData, extraLists) == 8);
static_assert(offsetof(RE::ItemList, items) == 0x38);
static_assert(offsetof(RE::ItemList, unk50) == 0x50);
static_assert(sizeof(RE::InventoryMenu::RUNTIME_DATA) == 0x58);

bool ReadDiagnostics() {
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ReadDiagnostics), &module)) return false;
    std::array<wchar_t, 32768> path{};
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return false;
    auto ini = std::filesystem::path(path.data()).replace_extension(L".ini");
    return GetPrivateProfileIntW(L"Diagnostics", L"Enabled", 0, ini.c_str()) == 1;
}

void Stack() {
    std::array<void*, 20> frames{};
    const auto count = CaptureStackBackTrace(1, static_cast<DWORD>(frames.size()), frames.data(), nullptr);
    for (USHORT i = 0; i < count; ++i) {
        HMODULE module{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(frames[i]), &module)) {
            std::array<wchar_t, 1024> name{};
            GetModuleFileNameW(module, name.data(), static_cast<DWORD>(name.size()));
            spdlog::info("  #{} {}+{:X}", i, std::filesystem::path(name.data()).filename().string(),
                reinterpret_cast<std::uintptr_t>(frames[i]) - reinterpret_cast<std::uintptr_t>(module));
        } else spdlog::info("  #{} {}", i, frames[i]);
    }
}

// Only called on the UI thread. The destructor hook never calls UI/Papyrus.
void RequestRefresh(RE::ItemList* list) {
    {
        std::scoped_lock lock(cache.gate);
        if (!cache.blocksList(list) || cache.queued) return;
    }
    const auto ui = RE::UI::GetSingleton();
    const auto menu = ui ? ui->GetMenu<RE::InventoryMenu>() : nullptr;
    if (!menu || menu->GetRuntimeData().itemList != list) return;
    {
        std::scoped_lock lock(cache.gate);
        if (!cache.blocksList(list) || cache.queued) return;
        cache.queued = true;
    }
    // Native Update marks the cache unavailable AND queues a complete rebuild.
    list->Update(RE::PlayerCharacter::GetSingleton());
}

void Destroy(void* extra) {
    // Native BaseExtraList destruction does not take ExtraDataList's read/write
    // lock. Serialize it with the preview's use of borrowed data. Recursion is
    // required: preview cleanup can itself destroy unrelated temporary lists.
    std::scoped_lock lock(cache.gate);
    if (cache.retire(extra) && diagnostics && retireLogs.fetch_add(1, std::memory_order_relaxed) < 64) {
        spdlog::info("RETIRED cached extra={} form={:08X} epoch={} tid={}; inventory cache invalidated BEFORE destruction",
            extra, cache.formFor(extra), cache.epoch, GetCurrentThreadId());
        Stack();
        spdlog::default_logger()->flush(); // One flush for the whole diagnostic event.
    }
    originalDestroy(extra);
}

RE::ItemList::Item* Add(RE::ItemList* list, RE::InventoryEntryData* entry, const RE::RefHandle* owner) {
    if (list != buildingList || !entry) return originalAdd(list, entry, owner);
    std::scoped_lock lock(cache.gate);
    std::vector<Lifetime::Key> extras;
    if (entry->extraLists) {
        for (const auto extra : *entry->extraLists) if (extra) extras.push_back(extra);
    }
    // Capture addresses before native row construction reads their contents.
    cache.add(entry, entry->object ? entry->object->GetFormID() : 0, std::move(extras));
    return originalAdd(list, entry, owner);
}

void Clear(RE::ItemList* list) {
    bool tracked{};
    {
        std::scoped_lock lock(cache.gate);
        tracked = cache.list == list;
    }
    if (!tracked) { originalClear(list); return; }
    Lifetime::Clearing::Scope scope(clearing, list);
    {
        std::scoped_lock lock(cache.gate);
        if (cache.list == list) cache.clear();
    }
    originalClear(list);
}

RE::ItemList::Item* Select(RE::ItemList* list) {
    if (clearing.blocks(list)) return nullptr;
    bool stale{};
    {
        std::scoped_lock lock(cache.gate);
        stale = cache.blocksList(list);
    }
    if (stale) { RequestRefresh(list); return nullptr; }
    return originalSelect(list);
}

void Preview(RE::Inventory3DManager* manager, RE::InventoryEntryData* entry) {
    RE::ItemList* list{};
    {
        std::unique_lock lock(cache.gate);
        if (clearing.blocks(cache.list)) return;
        const auto it = cache.rows.find(entry);
        if (it == cache.rows.end()) {
            lock.unlock();
            originalPreview(manager, entry);
            return;
        }
        if (diagnostics && cache.dirty && previewLogs.fetch_add(1, std::memory_order_relaxed) < 64) {
            spdlog::info("PREVIEW form={:08X} entry={} extra={} dirty={} epoch={} tid={}", it->second.form,
                static_cast<void*>(entry), it->second.extras.empty() ? nullptr : it->second.extras.front(),
                cache.dirty, cache.epoch, GetCurrentThreadId());
            spdlog::default_logger()->flush();
        }
        if (!cache.dirty) { // Membership was already checked above.
            // Keep the borrowed lists alive for this synchronous preview load.
            // Native code makes its own copy before queuing the 3D load task.
            originalPreview(manager, entry);
            return;
        }
        list = static_cast<RE::ItemList*>(const_cast<void*>(cache.list));
    }
    RequestRefresh(list);
}

void Refresh(RE::InventoryMenu* menu) {
    auto& runtime = menu->GetRuntimeData();
    const auto list = runtime.itemList;
    {
        std::scoped_lock lock(cache.gate);
        const bool invalidated = cache.dirty && cache.list == list;
        // unk60 is pendingUpdateObjects in the inspected 1.6.1170 engine; 1.7.104 layout requires validation.
        if (cache.begin(list, runtime.unk60.empty())) runtime.unk60.clear();
        if (diagnostics && invalidated && rebuildLogs.fetch_add(1, std::memory_order_relaxed) < 64) {
            spdlog::info("FULL REBUILD replacing invalidated inventory rows; epoch={}", cache.epoch);
            spdlog::default_logger()->flush();
        }
    }
    struct Scope {
        RE::ItemList* previous{buildingList};
        explicit Scope(RE::ItemList* value) { buildingList = value; }
        ~Scope() { buildingList = previous; }
    } scope(list);
    originalRefresh(menu);
    {
        std::scoped_lock lock(cache.gate);
        if (list) cache.prune(list->items, [](const auto item) -> Lifetime::Key {
            return item ? item->data.objDesc : nullptr;
        });
        else cache.prune({});
    }
    if (list) RequestRefresh(list);
}

struct Hook { std::uint64_t id; void* replacement; void** original; void* target{}; };
bool Install() {
    auto status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) return false;
    std::array hooks{
        Hook{11572, reinterpret_cast<void*>(Destroy), reinterpret_cast<void**>(&originalDestroy)},
        Hook{51011, reinterpret_cast<void*>(Add), reinterpret_cast<void**>(&originalAdd)},
        Hook{51014, reinterpret_cast<void*>(Clear), reinterpret_cast<void**>(&originalClear)},
        Hook{51017, reinterpret_cast<void*>(Select), reinterpret_cast<void**>(&originalSelect)},
        Hook{51757, reinterpret_cast<void*>(Preview), reinterpret_cast<void**>(&originalPreview)},
        Hook{51866, reinterpret_cast<void*>(Refresh), reinterpret_cast<void**>(&originalRefresh)}
    };
    std::size_t created{};
    for (auto& hook : hooks) {
        hook.target = reinterpret_cast<void*>(REL::ID(hook.id).address());
        status = MH_CreateHook(hook.target, hook.replacement, hook.original);
        if (status != MH_OK) {
            spdlog::error("Create hook ID {}: {}", hook.id, MH_StatusToString(status));
            for (std::size_t i = 0; i < created; ++i) MH_RemoveHook(hooks[i].target);
            return false;
        }
        ++created;
    }
    for (auto& hook : hooks) {
        status = MH_QueueEnableHook(hook.target);
        if (status != MH_OK) {
            spdlog::error("Queue hook ID {}: {}; rolling back", hook.id, MH_StatusToString(status));
            for (auto& own : hooks) MH_RemoveHook(own.target);
            return false;
        }
    }
    status = MH_ApplyQueued();
    if (status != MH_OK) {
        spdlog::error("Activate hooks: {}; rolling back this plugin's hooks", MH_StatusToString(status));
        for (auto& hook : hooks) { MH_DisableHook(hook.target); MH_RemoveHook(hook.target); }
        return false;
    }
    if (diagnostics) for (const auto& hook : hooks) spdlog::info("Hook ID={} RVA={:X}", hook.id,
        reinterpret_cast<std::uintptr_t>(hook.target) - REL::Module::get().base());
    return true;
}

void Message(SKSE::MessagingInterface::Message* message) {
    if (message->type == SKSE::MessagingInterface::kPostPostLoad) {
        spdlog::info("Guard {}", Install() ? "ACTIVE; six lifetime/UI hooks enabled" : "INACTIVE; hooks unavailable");
        spdlog::default_logger()->flush();
    }
}
}

extern "C" __declspec(dllexport) constinit auto SKSEPlugin_Version = [] {
    SKSE::PluginVersionData version{};
    version.PluginVersion(REL::Version{1, 0, 1, 0});
    version.PluginName(Name);
    version.AuthorName("Local Skyrim Tools");
    version.UsesUpdatedStructs();
    version.CompatibleVersions({Runtime});
    return version;
}();

SKSEPluginLoad(const SKSE::LoadInterface* skse) {
    if (skse->IsEditor() || skse->RuntimeVersion() != Runtime) return false;
    SKSE::Init(skse);
    diagnostics = ReadDiagnostics();
    auto folder = SKSE::log::log_directory();
    if (!folder) return false;
    auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>((*folder / "InventoryExtraDataGuard.log").string(), 4 * 1024 * 1024, 2);
    auto logger = std::make_shared<spdlog::logger>(Name, sink);
    spdlog::set_default_logger(logger);
    logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%t] %v");
    logger->flush_on(spdlog::level::warn);
    spdlog::info("SESSION InventoryExtraDataGuard 1.0.1; Skyrim 1.7.104; Diagnostics={}", diagnostics);
    logger->flush();
    return SKSE::GetMessagingInterface()->RegisterListener(Message);
}

