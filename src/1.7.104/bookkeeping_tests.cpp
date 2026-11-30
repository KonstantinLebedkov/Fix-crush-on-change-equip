#include "Lifetime.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <new>
#include <random>
#include <stdexcept>

// Measure actual allocations in a controlled bookkeeping operation, not time
// between game log messages. This executable does not load Skyrim or the DLL.
thread_local bool countAllocations{};
thread_local std::size_t allocations{}, releases{};
void* operator new(std::size_t bytes) {
    if (void* result = std::malloc(bytes ? bytes : 1)) {
        if (countAllocations) ++allocations;
        return result;
    }
    throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* value) noexcept {
    if (countAllocations && value) ++releases;
    std::free(value);
}
void operator delete[](void* value) noexcept { ::operator delete(value); }
void operator delete(void* value, std::size_t) noexcept { ::operator delete(value); }
void operator delete[](void* value, std::size_t) noexcept { ::operator delete(value); }

#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)
using Lifetime::Key;

void SharedAndReplacement() {
    Lifetime::Cache cache;
    int menu{}, a{}, b{}, x{}, y{}, z{};
    cache.begin(&menu, true);
    cache.add(&a, 1, {&x, &x, nullptr, &y});
    cache.add(&b, 2, {&x, &z});
    CHECK(cache.watched.at(&x) == 3);
    cache.add(&a, 1, {&y});
    CHECK(cache.watched.at(&x) == 1);
    CHECK(cache.watched.at(&y) == 1);
    CHECK(cache.retire(&x));
    CHECK(cache.formFor(&x) == 2);
    cache.prune({&a});
    CHECK(!cache.watched.contains(&x) && !cache.watched.contains(&z));
    CHECK(cache.dirty); // Removing the retired row does not revive the cache.
    CHECK(cache.begin(&menu, false));
    CHECK(!cache.dirty && cache.watched.empty());
    cache.add(&a, 1, {&x});
    cache.add(&b, 2, {&y});
    cache.prune({&a, &b});
    cache.sweepGeneration = std::numeric_limits<std::uint64_t>::max();
    cache.prune({&b});
    CHECK(!cache.rows.contains(&a) && cache.rows.contains(&b));
    CHECK(!cache.watched.contains(&x) && cache.watched.at(&y) == 1);
}

void AllocationBudget() {
    Lifetime::Cache cache;
    int menu{};
    std::array<int, 1000> rows{};
    std::array<int, 3000> extras{};
    std::array<Key, 1000> live{};
    cache.begin(&menu, true);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        live[i] = &rows[i];
        cache.add(live[i], 1, {&extras[3*i], &extras[3*i+1], &extras[3*i+2]});
    }
    allocations = releases = 0;
    countAllocations = true;
    for (unsigned pass = 0; pass < 100; ++pass) {
        cache.begin(&menu, false);
        cache.prune(live, [](Key entry) { return entry; });
    }
    countAllocations = false;
    CHECK(allocations == 0 && releases == 0);
    CHECK(cache.rows.size() == 1000 && cache.watched.size() == 3000);
    std::cout << "PASS: 100 unchanged partial sweeps, 1000 rows / 3000 extras: "
              << allocations << " allocations, " << releases << " frees\n";
}

void RandomReferenceModel() {
    Lifetime::Cache cache;
    std::array<int, 64> rowIDs{};
    std::array<int, 128> extraIDs{};
    std::array<int, 2> menus{};
    std::map<Key, std::vector<Key>> rows;
    std::mt19937 random(1170);
    Key menu = &menus[0];
    bool dirty{};
    cache.begin(menu, true);
    for (unsigned step = 0; step < 25000; ++step) {
        switch (random() % 6) {
        case 0: case 1: {
            const Key entry = &rowIDs[random() % rowIDs.size()];
            std::vector<Key> extras;
            const auto size = random() % 5;
            for (unsigned i = 0; i < size; ++i)
                extras.push_back(random() % 8 ? &extraIDs[random() % extraIDs.size()] : nullptr);
            cache.add(entry, 123, extras);
            rows[entry] = std::move(extras);
            break;
        }
        case 2: {
            std::vector<Key> live;
            for (auto it = rows.begin(); it != rows.end();) {
                if (random() % 3) { live.push_back(it->first); ++it; }
                else it = rows.erase(it);
            }
            live.push_back(nullptr); // Native null rows are harmless.
            cache.prune(live, [](Key entry) { return entry; });
            break;
        }
        case 3: {
            const Key extra = &extraIDs[random() % extraIDs.size()];
            bool found{};
            for (const auto& [entry, extras] : rows) {
                (void)entry;
                for (auto value : extras) if (value == extra) found = true;
            }
            CHECK(cache.retire(extra) == found);
            if (found) { dirty = true; CHECK(cache.formFor(extra) == 123); }
            break;
        }
        case 4: {
            const Key next = &menus[random() % menus.size()];
            const bool nativeFull = random() % 4 == 0;
            const bool full = next != menu || dirty || nativeFull;
            CHECK(cache.begin(next, nativeFull) == full);
            if (full) { rows.clear(); dirty = false; }
            menu = next;
            break;
        }
        case 5:
            cache.clear(); rows.clear(); dirty = false;
            break;
        }
        std::map<Key, std::size_t> expected;
        for (const auto& [entry, extras] : rows) {
            CHECK(cache.rows.contains(entry));
            for (auto value : extras) if (value) ++expected[value];
        }
        CHECK(cache.rows.size() == rows.size());
        CHECK(cache.watched.size() == expected.size());
        for (const auto& [extra, refs] : expected) CHECK(cache.watched.at(extra) == refs);
        CHECK(cache.dirty == dirty && cache.blocksList(menu) == dirty);
        for (auto& entry : rowIDs) CHECK(cache.blocksEntry(&entry) == (dirty && rows.contains(&entry)));
    }
    std::cout << "PASS: 25000 deterministic operations against an independent row/reference-count model\n";
}

int main() {
    try {
        SharedAndReplacement();
        AllocationBudget();
        RandomReferenceModel();
        std::cout << "PASS: shared extras, duplicate extras, replacement, removal, sticky invalidation, generation wrap\n";
    } catch (const std::exception& error) {
        countAllocations = false;
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
