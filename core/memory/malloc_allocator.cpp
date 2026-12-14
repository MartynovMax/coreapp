#include "malloc_allocator.hpp"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#if CORE_PLATFORM_WINDOWS
#include <malloc.h>
#endif

namespace core {
namespace {

// The 64-bit Windows CRT and macOS malloc guarantee 16-byte alignment,
// even when alignof(max_align_t) is smaller.
#if CORE_PLATFORM_WINDOWS
constexpr memory_alignment kMallocAlignment = sizeof(void*) == 8 ? 16u : 8u;
#elif CORE_PLATFORM_MACOS
constexpr memory_alignment kMallocAlignment = 16u;
#else
constexpr memory_alignment kMallocAlignment = alignof(std::max_align_t);
#endif

class CrtAllocator final : public IAllocator {
public:
    void* Allocate(const AllocationRequest& request) noexcept override {
        const auto alignment = detail::NormalizeAlignment(request.alignment);
        if (request.size == 0 || !detail::IsValidAlignment(alignment)) {
            return nullptr;
        }

        void* ptr = nullptr;
        if (alignment <= kMallocAlignment) {
            ptr = std::malloc(request.size);
        } else {
#if CORE_PLATFORM_WINDOWS
            ptr = _aligned_malloc(request.size, alignment);
#else
            if (::posix_memalign(&ptr, alignment, request.size) != 0) {
                ptr = nullptr;
            }
#endif
        }

        if (!ptr && Any(request.flags & AllocationFlags::NoFail)) {
            FATAL("MallocAllocator: out of memory with NoFail flag");
        }
        if (ptr && Any(request.flags & AllocationFlags::ZeroInitialize)) {
            std::memset(ptr, 0, request.size);
        }
        return ptr;
    }

    void Deallocate(const AllocationInfo& info) noexcept override {
#if CORE_PLATFORM_WINDOWS
        if (detail::NormalizeAlignment(info.alignment) > kMallocAlignment) {
            _aligned_free(info.ptr);
            return;
        }
#endif
        std::free(info.ptr);
    }
};

IAllocator& DefaultBacking() noexcept {
    static CrtAllocator allocator;
    return allocator;
}

} // namespace

MallocAllocator::MallocAllocator() noexcept
    : MallocAllocator(DefaultBacking()) {}

MallocAllocator::MallocAllocator(IAllocator& backing) noexcept
    : backing_(&backing) {}

void* MallocAllocator::Allocate(const AllocationRequest& request) noexcept {
    return backing_->Allocate(request);
}

void MallocAllocator::Deallocate(const AllocationInfo& info) noexcept {
    backing_->Deallocate(info);
}

IAllocator& GetDefaultAllocator() noexcept {
    static MallocAllocator instance;
    return instance;
}

} // namespace core
