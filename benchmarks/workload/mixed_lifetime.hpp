#pragma once

// =============================================================================
// mixed_lifetime.hpp
// Workloads where objects with different lifetimes share one live set.
//
// Time is measured in allocations. An object with lifetime L that is created
// by allocation t is freed immediately before allocation t + L. The complete
// operation sequence depends only on the workload and the seed, so every
// allocator receives the same requests.
// =============================================================================

#include "workload_params.hpp"
#include "common/seeded_rng.hpp"
#include "core/containers/dynamic_array.hpp"

namespace core::bench {

// ----------------------------------------------------------------------------
// Workload description
// ----------------------------------------------------------------------------

enum class LifetimeDistributionType {
    Exponential,        // Memoryless lifetime with the given mean
    Uniform,            // Uniform lifetime in [min, max]
    Permanent,          // Lives until BulkReclaim
};

struct LifetimeDistribution {
    LifetimeDistributionType type = LifetimeDistributionType::Exponential;
    u32 mean = 0;       // Exponential, in allocations
    u32 min = 0;        // Uniform, in allocations
    u32 max = 0;
};

struct LifetimeClass {
    const char* name = nullptr;
    SizeDistribution size = {};
    LifetimeDistribution lifetime = {};
};

struct MixedLifetimeWorkload {
    static constexpr u32 kMaxClasses = 8;
    static constexpr u32 kMaxStages = 8;
    static constexpr u64 kMaxAllocations = 50'000'000;

    // The first stage is RampUp. The remaining stages form the timed Steady phase.
    // Integer weights keep class selection identical on every platform.
    struct Stage {
        const char* name = nullptr;
        u64 allocations = 0;
        u32 weights[kMaxClasses] = {};
    };

    const char* name = nullptr;
    LifetimeClass classes[kMaxClasses] = {};
    u32 classCount = 0;
    Stage stages[kMaxStages] = {};
    u32 stageCount = 0;

    [[nodiscard]] u64 TotalAllocations() const noexcept;
    [[nodiscard]] u32 MinSize() const noexcept;
    [[nodiscard]] u32 MaxSize() const noexcept;
    // Probability that an allocation of this stage belongs to the class.
    [[nodiscard]] f64 Share(u32 stage, u32 lifetimeClass) const noexcept;
};

// Returns nullptr when the workload can be generated, or a description of the first problem.
const char* ValidateMixedLifetimeWorkload(const MixedLifetimeWorkload& workload) noexcept;

// Stable hash of every parameter that changes the operation sequence.
u32 HashMixedLifetimeWorkload(const MixedLifetimeWorkload& workload) noexcept;

// Draw one lifetime in allocations. Uses integer arithmetic only, because
// std::log may round differently between standard libraries.
u64 SampleLifetime(const LifetimeDistribution& lifetime, SeededRNG& rng) noexcept;

inline constexpr u64 kPermanentLifetime = static_cast<u64>(-1);

// ----------------------------------------------------------------------------
// MixedLifetimePlan - Operation sequence resolved before the timed region
// ----------------------------------------------------------------------------

struct MixedLifetimePlan {
    struct Step {
        u32 object = 0;         // Index of the allocation that created the object
        u32 size = 0;
        u8 lifetimeClass = 0;
        bool allocate = false;
    };

    struct ClassCounters {
        u64 allocCount = 0;     // During the stage
        u64 allocBytes = 0;
        u64 freeCount = 0;
        u64 freeBytes = 0;
        u64 liveCount = 0;      // At the end of the stage
        u64 liveBytes = 0;
    };

    struct Stage {
        usize end = 0;          // One past the last step
        u64 peakLiveCount = 0;  // Since the start of the run
        u64 peakLiveBytes = 0;
        ClassCounters classes[MixedLifetimeWorkload::kMaxClasses] = {};

        [[nodiscard]] ClassCounters Total() const noexcept;
    };

    DynamicArray<Step> steps;   // All stages, followed by the frees of the survivors
    DynamicArray<Stage> stages;
    u32 objectCount = 0;
};

// The workload must pass ValidateMixedLifetimeWorkload().
// Returns false when memory runs out. The content of plan is then incomplete.
CORE_NODISCARD bool BuildMixedLifetimePlan(const MixedLifetimeWorkload& workload, u64 seed,
                                           MixedLifetimePlan& plan) noexcept;

} // namespace core::bench
