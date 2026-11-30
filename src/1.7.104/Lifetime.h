#pragma once
#include <cstdint>
#include <cstddef>
#include <initializer_list>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace Lifetime {
using Key = const void*;
struct Row { std::uint32_t form{}; std::vector<Key> extras; std::uint64_t seen{}; };
// Scaleform's removal of old rows can call back before native Clear finishes.
// A thread-local scope prevents these callbacks from bypassing an emptied map.
struct Clearing {
    Key list{};
    bool blocks(Key candidate) const { return list && list == candidate; }
    struct Scope {
        Clearing& state;
        Key previous;
        Scope(Clearing& target, Key value) : state(target), previous(target.list) { state.list = value; }
        ~Scope() { state.list = previous; }
    };
};

// Callers hold gate. Never dereference a remembered address: these are identities
// of borrowed data, and a destructor can invalidate them at any time.
class Cache {
public:
    std::recursive_mutex gate;
    Key list{};
    bool dirty{};
    bool queued{};
    std::uint64_t epoch{};
    std::unordered_map<Key, Row> rows;
    // Reference counts preserve a watch shared by multiple rows (or repeated
    // within one row) when a partial update removes/replaces just one owner.
    std::unordered_map<Key, std::size_t> watched;
    std::uint64_t sweepGeneration{};

    void clear() {
        rows.clear(); watched.clear(); dirty = queued = false; ++epoch;
    }
    bool begin(Key newList, bool nativeFull) {
        const bool full = list != newList || dirty || nativeFull;
        list = newList;
        queued = false;
        if (full) clear();
        return full;
    }
    void add(Key entry, std::uint32_t form, std::vector<Key> extras) {
        auto [it, inserted] = rows.try_emplace(entry);
        (void)inserted;
        // Register replacements first so unchanged/shared watches keep their
        // nodes. There is no unlocked interval during this operation.
        for (auto extra : extras) if (extra) ++watched[extra];
        unwatch(it->second);
        it->second = {form, std::move(extras), 0};
    }
    bool retire(Key extra) {
        if (!watched.contains(extra)) return false;
        dirty = true;
        ++epoch;
        return true;
    }
    // Diagnostic only: no row scan on the ordinary destructor path.
    std::uint32_t formFor(Key extra) const {
        for (const auto& [entry, row] : rows) {
            (void)entry;
            for (auto candidate : row.extras) if (candidate == extra) return row.form;
        }
        return 0;
    }
    template<class Range, class Project>
    void prune(const Range& live, Project entryOf) {
        // Mark directly from native rows: no temporary hash set, no rebuilding
        // unchanged watched nodes after every partial/full refresh.
        if (++sweepGeneration == 0) {
            for (auto& [entry, row] : rows) { (void)entry; row.seen = 0; }
            sweepGeneration = 1;
        }
        for (const auto& item : live) {
            const auto it = rows.find(entryOf(item));
            if (it != rows.end()) it->second.seen = sweepGeneration;
        }
        for (auto it = rows.begin(); it != rows.end();) {
            if (it->second.seen != sweepGeneration) {
                unwatch(it->second);
                it = rows.erase(it);
            } else ++it;
        }
        // A retired pointer remains invalid until a FULL reconstruction, even
        // if its address has been reused or a partial update removed its row.
    }
    void prune(std::initializer_list<Key> live) {
        prune(live, [](Key entry) { return entry; });
    }
    bool blocksList(Key candidate) const { return dirty && candidate == list; }
    bool blocksEntry(Key candidate) const { return dirty && rows.contains(candidate); }
private:
    void unwatch(const Row& row) {
        for (auto extra : row.extras) {
            if (!extra) continue;
            const auto it = watched.find(extra);
            if (it != watched.end() && --it->second == 0) watched.erase(it);
        }
    }
};
}
