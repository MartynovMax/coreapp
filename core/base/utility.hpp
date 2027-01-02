#pragma once

// =============================================================================
// utility.hpp
// Language-level helpers for passing values without copying them.
//
// Constraints:
//   - No STL (<utility>).
//   - Move() and Forward() only change the value category of an expression.
//     They generate no code and move nothing by themselves.
// =============================================================================

#include "core_config.hpp"
#include "core_inline.hpp"
#include "type_traits.hpp"

namespace core {

// Allows the receiver to take over the resources of value.
template <typename T>
CORE_NODISCARD CORE_FORCE_INLINE constexpr remove_reference_t<T>&& Move(T&& value) noexcept {
    return static_cast<remove_reference_t<T>&&>(value);
}

// Passes a forwarding-reference parameter on as the caller provided it:
// lvalues stay lvalues, rvalues stay rvalues. T must be given explicitly.
template <typename T>
CORE_NODISCARD CORE_FORCE_INLINE constexpr T&& Forward(remove_reference_t<T>& value) noexcept {
    return static_cast<T&&>(value);
}

template <typename T>
CORE_NODISCARD CORE_FORCE_INLINE constexpr T&& Forward(remove_reference_t<T>&& value) noexcept {
    static_assert(!is_lvalue_reference_v<T>(), "Forward: an rvalue cannot be forwarded as an lvalue");
    return static_cast<T&&>(value);
}

} // namespace core
