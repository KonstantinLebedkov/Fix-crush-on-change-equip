#include "Lifetime.h"
#include <atomic>
#include <iostream>
#include <latch>
#include <stdexcept>
#include <thread>

#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)
int main() {
    try {
        Lifetime::Cache cache;
        int menu{}, otherMenu{}, collarRow{}, piercingRow{}, collarExtra{}, piercingExtra{}, replacement{};

        CHECK(cache.begin(&menu, true));
        cache.add(&collarRow, 0xFE288810, {&collarExtra});
        cache.add(&piercingRow, 0xFE2DC802, {&piercingExtra});
        CHECK(!cache.blocksEntry(&collarRow));
        CHECK(!cache.retire(&replacement));
        CHECK(!cache.dirty);

        // Displacement removes the real worn-only list. The copied UI row still
        // contains its address, so its preview must not reach native dereference.
        CHECK(cache.retire(&collarExtra));
        CHECK(cache.formFor(&collarExtra) == 0xFE288810);
        CHECK(cache.blocksList(&menu));
        CHECK(!cache.blocksList(&otherMenu));
        CHECK(cache.blocksEntry(&collarRow));
        unsigned nativeReads{};
        if (!cache.blocksEntry(&collarRow)) ++nativeReads;
        CHECK(nativeReads == 0);
        CHECK(!cache.blocksEntry(&replacement));

        // Updating only the newly equipped piercing cannot revive the collar.
        cache.add(&piercingRow, 0xFE2DC802, {&piercingExtra});
        cache.prune({&collarRow, &piercingRow});
        CHECK(cache.blocksEntry(&collarRow));
        // Address reuse is not a validity check.
        cache.add(&piercingRow, 0xFE2DC802, {&collarExtra});
        CHECK(cache.blocksEntry(&collarRow));
        CHECK(cache.begin(&menu, false)); // dirty partial refresh becomes full
        cache.add(&collarRow, 0xFE288810, {}); // ordinary unequipped base stack
        cache.add(&piercingRow, 0xFE2DC802, {&replacement});
        CHECK(!cache.blocksEntry(&collarRow));
        CHECK(!cache.retire(&collarExtra));
        CHECK(!cache.begin(&menu, false)); // clean partial refresh stays partial
        cache.prune({&collarRow});
        CHECK(!cache.retire(&replacement));

        // Selection can succeed before retirement; the preview rechecks after it.
        cache.add(&collarRow, 0xFE288810, {&collarExtra});
        CHECK(!cache.blocksList(&menu));
        CHECK(cache.retire(&collarExtra));
        CHECK(cache.blocksEntry(&collarRow));
        cache.clear();
        CHECK(!cache.retire(&collarExtra));

        // Destroying another instance of the same form is harmless.
        cache.begin(&menu, true);
        cache.add(&collarRow, 0xFE288810, {&collarExtra});
        CHECK(!cache.retire(&replacement));

        // A native preview already in progress pins its borrowed data. No sleep
        // or timing assumption: worker reports its failed try_lock via a latch.
        std::atomic<bool> destroyed{};
        std::atomic<bool> acquiredDuringPreview{};
        std::latch attempted(1);
        std::unique_lock previewLock(cache.gate);
        std::thread worker([&] {
            if (cache.gate.try_lock()) {
                acquiredDuringPreview = true;
                cache.gate.unlock();
            }
            attempted.count_down();
            std::scoped_lock lock(cache.gate);

            cache.retire(&collarExtra);
            destroyed = true;
        });
        attempted.wait();
        const bool serialized = !acquiredDuringPreview && !destroyed;
        // Reentrant cleanup on the preview thread must not deadlock.
        { std::scoped_lock nested(cache.gate); CHECK(!cache.dirty); }
        previewLock.unlock();
        worker.join();
        CHECK(serialized && destroyed);
        CHECK(cache.blocksEntry(&collarRow));

        // Changing menus drops all identities; an old destructor cannot block it.
        CHECK(cache.begin(&otherMenu, false));
        CHECK(!cache.retire(&collarExtra));
        // Native Clear first calls Scaleform RemoveElements, which can reenter
        // selection/preview before the old item pointers have been discarded.
        Lifetime::Clearing clearing;
        {
            Lifetime::Clearing::Scope scope(clearing, &otherMenu);
            cache.clear();
            CHECK(cache.rows.empty() && clearing.blocks(cache.list));
            CHECK(!clearing.blocks(&menu));
            {
                Lifetime::Clearing::Scope nested(clearing, &menu);
                CHECK(clearing.blocks(&menu));
            }
            CHECK(clearing.blocks(&otherMenu));
        }
        CHECK(!clearing.blocks(&otherMenu));
        std::cout << "PASS: stale preview, partial update, address reuse, full rebuild, instance identity, selection gap, concurrent destruction, recursive cleanup, menu lifetime\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << '\n';
        return 1;
    }
}
