// =============================================================================
// alloc_bench_experiment.cpp
// Parametric experiment for allocator benchmark matrix.
// =============================================================================

#include "alloc_bench_experiment.hpp"
#include "benchmark_allocator.hpp"

#include <new>
#include "allocator_replay.hpp"

#include "../common/allocator_capabilities.hpp"
#include "../runner/experiment_params.hpp"
#include "../workload/phase_descriptor.hpp"
#include "../workload/phase_executor.hpp"
#include "../workload/lifetime_tracker.hpp"
#include "core/memory/core_allocator.hpp"
#include "core/base/core_assert.hpp"

namespace core::bench {

// ============================================================================
// Internal helpers (anonymous namespace)
// ============================================================================

namespace {

// Adapter: bridges EventBus (multi-sink dispatcher) to IEventSink interface
// so PhaseExecutor can use it as its single eventSink parameter.
class BusBroadcastSink final : public IEventSink {
public:
    explicit BusBroadcastSink(EventBus& bus) noexcept : _bus(bus) {}
    AllocatorReplay::Sample replay{};
    void OnEvent(const Event& event) noexcept override {
        if (event.type == EventType::PhaseComplete && event.data.phaseComplete.phaseType == PhaseType::Steady) {
            auto enriched = event;
            auto& phase = enriched.data.phaseComplete;
            phase.replayDurationNs = replay.durationNs;
            phase.rssBefore = replay.rssBefore;
            phase.rssAfter = replay.rssAfter;
            phase.replayFailures = replay.failures;
            _bus.Emit(enriched);
        } else {
            _bus.Emit(event);
        }
    }
private:
    EventBus& _bus;
};

bool ImmediateCompletion(const PhaseContext& /*ctx*/) noexcept {
    return true;
}

void NoOpOperation(PhaseContext& /*ctx*/, const Operation& /*op*/) noexcept {
    // No-op: BulkReclaim phase has zero operationCount
}

// Execute one phase of the experiment
u64 RunPhaseOnce(
    IAllocator*             allocator,
    IEventSink*             eventSink,
    const char*             phaseName,
    const char*             experimentName,
    PhaseType               phaseType,
    u32                     repetitionId,
    const WorkloadParams&   params,
    ReclaimMode             reclaimMode,
    LifetimeTracker*        externalTracker     = nullptr,
    ReclaimCallback         reclaimCallback     = nullptr,
    PhaseOperationCallback  customOperation     = nullptr,
    PhaseCompletionCallback completionCheck     = nullptr,
    void*                   userData            = nullptr,
    FootprintCallback       footprintCallback   = nullptr,
    FallbackCountCallback   fallbackCountCallback = nullptr) noexcept
{
    ASSERT(allocator != nullptr);

    PhaseDescriptor desc{};
    desc.name             = phaseName;
    desc.experimentName   = experimentName;
    desc.type             = phaseType;
    desc.repetitionId     = repetitionId;
    desc.params           = params;
    desc.reclaimMode      = reclaimMode;
    desc.reclaimCallback  = reclaimCallback;
    desc.customOperation  = customOperation;
    desc.completionCheck  = completionCheck;
    desc.userData         = userData;
    desc.footprintCallback = footprintCallback;
    desc.fallbackCountCallback = fallbackCountCallback;

    SeededRNG rng(params.seed);
    PhaseContext ctx{};
    ctx.allocator      = allocator;
    ctx.callbackRng    = &rng;
    ctx.eventSink      = eventSink;
    ctx.phaseName      = phaseName;
    ctx.experimentName = experimentName;
    ctx.phaseType      = phaseType;
    ctx.repetitionId   = repetitionId;
    ctx.userData       = userData;
    ctx.liveSetTracker = externalTracker;

    PhaseExecutor exec(desc, ctx, eventSink);
    exec.Execute();
    return exec.GetStats().failedAllocCount;
}

} // namespace

// ============================================================================
// AllocBenchExperiment
// ============================================================================

AllocBenchExperiment::AllocBenchExperiment(const AllocBenchConfig& config) noexcept
    : _config(config)
{}

IExperiment* AllocBenchExperiment::Create(const AllocBenchConfig& config) noexcept {
    if (config.retentionGroups) return CreateGroupRetentionExperiment(config);
    if (config.mixedLifetimes) return CreateMixedLifetimeExperiment(config);
    return new AllocBenchExperiment(config);
}

// Metadata -------------------------------------------------------------------

const char* AllocBenchExperiment::Name() const noexcept {
    return _config.scenarioName ? _config.scenarioName : "alloc_bench";
}

const char* AllocBenchExperiment::Category() const noexcept {
    // Derive category from first path segment of scenario name (e.g. "article1/..." → "article1")
    static thread_local char catBuf[64];
    if (_config.scenarioName) {
        const char* slash = nullptr;
        for (const char* p = _config.scenarioName; *p; ++p) {
            if (*p == '/') { slash = p; break; }
        }
        if (slash && (slash - _config.scenarioName) < 63) {
            const auto len = static_cast<u32>(slash - _config.scenarioName);
            for (u32 c = 0; c < len; ++c) catBuf[c] = _config.scenarioName[c];
            catBuf[len] = '\0';
            return catBuf;
        }
        return _config.scenarioName;
    }
    return "experiment";
}

const char* AllocBenchExperiment::Description() const noexcept {
    return "Allocator benchmark scenario: allocator x lifetime x workload";
}

const char* AllocBenchExperiment::AllocatorName() const noexcept {
    return AllocatorTypeName(_config.allocatorType);
}

u64 AllocBenchExperiment::QueryFootprint() const noexcept {
    return _backend ? _backend->Footprint() : 0;
}

u64 AllocBenchExperiment::FootprintQueryCallback(void* userData) noexcept {
    return static_cast<const AllocBenchExperiment*>(userData)->QueryFootprint();
}

u64 AllocBenchExperiment::QueryFallbackCount() const noexcept {
    return _backend ? _backend->FallbackCount() : 0;
}

u64 AllocBenchExperiment::FallbackCountQueryCallback(void* userData) noexcept {
    return static_cast<const AllocBenchExperiment*>(userData)->QueryFallbackCount();
}

// Lifecycle ------------------------------------------------------------------

void AllocBenchExperiment::Setup(const ExperimentParams& params) {
    _seed             = params.seed;
    _rng              = SeededRNG(_seed);
    _trackerRng       = SeededRNG(_seed + 101);
    _warmupIndex = 0;
    _failedAllocations = 0;

    _backend = new BenchmarkAllocator();
    _backend->Setup(_config);
    _allocator = _backend->Get();

    const bool isResetOnlyOrLongLived =
        (_config.lifetime == LifetimeModel::LongLived) ||
        _backend->UsesReset();
    const u64 _totalAllocCapacity = (u64)_config.maxLiveObjects + _config.operationCount + 512;
    const u32 trackerCapacity = isResetOnlyOrLongLived
        ? static_cast<u32>(_totalAllocCapacity > 0x7FFFFFFFu ? 0x7FFFFFFFu : _totalAllocCapacity)
        : _config.maxLiveObjects + (_config.maxLiveObjects / 2) + 512;
    _trackerMem = core::GetDefaultAllocator().Allocate(core::AllocationRequest{
        .size      = sizeof(LifetimeTracker),
        .alignment = static_cast<core::memory_alignment>(alignof(LifetimeTracker)),
    });
    if (!_trackerMem) { FATAL("AllocBenchExperiment: failed to allocate LifetimeTracker"); }

    _sharedTracker = new(_trackerMem) LifetimeTracker(
        trackerCapacity,
        _config.lifetime,
        _trackerRng,
        _allocator,
        &core::GetDefaultAllocator());

    if (!_sharedTracker->isValid()) { FATAL("AllocBenchExperiment: LifetimeTracker init failed"); }
}

void AllocBenchExperiment::Warmup() {
    ASSERT(_allocator != nullptr);

    // ExperimentRunner calls Warmup once per requested iteration.
    BusBroadcastSink busSink(_eventBus);
    IEventSink* sink = _hasEventSinks ? &busSink : nullptr;
    WorkloadParams warm{};
    warm.seed = _seed + 1 + _warmupIndex;
    warm.operationCount = AllocBenchConfig::kWarmupOperations;
    warm.maxLiveObjects = AllocBenchConfig::kWarmupOperations;
    warm.allocFreeRatio = 1.0f;
    warm.sizeDistribution = SizeDistribution{
        .type = DistributionType::Uniform,
        .minSize = _config.sizeMin,
        .maxSize = _config.sizeMax,
    };
    warm.alignmentDistribution = AlignmentDistribution{};
    warm.lifetimeModel = LifetimeModel::Fifo;
    warm.tickInterval = 0;
    _failedAllocations += RunPhaseOnce(_allocator, sink, "Warmup", Name(),
                 PhaseType::Warmup, _warmupIndex++, warm, ReclaimMode::FreeAll);
    // Per-object deallocation is a no-op for a monotonic arena.
    _backend->Reset();
    // Prime both complete passes without publishing measurement events.
    RunPair(_warmupIndex - 1, true);
}

void AllocBenchExperiment::RunPhases(u32 repetitionIndex) {
    RunPair(repetitionIndex, false);
}

void AllocBenchExperiment::RunPair(u32 repetitionIndex, bool warmup) {
    ASSERT(_allocator != nullptr);
    ASSERT(_sharedTracker != nullptr && _sharedTracker->isValid());

    BusBroadcastSink busSink(_eventBus);
    IEventSink* sink = !warmup && _hasEventSinks ? &busSink : nullptr;

    const bool isResetOnly = _backend->UsesReset();
    const bool isLongLived = (_config.lifetime == LifetimeModel::LongLived);
    const f32  steadyRatio = (isResetOnly || isLongLived) ? 1.0f : _config.allocFreeRatio;

    // --- Phase 1: RampUp — fill the live set ---
    WorkloadParams ramp{};
    ramp.seed           = _seed;
    ramp.operationCount = _config.maxLiveObjects;
    ramp.maxLiveObjects = _config.maxLiveObjects;
    ramp.allocFreeRatio = 1.0f; // alloc-only during ramp
    ramp.lifetimeModel  = _config.lifetime;
    ramp.sizeDistribution = SizeDistribution{
        .type    = DistributionType::Uniform,
        .minSize = _config.sizeMin,
        .maxSize = _config.sizeMax,
    };
    ramp.alignmentDistribution = AlignmentDistribution{};
    ramp.tickInterval = 0;

    // --- Phase 2: Steady — main measurement phase ---
    WorkloadParams steady{};
    steady.seed           = _seed + 100;
    steady.operationCount = _config.operationCount;
    steady.maxLiveObjects = (isLongLived || isResetOnly) ? 0u : _config.maxLiveObjects;
    steady.allocFreeRatio = steadyRatio;
    steady.lifetimeModel  = _config.lifetime;
    steady.sizeDistribution = SizeDistribution{
        .type    = DistributionType::Uniform,
        .minSize = _config.sizeMin,
        .maxSize = _config.sizeMax,
    };
    steady.alignmentDistribution = AlignmentDistribution{};
    steady.tickInterval = _config.operationCount / 10; // 10 tick points

    // --- Phase 3: BulkReclaim ---
    WorkloadParams bulk{};
    bulk.seed           = _seed + 200;
    bulk.operationCount = 0; // do-while mode; completionCheck fires immediately
    bulk.tickInterval   = 0;

    _sharedTracker->Clear();

    if (!_replay) {
        _replay = new AllocatorReplay();
        _trackerRng = SeededRNG(_seed + 101);
        _replay->Prepare(ramp, steady, *_sharedTracker);
    }
    busSink.replay = _replay->Run(*_allocator);
    _failedAllocations += busSink.replay.failures;
    _backend->Reset();
    _trackerRng = SeededRNG(_seed + 101);

    // Footprint includes live objects from RampUp. Fallback traffic below
    // counts only requests issued during the timed phase.
    _backend->ResetFallbackPeak();

    _failedAllocations += RunPhaseOnce(_allocator, sink, "RampUp", Name(),
                 PhaseType::RampUp, repetitionIndex,
                 ramp, ReclaimMode::None, _sharedTracker);

    _backend->ResetFallbackCount();

    _failedAllocations += RunPhaseOnce(_allocator, sink, "Steady", Name(),
                 PhaseType::Steady, repetitionIndex,
                 steady, ReclaimMode::None, _sharedTracker,
                 /*reclaimCallback=*/nullptr,
                 /*customOperation=*/nullptr,
                 /*completionCheck=*/nullptr,
                 /*userData=*/this,
                 /*footprintCallback=*/AllocBenchExperiment::FootprintQueryCallback,
                 /*fallbackCountCallback=*/_backend->TracksFallback()
                     ? AllocBenchExperiment::FallbackCountQueryCallback : nullptr);

    if (isResetOnly) {
        // Arena reclaim: capture metrics, clear tracker, then Reset()
        _failedAllocations += RunPhaseOnce(_allocator, sink, "BulkReclaim", Name(),
                     PhaseType::BulkReclaim, repetitionIndex,
                     bulk, ReclaimMode::Custom,
                     /*externalTracker=*/nullptr,
                     ArenaReclaimCallback,
                     NoOpOperation,
                     ImmediateCompletion,
                     /*userData=*/this);
    } else {
        // Standard reclaim: FreeAll via LifetimeTracker
        _failedAllocations += RunPhaseOnce(_allocator, sink, "BulkReclaim", Name(),
                     PhaseType::BulkReclaim, repetitionIndex,
                     bulk, ReclaimMode::Custom,
                     /*externalTracker=*/nullptr,
                     StandardReclaimCallback,
                     NoOpOperation,
                     ImmediateCompletion,
                      /*userData=*/_sharedTracker);
    }
}

void AllocBenchExperiment::Teardown() noexcept {
    delete _replay;
    _replay = nullptr;
    // Destroy tracker first (it may reference _allocator for FreeAll)
    if (_sharedTracker) {
        _sharedTracker->~LifetimeTracker();
        _sharedTracker = nullptr;
    }
    if (_trackerMem) {
        core::GetDefaultAllocator().Deallocate(core::AllocationInfo{
            .ptr       = _trackerMem,
            .size      = sizeof(LifetimeTracker),
            .alignment = static_cast<core::memory_alignment>(alignof(LifetimeTracker)),
        });
        _trackerMem = nullptr;
    }

    delete _backend;
    _backend = nullptr;
    _allocator = nullptr;

    _hasEventSinks = false;
    _seed       = 0;
    _rng        = SeededRNG{0};
    _trackerRng = SeededRNG{0};
}

// Reclaim callbacks ----------------------------------------------------------

void AllocBenchExperiment::ArenaReclaimCallback(PhaseContext& ctx) noexcept {
    auto* self = static_cast<AllocBenchExperiment*>(ctx.userData);
    ASSERT(self != nullptr);

    // Capture live-set metrics before clearing
    if (self->_sharedTracker) {
        ctx.reclaimFreeCount  += self->_sharedTracker->GetLiveCount();
        ctx.reclaimBytesFreed += self->_sharedTracker->GetLiveBytes();
        // Clear tracker WITHOUT calling Deallocate (no-op for arena anyway)
        self->_sharedTracker->Clear();
    }

    // Actually free all arena memory in one shot
    self->_backend->Reset();
}

void AllocBenchExperiment::StandardReclaimCallback(PhaseContext& ctx) noexcept {
    auto* tracker = static_cast<LifetimeTracker*>(ctx.userData);
    ASSERT(tracker != nullptr);
    ASSERT(tracker->isValid());

    u64 count = 0, bytes = 0;
    tracker->FreeAll(&count, &bytes);

    ctx.reclaimFreeCount  += count;
    ctx.reclaimBytesFreed += bytes;
}

} // namespace core::bench

