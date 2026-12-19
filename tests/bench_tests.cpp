#include <doctest/doctest.h>

#include "core/GameBench.h"
#include <set>
#include <vector>

// The bench's scenes and its statistics (#363). What is drawn and timed needs a window; what a
// scene is made of, and what is done to the times, does not.

TEST_CASE("every bench scene builds, and is the same every time")
{
    for (const std::string& name : Bench::SceneNames())
    {
        BenchScene a, b;
        REQUIRE(Bench::Build(name, a));
        REQUIRE(Bench::Build(name, b));
        CHECK(a.layout.entities.size() == b.layout.entities.size());
        REQUIRE(a.entities.size() == b.entities.size());
        for (size_t i = 0; i < a.entities.size(); i++)
        {
            CHECK(a.entities[i].id == b.entities[i].id);
            CHECK(a.entities[i].pos.x == b.entities[i].pos.x);
            CHECK(a.entities[i].pos.y == b.entities[i].pos.y);
        }
        CHECK(a.zoom > 0.0f);

        std::set<int> ids;
        for (const Proto::EntitySnapshot& e : a.entities)
            CHECK(ids.insert(e.id).second);  // no id twice
        // The selection, the locks and the shots all name objects of the scene.
        if (a.selected != 0)
            CHECK(ids.count(a.selected) == 1);
        for (const Proto::LockView& l : a.locks)
            CHECK(ids.count(l.id) == 1);
        for (const Proto::LockedByView& l : a.lockedBy)
            CHECK(ids.count(l.id) == 1);
        // Every static in the snapshot has its layout, by id: the client builds it from there.
        std::set<int> inLayout;
        for (const Proto::EntityLayout& l : a.layout.entities)
            inLayout.insert(l.id);
        for (const Proto::EntitySnapshot& e : a.entities)
            if (e.kind != Proto::EntityKind::Npc && e.kind != Proto::EntityKind::PlayerShip)
                CHECK(inLayout.count(e.id) == 1);
    }
    BenchScene none;
    CHECK_FALSE(Bench::Build("no such scene", none));
}

TEST_CASE("the battle scene has what it names: a dozen ships, locks, fire")
{
    BenchScene s;
    REQUIRE(Bench::Build("battle", s));
    int ships = 0;
    for (const Proto::EntitySnapshot& e : s.entities)
        ships += e.kind == Proto::EntityKind::Npc ? 1 : 0;
    CHECK(ships == 12);
    CHECK(s.locks.size() == 3);
    CHECK(s.fires.size() == 12);
}

TEST_CASE("the statistics are the ones they say")
{
    std::vector<double> v;
    for (int i = 100; i >= 1; i--)
        v.push_back((double)i);  // unsorted on purpose
    const Bench::Stat s = Bench::Summarise(v);
    CHECK(s.mean == doctest::Approx(50.5));
    CHECK(s.p50 == 50.0);
    CHECK(s.p95 == 95.0);
    CHECK(s.p99 == 99.0);

    std::vector<double> none;
    CHECK(Bench::Summarise(none).mean == 0.0);
    std::vector<double> one = { 7.0 };
    CHECK(Bench::Summarise(one).p99 == 7.0);
}

TEST_CASE("a report of frames is their percentiles, in hundredths of a millisecond")
{
    std::vector<Render::Perf::Sample> frames(100);
    for (int i = 0; i < 100; i++)
    {
        frames[(size_t)i].frameMs = (double)(i + 1);  // 1..100 ms
        frames[(size_t)i].cpuMs[(int)Render::Perf::Phase::Hud] = 2.0;
        frames[(size_t)i].gpu = i % 2 == 0;
        frames[(size_t)i].gpuMs[(int)Render::Perf::Phase::Treatment] = 0.5;
    }
    const Proto::PerfReport r = Bench::ReportOf(frames, 100);
    CHECK(r.frames == 100);
    CHECK(r.cpu[5][0] == 5000);  // total p50
    CHECK(r.cpu[5][2] == 9900);  // total p99
    CHECK(r.cpu[3][1] == 200);   // hud
    CHECK(r.hasGpu);
    CHECK(r.gpu[2][0] == 50);  // treatment, from the frames that have it
    CHECK(Bench::ReportOf(frames, 1000).frames == 100);
    CHECK_FALSE(Bench::ReportOf({}, 10).hasGpu);
}
