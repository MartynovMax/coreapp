#pragma once

#include "alloc_bench_experiment.hpp"
#include "core/memory/core_allocator.hpp"
#include <memory>

namespace core::bench {

// Implement these entry points in the external adapter target.
class ExternalAllocator : public IAllocator {
public:
    // Report benchmark capacity when the allocator exposes it. Zero means unavailable.
    virtual u64 ReservedBytes() const noexcept { return 0; }
    // Used by the runner only when ExternalAllocatorUsesReset() returns true.
    virtual void Reset() noexcept {}
};

std::unique_ptr<ExternalAllocator> CreateExternalAllocator(const AllocBenchConfig& config);
bool ExternalAllocatorUsesReset() noexcept;
const char* ValidateExternalAllocator(const AllocBenchConfig& config) noexcept;

} // namespace core::bench
