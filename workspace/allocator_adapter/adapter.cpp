#include "benchmarks/experiments/external_allocator.hpp"

namespace core::bench {
namespace {

// This example can be run as copied. Replace these calls with your allocator.
class ExampleAdapter final : public ExternalAllocator {
public:
    void* Allocate(const AllocationRequest& request) noexcept override {
        return GetDefaultAllocator().Allocate(request);
    }

    void Deallocate(const AllocationInfo& info) noexcept override {
        GetDefaultAllocator().Deallocate(info);
    }
};

} // namespace

std::unique_ptr<ExternalAllocator> CreateExternalAllocator(const AllocBenchConfig&) {
    return std::make_unique<ExampleAdapter>();
}

bool ExternalAllocatorUsesReset() noexcept {
    return false;
}

const char* ValidateExternalAllocator(const AllocBenchConfig&) noexcept {
    // Return an error message for unsupported request sizes or lifetime models.
    return nullptr;
}

} // namespace core::bench
