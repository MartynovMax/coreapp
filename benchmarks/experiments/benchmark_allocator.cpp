// =============================================================================
// benchmark_allocator.cpp
// Allocator construction and footprint reporting shared by the experiments.
// =============================================================================

#include "benchmark_allocator.hpp"
#include "external_allocator.hpp"
#include "../common/allocator_capabilities.hpp"

#include <stdexcept>

namespace core::bench {
namespace {

// Default size classes for SegregatedListAllocator
constexpr SizeClassConfig kSegSizeClasses[] = {
    {  16, 2048 },
    {  32, 2048 },
    {  64, 2048 },
    { 128, 2048 },
    { 256, 2048 },
    { 512, 2048 },
};
constexpr u32 kSegClassCount = 6;

// Compute arena backing capacity for MonotonicArena scenarios.
// All operations are allocs (ratio forced to 1.0), so total bytes =
// (rampUpOps + steadyOps) * avgSize * 1.25 safety factor.
memory_size ComputeArenaCapacity(const AllocBenchConfig& cfg) noexcept {
    const u64 avgSize     = ((u64)cfg.sizeMin + cfg.sizeMax) / 2;
    const u64 totalAllocs = (u64)cfg.maxLiveObjects + cfg.operationCount;
    const u64 bytes       = totalAllocs * avgSize * 5 / 4; // 1.25x safety
    const u64 minimum     = 1024 * 1024; // at least 1 MB
    return static_cast<memory_size>(bytes < minimum ? minimum : bytes);
}

} // namespace

void BenchmarkAllocator::Setup(const AllocBenchConfig& config) {
    Teardown();
    IAllocator& bk = GetDefaultAllocator();
    _type = config.allocatorType;

    switch (_type) {

        case AllocatorType::External:
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
            _allocator = CreateExternalAllocator(config).release();
#endif
            if (!_allocator) throw std::runtime_error("Could not create external allocator");
            break;

        case AllocatorType::Malloc:
            _allocator = &bk;
            break;

        case AllocatorType::MonotonicArena: {
            const memory_size cap = ComputeArenaCapacity(config);
            _arena        = new BumpArena(cap, bk);
            _arenaAdapter = new ArenaAllocatorAdapter(*_arena);
            _allocator    = _arenaAdapter;
            break;
        }

        case AllocatorType::Pool: {
            const u32 blockSize  = config.poolBlockSize ? config.poolBlockSize : config.sizeMax;
            const u64 blockCount = config.PoolCapacity();
            const auto stride = detail::ComputeBlockSize(blockSize, CORE_DEFAULT_ALIGNMENT);
            if (!stride || !blockCount || blockCount > static_cast<memory_size>(-1) / stride) {
                FATAL("Pool size exceeds the supported range");
            }
            _pool      = new PoolAllocator(blockSize, static_cast<memory_size>(blockCount), bk);
            _allocator = _pool;
            break;
        }

        case AllocatorType::SegregatedList:
            _fallbackMeter.backing = &bk;
            // Same 32-byte class capacity as the multi-class control.
            if (config.workload == WorkloadProfile::IdealFit32) {
                static constexpr SizeClassConfig single[] = {{32, 2048}};
                _segregated = new SegregatedListAllocator(single, 1, bk, _fallbackMeter);
            } else {
                _segregated = new SegregatedListAllocator(kSegSizeClasses, kSegClassCount, bk, _fallbackMeter);
            }
            _allocator = _segregated;
            break;
    }

    ASSERT(_allocator != nullptr);
}

void BenchmarkAllocator::Teardown() noexcept {
    // Destroy in reverse construction order; each owns its backing buffer.
    if (_type == AllocatorType::External) delete _allocator;
    delete _segregated;   _segregated   = nullptr;
    delete _pool;         _pool         = nullptr;
    delete _arenaAdapter; _arenaAdapter = nullptr;
    delete _arena;        _arena        = nullptr;
    _allocator = nullptr;
}

void BenchmarkAllocator::Reset() noexcept {
    if (_arena) _arena->Reset();
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
    if (_type == AllocatorType::External && ExternalAllocatorUsesReset())
        static_cast<ExternalAllocator*>(_allocator)->Reset();
#endif
}

void BenchmarkAllocator::ResetFallbackPeak() noexcept {
    ASSERT(_fallbackMeter.live == 0);
    _fallbackMeter.peak = 0;
}

void BenchmarkAllocator::ResetFallbackCount() noexcept {
    if (_segregated) _segregated->ResetFallbackCount();
}

bool BenchmarkAllocator::UsesReset() const noexcept {
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
    if (_type == AllocatorType::External) return ExternalAllocatorUsesReset();
#endif
    return IsResetOnly(_type);
}

u64 BenchmarkAllocator::Footprint() const noexcept {
    switch (_type) {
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

u64 BenchmarkAllocator::FallbackCount() const noexcept {
    return _segregated ? _segregated->FallbackCount() : 0;
}

} // namespace core::bench
