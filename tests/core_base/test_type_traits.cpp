#include "core/base/type_traits.hpp"
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <type_traits>

namespace {

struct Trivial { int value; };
struct MoveOnly { MoveOnly(const MoveOnly&) = delete; MoveOnly(MoveOnly&&) = default; };
struct WithDestructor { ~WithDestructor() {} };
struct WithMember { WithDestructor member; };
struct DefaultedDestructor { ~DefaultedDestructor() = default; };
struct VirtualDestructor { virtual ~VirtualDestructor() = default; };
enum class Color { Red };

template <typename T>
constexpr bool MatchesStd() {
    return std::is_same_v<core::remove_reference_t<T>, std::remove_reference_t<T>> &&
           core::is_lvalue_reference_v<T>() == std::is_lvalue_reference_v<T> &&
           core::is_copy_constructible_v<T>() == std::is_copy_constructible_v<T> &&
           core::is_trivially_destructible_v<T>() == std::is_trivially_destructible_v<T>;
}

template <typename... Ts>
constexpr bool AllMatchStd() {
    return (... && (MatchesStd<Ts>() && MatchesStd<const Ts>() && MatchesStd<Ts&>() &&
                    MatchesStd<const Ts&>() && MatchesStd<Ts&&>()));
}

} // namespace

TEST(TypeTraits, AllTraits_MatchStandardLibrary) {
    EXPECT_TRUE((AllMatchStd<int, float, void*, Color, int[3], Trivial, MoveOnly, WithDestructor, WithMember,
                             DefaultedDestructor, VirtualDestructor, std::string, std::unique_ptr<int>>()));
}
