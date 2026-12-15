#include "external_allocator.hpp"

#include "../common/high_res_timer.hpp"
#include "../common/optimization_barriers.hpp"
#include <stdexcept>
#include <vector>

namespace core::bench {
namespace {

class GroupRetentionExperiment final : public IExperiment {
public:
    explicit GroupRetentionExperiment(const AllocBenchConfig& config) noexcept : _config(config) {}

    void Setup(const ExperimentParams&) override { _failed = false; }
    void Warmup() override { Execute(0, false); }
    void RunPhases(u32 repetition) override { Execute(repetition, true); }
    void Teardown() noexcept override {}
    bool HasAllocationFailures() const noexcept override { return _failed; }

    const char* Name() const noexcept override { return _config.scenarioName; }
    const char* Category() const noexcept override { return "group_retention"; }
    const char* Description() const noexcept override { return "Objects retained after group cleanup"; }
    const char* AllocatorName() const noexcept override {
        return _config.allocatorType == AllocatorType::External ? "external" : "malloc";
    }
    void AttachEventSink(IEventSink* sink) noexcept override { _bus.Attach(sink); }

private:
    struct Group {
        std::unique_ptr<ExternalAllocator> owner;
        IAllocator* allocator = nullptr;
    };

    struct Capacity {
        u64 bytes = 0;
        bool known = true;
    };

    static Capacity MeasureCapacity(const std::vector<Group>& groups, bool allFreed) noexcept {
        Capacity result;
        for (const auto& group : groups) {
            if (!group.owner) return {0, false};
            const auto bytes = group.owner->ReservedBytes();
            if ((!bytes && !allFreed) || bytes > kU64Max - result.bytes) return {0, false};
            result.bytes += bytes;
        }
        return result;
    }

    void Execute(u32 repetition, bool measured) {
        const u64 objects = _config.operationCount;
        const u64 total = objects * _config.retentionGroups;
        std::vector<void*> slots;
        if (total > slots.max_size()) throw std::runtime_error("Too many retention objects");
        slots.resize(static_cast<size_t>(total));
        std::vector<Group> groups(_config.retentionGroups);

        // Each group owns a distinct adapter instance, which mirrors request-local storage.
        // Factory setup and the sample's bookkeeping vectors are outside the timed region.
        for (auto& group : groups) {
            if (_config.allocatorType == AllocatorType::Malloc) {
                group.allocator = &GetDefaultAllocator();
                continue;
            }
#ifdef COREAPP_HAS_EXTERNAL_ALLOCATOR
            auto child = _config;
            child.maxLiveObjects = 0;
            group.owner = CreateExternalAllocator(child);
            group.allocator = group.owner.get();
#endif
            if (!group.allocator) throw std::runtime_error("Could not create a group adapter");
        }

        HighResTimer timer;
        const AllocationRequest request{.size = _config.sizeMin};
        u64 allocated = 0;
        const u64 begin = timer.Now();
        for (size_t group = 0; group < groups.size(); ++group) {
            for (u64 i = 0; i < objects; ++i) {
                void* ptr = groups[group].allocator->Allocate(request);
                slots[group * objects + i] = ptr;
                if (ptr) {
                    auto* byte = static_cast<volatile u8*>(ptr);
                    *byte = 0xff;
                    const u8 sample = *byte;
                    DoNotOptimize(sample);
                    ++allocated;
                }
            }
        }
        const u64 afterAllocate = timer.Now();
        const auto peak = MeasureCapacity(groups, false);
        auto release = [&](u64 first, u64 end) noexcept {
            u64 count = 0;
            for (size_t group = 0; group < groups.size(); ++group) {
                for (u64 i = first; i < end; ++i) {
                    void* ptr = slots[group * objects + i];
                    if (!ptr) continue;
                    groups[group].allocator->Deallocate({ptr, request.size, request.alignment, request.tag});
                    ++count;
                }
            }
            return count;
        };
        const u64 beginCleanup = timer.Now();
        const u64 released = release(_config.survivorsPerGroup, objects);
        const u64 afterCleanup = timer.Now();
        const u64 live = allocated - released;
        const auto retained = peak.known ? MeasureCapacity(groups, live == 0) : Capacity{0, false};
        const u64 beginFinal = timer.Now();
        const u64 finalFreed = release(0, _config.survivorsPerGroup);
        const u64 afterFinal = timer.Now();
        _failed |= allocated != total;
        if (!measured) return;

        Event steady = MakeEvent("Steady", PhaseType::Steady, repetition, begin, afterAllocate);
        auto& sample = steady.data.phaseComplete;
        sample.replayDurationNs = sample.durationNs;
        sample.replayFailures = sample.failedAllocCount = total - allocated;
        sample.totalOperations = sample.issuedOpCount = total;
        sample.allocProbability = 1.0f;
        sample.allocCount = sample.peakLiveCount = sample.finalLiveCount = allocated;
        sample.bytesAllocated = sample.peakLiveBytes = sample.finalLiveBytes = allocated * request.size;
        sample.reservedBytes = peak.bytes;
        sample.opsPerSec = static_cast<f64>(total) * 1e9 / sample.durationNs;
        sample.throughput = static_cast<f64>(sample.bytesAllocated) * 1e9 / sample.durationNs;
        sample.retentionGroups = _config.retentionGroups;
        sample.retainedLiveCount = live;
        sample.retainedLiveBytes = live * request.size;
        sample.retainedReservedBytes = retained.bytes;
        sample.hasRetainedReservedBytes = retained.known;
        _bus.Emit(steady);

        Event bulk = MakeEvent("BulkReclaim", PhaseType::BulkReclaim, repetition, beginCleanup, afterFinal);
        auto& cleanup = bulk.data.phaseComplete;
        cleanup.durationNs = (afterCleanup - beginCleanup) + (afterFinal - beginFinal);
        cleanup.totalFreeCount = cleanup.reclaimFreeCount = released + finalFreed;
        cleanup.totalBytesFreed = cleanup.reclaimBytesFreed = cleanup.totalFreeCount * request.size;
        _bus.Emit(bulk);
    }

    Event MakeEvent(const char* name, PhaseType phase, u32 repetition, u64 begin, u64 end) const noexcept {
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

    AllocBenchConfig _config;
    EventBus _bus;
    bool _failed = false;
};

} // namespace

IExperiment* CreateGroupRetentionExperiment(const AllocBenchConfig& config) {
    return new GroupRetentionExperiment(config);
}

} // namespace core::bench
