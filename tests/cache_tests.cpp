#include "MotionCache.h"
#include "MotionSafety.h"
#include <array>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <thread>

#define CHECK(x) do { if (!(x)) { std::cerr << "check failed: " #x << " at " << __LINE__ << '\n'; std::exit(1); } } while (false)

namespace
{
    struct Data
    {
        int value;
        std::function<void()> onDestroy;
        ~Data() { if (onDestroy) onDestroy(); }
    };
    struct Runtime { int value{}; };
    using Cache = amr::MotionCache<Data, Runtime>;
    Cache::Snapshot MakeData(int value, std::function<void()> callback = {})
    {
        return std::shared_ptr<const Data>(new Data{ value, std::move(callback) });
    }

    void PlaybackOrderingAndSnapshots()
    {
        Cache cache;
        int character{}, graph{}, animationA{}, animationB{}, genOld{}, genB{}, genNew{};
        cache.RegisterCharacter(&character);
        const auto ticket = cache.Begin(&character, &graph);
        auto first = MakeData(1), second = MakeData(2), third = MakeData(3);
        cache.Activate(ticket, "clip", &animationA, first, &genOld);
        const auto held = cache.LookupBinding(&character, &graph, "clip");
        held.runtime->value = 10;
        cache.Activate(ticket, "clip", &animationA, second, &genB);
        cache.Activate(ticket, "clip", &animationA, third, &genNew);
        CHECK(cache.LookupBinding(&character, &graph, "clip").runtime != held.runtime);
        cache.Deactivate(ticket, "clip", &animationB, &genNew);
        CHECK(cache.Lookup(&character, &graph, "clip") == third);
        cache.Deactivate(ticket, "clip", &animationA, &genOld);
        CHECK(cache.Lookup(&character, &graph, "clip") == third);
        cache.Deactivate(ticket, "clip", &animationA, &genNew);
        CHECK(cache.Lookup(&character, &graph, "clip") == second);
        cache.Deactivate(ticket, "clip", &animationA, &genB);
        CHECK(!cache.HasActive(&character, [](const auto&) { return true; }));
        CHECK(held.data == first && held.runtime->value == 10);

        cache.Activate(ticket, "clip", &animationA, first, &genOld);
        cache.Activate(ticket, "clip", &animationA, second, &genOld);
        cache.Deactivate(ticket, "clip", &animationA, &genOld);
        CHECK(cache.Lookup(&character, &graph, "clip") == first);
        cache.Activate(ticket, "clip", &animationB, third, &genOld);
        CHECK(!cache.FindBinding(&character, &graph, "clip", &animationA, &genOld).data);
        CHECK(cache.FindGeneratorBinding(&character, &graph, "clip", &genOld).data == third);
        cache.Activate(ticket, "clip", &animationA, second, &genB);
        const auto retired = cache.DeactivateGenerator(ticket, "clip", &genOld);
        CHECK(retired.size() == 1 && cache.Lookup(&character, &graph, "clip") == second);
        cache.Clear();
        CHECK(!cache.Lookup(&character, &graph, "clip") && held.data == first);
    }

    void RemovedRuntimeIdentity()
    {
        Cache cache;
        int character{}, graph{}, a{}, b{}, generator{}, other{};
        cache.RegisterCharacter(&character);
        auto ticket = cache.Begin(&character, &graph);
        cache.Activate(ticket, "clip", &a, MakeData(1), &other);
        cache.Activate(ticket, "clip", &a, MakeData(2), &generator);
        auto first = cache.LookupBinding(&character, &graph, "clip").runtime;
        cache.Activate(ticket, "clip", &a, MakeData(3), &generator);
        auto second = cache.LookupBinding(&character, &graph, "clip").runtime;
        std::vector<Cache::RuntimeOwner> removed;
        cache.Activate(ticket, "clip", &b, MakeData(4), &generator, &removed);
        CHECK(removed.size() == 2 && removed[0] == first && removed[1] == second);
        CHECK(!cache.Deactivate(ticket, "clip", &a, &generator));
        auto replacement = cache.LookupBinding(&character, &graph, "clip").runtime;
        cache.Activate(ticket, "clip", &b, MakeData(5), &generator);
        auto latest = cache.LookupBinding(&character, &graph, "clip").runtime;
        CHECK(cache.Deactivate(ticket, "clip", &b, &generator) == latest);
        auto orphaned = cache.DeactivateGenerator(ticket, "clip", &generator);
        CHECK(orphaned.size() == 1 && orphaned.front() == replacement);
        CHECK(cache.Lookup(&character, &graph, "clip")->value == 1);
    }

    void MotionSafety()
    {
        struct Point { float x, y, z; };
        CHECK(amr::SafeMotionPoint(Point{100, -500, 10}));
        CHECK(!amr::SafeMotionPoint(Point{3e38f, 0, 0}));
        CHECK(!amr::SafeMotionPoint(Point{0, NAN, 0}));
        CHECK(!amr::FinitePoint(Point{0, 0, INFINITY}));
        amr::MotionOrder order{2};
        CHECK(order.Stale(1, 0, .3f, .4f));
        CHECK(order.Stale(1, 0, .9f, .1f));
        CHECK(order.Stale(3, 1, .3f, .4f));
        CHECK(!order.Stale(3, 2, .1f, .9f));
        CHECK(!order.Stale(3, 1, .5f, .4f));
    }

    void ConcurrentPublication()
    {
        amr::GraphUpdates updates;
        bool desired = true, published = false;
        int writes = 0;
        updates.Refresh(1, [&] {
            const bool snapshot = desired;
            if (++writes == 1) {
                std::thread change([&] {
                    desired = false;
                    updates.Refresh(1, [] { CHECK(false); });
                });
                change.join();
                updates.Refresh(1, [] { CHECK(false); });
                updates.Refresh(2, [&] { CHECK(writes == 1); });
            }
            published = snapshot;
        });
        CHECK(writes == 2 && !published);
        try {
            updates.Refresh(1, [] { throw std::bad_alloc{}; });
        } catch (const std::bad_alloc&) {}
        updates.Refresh(1, [&] { ++writes; });
        CHECK(writes == 3);
    }

    void DestructionAndRetirementOutsideLocks()
    {
        Cache cache;
        int character{}, graph{}, nextGraph{}, animation{};
        cache.RegisterCharacter(&character);
        auto ticket = cache.Begin(&character, &graph);
        int destroyed = 0;
        auto make = [&] { return MakeData(1, [&] {
            CHECK(!cache.HasActive(&character, [](const auto&) { return true; }));
            ++destroyed;
        }); };
        cache.Activate(ticket, "clip", &animation, make());
        cache.Deactivate(ticket, "clip", &animation);
        CHECK(destroyed == 1);
        cache.Activate(ticket, "clip", &animation, make());
        cache.RetireCharacter(ticket, [&](const auto&) {
            CHECK(!cache.HasActive(&character, [](const auto&) { return true; }));
        });
        CHECK(destroyed == 2);
        cache.Activate(ticket, "clip", &animation, make());
        ticket = cache.Begin(&character, &nextGraph);
        CHECK(destroyed == 3);
        cache.Activate(ticket, "clip", &animation, make());
        cache.UnregisterCharacter(&character);
        CHECK(destroyed == 4);
        cache.RegisterCharacter(&character);
        cache.Activate(cache.Begin(&character, &graph), "clip", &animation, make());
        cache.Clear();
        CHECK(destroyed == 5);
    }

    void ConcurrentReadersWritersAndClear()
    {
        Cache cache;
        std::array<int, 8> characters{}, graphs{}, animations{};
        std::vector<std::thread> threads;
        for (std::size_t i = 0; i < characters.size(); ++i) {
            cache.RegisterCharacter(&characters[i]);
            threads.emplace_back([&, i] {
                for (int n = 0; n < 500; ++n) {
                    const auto ticket = cache.Begin(&characters[i], &graphs[i]);
                    cache.Activate(ticket, "clip", &animations[i], MakeData(n));
                    (void)cache.LookupBinding(&characters[i], &graphs[i], "clip");
                    cache.Deactivate(ticket, "clip", &animations[i]);
                }
            });
        }
        std::thread clearer([&] { for (int n = 0; n < 80; ++n) cache.Clear(); });
        for (auto& thread : threads) thread.join();
        clearer.join();
        cache.Clear();
        for (const auto& character : characters) {
            CHECK(!cache.HasActive(&character, [](const auto&) { return true; }));
        }
    }
}

int main()
{
    PlaybackOrderingAndSnapshots();
    RemovedRuntimeIdentity();
    MotionSafety();
    ConcurrentPublication();
    DestructionAndRetirementOutsideLocks();
    ConcurrentReadersWritersAndClear();
    std::cout << "MotionCache host tests passed\n";
}
