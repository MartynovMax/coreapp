#include "benchmarks/experiments/external_allocator.hpp"

namespace core::bench {
namespace {

// The starter uses the runtime heap so you can run the copied folder as-is.
// TODO: Add your allocator and any backing storage as members of this class.
class ExampleAdapter final : public ExternalAllocator {
public:
    void* Allocate(const AllocationRequest& request) noexcept override {
        // TODO: Forward the requested size and alignment to your allocator.
        return GetDefaultAllocator().Allocate(request);
    }

    void Deallocate(const AllocationInfo& info) noexcept override {
        // TODO: Forward the pointer and any metadata your allocator needs.
        GetDefaultAllocator().Deallocate(info);
    }
};

} // namespace

std::unique_ptr<ExternalAllocator> CreateExternalAllocator(const AllocBenchConfig&) {
    // TODO: Use AllocBenchConfig here if your allocator needs a capacity at setup.
    return std::make_unique<ExampleAdapter>();
}

bool ExternalAllocatorUsesReset() noexcept {
    // TODO: Return true and implement Reset() if the allocator frees by reset.
    return false;
}

const char* ValidateExternalAllocator(const AllocBenchConfig&) noexcept {
    // TODO: Return an error message for unsupported sizes, lifetimes or capacity.
    return nullptr;
}

} // namespace core::bench
