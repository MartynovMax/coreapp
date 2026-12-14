// Example adapter for a block that serves one group of fixed-size objects.
// In a copy of the template, switch CMakeLists.txt to this file and run the
// launcher with --config pointing to grouped_scenarios.json.

#include "benchmarks/experiments/external_allocator.hpp"

#include <cassert>
#include <cstddef>
#include <limits>
#include <memory>
#include <new>

namespace core::bench {
namespace {

class GroupedAllocatorAdapter final : public ExternalAllocator {
    // Every slot supports alignments up to 16 bytes in this example.
    struct alignas(16) Slot {
        std::byte data[32];
    };
    static_assert(sizeof(Slot) == 32);

public:
    static constexpr auto kSlotBytes = sizeof(Slot);
    static constexpr auto kMaxSlots = std::numeric_limits<std::ptrdiff_t>::max() / kSlotBytes;

    explicit GroupedAllocatorAdapter(std::size_t slots) noexcept : capacity_(slots) {}

    void* Allocate(const AllocationRequest& request) noexcept override {
        const auto alignment = request.alignment ? request.alignment : CORE_DEFAULT_ALIGNMENT;
        if (request.size != kSlotBytes || alignof(Slot) % alignment != 0 || next_ == capacity_) {
            return nullptr;
        }

        // Acquire the backing block on the first request in each group.
        if (!block_) {
            block_.reset(new (std::nothrow) Slot[capacity_]);
            if (!block_) {
                return nullptr;
            }
        }

        // Bump the cursor. Slots become available again when a new group starts.
        ++live_;
        return block_[next_++].data;
    }

    void Deallocate(const AllocationInfo& info) noexcept override {
        if (!info.ptr) {
            return;
        }

        // CoreApp returns each live pointer once. Release the whole backing
        // block as soon as the last object is gone.
        assert(live_ > 0);
        if (--live_ == 0) {
            block_.reset();
            next_ = 0;
        }
    }

    u64 ReservedBytes() const noexcept override {
        // Report the bytes in the slot array. The runtime may add bookkeeping.
        return block_ ? static_cast<u64>(capacity_) * kSlotBytes : 0;
    }

private:
    std::size_t capacity_;
    std::unique_ptr<Slot[]> block_;
    std::size_t next_ = 0;
    std::size_t live_ = 0;
};

} // namespace

std::unique_ptr<ExternalAllocator> CreateExternalAllocator(const AllocBenchConfig& config) {
    // The runner validates the config first. In long_lived, PoolCapacity()
    // covers both RampUp and Steady and allows for the warmup batch.
    return std::make_unique<GroupedAllocatorAdapter>(static_cast<std::size_t>(config.PoolCapacity()));
}

bool ExternalAllocatorUsesReset() noexcept {
    // Each object goes through Deallocate even though storage is freed as a group.
    return false;
}

const char* ValidateExternalAllocator(const AllocBenchConfig& config) noexcept {
    if (config.lifetime != LifetimeModel::LongLived ||
        config.sizeMin != GroupedAllocatorAdapter::kSlotBytes ||
        config.sizeMax != GroupedAllocatorAdapter::kSlotBytes) {
        return "The grouped allocator example requires long_lived 32-byte requests";
    }
    const auto slots = config.PoolCapacity();
    if (!slots || slots > GroupedAllocatorAdapter::kMaxSlots) {
        return "The requested capacity is too large for one block";
    }
    return nullptr;
}

} // namespace core::bench
