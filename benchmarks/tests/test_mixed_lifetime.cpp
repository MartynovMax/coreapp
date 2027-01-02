// =============================================================================
// test_mixed_lifetime.cpp
// Mixed-lifetime plans, their experiment, JSON config, and outputs.
// =============================================================================

#include "../config/scenario_loader.hpp"
#include "../output/output_manager.hpp"
#include "../runner/experiment_registry.hpp"
#include "../runner/experiment_runner.hpp"
#include "../workload/mixed_lifetime.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace core;
using namespace core::bench;

namespace {

#ifndef BENCHMARK_CONFIG_DIR
#define BENCHMARK_CONFIG_DIR "config"
#endif

const char* kArticle1Path = BENCHMARK_CONFIG_DIR "/article1_matrix.json";
const char* kArticle2Path = BENCHMARK_CONFIG_DIR "/article2_mixed_lifetimes.json";

LifetimeClass MakeClass(const char* name, u32 minSize, u32 maxSize, LifetimeDistribution lifetime) {
    LifetimeClass cls;
    cls.name = name;
    cls.size.minSize = minSize;
    cls.size.maxSize = maxSize;
    cls.lifetime = lifetime;
    return cls;
}

LifetimeDistribution Exponential(u32 mean) {
    LifetimeDistribution d;
    d.mean = mean;
    return d;
}

LifetimeDistribution Uniform(u32 min, u32 max) {
    LifetimeDistribution d;
    d.type = LifetimeDistributionType::Uniform;
    d.min = min;
    d.max = max;
    return d;
}

LifetimeDistribution Permanent() {
    LifetimeDistribution d;
    d.type = LifetimeDistributionType::Permanent;
    return d;
}

MixedLifetimeWorkload::Stage MakeStage(const char* name, u64 allocations, std::vector<u32> weights) {
    MixedLifetimeWorkload::Stage stage;
    stage.name = name;
    stage.allocations = allocations;
    for (size_t i = 0; i < weights.size(); ++i) stage.weights[i] = weights[i];
    return stage;
}

MixedLifetimeWorkload TwoClasses(LifetimeDistribution first, LifetimeDistribution second) {
    MixedLifetimeWorkload w;
    w.name = "test";
    w.classes[0] = MakeClass("first", 16, 64, first);
    w.classes[1] = MakeClass("second", 128, 256, second);
    w.classCount = 2;
    w.stages[0] = MakeStage("ramp", 1000, {9, 1});
    w.stages[1] = MakeStage("steady", 4000, {9, 1});
    w.stageCount = 2;
    return w;
}

MixedLifetimePlan MakePlan(const MixedLifetimeWorkload& workload, u64 seed) {
    MixedLifetimePlan plan;
    EXPECT_TRUE(BuildMixedLifetimePlan(workload, seed, plan));
    return plan;
}

u32 HashPlan(const MixedLifetimePlan& plan) {
    u32 h = 2166136261u;
    auto mix = [&](u32 v) { h = (h ^ v) * 16777619u; };
    for (const auto& step : plan.steps) {
        mix(step.object);
        mix(step.size);
        mix(step.lifetimeClass * 2u + (step.allocate ? 1u : 0u));
    }
    return h;
}

class CollectingSink final : public IEventSink {
public:
    void OnEvent(const Event& event) noexcept override { events.push_back(event); }
    std::vector<Event> events;
};

// Allocator-independent totals of every measured phase.
u32 RunFingerprint(const AllocBenchConfig& cfg) {
    CollectingSink sink;
    std::unique_ptr<IExperiment> experiment(AllocBenchExperiment::Create(cfg));
    experiment->AttachEventSink(&sink);
    ExperimentParams params;
    params.seed = cfg.seed;
    experiment->Setup(params);
    experiment->RunPhases(0);
    EXPECT_FALSE(experiment->HasAllocationFailures()) << cfg.scenarioName;
    experiment->Teardown();

    u32 h = 2166136261u;
    auto mix = [&](u64 v) {
        h = (h ^ static_cast<u32>(v)) * 16777619u;
        h = (h ^ static_cast<u32>(v >> 32)) * 16777619u;
    };
    for (const auto& event : sink.events) {
        if (event.type != EventType::PhaseComplete) continue;
        const auto& p = event.data.phaseComplete;
        mix(p.allocCount);     mix(p.totalFreeCount);
        mix(p.bytesAllocated); mix(p.totalBytesFreed);
        mix(p.peakLiveCount);  mix(p.peakLiveBytes);
        mix(p.finalLiveCount); mix(p.finalLiveBytes);
        mix(p.forcedFreeCount);
    }
    return h;
}

struct TempFile {
    explicit TempFile(std::string p) : path(std::move(p)) {}
    ~TempFile() { std::remove(path.c_str()); }
    std::string path;
};

ScenarioLoadResult LoadText(const std::string& text) {
    TempFile file("mixed_lifetime_test_config.json");
    std::ofstream(file.path) << text;
    return LoadScenariosFromJson(file.path.c_str());
}

std::string ConfigText(const std::string& classes, const std::string& stages,
                       const std::string& scenario =
                           R"({"name":"t/malloc/mixed/w","allocator":"malloc","lifetime":"mixed","workload":"w"})") {
    return R"({"workload_profiles":{"w":{"lifetime_classes":[)" + classes + R"(],"stages":[)" + stages +
           R"(]}},"scenarios":[)" + scenario + "]}";
}

const char* kClass = R"({"name":"a","size_min":8,"size_max":16,"lifetime":{"type":"exponential","mean":8}})";
const char* kStages = R"({"name":"ramp","allocations":10,"weights":{"a":1}},
                         {"name":"steady","allocations":10,"weights":{"a":1}})";

} // namespace

// ---------------------------------------------------------------------------
// Lifetime sampling
// ---------------------------------------------------------------------------

TEST(MixedLifetime, ExponentialSamplesMatchTheDistribution) {
    constexpr u32 kSamples = 200000;
    for (u32 mean : {16u, 256u, 50000u}) {
        SeededRNG rng(7);
        f64 sum = 0;
        u32 beyondMean = 0, beyondThreeMeans = 0;
        for (u32 i = 0; i < kSamples; ++i) {
            const u64 lifetime = SampleLifetime(Exponential(mean), rng);
            ASSERT_GE(lifetime, 1u);
            sum += static_cast<f64>(lifetime);
            beyondMean += lifetime > mean;
            beyondThreeMeans += lifetime > 3ull * mean;
        }
        // Five standard errors, plus the rounding of short lifetimes.
        EXPECT_NEAR(sum / kSamples / mean, 1.0, 5.0 / std::sqrt(static_cast<f64>(kSamples)) + 0.001);
        // A memoryless lifetime exceeds k means with probability exp(-k).
        const f64 rounding = 0.6 / mean;
        EXPECT_NEAR(static_cast<f64>(beyondMean) / kSamples, std::exp(-1.0), 0.006 + rounding);
        EXPECT_NEAR(static_cast<f64>(beyondThreeMeans) / kSamples, std::exp(-3.0), 0.003 + rounding);
    }
}

TEST(MixedLifetime, UniformSamplesCoverTheRange) {
    SeededRNG rng(3);
    std::set<u64> seen;
    for (u32 i = 0; i < 1000; ++i) seen.insert(SampleLifetime(Uniform(5, 8), rng));
    EXPECT_EQ(seen, (std::set<u64>{5, 6, 7, 8}));
    EXPECT_EQ(SampleLifetime(Permanent(), rng), kPermanentLifetime);
}

// ---------------------------------------------------------------------------
// Plan
// ---------------------------------------------------------------------------

TEST(MixedLifetime, FreesAnObjectBeforeTheAllocationThatEndsItsLifetime) {
    MixedLifetimeWorkload w;
    w.name = "fixed";
    w.classes[0] = MakeClass("a", 32, 32, Uniform(2, 2));
    w.classCount = 1;
    w.stages[0] = MakeStage("ramp", 3, {1});
    w.stages[1] = MakeStage("steady", 2, {1});
    w.stageCount = 2;

    const auto plan = MakePlan(w, 1);
    std::string order;
    for (const auto& step : plan.steps) order += (step.allocate ? "+" : "-") + std::to_string(step.object);
    // Object 0 dies before allocation 2. Objects 3 and 4 are left for the bulk reclaim.
    EXPECT_EQ(order, "+0+1-0+2-1+3-2+4-3-4");

    ASSERT_EQ(plan.stages.Size(), 2u);
    EXPECT_EQ(plan.stages[0].end, 4u);
    EXPECT_EQ(plan.stages[1].end, 8u);
    const auto steady = plan.stages[1].Total();
    EXPECT_EQ(steady.allocCount, 2u);
    EXPECT_EQ(steady.freeCount, 2u);
    EXPECT_EQ(steady.liveCount, 2u);
    EXPECT_EQ(steady.liveBytes, 64u);
    EXPECT_EQ(plan.stages[1].peakLiveCount, 2u);
}

TEST(MixedLifetime, CountersAgreeWithTheSteps) {
    const auto w = TwoClasses(Exponential(50), Exponential(2000));
    const auto plan = MakePlan(w, 42);

    std::vector<int> state(plan.objectCount, 0);
    u64 count[2] = {}, bytes[2] = {}, allocs[2] = {}, frees[2] = {};
    u64 peakCount = 0, peakBytes = 0;
    size_t stage = 0;
    for (size_t i = 0; i < plan.steps.Size(); ++i) {
        const auto& step = plan.steps[i];
        ASSERT_LT(step.lifetimeClass, 2u);
        const auto& size = w.classes[step.lifetimeClass].size;
        ASSERT_GE(step.size, size.minSize);
        ASSERT_LE(step.size, size.maxSize);
        ASSERT_EQ(state[step.object], step.allocate ? 0 : 1) << "step " << i;
        ++state[step.object];
        if (step.allocate) {
            ++count[step.lifetimeClass];
            ++allocs[step.lifetimeClass];
            bytes[step.lifetimeClass] += step.size;
        } else {
            --count[step.lifetimeClass];
            ++frees[step.lifetimeClass];
            bytes[step.lifetimeClass] -= step.size;
        }
        peakCount = std::max(peakCount, count[0] + count[1]);
        peakBytes = std::max(peakBytes, bytes[0] + bytes[1]);

        if (stage < plan.stages.Size() && i + 1 == plan.stages[stage].end) {
            for (u32 c = 0; c < 2; ++c) {
                const auto& reported = plan.stages[stage].classes[c];
                EXPECT_EQ(reported.liveCount, count[c]);
                EXPECT_EQ(reported.liveBytes, bytes[c]);
                EXPECT_EQ(reported.allocCount, allocs[c]);
                EXPECT_EQ(reported.freeCount, frees[c]);
                allocs[c] = frees[c] = 0;
            }
            EXPECT_EQ(plan.stages[stage].peakLiveCount, peakCount);
            EXPECT_EQ(plan.stages[stage].peakLiveBytes, peakBytes);
            ++stage;
        }
    }
    EXPECT_EQ(stage, plan.stages.Size());
    EXPECT_EQ(count[0] + count[1], 0u) << "every object must be freed once";
}

TEST(MixedLifetime, LiveSetFollowsLittlesLaw) {
    // Expected live objects of a class = share of allocations x mean lifetime.
    MixedLifetimeWorkload w = TwoClasses(Exponential(200), Exponential(10000));
    w.stages[0] = MakeStage("ramp", 60000, {9, 1});
    w.stages[1] = MakeStage("steady", 200000, {9, 1});
    f64 live[2] = {};
    constexpr u32 kSeeds = 10;
    for (u64 seed = 1; seed <= kSeeds; ++seed) {
        const auto plan = MakePlan(w, seed);
        for (u32 c = 0; c < 2; ++c) live[c] += static_cast<f64>(plan.stages[1].classes[c].liveCount) / kSeeds;
    }
    EXPECT_NEAR(live[0], 0.9 * 200, 0.1 * 0.9 * 200);
    EXPECT_NEAR(live[1], 0.1 * 10000, 0.06 * 0.1 * 10000);
}

TEST(MixedLifetime, StageWeightsControlTheMix) {
    auto w = TwoClasses(Exponential(10), Permanent());
    w.stages[0] = MakeStage("ramp", 10000, {3, 1});
    w.stages[1] = MakeStage("steady", 10000, {1, 0});
    const auto plan = MakePlan(w, 5);
    const auto anchors = plan.stages[0].classes[1].allocCount;
    EXPECT_NEAR(static_cast<f64>(anchors), 2500.0, 250.0);
    EXPECT_DOUBLE_EQ(w.Share(0, 1), 0.25);
    EXPECT_EQ(plan.stages[1].classes[1].allocCount, 0u);
    // Permanent objects survive all churn.
    EXPECT_EQ(plan.stages[1].classes[1].freeCount, 0u);
    EXPECT_EQ(plan.stages[1].classes[1].liveCount, anchors);
}

TEST(MixedLifetime, PlanCanBeRebuilt) {
    const auto w = TwoClasses(Exponential(50), Exponential(500));
    auto plan = MakePlan(w, 1);
    ASSERT_TRUE(BuildMixedLifetimePlan(w, 42, plan));
    EXPECT_EQ(HashPlan(plan), HashPlan(MakePlan(w, 42)));
    EXPECT_EQ(plan.stages.Size(), w.stageCount);
}

TEST(MixedLifetime, PlanReportsAllocationFailure) {
    class EmptyAllocator final : public IAllocator {
    public:
        void* Allocate(const AllocationRequest&) noexcept override { return nullptr; }
        void Deallocate(const AllocationInfo&) noexcept override {}
    } allocator;
    const auto w = TwoClasses(Exponential(50), Exponential(500));
    MixedLifetimePlan plan;
    plan.steps = DynamicArray<MixedLifetimePlan::Step>(allocator);
    EXPECT_FALSE(BuildMixedLifetimePlan(w, 42, plan));
    plan = {};
    plan.stages = DynamicArray<MixedLifetimePlan::Stage>(allocator);
    EXPECT_FALSE(BuildMixedLifetimePlan(w, 42, plan));
}

TEST(MixedLifetime, SeedSelectsTheSequence) {
    const auto w = TwoClasses(Exponential(50), Exponential(500));
    EXPECT_EQ(HashPlan(MakePlan(w, 42)), HashPlan(MakePlan(w, 42)));
    EXPECT_NE(HashPlan(MakePlan(w, 42)), HashPlan(MakePlan(w, 43)));
    EXPECT_NE(HashPlan(MakePlan(w, 0)), HashPlan(MakePlan(w, 1)));
}

TEST(MixedLifetime, ChangingOneClassKeepsTheOtherRequests) {
    const auto sizesOfFirst = [](const MixedLifetimePlan& plan) {
        std::vector<u32> sizes;
        for (const auto& step : plan.steps)
            if (step.allocate && step.lifetimeClass == 0) sizes.push_back(step.size);
        return sizes;
    };
    auto w = TwoClasses(Exponential(50), Exponential(500));
    const auto before = sizesOfFirst(MakePlan(w, 42));
    w.classes[1] = MakeClass("second", 8, 2048, Uniform(1, 9));
    EXPECT_EQ(before, sizesOfFirst(MakePlan(w, 42)));
}

TEST(MixedLifetime, HashCoversEveryParameter) {
    const auto base = TwoClasses(Exponential(50), Uniform(5, 9));
    const u32 hash = HashMixedLifetimeWorkload(base);
    EXPECT_EQ(hash, HashMixedLifetimeWorkload(base));
    const auto changed = [&](auto edit) {
        auto w = base;
        edit(w);
        return HashMixedLifetimeWorkload(w) != hash;
    };
    EXPECT_TRUE(changed([](auto& w) { w.classes[0].size.minSize = 17; }));
    EXPECT_TRUE(changed([](auto& w) { w.classes[0].size.maxSize = 65; }));
    EXPECT_TRUE(changed([](auto& w) { w.classes[0].lifetime.mean = 51; }));
    EXPECT_TRUE(changed([](auto& w) { w.classes[1].lifetime.min = 4; }));
    EXPECT_TRUE(changed([](auto& w) { w.classes[1].lifetime.max = 10; }));
    EXPECT_TRUE(changed([](auto& w) { w.classes[1].lifetime = Permanent(); }));
    EXPECT_TRUE(changed([](auto& w) { w.stages[1].allocations = 4001; }));
    EXPECT_TRUE(changed([](auto& w) { w.stages[1].weights[1] = 2; }));
    EXPECT_TRUE(changed([](auto& w) { w.stages[2] = w.stages[1]; w.stageCount = 3; }));
}

TEST(MixedLifetime, RejectsWorkloadsThatCannotBeGenerated) {
    const auto base = TwoClasses(Exponential(50), Uniform(5, 9));
    ASSERT_EQ(ValidateMixedLifetimeWorkload(base), nullptr);
    const auto rejected = [&](auto edit) {
        auto w = base;
        edit(w);
        return ValidateMixedLifetimeWorkload(w) != nullptr;
    };
    EXPECT_TRUE(rejected([](auto& w) { w.classCount = 0; }));
    EXPECT_TRUE(rejected([](auto& w) { w.classCount = 9; }));
    EXPECT_TRUE(rejected([](auto& w) { w.stageCount = 1; }));
    EXPECT_TRUE(rejected([](auto& w) { w.classes[0].name = ""; }));
    EXPECT_TRUE(rejected([](auto& w) { w.classes[0].size.minSize = 0; }));
    EXPECT_TRUE(rejected([](auto& w) { w.classes[0].size.maxSize = 1; }));
    EXPECT_TRUE(rejected([](auto& w) { w.classes[0].lifetime.mean = 1; }));
    EXPECT_TRUE(rejected([](auto& w) { w.classes[1].lifetime.min = 0; }));
    EXPECT_TRUE(rejected([](auto& w) { w.classes[1].lifetime.max = 4; }));
    EXPECT_TRUE(rejected([](auto& w) { w.stages[0].allocations = 0; }));
    EXPECT_TRUE(rejected([](auto& w) { w.stages[1].allocations = MixedLifetimeWorkload::kMaxAllocations; }));
    EXPECT_TRUE(rejected([](auto& w) { w.stages[1].weights[0] = w.stages[1].weights[1] = 0; }));
    EXPECT_TRUE(rejected([](auto& w) { w.stages[1].weights[0] = 0xFFFFFFFFu; }));
}

// ---------------------------------------------------------------------------
// Published configurations
// ---------------------------------------------------------------------------

TEST(MixedLifetime, Article2FamiliesRunOnThreeAllocators) {
    const auto loaded = LoadScenariosFromJson(kArticle2Path);
    ASSERT_TRUE(loaded.ok) << loaded.errorMessage;
    ASSERT_EQ(loaded.count, 18u);
    EXPECT_STREQ(loaded.runPrefix, "article2");

    std::set<std::string> workloads;
    std::set<AllocatorType> allocators;
    for (u32 i = 0; i < loaded.count; ++i) {
        const auto& cfg = loaded.scenarios[i];
        ASSERT_NE(cfg.mixedLifetimes, nullptr);
        workloads.insert(cfg.mixedLifetimes->name);
        allocators.insert(cfg.allocatorType);

        CollectingSink sink;
        std::unique_ptr<IExperiment> experiment(AllocBenchExperiment::Create(cfg));
        experiment->AttachEventSink(&sink);
        ExperimentParams params;
        params.seed = cfg.seed;
        experiment->Setup(params);
        experiment->RunPhases(0);
        EXPECT_FALSE(experiment->HasAllocationFailures()) << cfg.scenarioName;
        experiment->Teardown();

        u64 allocated = 0, freed = 0;
        u32 samples = 0;
        for (const auto& event : sink.events) {
            if (event.type == EventType::LifetimeClassSample) ++samples;
            if (event.type != EventType::PhaseComplete) continue;
            allocated += event.data.phaseComplete.allocCount;
            freed += event.data.phaseComplete.totalFreeCount;
        }
        EXPECT_EQ(allocated, cfg.mixedLifetimes->TotalAllocations());
        EXPECT_EQ(freed, allocated);
        EXPECT_EQ(samples, cfg.mixedLifetimes->classCount * cfg.mixedLifetimes->stageCount);
    }
    EXPECT_EQ(workloads, (std::set<std::string>{"anchors_churn", "bimodal", "phase_shift",
                                                "small_long_large_short", "small_short_large_long", "trimodal"}));
    EXPECT_EQ(allocators.size(), 3u);
}

// The expected values pin the operation sequences across compilers and platforms.
// Update them only for an intentional change that also bumps the config version.
TEST(MixedLifetime, Article2SequencesAreStable) {
    const auto loaded = LoadScenariosFromJson(kArticle2Path);
    ASSERT_TRUE(loaded.ok) << loaded.errorMessage;
    const u32 expected[] = {3553245989u, 4121194367u, 1925669259u,
                            1546363503u, 3711583077u, 464877389u};
    ASSERT_GE(loaded.count, 6u);
    for (u32 i = 0; i < 6; ++i) {
        EXPECT_EQ(HashPlan(MakePlan(*loaded.scenarios[i].mixedLifetimes, 42)), expected[i])
            << loaded.scenarios[i].scenarioName;
    }
}

TEST(MixedLifetime, Article1PhaseTotalsAreUnchanged) {
    const auto loaded = LoadScenariosFromJson(kArticle1Path);
    ASSERT_TRUE(loaded.ok) << loaded.errorMessage;
    u32 parameters = 2166136261u, runs = 2166136261u;
    for (u32 i = 0; i < loaded.count; ++i) {
        const auto& cfg = loaded.scenarios[i];
        parameters = (parameters ^ ComputeAllocBenchParamsHash(cfg)) * 16777619u;
        // The large profiles use the same generator and take most of the time.
        if (cfg.operationCount < 1000000) runs = (runs ^ RunFingerprint(cfg)) * 16777619u;
    }
    EXPECT_EQ(parameters, 3471994210u);
    EXPECT_EQ(runs, 3555342483u);
}

// ---------------------------------------------------------------------------
// Experiment
// ---------------------------------------------------------------------------

TEST(MixedLifetime, PhasesAndClassSamplesAgree) {
    auto w = TwoClasses(Exponential(50), Exponential(500));
    w.stages[2] = MakeStage("shifted", 2000, {1, 1});
    w.stageCount = 3;
    AllocBenchConfig cfg;
    cfg.scenarioName = "test/segregated_list/mixed";
    cfg.allocatorType = AllocatorType::SegregatedList;
    cfg.mixedLifetimes = &w;
    cfg.sizeMin = w.MinSize();
    cfg.sizeMax = w.MaxSize();

    CollectingSink sink;
    std::unique_ptr<IExperiment> experiment(AllocBenchExperiment::Create(cfg));
    EXPECT_STREQ(experiment->AllocatorName(), "segregated_list");
    experiment->AttachEventSink(&sink);
    experiment->Setup({.seed = 9});
    experiment->Warmup();
    EXPECT_TRUE(sink.events.empty()) << "warmup must not publish measurements";
    experiment->RunPhases(0);
    experiment->RunPhases(1);
    experiment->Teardown();

    // RampUp + 2 classes, Steady + 2 stages x 2 classes, BulkReclaim.
    ASSERT_EQ(sink.events.size(), 2u * 9u);
    for (size_t i = 0; i < 9; ++i) EXPECT_EQ(sink.events[i].type, sink.events[i + 9].type);

    const auto& ramp = sink.events[0].data.phaseComplete;
    const auto& steady = sink.events[3].data.phaseComplete;
    const auto& bulk = sink.events[8].data.phaseComplete;
    ASSERT_EQ(ramp.phaseType, PhaseType::RampUp);
    ASSERT_EQ(steady.phaseType, PhaseType::Steady);
    ASSERT_EQ(bulk.phaseType, PhaseType::BulkReclaim);
    EXPECT_EQ(ramp.allocCount, 1000u);
    EXPECT_EQ(steady.allocCount, 6000u);
    EXPECT_EQ(steady.issuedOpCount, steady.allocCount + steady.freeCount);
    EXPECT_EQ(ramp.finalLiveCount + steady.allocCount - steady.freeCount, steady.finalLiveCount);
    EXPECT_EQ(ramp.finalLiveBytes + steady.bytesAllocated - steady.bytesFreed, steady.finalLiveBytes);
    EXPECT_EQ(bulk.totalFreeCount, steady.finalLiveCount);
    EXPECT_EQ(bulk.totalBytesFreed, steady.finalLiveBytes);
    EXPECT_GT(steady.replayDurationNs, 0u);
    EXPECT_GT(steady.reservedBytes, steady.peakLiveBytes);

    u64 allocs = 0, live = 0;
    for (size_t i = 4; i < 8; ++i) {
        ASSERT_EQ(sink.events[i].type, EventType::LifetimeClassSample);
        const auto& sample = sink.events[i].data.lifetimeClass;
        EXPECT_STREQ(sample.stage, i < 6 ? "steady" : "shifted");
        EXPECT_STREQ(sample.name, i % 2 ? "second" : "first");
        allocs += sample.allocCount;
        if (sample.stageIndex == 2) live += sample.liveCount;
    }
    EXPECT_EQ(allocs, steady.allocCount);
    EXPECT_EQ(live, steady.finalLiveCount);
}

TEST(MixedLifetime, PoolIsSizedForThePeakLiveSet) {
    auto w = TwoClasses(Exponential(50), Exponential(500));
    AllocBenchConfig cfg;
    cfg.scenarioName = "test/pool_allocator/mixed";
    cfg.allocatorType = AllocatorType::Pool;
    cfg.mixedLifetimes = &w;
    cfg.sizeMax = w.MaxSize();
    const u64 peak = MakePlan(w, 9).stages.Last().peakLiveCount;

    const auto run = [&](u64& reserved) {
        CollectingSink sink;
        std::unique_ptr<IExperiment> experiment(AllocBenchExperiment::Create(cfg));
        experiment->AttachEventSink(&sink);
        experiment->Setup({.seed = 9});
        experiment->RunPhases(0);
        const bool failed = experiment->HasAllocationFailures();
        experiment->Teardown();
        for (const auto& event : sink.events)
            if (event.type == EventType::PhaseComplete && event.data.phaseComplete.phaseType == PhaseType::Steady)
                reserved = event.data.phaseComplete.reservedBytes;
        return failed;
    };
    u64 reserved = 0;
    EXPECT_FALSE(run(reserved));
    EXPECT_EQ(reserved, peak * 256);

    cfg.poolBlockCount = static_cast<u32>(peak - 1);
    EXPECT_TRUE(run(reserved)) << "one block short of the peak must fail";
}

TEST(MixedLifetime, EventsReportThePlan) {
    auto w = TwoClasses(Exponential(50), Exponential(500));
    w.stages[1] = MakeStage("shrinking", 4000, {1, 0}); // The peak differs from the final live set
    AllocBenchConfig cfg;
    cfg.scenarioName = "test/malloc/mixed";
    cfg.mixedLifetimes = &w;
    CollectingSink sink;
    std::unique_ptr<IExperiment> experiment(AllocBenchExperiment::Create(cfg));
    experiment->AttachEventSink(&sink);
    experiment->Setup({.seed = 9});
    experiment->RunPhases(0);
    experiment->Teardown();

    const auto plan = MakePlan(w, 9);
    ASSERT_EQ(sink.events.size(), 7u);
    for (u32 s = 0; s < 2; ++s) {
        const auto& stage = plan.stages[s];
        const auto total = stage.Total();
        const auto& phase = sink.events[s * 3].data.phaseComplete;
        EXPECT_EQ(phase.allocCount, total.allocCount);
        EXPECT_EQ(phase.freeCount, total.freeCount);
        EXPECT_EQ(phase.bytesAllocated, total.allocBytes);
        EXPECT_EQ(phase.bytesFreed, total.freeBytes);
        EXPECT_EQ(phase.peakLiveCount, stage.peakLiveCount);
        EXPECT_EQ(phase.peakLiveBytes, stage.peakLiveBytes);
        EXPECT_EQ(phase.finalLiveCount, total.liveCount);
        EXPECT_EQ(phase.finalLiveBytes, total.liveBytes);
        for (u32 c = 0; c < 2; ++c) {
            const auto& sample = sink.events[s * 3 + 1 + c].data.lifetimeClass;
            const auto& counters = stage.classes[c];
            EXPECT_EQ(sample.stageIndex, s);
            EXPECT_EQ(sample.classIndex, c);
            EXPECT_EQ(sample.allocCount, counters.allocCount);
            EXPECT_EQ(sample.allocBytes, counters.allocBytes);
            EXPECT_EQ(sample.freeCount, counters.freeCount);
            EXPECT_EQ(sample.freeBytes, counters.freeBytes);
            EXPECT_EQ(sample.liveCount, counters.liveCount);
            EXPECT_EQ(sample.liveBytes, counters.liveBytes);
        }
    }
    EXPECT_LT(plan.stages[1].Total().liveCount, plan.stages[1].peakLiveCount);
}

// Requests above the largest size class go to the fallback, which counts the
// bytes it receives. The counts therefore show what the allocator was asked for.
TEST(MixedLifetime, AllocatorReceivesThePlannedSizes) {
    auto w = TwoClasses(Exponential(50), Exponential(500));
    w.classes[0].size.minSize = 600;
    w.classes[0].size.maxSize = 900;
    w.classes[1].size.minSize = 1000;
    w.classes[1].size.maxSize = 4000;
    AllocBenchConfig cfg;
    cfg.scenarioName = "test/segregated_list/mixed";
    cfg.allocatorType = AllocatorType::SegregatedList;
    cfg.mixedLifetimes = &w;
    CollectingSink sink;
    std::unique_ptr<IExperiment> experiment(AllocBenchExperiment::Create(cfg));
    experiment->AttachEventSink(&sink);
    experiment->Setup({.seed = 9});
    experiment->RunPhases(0);
    experiment->RunPhases(1);
    experiment->Teardown();

    const auto plan = MakePlan(w, 9);
    const u64 classCapacity = 2048u * (16 + 32 + 64 + 128 + 256 + 512);
    u32 steadyPhases = 0;
    for (const auto& event : sink.events) {
        if (event.type != EventType::PhaseComplete) continue;
        const auto& phase = event.data.phaseComplete;
        if (phase.phaseType != PhaseType::Steady) continue;
        ++steadyPhases;
        EXPECT_TRUE(phase.hasFallbackTracking);
        EXPECT_EQ(phase.fallbackCount, plan.stages[1].Total().allocCount);
        EXPECT_EQ(phase.reservedBytes, classCapacity + plan.stages[1].peakLiveBytes);
    }
    EXPECT_EQ(steadyPhases, 2u);
}

TEST(MixedLifetime, RampUpFailuresInvalidateTheRun) {
    auto w = TwoClasses(Uniform(100, 100), Uniform(2, 2));
    w.stages[0] = MakeStage("ramp", 1000, {1, 0});
    w.stages[1] = MakeStage("steady", 1000, {0, 1});
    AllocBenchConfig cfg;
    cfg.scenarioName = "test/pool_allocator/mixed";
    cfg.allocatorType = AllocatorType::Pool;
    cfg.mixedLifetimes = &w;
    cfg.sizeMax = w.MaxSize();
    cfg.poolBlockCount = 99; // RampUp keeps 100 objects alive, Steady never needs more than 99 at once
    CollectingSink sink;
    std::unique_ptr<IExperiment> experiment(AllocBenchExperiment::Create(cfg));
    experiment->AttachEventSink(&sink);
    experiment->Setup({.seed = 9});
    experiment->RunPhases(0);
    EXPECT_TRUE(experiment->HasAllocationFailures());
    experiment->Teardown();
    EXPECT_GT(sink.events[0].data.phaseComplete.failedAllocCount, 0u);
    EXPECT_EQ(sink.events[3].data.phaseComplete.phaseType, PhaseType::Steady);
    EXPECT_EQ(sink.events[3].data.phaseComplete.failedAllocCount, 0u);
}

TEST(MixedLifetime, ParamsHashIncludesTheWorkload) {
    const auto first = TwoClasses(Exponential(50), Exponential(500));
    const auto second = TwoClasses(Exponential(50), Exponential(501));
    AllocBenchConfig cfg;
    const u32 plain = ComputeAllocBenchParamsHash(cfg);
    cfg.mixedLifetimes = &first;
    const u32 withFirst = ComputeAllocBenchParamsHash(cfg);
    cfg.mixedLifetimes = &second;
    EXPECT_NE(withFirst, plain);
    EXPECT_NE(ComputeAllocBenchParamsHash(cfg), withFirst);
}

// ---------------------------------------------------------------------------
// JSON config
// ---------------------------------------------------------------------------

TEST(MixedLifetimeConfig, ParsesClassesAndStages) {
    const auto loaded = LoadText(ConfigText(
        std::string(kClass) + R"(,{"name":"b","size_min":32,"size_max":64,"lifetime":{"type":"uniform","min":3,"max":7}},
           {"name":"c","size_min":128,"size_max":128,"lifetime":{"type":"permanent"}})",
        R"({"name":"ramp","allocations":100,"weights":{"a":5,"c":1}},
           {"name":"steady","allocations":300,"weights":{"b":2}})"));
    ASSERT_TRUE(loaded.ok) << loaded.errorMessage;
    ASSERT_EQ(loaded.count, 1u);
    const auto& cfg = loaded.scenarios[0];
    ASSERT_NE(cfg.mixedLifetimes, nullptr);
    const auto& w = *cfg.mixedLifetimes;
    EXPECT_EQ(cfg.workload, WorkloadProfile::MixedLifetime);
    EXPECT_EQ(cfg.sizeMin, 8u);
    EXPECT_EQ(cfg.sizeMax, 128u);
    EXPECT_EQ(cfg.operationCount, 400u);
    ASSERT_EQ(w.classCount, 3u);
    EXPECT_EQ(w.classes[0].lifetime.mean, 8u);
    EXPECT_EQ(w.classes[1].lifetime.type, LifetimeDistributionType::Uniform);
    EXPECT_EQ(w.classes[1].lifetime.min, 3u);
    EXPECT_EQ(w.classes[1].lifetime.max, 7u);
    EXPECT_EQ(w.classes[2].lifetime.type, LifetimeDistributionType::Permanent);
    ASSERT_EQ(w.stageCount, 2u);
    EXPECT_EQ(w.stages[0].weights[0], 5u);
    EXPECT_EQ(w.stages[0].weights[1], 0u);
    EXPECT_EQ(w.stages[0].weights[2], 1u);
    EXPECT_EQ(w.stages[1].weights[1], 2u);
}

TEST(MixedLifetimeConfig, ReportsInvalidInput) {
    const auto expectError = [](const std::string& text, const char* message) {
        const auto loaded = LoadText(text);
        EXPECT_FALSE(loaded.ok) << message;
        EXPECT_NE(std::string(loaded.errorMessage).find(message), std::string::npos) << loaded.errorMessage;
    };
    const std::string twoOfTheSame = std::string(kClass) + "," + kClass;
    expectError(ConfigText(twoOfTheSame, kStages), "duplicate lifetime class");
    expectError(ConfigText(kClass, R"({"name":"ramp","allocations":10,"weights":{"x":1}})"), "unknown lifetime class 'x'");
    expectError(ConfigText(kClass, R"({"name":"ramp","allocations":-1,"weights":{"a":1}})"), "'allocations'");
    expectError(ConfigText(kClass, R"({"name":"ramp","allocations":10,"weights":{"a":0.5}})"), "'a'");
    expectError(ConfigText(kClass, R"({"name":"ramp","allocations":10,"weights":{"a":1}})"), "2 to 8 stages");
    expectError(ConfigText(R"({"name":"a","size_min":8,"size_max":16,"lifetime":{"type":"weibull"}})", kStages),
                "unknown lifetime type 'weibull'");

    // A misspelled or unsupported parameter must not be ignored.
    expectError(ConfigText(R"({"name":"a","size_min":8,"size_max":16,"distribution":"lognormal",
                               "lifetime":{"type":"permanent"}})", kStages), "unknown key 'distribution'");
    expectError(ConfigText(R"({"name":"a","size_min":8,"size_max":16,
                               "lifetime":{"type":"exponential","mean":8,"max":9}})", kStages), "unknown key 'max'");
    expectError(ConfigText(kClass, R"({"name":"ramp","allocations":10,"weights":{"a":1},"repeat":2})"),
                "unknown key 'repeat'");

    const auto scenario = [](const char* allocator, const char* lifetime) {
        return std::string(R"({"name":"s","allocator":")") + allocator + R"(","lifetime":")" + lifetime +
               R"(","workload":"w"})";
    };
    expectError(ConfigText(kClass, kStages, scenario("malloc", "fifo")), "must be used together");
    expectError(ConfigText(kClass, kStages, scenario("monotonic_arena", "mixed")), "Reset-only allocator");
    expectError(R"({"workload_profiles":{"churn":{}},"scenarios":[
                   {"name":"s","allocator":"malloc","lifetime":"mixed","workload":"churn"}]})", "must be used together");
}

// ---------------------------------------------------------------------------
// Outputs
// ---------------------------------------------------------------------------

TEST(MixedLifetimeOutput, ManifestAndTimeSeriesDescribeTheClasses) {
    const auto loaded = LoadText(ConfigText(
        R"({"name":"a","size_min":8,"size_max":16,"lifetime":{"type":"exponential","mean":11}},
           {"name":"anchor","size_min":32,"size_max":32,"lifetime":{"type":"permanent"}})",
        R"({"name":"ramp","allocations":100,"weights":{"a":3,"anchor":1}},
           {"name":"churn","allocations":200,"weights":{"a":1}})",
        R"({"name":"t/malloc/mixed/w","allocator":"malloc","lifetime":"mixed","workload":"w","seed":5},
           {"name":"t/segregated_list/mixed/w","allocator":"segregated_list","lifetime":"mixed","workload":"w"})"));
    ASSERT_TRUE(loaded.ok) << loaded.errorMessage;
    ExperimentRegistry registry;
    ASSERT_EQ(loaded.count, 2u);
    for (u32 i = 0; i < 2; ++i) RegisterLoadedScenario(registry, loaded.scenarios[i], "test");

    TempFile manifestFile("mixed_lifetime_test_manifest.json");
    TempFile seriesFile("mixed_lifetime_test.jsonl");
    TempFile summaryFile("mixed_lifetime_test.csv");
    {
        ExperimentRunner runner(registry);
        RunConfig config;
        config.measuredRepetitions = 2;
        config.minRepetitions = 1;
        config.warmupIterations = 1;
        config.enableTimeSeriesOutput = true;
        config.enableSummaryOutput = true;
        config.seed = 6;
        config.outputPath = "mixed_lifetime_test";
        ASSERT_EQ(runner.Run(config), kSuccess);
    }

    std::ifstream manifestStream(manifestFile.path);
    const auto manifest = nlohmann::json::parse(manifestStream);
    ASSERT_EQ(manifest.at("workloads").size(), 2u);
    EXPECT_EQ(manifest["workloads"][0]["seed"], 5);
    EXPECT_EQ(manifest["workloads"][1]["seed"], 6);
    EXPECT_EQ(manifest["workloads"][1]["scenario"], "t/segregated_list/mixed/w");
    const auto& workload = manifest.at("workloads").at(0);
    EXPECT_EQ(workload.at("scenario"), "t/malloc/mixed/w");
    EXPECT_EQ(workload.at("lifetime_classes").at(0).at("lifetime").at("mean"), 11);
    EXPECT_EQ(workload.at("lifetime_classes").at(1).at("lifetime").at("type"), "permanent");
    EXPECT_EQ(workload.at("stages").at(0).at("phase"), "RampUp");
    EXPECT_DOUBLE_EQ(workload.at("stages").at(0).at("shares").at("anchor").get<f64>(), 0.25);
    EXPECT_DOUBLE_EQ(workload.at("stages").at(1).at("shares").at("anchor").get<f64>(), 0.0);

    std::ifstream series(seriesFile.path);
    u32 samples = 0;
    const MixedLifetimePlan plans[] = {MakePlan(*loaded.scenarios[0].mixedLifetimes, 5),
                                       MakePlan(*loaded.scenarios[1].mixedLifetimes, 6)};
    u64 anchorsAfterRamp = 0, anchorsAfterChurn = 0;
    for (std::string line; std::getline(series, line);) {
        const auto record = nlohmann::json::parse(line);
        const auto& payload = record.at("payload");
        if (payload.at("event_type") != "LifetimeClassSample") continue;
        ++samples;
        const auto& counters = plans[record.at("experiment_name") == "t/malloc/mixed/w" ? 0 : 1]
                                   .stages[payload.at("stage_index").get<u32>()]
                                   .classes[payload.at("class_index").get<u32>()];
        EXPECT_EQ(payload.at("alloc_count"), counters.allocCount);
        EXPECT_EQ(payload.at("alloc_bytes"), counters.allocBytes);
        EXPECT_EQ(payload.at("free_count"), counters.freeCount);
        EXPECT_EQ(payload.at("free_bytes"), counters.freeBytes);
        EXPECT_EQ(payload.at("live_count"), counters.liveCount);
        EXPECT_EQ(payload.at("live_bytes"), counters.liveBytes);
        if (payload.at("lifetime_class") != "anchor") continue;
        EXPECT_EQ(payload.at("live_bytes").get<u64>(), 32 * payload.at("live_count").get<u64>());
        (payload.at("stage") == "ramp" ? anchorsAfterRamp : anchorsAfterChurn) = payload.at("live_count").get<u64>();
    }
    EXPECT_EQ(samples, 2u * 2u * 2u * 2u);
    EXPECT_GT(anchorsAfterRamp, 0u);
    EXPECT_EQ(anchorsAfterRamp, anchorsAfterChurn);
}
