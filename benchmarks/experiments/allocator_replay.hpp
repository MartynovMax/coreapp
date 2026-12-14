#pragma once

#include "core/base/core_assert.hpp"
#include "../common/high_res_timer.hpp"
#include "../common/optimization_barriers.hpp"
#include "../common/resident_memory.hpp"
#include "../workload/lifetime_tracker.hpp"
#include "../workload/operation_stream.hpp"
#include <vector>

namespace core::bench {

// Build once, using the same operation generator and lifetime policy as the
// instrumented pass. Resolve free targets before timing. No per-call clocks.
class AllocatorReplay {
    struct Step {
        AllocationRequest request;
        size_t slot;
        bool allocate;
    };
    std::vector<Step> steps;
    std::vector<void*> slots;
    size_t start = 0;
    size_t finish = 0;

public:
    void Prepare(const WorkloadParams& ramp, const WorkloadParams& steady,
                 LifetimeTracker& tracker) {
        steps.clear();
        slots.clear();
        // Reserve before storing tokens in the shared tracker. Preparation
        // must never unwind with a token still registered as a live pointer.
        const auto count = ramp.operationCount + steady.operationCount;
        if (count < steady.operationCount || count > steps.max_size() / 2)
            FATAL("Replay exceeds addressable memory");
        steps.reserve(2 * count);
        slots.reserve(count);
        auto append = [&](const WorkloadParams& params) {
            OperationStream stream(params);
            while (stream.HasNext()) {
                const auto op = stream.Next(tracker.GetLiveCount());
                if (op.reason == OpReason::NoopFreeEmptyLive) continue;
                if (op.type == OpType::Alloc) {
                    size_t slot = slots.size();
                    slots.push_back(nullptr);
                    // Non-null token only. Clear the tracker before it can reclaim tokens.
                    auto result = tracker.Track(this, op.size, op.alignment, op.tag, slot);
                    if (!result.tracked || result.forcedFree) FATAL("Invalid replay capacity");
                    steps.push_back({{op.size, op.alignment, op.tag, op.flags}, slot, true});
                } else {
                    AllocInfo info{};
                    if (!tracker.PopForFree(info)) FATAL("Invalid replay free");
                    steps.push_back({{info.size, info.alignment, info.tag},
                                     static_cast<size_t>(info.allocTime), false});
                }
            }
        };
        append(ramp);
        start = steps.size();
        append(steady);
        finish = steps.size();
        tracker.ForEachLive([](const AllocInfo& info, void* data) {
            static_cast<AllocatorReplay*>(data)->steps.push_back({
                {info.size, info.alignment, info.tag}, static_cast<size_t>(info.allocTime), false});
        }, this);
        tracker.Clear();
    }

    struct Sample {
        u64 durationNs = 0;
        u64 rssBefore = 0;
        u64 rssAfter = 0;
        u64 failures = 0;
    };

    Sample Run(IAllocator& allocator) noexcept {
        Sample sample{};
        auto execute = [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                const auto& step = steps[i];
                auto& ptr = slots[step.slot];
                const auto& req = step.request;
                if (step.allocate) {
                    ptr = allocator.Allocate(req);
                    if (!ptr) {
                        ++sample.failures;
                        continue;
                    }
                    auto* byte = static_cast<volatile u8*>(ptr);
                    *byte = 0xff;
                    const u8 value = *byte;
                    DoNotOptimize(value);
                } else if (ptr) {
                    allocator.Deallocate({ptr, req.size, req.alignment, req.tag});
                    ptr = nullptr;
                }
            }
        };
        HighResTimer timer;
        execute(0, start);
        sample.rssBefore = ResidentBytes();
        const u64 begin = timer.Now();
        execute(start, finish);
        sample.durationNs = timer.Elapsed(begin);
        sample.rssAfter = ResidentBytes();
        execute(finish, steps.size());
        return sample;
    }
};

} // namespace core::bench
