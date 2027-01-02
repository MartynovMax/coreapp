#include "core/containers/priority_queue.hpp"
#include "test_helpers.hpp"
#include <gtest/gtest.h>
#include <functional>
#include <memory>
#include <queue>
#include <random>
#include <string>
#include <vector>

namespace {

using core::PriorityQueue;
using core::test::CheckedAllocator;
using core::test::Counted;

struct Less {
    template <typename T>
    bool operator()(const T& a, const T& b) const noexcept { return a < b; }
};

struct KeyLess {
    template <typename T>
    bool operator()(const T& a, const T& b) const noexcept { return a.key < b.key; }
};

struct Item {
    core::u32 key;
    char id;
};

// =============================================================================
// Basic operations
// =============================================================================

TEST(PriorityQueue, Empty_AllocatesNothing) {
    CheckedAllocator allocator;
    const PriorityQueue<int, Less> queue(allocator);
    EXPECT_TRUE(queue.IsEmpty());
    EXPECT_EQ(queue.Size(), 0u);
    EXPECT_EQ(allocator.allocations, 0u);
}

TEST(PriorityQueue, SingleElement_LeavesQueueEmpty) {
    PriorityQueue<std::string, Less> queue;
    const std::string text(50, 'x');
    for (int round = 0; round < 2; ++round) {
        ASSERT_TRUE(queue.Push(text));
        EXPECT_EQ(queue.Size(), 1u);
        EXPECT_EQ(queue.Top(), text);
        EXPECT_EQ(queue.Pop(), text);
        EXPECT_TRUE(queue.IsEmpty());
    }
}

TEST(PriorityQueue, Pop_ReturnsElementThatComesFirst) {
    PriorityQueue<int, Less> smallestFirst;
    PriorityQueue<int, std::greater<int>> largestFirst;
    for (int value : {3, 1, 4, 1, 5, 9, 2, 6}) {
        ASSERT_TRUE(smallestFirst.Push(value));
        ASSERT_TRUE(largestFirst.Push(value));
    }
    for (int value : {1, 1, 2, 3, 4, 5, 6, 9}) EXPECT_EQ(smallestFirst.Pop(), value);
    for (int value : {9, 6, 5, 4, 3, 2, 1, 1}) EXPECT_EQ(largestFirst.Pop(), value);
}

TEST(PriorityQueue, Compare_MayHaveState) {
    const int ranks[] = {2, 0, 1};
    const auto byRank = [&ranks](int a, int b) noexcept { return ranks[a] < ranks[b]; };
    PriorityQueue<int, decltype(byRank)> queue(byRank);
    for (int value : {0, 1, 2}) ASSERT_TRUE(queue.Push(value));
    for (int value : {1, 2, 0}) EXPECT_EQ(queue.Pop(), value);
}

TEST(PriorityQueue, ReserveAndClear_KeepMemory) {
    CheckedAllocator allocator;
    PriorityQueue<int, Less> queue(allocator);
    ASSERT_TRUE(queue.Reserve(20));
    EXPECT_EQ(queue.Capacity(), 20u);
    for (int i = 20; i > 0; --i) ASSERT_TRUE(queue.Push(i));
    queue.Clear();
    EXPECT_TRUE(queue.IsEmpty());
    ASSERT_TRUE(queue.Push(7));
    EXPECT_EQ(queue.Top(), 7);
    EXPECT_EQ(allocator.allocations, 1u);
}

TEST(PriorityQueue, AllocationFailure_LeavesQueueUnchanged) {
    CheckedAllocator allocator;
    PriorityQueue<std::unique_ptr<int>, Less> queue(allocator);
    allocator.failing = true;
    auto value = std::make_unique<int>(1);
    EXPECT_FALSE(queue.Push(core::Move(value)));
    EXPECT_FALSE(queue.Reserve(1));
    EXPECT_NE(value, nullptr);
    EXPECT_TRUE(queue.IsEmpty());
}

TEST(PriorityQueue, Push_AcceptsOwnTopWhileGrowing) {
    PriorityQueue<std::string, Less> queue;
    const std::string text(50, 'a');
    ASSERT_TRUE(queue.Push(text));
    while (queue.Size() < queue.Capacity()) ASSERT_TRUE(queue.Push("b"));
    ASSERT_TRUE(queue.Push(queue.Top()));
    EXPECT_EQ(queue.Pop(), text);
    EXPECT_EQ(queue.Pop(), text);
    EXPECT_EQ(queue.Pop(), "b");
}

TEST(PriorityQueue, Elements_AreDestroyedOnce) {
    struct ValueLess {
        bool operator()(const Counted& a, const Counted& b) const noexcept { return a.Value() < b.Value(); }
    };
    Counted::ResetCounts();
    {
        PriorityQueue<Counted, ValueLess> queue;
        for (int i = 0; i < 100; ++i) ASSERT_TRUE(queue.Push(Counted((i * 37) % 100)));
        for (int i = 0; i < 60; ++i) EXPECT_EQ(queue.Pop().Value(), i);
        EXPECT_EQ(Counted::Live(), 40u);
        for (int i = 60; i < 100; ++i) EXPECT_EQ(queue.Pop().Value(), i);
        EXPECT_EQ(Counted::Live(), 0u);
        for (int i = 0; i < 5; ++i) ASSERT_TRUE(queue.Push(Counted(i))); // Left to the destructor
        EXPECT_EQ(Counted::copied, 0u);
    }
    EXPECT_EQ(Counted::Live(), 0u);
}

// =============================================================================
// Ordering
// =============================================================================

// Keys from a small range create many duplicates.
TEST(PriorityQueue, RandomOperations_MatchStdPriorityQueue) {
    for (core::u32 seed = 0; seed < 30; ++seed) {
        std::mt19937 rng(seed);
        const core::u32 range = seed % 2 ? 10 : 1'000'000;
        PriorityQueue<core::u32, Less> queue;
        std::priority_queue<core::u32, std::vector<core::u32>, std::greater<core::u32>> expected;
        for (int i = 0; i < 5000; ++i) {
            if (expected.empty() || rng() % 5 < 3) {
                const core::u32 value = static_cast<core::u32>(rng()) % range;
                ASSERT_TRUE(queue.Push(value));
                expected.push(value);
            } else {
                ASSERT_EQ(queue.Pop(), expected.top());
                expected.pop();
            }
            ASSERT_EQ(queue.Size(), expected.size());
            if (!expected.empty()) {
                ASSERT_EQ(queue.Top(), expected.top());
            }
        }
        for (; !expected.empty(); expected.pop()) ASSERT_EQ(queue.Pop(), expected.top());
        EXPECT_TRUE(queue.IsEmpty());
    }
}

TEST(PriorityQueue, MoveOnlyElements_MatchSortedOrder) {
    struct PointeeLess {
        bool operator()(const std::unique_ptr<int>& a, const std::unique_ptr<int>& b) const noexcept {
            return *a < *b; // Also fails when an element was moved from
        }
    };
    PriorityQueue<std::unique_ptr<int>, PointeeLess> queue;
    for (int i = 0; i < 200; ++i) ASSERT_TRUE(queue.Push(std::make_unique<int>((i * 77) % 200)));
    for (int i = 0; i < 200; ++i) EXPECT_EQ(*queue.Pop(), i);
}

// The order of equal elements is not a promise to callers, but it is the same
// on every platform. A change here changes every sequence that depends on it.
TEST(PriorityQueue, EqualElements_LeaveInReproducibleOrder) {
    PriorityQueue<Item, KeyLess> queue;
    for (char id = 'a'; id <= 'g'; ++id) ASSERT_TRUE(queue.Push({1, id}));
    std::string order;
    while (!queue.IsEmpty()) order += queue.Pop().id;
    EXPECT_EQ(order, "agfedcb");
}

TEST(PriorityQueue, Comparisons_StayWithinDocumentedBound) {
    core::u32 comparisons = 0;
    const auto compare = [&comparisons](core::u32 a, core::u32 b) noexcept {
        ++comparisons;
        return a < b;
    };
    const auto floorLog2 = [](core::usize n) {
        core::u32 result = 0;
        while (n >>= 1) ++result;
        return result;
    };
    PriorityQueue<core::u32, decltype(compare)> queue(compare);
    for (core::u32 i = 2000; i > 0; --i) { // Every new element moves to the top
        const core::usize size = queue.Size();
        comparisons = 0;
        ASSERT_TRUE(queue.Push(i));
        ASSERT_LE(comparisons, floorLog2(size + 1));
    }
    while (!queue.IsEmpty()) {
        const core::usize size = queue.Size();
        comparisons = 0;
        queue.Pop();
        ASSERT_LE(comparisons, 2 * floorLog2(size));
    }
}

// =============================================================================
// Wrong use
// =============================================================================

#if CORE_ASSERT_ENABLED && GTEST_HAS_DEATH_TEST
TEST(PriorityQueueDeathTest, EmptyQueue_Asserts) {
    PriorityQueue<int, Less> queue;
    EXPECT_DEATH(queue.Top(), "");
    EXPECT_DEATH(queue.Pop(), "");
}
#endif

} // namespace
