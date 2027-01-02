#pragma once

// =============================================================================
// object_ops.hpp
// Construction, destruction, and relocation of objects in raw memory.
//
// These functions manage object lifetime only. Memory comes from the helpers in
// core_allocator.hpp: allocate, construct, use, destroy, deallocate.
//
// Contract:
//   - Pointers must be aligned for T and refer to enough memory
//   - Destination memory must not contain live objects
//   - Constructors and destructors must not throw
//
// Relocation moves an object to a new address and ends its lifetime at the old
// one. For types marked is_trivially_relocatable this is a plain byte copy.
//
// Constraints:
//   - No STL (<new>). Placement new uses its own tag, so it does not conflict
//     with the standard overload when user code includes both.
// =============================================================================

#include "core_memory.hpp"
#include "memory_ops.hpp"
#include "memory_traits.hpp"
#include "../base/type_traits.hpp"
#include "../base/utility.hpp"

namespace core::detail {

struct PlacementTag {};

// The language requires the exact type of sizeof, which may differ from usize.
using placement_size = decltype(sizeof(0));

} // namespace core::detail

// Tells the compiler that construction needs no null check.
#if CORE_COMPILER_CLANG || CORE_COMPILER_GCC
__attribute__((returns_nonnull))
#endif
CORE_FORCE_INLINE void* operator new(
    core::detail::placement_size,
    core::detail::PlacementTag,
    void* ptr) noexcept
{
    return ptr;
}

// Called only if a constructor throws. Required to match the overload above.
CORE_FORCE_INLINE void operator delete(void*, core::detail::PlacementTag, void*) noexcept {}

namespace core {

// ----------------------------------------------------------------------------
// Single objects
// ----------------------------------------------------------------------------

// T() for an empty argument list, so fundamental types become zero.
template <typename T, typename... Args>
CORE_FORCE_INLINE T* ConstructObject(T* ptr, Args&&... args) noexcept {
#if CORE_MEMORY_DEBUG
    CORE_MEM_ASSERT(ptr != nullptr);
#endif
    return ::new (detail::PlacementTag{}, static_cast<void*>(ptr)) T(Forward<Args>(args)...);
}

template <typename T>
CORE_FORCE_INLINE void DestroyObject(T* ptr) noexcept {
#if CORE_MEMORY_DEBUG
    CORE_MEM_ASSERT(ptr != nullptr);
#endif
    if constexpr (!is_trivially_destructible_v<T>()) {
        ptr->~T();
    } else {
        CORE_UNUSED(ptr);
    }
}

// ----------------------------------------------------------------------------
// Arrays
// ----------------------------------------------------------------------------

// Value-initializes count objects.
template <typename T>
CORE_FORCE_INLINE void ConstructArray(T* ptr, memory_size count) noexcept {
    for (memory_size i = 0; i < count; ++i) {
        ConstructObject(ptr + i);
    }
}

template <typename T>
CORE_FORCE_INLINE void DestroyArray(T* ptr, memory_size count) noexcept {
    if constexpr (!is_trivially_destructible_v<T>()) {
        for (memory_size i = 0; i < count; ++i) {
            DestroyObject(ptr + i);
        }
    } else {
        CORE_UNUSED(ptr);
        CORE_UNUSED(count);
    }
}

// The source objects stay alive.
template <typename T>
CORE_FORCE_INLINE void CopyArray(T* dst, const T* src, memory_size count) noexcept {
    static_assert(is_copy_constructible_v<T>(), "CopyArray: T cannot be copied");
    if constexpr (is_trivially_copyable_v<T>()) {
        memory_copy(dst, src, BytesFor<T>(count));
    } else {
        for (memory_size i = 0; i < count; ++i) {
            ConstructObject(dst + i, src[i]);
        }
    }
}

// The source objects end their lifetime. The ranges must not overlap.
template <typename T>
CORE_FORCE_INLINE void RelocateArray(T* dst, T* src, memory_size count) noexcept {
    if constexpr (is_trivially_relocatable_v<T>()) {
        memory_copy(dst, src, BytesFor<T>(count));
    } else {
        for (memory_size i = 0; i < count; ++i) {
            ConstructObject(dst + i, Move(src[i]));
            DestroyObject(src + i);
        }
    }
}

} // namespace core
