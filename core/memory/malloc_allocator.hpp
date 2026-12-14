#pragma once

// =============================================================================
// malloc_allocator.hpp
// The default backing uses malloc/free for ordinary alignment and the
// platform aligned allocation API for stricter alignment. On Windows pass
// the original alignment to Deallocate to select the matching CRT free.
// ZeroInitialize explicitly clears the requested bytes. NoFail is fatal on OOM.
// An explicit backing receives requests unchanged and defines its own guarantees.
// GetSystemAllocator() remains available for direct virtual memory allocation.
// =============================================================================

#include "core_memory.hpp"
#include "core_allocator.hpp"

namespace core {

class MallocAllocator final : public IAllocator {
public:
    MallocAllocator() noexcept;
    
    explicit MallocAllocator(IAllocator& backing) noexcept;
    
    ~MallocAllocator() noexcept override = default;

    MallocAllocator(const MallocAllocator&) = delete;
    MallocAllocator& operator=(const MallocAllocator&) = delete;

    void* Allocate(const AllocationRequest& request) noexcept override;
    void Deallocate(const AllocationInfo& info) noexcept override;

    IAllocator& GetBacking() const noexcept { return *backing_; }

private:
    IAllocator* backing_;
};

} // namespace core

