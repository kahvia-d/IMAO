#include <cstdint>
#include <iostream>
#include <vector>
#include <thread>
#include "App/ViewportRowSet.h"
#include "ViewportRankingTests.h"
#include "ViewportCacheBudgetTests.h"
#include "App/ViewportWorkerWait.h"
#include "App/MapViewportWorkBudget.h"
int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* name) { if (!ok) { std::cerr << "FAIL: " << name << '\n'; ++failures; } };
    {
        ViewportRowSet seen(2051);
        check(seen.StorageBytes() == 33 * sizeof(std::uint64_t), "one bit per row, rounded to whole words");
        for (const auto row : {2050u, 1024u, 64u, 63u, 0u, 1023u}) {
            check(seen.Insert(row) && !seen.Insert(row), "overlapping tiles spend the budget only once");
        }
        check(!seen.Insert(2051) && !seen.Insert(UINT32_MAX) && !ViewportRowSet(0).Insert(0),
            "invalid rows and tail padding are ignored");
        std::vector<std::uint32_t> rows;
        std::vector<std::size_t> checkpointSizes;
        seen.VisitOrdered([&](auto row) { rows.push_back(row); }, [&] { checkpointSizes.push_back(rows.size()); });
        check(rows == std::vector<std::uint32_t>{0, 63, 64, 1023, 1024, 2050},
            "sparse candidates keep map order across word boundaries");
        check(checkpointSizes == std::vector<std::size_t>{0, 4, 5},
            "cancellation is checked before each block of 1024 map rows");
        struct Cancelled {};
        int probes = 0;
        bool interrupted = false;
        try {
            seen.VisitOrdered([](auto) {}, [&] { if (++probes == 2) throw Cancelled{}; });
        } catch (const Cancelled&) { interrupted = true; }
        check(interrupted && probes == 2, "interrupted row enumeration stops immediately");
    }
    {
        std::condition_variable condition;
        std::mutex mutex;
        std::unique_lock lock(mutex);
        int trims = 0;
        bool queued = true;
        const auto ready = [&] { return queued; };
        const auto trim = [&] {
            check(!lock.owns_lock(), "releasing matchers leaves the request mutex available");
            ++trims;
            queued = true; // A request arriving during destruction must survive.
        };
        WaitForViewportWork(condition, lock, ready, true, trim, std::chrono::milliseconds(0));
        check(trims == 0, "work or shutdown already queued wins over an idle timeout");
        queued = false;
        WaitForViewportWork(condition, lock, ready, true, trim, std::chrono::milliseconds(0));
        check(trims == 1 && lock.owns_lock() && queued, "idle cache trimmed once and arriving request is ready");
        queued = false;
        std::jthread submit([&] {
            std::scoped_lock guard(mutex);
            queued = true;
            condition.notify_one();
        });
        WaitForViewportWork(condition, lock, ready, false, trim, std::chrono::milliseconds(0));
        check(trims == 1 && queued, "empty cache sleeps until signalled without trimming again");
        lock.unlock();
    }
    {
        using B = MapViewportWorkBudget;
        check(B::SliceOpening(true,true,2,2,325), "split competing opening search at a group boundary");
        check(!B::SliceOpening(false,true,2,2,900) && !B::SliceOpening(true,false,2,2,900) &&
              !B::SliceOpening(true,true,1,2,900) && !B::SliceOpening(true,true,2,0,900) &&
              !B::SliceOpening(true,true,2,2,319), "never shorten steady, decisive or incomplete groups");
        B resume;
        resume.Begin(1,2,3,16); resume.Completed(2); resume.Sliced(5); resume.Reranked(5);
        check(resume.Begin(1,2,3,16)==3,"stable opening rank resumes remaining work");
        resume.Sliced(5); resume.Reranked(1);
        check(resume.Begin(1,2,3,16)==0,"changed opening rank verifies its new leading group");
    }
    MapViewportWorkBudget budget;
    std::vector<int> visited(16);
    for (int request = 0; request < 32; ++request) {
        auto group = budget.Begin(1, 2, 3, visited.size());
        ++visited[group];
        budget.Completed(group);
        check(MapViewportWorkBudget::ShouldYield(true, 1, 2001), "global yields after a complete group exceeds budget");
    }
    for (auto visits : visited) check(visits == 2, "repeated budget exhaustion does not starve later groups");
    budget.Completed(4);
    check(budget.Begin(1, 2, 3, 16) == 5, "continuation remembers only next work position");
    check(budget.Begin(2, 2, 3, 16) == 0, "new session resets schedule");
    budget.Completed(4);
    check(budget.Begin(2, 4, 3, 16) == 0, "new UI generation resets schedule");
    budget.Completed(4);
    check(budget.Begin(2, 4, 5, 16) == 0, "new viewport generation resets schedule");
    budget.Completed(4);
    check(budget.Begin(2, 4, 5, 8) == 0, "changed group layout resets schedule");
    check(!MapViewportWorkBudget::ShouldYield(false, 8, 9000), "local search bypasses global budget");
    check(!MapViewportWorkBudget::ShouldYield(true, 0, 9000), "at least one full ambiguity group always runs");
    check(!MapViewportWorkBudget::ShouldYield(true, 2, 1999), "global can continue while within budget");
    budget.Reset();
    check(budget.Begin(2, 4, 5, 8) == 0, "accepted result resets schedule");
    CheckViewportRanking(check);
    CheckViewportCacheBudget(check);
    if (!failures) std::cout << "All viewport budget tests passed.\n";
    return failures ? 1 : 0;
}
