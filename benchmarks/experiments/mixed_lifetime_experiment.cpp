// =============================================================================
// mixed_lifetime_experiment.cpp
// Replays a mixed-lifetime plan against one allocator.
// =============================================================================

#include "benchmark_allocator.hpp"
#include "../common/high_res_timer.hpp"
#include "../common/optimization_barriers.hpp"
#include "../common/resident_memory.hpp"
#include "../workload/mixed_lifetime.hpp"
#include "core/containers/dynamic_array.hpp"

#include <stdexcept>

namespace core::bench {
namespace {

class MixedLifetimeExperiment final : public IExperiment {
public:
    explicit MixedLifetimeExperiment(const AllocBenchConfig& config) noexcept : _config(config) {}

    void Setup(const ExperimentParams& params) override {
        _failures = 0;
        _pointers.Clear();
        if (!BuildMixedLifetimePlan(*_config.mixedLifetimes, params.seed, _plan) ||
            !_pointers.Resize(_plan.objectCount)) {
            throw std::runtime_error("Not enough memory for the operation plan");
        }

        // Size fixed-capacity allocators for the live set, not for the traffic.
        auto config = _config;
        config.maxLiveObjects = static_cast<u32>(_plan.stages.Last().peakLiveCount);
        if (!config.poolBlockCount) config.poolBlockCount = config.maxLiveObjects;
        _backend.Setup(config);
    }
    void Warmup() override { Execute(0, false); }
    void RunPhases(u32 repetition) override { Execute(repetition, true); }
    void Teardown() noexcept override {
        _backend.Teardown();
        _plan = {};
        _pointers = {};
    }
    bool HasAllocationFailures() const noexcept override { return _failures != 0; }

    const char* Name() const noexcept override { return _config.scenarioName; }
    const char* Category() const noexcept override { return "mixed_lifetime"; }
    const char* Description() const noexcept override { return "Objects with different lifetimes in one live set"; }
    const char* AllocatorName() const noexcept override { return AllocatorTypeName(_config.allocatorType); }
    void AttachEventSink(IEventSink* sink) noexcept override { _bus.Attach(sink); }

private:
    using Stage = MixedLifetimePlan::Stage;

    // Returns the number of failed allocations.
    u64 Replay(size_t begin, size_t end) noexcept {
        IAllocator& allocator = *_backend.Get();
        u64 failures = 0;
        for (size_t i = begin; i < end; ++i) {
            const auto& step = _plan.steps[i];
            void*& ptr = _pointers[step.object];
            if (step.allocate) {
                ptr = allocator.Allocate({.size = step.size});
                if (!ptr) {
                    ++failures;
                    continue;
                }
                auto* byte = static_cast<volatile u8*>(ptr);
                *byte = 0xff;
                const u8 value = *byte;
                DoNotOptimize(value);
            } else if (ptr) {
                allocator.Deallocate({.ptr = ptr, .size = step.size});
                ptr = nullptr;
            }
        }
        return failures;
    }

    void Execute(u32 repetition, bool measured) {
        const size_t rampEnd = _plan.stages.First().end;
        const size_t steadyEnd = _plan.stages.Last().end;

        _backend.ResetFallbackPeak();
        HighResTimer timer;
        const u64 rampBegin = timer.Now();
        const u64 rampFailures = Replay(0, rampEnd);
        const u64 rampFinish = timer.Now();

        _backend.ResetFallbackCount();
        const u64 rssBefore = ResidentBytes();
        const u64 steadyBegin = timer.Now();
        const u64 steadyFailures = Replay(rampEnd, steadyEnd);
        const u64 steadyFinish = timer.Now();
        const u64 rssAfter = ResidentBytes();
        const u64 reserved = _backend.Footprint();
        const u64 fallbacks = _backend.FallbackCount();

        const u64 bulkBegin = timer.Now();
        Replay(steadyEnd, _plan.steps.Size());
        const u64 bulkFinish = timer.Now();

        _failures += rampFailures + steadyFailures;
        if (!measured) return;

        Event ramp = MakePhase("RampUp", PhaseType::RampUp, repetition, rampBegin, rampFinish);
        FillPhase(ramp.data.phaseComplete, 0, 1);
        ramp.data.phaseComplete.failedAllocCount = rampFailures;
        _bus.Emit(ramp);
        EmitClasses(0, ramp);

        Event steady = MakePhase("Steady", PhaseType::Steady, repetition, steadyBegin, steadyFinish);
        auto& sample = steady.data.phaseComplete;
        FillPhase(sample, 1, _plan.stages.Size());
        sample.failedAllocCount = sample.replayFailures = steadyFailures;
        sample.replayDurationNs = sample.durationNs;
        sample.rssBefore = rssBefore;
        sample.rssAfter = rssAfter;
        sample.reservedBytes = reserved;
        sample.fallbackCount = fallbacks;
        sample.hasFallbackTracking = _backend.TracksFallback();
        _bus.Emit(steady);
        for (size_t s = 1; s < _plan.stages.Size(); ++s) EmitClasses(s, steady);

        Event bulk = MakePhase("BulkReclaim", PhaseType::BulkReclaim, repetition, bulkBegin, bulkFinish);
        auto& reclaim = bulk.data.phaseComplete;
        const auto survivors = _plan.stages.Last().Total();
        reclaim.reclaimFreeCount = reclaim.totalFreeCount = survivors.liveCount;
        reclaim.reclaimBytesFreed = reclaim.totalBytesFreed = survivors.liveBytes;
        _bus.Emit(bulk);
    }

    // Sum the stages [first, last). Counts describe the plan, so they are exact
    // only for runs without failed allocations. Other runs are marked invalid.
    void FillPhase(PhaseCompletePayload& phase, size_t first, size_t last) const noexcept {
        for (size_t s = first; s < last; ++s) {
            const auto stage = _plan.stages[s].Total();
            phase.allocCount     += stage.allocCount;
            phase.freeCount      += stage.freeCount;
            phase.bytesAllocated += stage.allocBytes;
            phase.bytesFreed     += stage.freeBytes;
        }
        const Stage& end = _plan.stages[last - 1];
        const auto live = end.Total();
        phase.peakLiveCount   = end.peakLiveCount;
        phase.peakLiveBytes   = end.peakLiveBytes;
        phase.finalLiveCount  = phase.preReclaimLiveCount = live.liveCount;
        phase.finalLiveBytes  = phase.preReclaimLiveBytes = live.liveBytes;
        phase.totalFreeCount  = phase.freeCount;
        phase.totalBytesFreed = phase.bytesFreed;
        phase.totalOperations = phase.issuedOpCount = phase.allocCount + phase.freeCount;
        phase.allocProbability = static_cast<f32>(phase.allocCount) / static_cast<f32>(phase.issuedOpCount);
        phase.opsPerSec  = static_cast<f64>(phase.issuedOpCount) * 1e9 / static_cast<f64>(phase.durationNs);
        phase.throughput = static_cast<f64>(phase.bytesAllocated) * 1e9 / static_cast<f64>(phase.durationNs);
    }

    void EmitClasses(size_t stage, const Event& phase) noexcept {
        for (u32 c = 0; c < _config.mixedLifetimes->classCount; ++c) {
            const auto& counters = _plan.stages[stage].classes[c];
            Event event = phase;
            event.type = EventType::LifetimeClassSample;
            event.data.lifetimeClass = {
                .stage      = _config.mixedLifetimes->stages[stage].name,
                .name       = _config.mixedLifetimes->classes[c].name,
                .stageIndex = static_cast<u32>(stage),
                .classIndex = c,
                .allocCount = counters.allocCount,
                .allocBytes = counters.allocBytes,
                .freeCount  = counters.freeCount,
                .freeBytes  = counters.freeBytes,
                .liveCount  = counters.liveCount,
                .liveBytes  = counters.liveBytes,
            };
            _bus.Emit(event);
        }
    }

    Event MakePhase(const char* name, PhaseType phase, u32 repetition, u64 begin, u64 end) const noexcept {
        Event event{};
        event.type = EventType::PhaseComplete;
        event.experimentName = Name();
        event.phaseName = name;
        event.repetitionId = repetition;
        event.timestamp = end;
        auto& data = event.data.phaseComplete;
        data.experimentName = Name();
        data.phaseName = name;
        data.phaseType = phase;
        data.repetitionId = repetition;
        data.startTimestamp = begin;
        data.endTimestamp = end;
        data.durationNs = begin < end ? end - begin : 1;
        return event;
    }

    AllocBenchConfig    _config;
    MixedLifetimePlan   _plan;
    DynamicArray<void*> _pointers;
    BenchmarkAllocator  _backend;
    EventBus            _bus;
    u64                 _failures = 0;
};

} // namespace

IExperiment* CreateMixedLifetimeExperiment(const AllocBenchConfig& config) {
    return new MixedLifetimeExperiment(config);
}

} // namespace core::bench
