#pragma once

// =============================================================================
// type_traits.hpp
// Compile-time type queries and transformations used by Core code.
//
// Constraints:
//   - No STL (<type_traits>). The traits rely on compiler builtins.
//   - A trait is added only when Core code needs it.
//   - Traits about copying and relocating bytes are in memory_traits.hpp.
// =============================================================================

#include "core_platform.hpp"

namespace core {

// ----------------------------------------------------------------------------
// References
// ----------------------------------------------------------------------------

template <typename T>
struct remove_reference {
    using type = T;
};
template <typename T>
struct remove_reference<T&> {
    using type = T;
};
template <typename T>
struct remove_reference<T&&> {
    using type = T;
};
template <typename T>
using remove_reference_t = typename remove_reference<T>::type;

template <typename T>
struct is_lvalue_reference {
    static constexpr bool value = false;
};
template <typename T>
struct is_lvalue_reference<T&> {
    static constexpr bool value = true;
};
template <typename T>
constexpr bool is_lvalue_reference_v() noexcept {
    return is_lvalue_reference<T>::value;
}

// ----------------------------------------------------------------------------
// Object lifetime
// ----------------------------------------------------------------------------

// A trivially copyable type may still delete its copy constructor.
template <typename T>
struct is_copy_constructible {
    static constexpr bool value = __is_constructible(T, const T&);
};
template <typename T>
constexpr bool is_copy_constructible_v() noexcept {
    return is_copy_constructible<T>::value;
}

// True when destroying a T runs no code. T must be a complete, destructible type.
template <typename T>
struct is_trivially_destructible {
#if CORE_COMPILER_MSVC || CORE_COMPILER_CLANG
    static constexpr bool value = __is_trivially_destructible(T);
#elif CORE_COMPILER_GCC
    static constexpr bool value = __has_trivial_destructor(T);
#else
    static constexpr bool value = false;
#endif
};
template <typename T>
constexpr bool is_trivially_destructible_v() noexcept {
    return is_trivially_destructible<T>::value;
}

} // namespace core
