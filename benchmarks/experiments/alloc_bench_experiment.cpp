// =============================================================================
// alloc_bench_experiment.cpp
// Parametric experiment for allocator benchmark matrix.
// =============================================================================

#include "alloc_bench_experiment.hpp"
#include "external_allocator.hpp"

#include <new>
#include <stdexcept>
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

// Default size classes for SegregatedListAllocator
static const core::SizeClassConfig kSegSizeClasses[] = {
    {  16, 2048 },
    {  32, 2048 },
    {  64, 2048 },
    { 128, 2048 },
    { 256, 2048 },
    { 512, 2048 },
};
static constexpr u32 kSegClassCount = 6;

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

// Compute arena backing capacity for MonotonicArena scenarios.
// All operations are allocs (ratio forced to 1.0), so total bytes =
// (rampUpOps + steadyOps) * avgSize * 1.25 safety factor.
core::memory_size ComputeArenaCapacity(const AllocBenchConfig& cfg) noexcept {
    const u64 avgSize     = ((u64)cfg.sizeMin + cfg.sizeMax) / 2;
    const u64 totalAllocs = (u64)cfg.maxLiveObjects + cfg.operationCount;
    const u64 bytes       = totalAllocs * avgSize * 5 / 4; // 1.25x safety
    const u64 minimum     = 1024 * 1024; // at least 1 MB
    return static_cast<core::memory_size>(bytes < minimum ? minimum : bytes);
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
    switch (_config.allocatorType) {
        case AllocatorType::External:       return "external";
        case AllocatorType::Malloc:         return "malloc";
        case AllocatorType::MonotonicArena: return "monotonic_arena";
        case AllocatorType::Pool:           return "pool_allocator";
        case AllocatorType::SegregatedList: return "segregated_list";
    }
    return "unknown";
}

u64 AllocBenchExperiment::QueryFootprint() const noexcept {
    switch (_config.allocatorType) {
        case AllocatorType::External:
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
            return _allocator ? static_cast<const ExternalAllocator*>(_allocator)->ReservedBytes() : 0;
#else
            return 0;
#endif
        case AllocatorType::Malloc:
            return 0; // malloc has no capacity introspection
        case AllocatorType::MonotonicArena:
            return _arena ? static_cast<u64>(_arena->Capacity()) : 0u;
        case AllocatorType::Pool:
            return _pool ? static_cast<u64>(_pool->CapacityBytes()) : 0u;
        case AllocatorType::SegregatedList: {
            if (!_segregated) return 0u;
            u64 total = 0;
            for (u32 i = 0; i < _segregated->SizeClassCount(); ++i) {
                total += static_cast<u64>(_segregated->ClassCapacityBytes(i));
            }
            return total + _fallbackMeter.peak;
        }
    }
    return 0;
}

u64 AllocBenchExperiment::FootprintQueryCallback(void* userData) noexcept {
    return static_cast<const AllocBenchExperiment*>(userData)->QueryFootprint();
}

u64 AllocBenchExperiment::QueryFallbackCount() const noexcept {
    if (_config.allocatorType == AllocatorType::SegregatedList && _segregated) {
        return _segregated->FallbackCount();
    }
    return 0;
}

u64 AllocBenchExperiment::FallbackCountQueryCallback(void* userData) noexcept {
    return static_cast<const AllocBenchExperiment*>(userData)->QueryFallbackCount();
}

// Setup / Teardown helpers ---------------------------------------------------

void AllocBenchExperiment::SetupAllocator() {
    IAllocator& bk = core::GetDefaultAllocator();

    switch (_config.allocatorType) {

        case AllocatorType::External:
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
            _allocator = CreateExternalAllocator(_config).release();
#endif
            if (!_allocator) throw std::runtime_error("Could not create external allocator");
            break;
        case AllocatorType::Malloc:
            _allocator = &core::GetDefaultAllocator();
            break;

        case AllocatorType::MonotonicArena: {
            const core::memory_size cap = ComputeArenaCapacity(_config);
            _arena        = new core::BumpArena(cap, bk);
            _arenaAdapter = new core::ArenaAllocatorAdapter(*_arena);
            _allocator    = _arenaAdapter;
            break;
        }

        case AllocatorType::Pool: {
            const u32 blockSize  = _config.poolBlockSize  ? _config.poolBlockSize  : _config.sizeMax;
            const u64 blockCount = _config.PoolCapacity();
            const auto stride = core::detail::ComputeBlockSize(blockSize, CORE_DEFAULT_ALIGNMENT);
            if (!stride || !blockCount || blockCount > static_cast<memory_size>(-1) / stride) {
                FATAL("Pool size exceeds the supported range");
            }
            _pool      = new core::PoolAllocator(blockSize, static_cast<memory_size>(blockCount), bk);
            _allocator = _pool;
            break;
        }

        case AllocatorType::SegregatedList:
            _fallbackMeter.backing = &bk;
            // Same 32-byte class capacity as the multi-class control.
            if (_config.workload == WorkloadProfile::IdealFit32) {
                static constexpr core::SizeClassConfig single[] = {{32, 2048}};
                _segregated = new core::SegregatedListAllocator(single, 1, bk, _fallbackMeter);
            } else {
                _segregated = new core::SegregatedListAllocator(kSegSizeClasses, kSegClassCount, bk, _fallbackMeter);
            }
            _allocator  = _segregated;
            break;
    }

    ASSERT(_allocator != nullptr);
}

void AllocBenchExperiment::TeardownAllocator() noexcept {
    // Destroy in reverse construction order; each owns its backing buffer.
    if (_config.allocatorType == AllocatorType::External) delete _allocator;
    delete _segregated;  _segregated  = nullptr;
    delete _pool;        _pool        = nullptr;
    delete _arenaAdapter; _arenaAdapter = nullptr;
    delete _arena;       _arena       = nullptr;
    _allocator = nullptr;
}

void AllocBenchExperiment::ResetAllocator() noexcept {
    if (_arena) _arena->Reset();
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
    if (_config.allocatorType == AllocatorType::External && ExternalAllocatorUsesReset())
        static_cast<ExternalAllocator*>(_allocator)->Reset();
#endif
}

bool AllocBenchExperiment::UsesReset() const noexcept {
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
    if (_config.allocatorType == AllocatorType::External) return ExternalAllocatorUsesReset();
#endif
    return IsResetOnly(_config.allocatorType);
}

// Lifecycle ------------------------------------------------------------------

void AllocBenchExperiment::Setup(const ExperimentParams& params) {
    _seed             = params.seed;
    _rng              = SeededRNG(_seed);
    _trackerRng       = SeededRNG(_seed + 101);
    _warmupIndex = 0;
    _failedAllocations = 0;

    SetupAllocator();

    const bool isResetOnlyOrLongLived =
        (_config.lifetime == LifetimeModel::LongLived) ||
        UsesReset();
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
    ResetAllocator();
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

    const bool isResetOnly = UsesReset();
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
    ResetAllocator();
    _trackerRng = SeededRNG(_seed + 101);

    // Footprint includes live objects from RampUp. Fallback traffic below
    // counts only requests issued during the timed phase.
    ASSERT(_fallbackMeter.live == 0);
    _fallbackMeter.peak = 0;

    _failedAllocations += RunPhaseOnce(_allocator, sink, "RampUp", Name(),
                 PhaseType::RampUp, repetitionIndex,
                 ramp, ReclaimMode::None, _sharedTracker);

    if (_segregated) _segregated->ResetFallbackCount();

    _failedAllocations += RunPhaseOnce(_allocator, sink, "Steady", Name(),
                 PhaseType::Steady, repetitionIndex,
                 steady, ReclaimMode::None, _sharedTracker,
                 /*reclaimCallback=*/nullptr,
                 /*customOperation=*/nullptr,
                 /*completionCheck=*/nullptr,
                 /*userData=*/this,
                 /*footprintCallback=*/AllocBenchExperiment::FootprintQueryCallback,
                 /*fallbackCountCallback=*/(_config.allocatorType == AllocatorType::SegregatedList)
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

    TeardownAllocator();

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
    self->ResetAllocator();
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

