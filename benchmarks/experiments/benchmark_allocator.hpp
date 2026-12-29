#pragma once

// =============================================================================
// benchmark_allocator.hpp
// Owns the allocator selected by a scenario and its benchmark-side metrics.
// =============================================================================

#include "alloc_bench_experiment.hpp"
#include "core/base/core_assert.hpp"
#include "core/memory/arena.hpp"
#include "core/memory/bump_arena.hpp"
#include "core/memory/pool_allocator.hpp"
#include "core/memory/segregated_list_allocator.hpp"

namespace core::bench {

class BenchmarkAllocator {
public:
    BenchmarkAllocator() noexcept = default;
    ~BenchmarkAllocator() noexcept { Teardown(); }

    BenchmarkAllocator(const BenchmarkAllocator&) = delete;
    BenchmarkAllocator& operator=(const BenchmarkAllocator&) = delete;

    // Throws when an external adapter cannot create its allocator.
    void Setup(const AllocBenchConfig& config);
    void Teardown() noexcept;

    // Bulk reclaim. No-op for allocators that free objects individually.
    void Reset() noexcept;

    // Start a new measurement window for overlapping fallback bytes.
    void ResetFallbackPeak() noexcept;
    // Start a new measurement window for the number of fallback requests.
    void ResetFallbackCount() noexcept;

    [[nodiscard]] IAllocator* Get() const noexcept { return _allocator; }
    [[nodiscard]] bool UsesReset() const noexcept;
    [[nodiscard]] bool TracksFallback() const noexcept { return _type == AllocatorType::SegregatedList; }

    // Allocator-specific reserved/capacity bytes; 0 if not available.
    [[nodiscard]] u64 Footprint() const noexcept;
    // Fallback allocations since the last reset; 0 without fallback tracking.
    [[nodiscard]] u64 FallbackCount() const noexcept;

private:
    // Benchmark requests carry the exact size back to Deallocate. Track
    // overlapping live fallback bytes rather than cumulative traffic.
    class FallbackMeter final : public IAllocator {
    public:
        void* Allocate(const AllocationRequest& request) noexcept override {
            void* ptr = backing->Allocate(request);
            if (ptr) {
                live += request.size;
                if (live > peak) peak = live;
            }
            return ptr;
        }
        void Deallocate(const AllocationInfo& info) noexcept override {
            if (!info.ptr) return;
            ASSERT(info.size <= live);
            live -= info.size;
            backing->Deallocate(info);
        }
        IAllocator* backing = nullptr;
        u64 live = 0;
        u64 peak = 0;
    } _fallbackMeter;

    AllocatorType _type = AllocatorType::Malloc;
    IAllocator*   _allocator = nullptr;

    BumpArena*               _arena        = nullptr;
    ArenaAllocatorAdapter*   _arenaAdapter = nullptr;
    PoolAllocator*           _pool         = nullptr;
    SegregatedListAllocator* _segregated   = nullptr;
};

} // namespace core::bench
