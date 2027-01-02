// tests/core_containers/test_helpers.hpp
// Common test utilities for container tests

#pragma once

#include "core/memory/core_allocator.hpp"
#include <gtest/gtest.h>
#include <map>

namespace core::test {

// =============================================================================
// CheckedAllocator - Verifies that memory returns to where it came from
// =============================================================================
//
// Every block must be returned once, with the size, alignment, and tag of its
// request. Allocations fail while failing is set.

class CheckedAllocator final : public IAllocator {
public:
    ~CheckedAllocator() noexcept override {
        EXPECT_TRUE(_live.empty()) << _live.size() << " blocks were not returned";
    }

    void* Allocate(const AllocationRequest& request) noexcept override {
        if (failing) {
            ++failedRequests;
            return nullptr;
        }
        void* ptr = GetDefaultAllocator().Allocate(request);
        _live[ptr] = request;
        ++allocations;
        lastSize = request.size;
        return ptr;
    }

    void Deallocate(const AllocationInfo& info) noexcept override {
        const auto it = _live.find(info.ptr);
        if (it == _live.end()) {
            ADD_FAILURE() << "the block belongs to another allocator or was already returned";
            return;
        }
        EXPECT_EQ(info.size, it->second.size);
        EXPECT_EQ(info.alignment, it->second.alignment);
        EXPECT_EQ(info.tag, it->second.tag);
        _live.erase(it);
        GetDefaultAllocator().Deallocate(info);
    }

    usize LiveBlocks() const { return _live.size(); }

    bool failing = false;
    u32 failedRequests = 0;
    u32 allocations = 0;
    memory_size lastSize = 0;

private:
    std::map<void*, AllocationRequest> _live;
};

// =============================================================================
// Counted - Counts its own operations and detects use outside its lifetime
// =============================================================================

struct Counted {
    static inline u32 constructed = 0;
    static inline u32 copied = 0;
    static inline u32 moved = 0;
    static inline u32 assigned = 0;
    static inline u32 destroyed = 0;

    static void ResetCounts() { constructed = copied = moved = assigned = destroyed = 0; }
    static u32 Live() { return constructed + copied + moved - destroyed; }

    explicit Counted(int v = 0) noexcept : value(v), self(this) { ++constructed; }
    Counted(const Counted& other) noexcept : value(other.Value()), self(this) { ++copied; }
    Counted(Counted&& other) noexcept : value(other.Value()), self(this) {
        other.value = kMovedFrom;
        ++moved;
    }
    Counted& operator=(Counted&& other) noexcept {
        EXPECT_EQ(self, this);
        EXPECT_NE(&other, this) << "moved into itself";
        value = other.Value();
        other.value = kMovedFrom;
        ++assigned;
        return *this;
    }
    ~Counted() noexcept {
        EXPECT_EQ(self, this) << "destroyed twice, never constructed, or moved as bytes";
        self = nullptr;
        ++destroyed;
    }

    int Value() const {
        EXPECT_EQ(self, this) << "used outside its lifetime";
        return value;
    }

    static constexpr int kMovedFrom = -1;
    int value;
    const Counted* self;
};

} // namespace core::test
