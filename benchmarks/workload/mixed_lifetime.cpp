// =============================================================================
// mixed_lifetime.cpp
// Deterministic generator for mixed-lifetime workloads.
// =============================================================================

#include "mixed_lifetime.hpp"
#include "operation_stream.hpp"
#include "core/base/core_assert.hpp"
#include "core/containers/priority_queue.hpp"

namespace core::bench {
namespace {

// SplitMix64 finalizer. Gives every random decision its own stream, so changing
// the parameters of one class does not reshuffle the others.
u64 DeriveSeed(u64 seed, u64 stream) noexcept {
    u64 z = seed + (stream + 1) * 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

constexpr u32 kFractionBits = 24;

// -log2(value / 2^32) in fixed point. value must be positive.
u64 NegativeLog2(u32 value) noexcept {
    u32 exponent = 0;
    u64 mantissa = value;
    while (mantissa < 0x80000000ull) {
        mantissa <<= 1;
        ++exponent;
    }
    // mantissa / 2^31 lies in [1, 2). Each squaring yields one bit of its log2.
    u64 fraction = 0;
    for (u32 bit = 0; bit < kFractionBits; ++bit) {
        mantissa = (mantissa * mantissa) >> 31;
        fraction <<= 1;
        if (mantissa >= 0x100000000ull) {
            mantissa >>= 1;
            fraction |= 1;
        }
    }
    return (static_cast<u64>(exponent + 1) << kFractionBits) - fraction;
}

u64 StageWeight(const MixedLifetimeWorkload& workload, u32 stage) noexcept {
    u64 sum = 0;
    for (u32 c = 0; c < workload.classCount; ++c) sum += workload.stages[stage].weights[c];
    return sum;
}

struct Object {
    u32 size;
    u8 lifetimeClass;
    bool live;
};

struct Death {
    u64 time;
    u32 object;
};

// Earliest death first. Objects that die together are freed in allocation order,
// so no two deaths are equal and the sequence does not depend on the queue.
struct DiesBefore {
    bool operator()(const Death& a, const Death& b) const noexcept {
        return a.time != b.time ? a.time < b.time : a.object < b.object;
    }
};

} // namespace

// ----------------------------------------------------------------------------
// Workload description
// ----------------------------------------------------------------------------

u64 MixedLifetimeWorkload::TotalAllocations() const noexcept {
    u64 total = 0;
    for (u32 s = 0; s < stageCount; ++s) total += stages[s].allocations;
    return total;
}

u32 MixedLifetimeWorkload::MinSize() const noexcept {
    u32 size = classCount ? classes[0].size.minSize : 0;
    for (u32 c = 1; c < classCount; ++c)
        if (classes[c].size.minSize < size) size = classes[c].size.minSize;
    return size;
}

u32 MixedLifetimeWorkload::MaxSize() const noexcept {
    u32 size = 0;
    for (u32 c = 0; c < classCount; ++c)
        if (classes[c].size.maxSize > size) size = classes[c].size.maxSize;
    return size;
}

f64 MixedLifetimeWorkload::Share(u32 stage, u32 lifetimeClass) const noexcept {
    const u64 sum = StageWeight(*this, stage);
    return sum ? static_cast<f64>(stages[stage].weights[lifetimeClass]) / static_cast<f64>(sum) : 0.0;
}

const char* ValidateMixedLifetimeWorkload(const MixedLifetimeWorkload& workload) noexcept {
    if (workload.classCount < 1 || workload.classCount > MixedLifetimeWorkload::kMaxClasses)
        return "expected 1 to 8 lifetime classes";
    if (workload.stageCount < 2 || workload.stageCount > MixedLifetimeWorkload::kMaxStages)
        return "expected 2 to 8 stages, starting with ramp-up";

    for (u32 c = 0; c < workload.classCount; ++c) {
        const auto& cls = workload.classes[c];
        if (!cls.name || !cls.name[0]) return "every lifetime class needs a name";
        if (cls.size.minSize < 1 || cls.size.maxSize < cls.size.minSize)
            return "class sizes must satisfy 1 <= size_min <= size_max";
        if (cls.lifetime.type == LifetimeDistributionType::Exponential && cls.lifetime.mean < 2)
            return "an exponential lifetime needs a mean of at least 2 allocations";
        if (cls.lifetime.type == LifetimeDistributionType::Uniform &&
            (cls.lifetime.min < 1 || cls.lifetime.max < cls.lifetime.min))
            return "a uniform lifetime must satisfy 1 <= min <= max";
    }

    u64 total = 0;
    for (u32 s = 0; s < workload.stageCount; ++s) {
        const auto& stage = workload.stages[s];
        if (!stage.name || !stage.name[0]) return "every stage needs a name";
        if (!stage.allocations || stage.allocations > MixedLifetimeWorkload::kMaxAllocations - total)
            return "every stage needs allocations, at most 50 million in total";
        total += stage.allocations;
        const u64 weight = StageWeight(workload, s);
        if (!weight || weight > 0xFFFFFFFFull)
            return "stage weights must have a positive 32-bit sum";
    }
    return nullptr;
}

u32 HashMixedLifetimeWorkload(const MixedLifetimeWorkload& workload) noexcept {
    u32 h = 2166136261u;
    auto mix = [&](u64 v) noexcept {
        h = (h ^ static_cast<u32>(v)) * 16777619u;
        h = (h ^ static_cast<u32>(v >> 32)) * 16777619u;
    };
    mix(1); // Generator version
    mix(workload.classCount);
    for (u32 c = 0; c < workload.classCount; ++c) {
        const auto& cls = workload.classes[c];
        mix(static_cast<u32>(cls.size.type));
        mix(cls.size.minSize);
        mix(cls.size.maxSize);
        mix(static_cast<u32>(cls.lifetime.type));
        switch (cls.lifetime.type) {
            case LifetimeDistributionType::Exponential: mix(cls.lifetime.mean); break;
            case LifetimeDistributionType::Uniform:     mix(cls.lifetime.min); mix(cls.lifetime.max); break;
            case LifetimeDistributionType::Permanent:   break;
        }
    }
    mix(workload.stageCount);
    for (u32 s = 0; s < workload.stageCount; ++s) {
        mix(workload.stages[s].allocations);
        for (u32 c = 0; c < workload.classCount; ++c) mix(workload.stages[s].weights[c]);
    }
    return h;
}

u64 SampleLifetime(const LifetimeDistribution& lifetime, SeededRNG& rng) noexcept {
    switch (lifetime.type) {
        case LifetimeDistributionType::Exponential: {
            // Inverse transform sampling: -ln(U) is exponential with mean 1.
            // 1 + floor(m * -ln(U)) has a mean close to m + 0.5, hence m = mean - 0.5.
            constexpr u64 kLn2 = 11629080; // ln(2) * 2^24
            const u64 unit = (NegativeLog2(rng.NextRange(1, 0xFFFFFFFFu)) * kLn2) >> kFractionBits;
            const u64 doubledMean = 2ull * lifetime.mean - 1;
            return 1 + ((unit * doubledMean) >> (kFractionBits + 1));
        }
        case LifetimeDistributionType::Uniform:
            return rng.NextRange(lifetime.min, lifetime.max);
        case LifetimeDistributionType::Permanent:
            break;
    }
    return kPermanentLifetime;
}

// ----------------------------------------------------------------------------
// MixedLifetimePlan
// ----------------------------------------------------------------------------

MixedLifetimePlan::ClassCounters MixedLifetimePlan::Stage::Total() const noexcept {
    ClassCounters total;
    for (const auto& c : classes) {
        total.allocCount += c.allocCount;
        total.allocBytes += c.allocBytes;
        total.freeCount  += c.freeCount;
        total.freeBytes  += c.freeBytes;
        total.liveCount  += c.liveCount;
        total.liveBytes  += c.liveBytes;
    }
    return total;
}

bool BuildMixedLifetimePlan(const MixedLifetimeWorkload& workload, u64 seed,
                            MixedLifetimePlan& plan) noexcept {
    ASSERT(ValidateMixedLifetimeWorkload(workload) == nullptr);

    const u64 total = workload.TotalAllocations();
    plan.steps.Clear();
    plan.stages.Clear();
    plan.objectCount = static_cast<u32>(total);

    DynamicArray<OperationStream> sizes;
    DynamicArray<SeededRNG> lifetimes;
    DynamicArray<Object> objects;
    PriorityQueue<Death, DiesBefore> deaths;
    if (!plan.steps.Reserve(static_cast<usize>(2 * total)) || !plan.stages.Reserve(workload.stageCount) ||
        !sizes.Reserve(workload.classCount) || !lifetimes.Reserve(workload.classCount) ||
        !objects.Reserve(static_cast<usize>(total))) {
        return false;
    }

    SeededRNG classRng(DeriveSeed(seed, 0));
    for (u32 c = 0; c < workload.classCount; ++c) {
        // Reuse the size distributions of the single-lifetime workloads.
        WorkloadParams params;
        params.seed = DeriveSeed(seed, 2ull * c + 1);
        params.operationCount = total;
        params.allocFreeRatio = 1.0f;
        params.sizeDistribution = workload.classes[c].size;
        if (!sizes.EmplaceBack(params) || !lifetimes.EmplaceBack(DeriveSeed(seed, 2ull * c + 2))) return false;
    }

    MixedLifetimePlan::ClassCounters counters[MixedLifetimeWorkload::kMaxClasses];
    u64 liveCount = 0, liveBytes = 0, peakCount = 0, peakBytes = 0;

    for (u32 s = 0; s < workload.stageCount; ++s) {
        const auto& stage = workload.stages[s];
        const u32 weightSum = static_cast<u32>(StageWeight(workload, s));
        for (auto& c : counters) c.allocCount = c.allocBytes = c.freeCount = c.freeBytes = 0;

        for (u64 i = 0; i < stage.allocations; ++i) {
            const u32 index = static_cast<u32>(objects.Size());

            while (!deaths.IsEmpty() && deaths.Top().time <= index) {
                const u32 dead = deaths.Pop().object;
                auto& object = objects[dead];
                object.live = false;
                if (!plan.steps.PushBack({dead, object.size, object.lifetimeClass, false})) return false;
                auto& c = counters[object.lifetimeClass];
                ++c.freeCount;
                c.freeBytes += object.size;
                --c.liveCount;
                c.liveBytes -= object.size;
                --liveCount;
                liveBytes -= object.size;
            }

            u32 pick = classRng.NextRange(0, weightSum - 1);
            u8 cls = 0;
            while (pick >= stage.weights[cls]) pick -= stage.weights[cls++];

            const u32 size = sizes[cls].Next(0).size;
            const u64 lifetime = SampleLifetime(workload.classes[cls].lifetime, lifetimes[cls]);
            if (!objects.PushBack({size, cls, true})) return false;
            if (lifetime != kPermanentLifetime && !deaths.Push({index + lifetime, index})) return false;
            if (!plan.steps.PushBack({index, size, cls, true})) return false;

            auto& c = counters[cls];
            ++c.allocCount;
            c.allocBytes += size;
            ++c.liveCount;
            c.liveBytes += size;
            ++liveCount;
            liveBytes += size;
            if (liveCount > peakCount) peakCount = liveCount;
            if (liveBytes > peakBytes) peakBytes = liveBytes;
        }

        MixedLifetimePlan::Stage result;
        result.end = plan.steps.Size();
        result.peakLiveCount = peakCount;
        result.peakLiveBytes = peakBytes;
        for (u32 c = 0; c < workload.classCount; ++c) result.classes[c] = counters[c];
        if (!plan.stages.PushBack(result)) return false;
    }

    for (u32 i = 0; i < plan.objectCount; ++i) {
        const auto& object = objects[i];
        if (object.live && !plan.steps.PushBack({i, object.size, object.lifetimeClass, false})) return false;
    }
    return true;
}

} // namespace core::bench
