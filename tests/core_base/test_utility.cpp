#include "core/base/utility.hpp"
#include <gtest/gtest.h>
#include <memory>
#include <type_traits>
#include <utility>

namespace {

// Reports how an argument arrives after one level of forwarding.
const char* Kind(int&) { return "lvalue"; }
const char* Kind(const int&) { return "const lvalue"; }
const char* Kind(int&&) { return "rvalue"; }

template <typename T>
const char* ForwardKind(T&& value) { return Kind(core::Forward<T>(value)); }

} // namespace

TEST(Utility, Move_MatchesStdMove) {
    int value = 0;
    const int constant = 0;
    static_assert(std::is_same_v<decltype(core::Move(value)), decltype(std::move(value))>);
    static_assert(std::is_same_v<decltype(core::Move(constant)), decltype(std::move(constant))>);
    static_assert(std::is_same_v<decltype(core::Move(1)), decltype(std::move(1))>);
    EXPECT_EQ(&static_cast<const int&>(core::Move(value)), &value);

    auto source = std::make_unique<int>(3);
    const std::unique_ptr<int> target = core::Move(source);
    EXPECT_EQ(source, nullptr);
    EXPECT_EQ(*target, 3);
}

TEST(Utility, Forward_KeepsValueCategory) {
    int value = 0;
    const int constant = 0;
    EXPECT_STREQ(ForwardKind(value), "lvalue");
    EXPECT_STREQ(ForwardKind(constant), "const lvalue");
    EXPECT_STREQ(ForwardKind(1), "rvalue");
    EXPECT_STREQ(ForwardKind(core::Move(value)), "rvalue");
    EXPECT_STREQ(Kind(core::Forward<int>(core::Move(value))), "rvalue");
}
