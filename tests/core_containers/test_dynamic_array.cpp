#include "core/containers/dynamic_array.hpp"
#include "core/memory/memory_traits.hpp"
#include "test_helpers.hpp"
#include <gtest/gtest.h>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

using core::DynamicArray;
using core::test::CheckedAllocator;
using core::test::Counted;

// Trivially relocatable by declaration, although it has a move constructor.
struct Relocatable {
    static inline core::u32 moved = 0;
    static inline core::u32 destroyed = 0;

    explicit Relocatable(int v) noexcept : value(v) {}
    Relocatable(Relocatable&& other) noexcept : value(other.value) { ++moved; }
    ~Relocatable() noexcept { ++destroyed; }

    int value;
};

} // namespace

template <>
struct core::is_trivially_relocatable<Relocatable> {
    static constexpr bool value = true;
};

namespace {

// =============================================================================
// Construction and ownership
// =============================================================================

TEST(DynamicArray, DefaultConstructor_AllocatesNothing) {
    const DynamicArray<int> array;
    EXPECT_EQ(&array.Allocator(), &core::GetDefaultAllocator());
    EXPECT_EQ(array.Data(), nullptr);
    EXPECT_EQ(array.Size(), 0u);
    EXPECT_EQ(array.Capacity(), 0u);
    EXPECT_TRUE(array.IsEmpty());
    EXPECT_EQ(array.begin(), array.end());
}

TEST(DynamicArray, EmptyArray_NeverCallsAllocator) {
    CheckedAllocator allocator;
    {
        DynamicArray<std::string> array(allocator);
        DynamicArray<std::string> moved(core::Move(array));
        array.Clear();
        EXPECT_TRUE(array.Reserve(0));
        EXPECT_TRUE(array.Resize(0));
        EXPECT_TRUE(array.ShrinkToFit());
        EXPECT_TRUE(array.CopyFrom(moved));
    }
    EXPECT_EQ(allocator.allocations, 0u);
}

TEST(DynamicArray, MoveConstructor_TakesBlockAndAllocator) {
    CheckedAllocator allocator;
    DynamicArray<Counted> source(allocator);
    ASSERT_TRUE(source.EmplaceBack(1));
    ASSERT_TRUE(source.EmplaceBack(2));
    const Counted* data = source.Data();
    Counted::ResetCounts();

    DynamicArray<Counted> target(core::Move(source));
    EXPECT_EQ(Counted::moved, 0u);
    EXPECT_EQ(target.Data(), data);
    EXPECT_EQ(target.Size(), 2u);
    EXPECT_EQ(target[1].Value(), 2);
    EXPECT_EQ(&target.Allocator(), &allocator);

    EXPECT_TRUE(source.IsEmpty());
    EXPECT_EQ(source.Capacity(), 0u);
    EXPECT_EQ(source.Data(), nullptr);
    ASSERT_TRUE(source.EmplaceBack(3)); // Still usable
    EXPECT_EQ(source.First().Value(), 3);
}

TEST(DynamicArray, MoveAssignment_ReleasesOldBlock) {
    CheckedAllocator first, second;
    Counted::ResetCounts();
    {
        DynamicArray<Counted> target(first);
        DynamicArray<Counted> source(second);
        ASSERT_TRUE(target.Resize(5));
        ASSERT_TRUE(source.EmplaceBack(7));

        target = core::Move(source);
        EXPECT_EQ(first.LiveBlocks(), 0u);
        EXPECT_EQ(Counted::Live(), 1u);
        ASSERT_EQ(target.Size(), 1u);
        EXPECT_EQ(target[0].Value(), 7);
        EXPECT_EQ(&target.Allocator(), &second);
        EXPECT_TRUE(source.IsEmpty());

        auto& alias = target;
        target = core::Move(alias);
        ASSERT_EQ(target.Size(), 1u);
        EXPECT_EQ(target[0].Value(), 7);
    }
    EXPECT_EQ(Counted::Live(), 0u);
}

TEST(DynamicArray, MoveAssignment_AcceptsArrayInsideOwnElement) {
    struct Node {
        int value = 0;
        DynamicArray<Node> children;
    };
    DynamicArray<Node> nodes;
    ASSERT_TRUE(nodes.Resize(1));
    ASSERT_TRUE(nodes[0].children.Resize(3));
    nodes[0].children[2].value = 5;
    nodes = core::Move(nodes[0].children);
    ASSERT_EQ(nodes.Size(), 3u);
    EXPECT_EQ(nodes[2].value, 5);
}

TEST(DynamicArray, CopyFrom_CopiesIntoOwnAllocator) {
    CheckedAllocator first, second;
    Counted::ResetCounts();
    {
        DynamicArray<Counted> source(first);
        for (int i = 0; i < 20; ++i) ASSERT_TRUE(source.EmplaceBack(i));
        DynamicArray<Counted> target(second);
        ASSERT_TRUE(target.EmplaceBack(99));

        ASSERT_TRUE(target.CopyFrom(source)); // Needs a larger block
        EXPECT_EQ(target.Capacity(), 20u);
        EXPECT_EQ(&target.Allocator(), &second);
        EXPECT_NE(target.Data(), source.Data());
        ASSERT_EQ(target.Size(), 20u);
        for (int i = 0; i < 20; ++i) EXPECT_EQ(target[i].Value(), i);
        EXPECT_EQ(source.Size(), 20u);
        EXPECT_EQ(source[19].Value(), 19);

        ASSERT_TRUE(source.Resize(3));
        second.failing = true;
        ASSERT_TRUE(target.CopyFrom(source)); // Fits into the existing block
        EXPECT_EQ(target.Size(), 3u);
        EXPECT_EQ(target.Capacity(), 20u);
        EXPECT_TRUE(target.CopyFrom(target));
        ASSERT_EQ(target.Size(), 3u);
        EXPECT_EQ(target[2].Value(), 2);
        EXPECT_EQ(Counted::Live(), 6u);
    }
    EXPECT_EQ(Counted::Live(), 0u);
}

// =============================================================================
// Capacity
// =============================================================================

TEST(DynamicArray, Growth_FollowsDocumentedCapacities) {
    CheckedAllocator allocator;
    DynamicArray<core::u32> array(allocator);
    std::vector<core::usize> capacities;
    for (core::u32 i = 0; i < 100; ++i) {
        ASSERT_TRUE(array.PushBack(i));
        if (capacities.empty() || capacities.back() != array.Capacity()) {
            capacities.push_back(array.Capacity());
            EXPECT_EQ(allocator.lastSize, array.Capacity() * sizeof(core::u32));
        }
    }
    EXPECT_EQ(capacities, (std::vector<core::usize>{8, 12, 18, 27, 40, 60, 90, 135}));
    EXPECT_EQ(allocator.allocations, 8u);
    for (core::u32 i = 0; i < 100; ++i) EXPECT_EQ(array[i], i);
}

TEST(DynamicArray, Growth_MovesAtMostThreeTimesPerElement) {
    constexpr core::u32 kCount = 100'000;
    Counted::ResetCounts();
    DynamicArray<Counted> array;
    for (core::u32 i = 0; i < kCount; ++i) ASSERT_TRUE(array.EmplaceBack(1));
    // The old blocks form a geometric series with the ratio 1/1.5.
    EXPECT_GT(Counted::moved, kCount);
    EXPECT_LE(Counted::moved, 3 * kCount);
    EXPECT_EQ(Counted::copied, 0u);
    EXPECT_EQ(Counted::constructed, kCount);
}

TEST(DynamicArray, Reserve_IsExactAndPreventsReallocation) {
    CheckedAllocator allocator;
    DynamicArray<int> array(allocator);
    ASSERT_TRUE(array.Reserve(100));
    EXPECT_EQ(array.Capacity(), 100u);
    EXPECT_EQ(array.Size(), 0u);
    const int* data = array.Data();
    for (int i = 0; i < 100; ++i) ASSERT_TRUE(array.PushBack(i));
    ASSERT_TRUE(array.Reserve(50)); // Never shrinks
    EXPECT_EQ(array.Capacity(), 100u);
    EXPECT_EQ(array.Data(), data);
    EXPECT_EQ(allocator.allocations, 1u);
}

TEST(DynamicArray, Resize_ValueInitializesAndDestroys) {
    CheckedAllocator allocator;
    DynamicArray<void*> pointers(allocator);
    int target = 0;
    ASSERT_TRUE(pointers.Resize(4));
    for (auto& pointer : pointers) {
        EXPECT_EQ(pointer, nullptr);
        pointer = &target;
    }
    ASSERT_TRUE(pointers.Resize(2));
    ASSERT_TRUE(pointers.Resize(4)); // Reused slots must not show old values
    EXPECT_EQ(pointers[1], &target);
    EXPECT_EQ(pointers[2], nullptr);
    EXPECT_EQ(pointers[3], nullptr);
    EXPECT_EQ(pointers.Capacity(), 4u);

    Counted::ResetCounts();
    DynamicArray<Counted> objects;
    ASSERT_TRUE(objects.Resize(10));
    EXPECT_EQ(Counted::constructed, 10u);
    ASSERT_TRUE(objects.Resize(3));
    EXPECT_EQ(Counted::destroyed, 7u);
    EXPECT_EQ(objects.Size(), 3u);
}

TEST(DynamicArray, ShrinkToFit_ReturnsUnusedMemory) {
    CheckedAllocator allocator;
    DynamicArray<std::string> array(allocator);
    ASSERT_TRUE(array.Reserve(50));
    ASSERT_TRUE(array.PushBack("a"));
    ASSERT_TRUE(array.PushBack("b"));
    ASSERT_TRUE(array.ShrinkToFit());
    EXPECT_EQ(array.Capacity(), 2u);
    EXPECT_EQ(array[1], "b");
    const auto allocations = allocator.allocations;
    ASSERT_TRUE(array.ShrinkToFit());
    EXPECT_EQ(allocator.allocations, allocations);

    array.Clear();
    EXPECT_EQ(array.Capacity(), 2u);
    ASSERT_TRUE(array.ShrinkToFit());
    EXPECT_EQ(array.Capacity(), 0u);
    EXPECT_EQ(array.Data(), nullptr);
    EXPECT_EQ(allocator.LiveBlocks(), 0u);
}

// =============================================================================
// Elements
// =============================================================================

TEST(DynamicArray, RemoveSwap_MovesLastElementIntoGap) {
    Counted::ResetCounts();
    DynamicArray<Counted> array;
    for (int i = 0; i < 4; ++i) ASSERT_TRUE(array.EmplaceBack(i));
    array.RemoveSwap(1);
    ASSERT_EQ(array.Size(), 3u);
    EXPECT_EQ(array[0].Value(), 0);
    EXPECT_EQ(array[1].Value(), 3);
    EXPECT_EQ(array[2].Value(), 2);
    array.RemoveSwap(2); // The last element leaves no gap
    ASSERT_EQ(array.Size(), 2u);
    EXPECT_EQ(array.Last().Value(), 3);
    EXPECT_EQ(Counted::moved, 1u);
    EXPECT_EQ(Counted::Live(), 2u);
}

TEST(DynamicArray, PushBack_AcceptsOwnElementWhileGrowing) {
    DynamicArray<std::string> array;
    const std::string text(100, 'x'); // Too long for the inline buffer
    ASSERT_TRUE(array.PushBack(text));
    while (array.Size() < array.Capacity()) ASSERT_TRUE(array.PushBack("filler"));
    ASSERT_TRUE(array.PushBack(array[0]));
    EXPECT_EQ(array.First(), text);
    EXPECT_EQ(array.Last(), text);

    while (array.Size() < array.Capacity()) ASSERT_TRUE(array.PushBack("filler"));
    ASSERT_TRUE(array.PushBack(core::Move(array[0])));
    EXPECT_EQ(array.Last(), text);
}

TEST(DynamicArray, EmplaceBack_ForwardsArguments) {
    DynamicArray<std::pair<std::string, std::unique_ptr<int>>> array;
    std::string name = "name";
    auto* element = array.EmplaceBack(name, std::make_unique<int>(5));
    ASSERT_NE(element, nullptr);
    EXPECT_EQ(element, &array.Last());
    EXPECT_EQ(name, "name"); // An lvalue is copied
    EXPECT_EQ(element->first, "name");
    EXPECT_EQ(*element->second, 5);
}

TEST(DynamicArray, TriviallyRelocatable_MovesAsBytes) {
    Relocatable::moved = Relocatable::destroyed = 0;
    {
        DynamicArray<Relocatable> array;
        for (int i = 0; i < 50; ++i) ASSERT_TRUE(array.EmplaceBack(i));
        array.RemoveSwap(0);
        EXPECT_EQ(Relocatable::moved, 0u);
        EXPECT_EQ(Relocatable::destroyed, 1u);
        EXPECT_EQ(array[0].value, 49);
        for (int i = 1; i < 49; ++i) EXPECT_EQ(array[i].value, i);
    }
    EXPECT_EQ(Relocatable::destroyed, 50u);
}

TEST(DynamicArray, OverAlignedElements_StayAligned) {
    struct alignas(64) Line {
        core::u8 bytes[64];
    };
    CheckedAllocator allocator;
    DynamicArray<Line> array(allocator);
    for (int i = 0; i < 30; ++i) {
        ASSERT_TRUE(array.EmplaceBack());
        EXPECT_TRUE(core::IsAlignedPtr(array.Data(), 64));
    }
}

TEST(DynamicArray, Access_ReadsAndWritesEveryElement) {
    DynamicArray<int> array;
    for (int i = 1; i <= 5; ++i) ASSERT_TRUE(array.PushBack(i));
    for (int& value : array) value *= 10;
    array.First() += 1;
    array.Last() += 2;

    const DynamicArray<int>& view = array;
    EXPECT_EQ(std::vector<int>(view.begin(), view.end()), (std::vector<int>{11, 20, 30, 40, 52}));
    EXPECT_EQ(view.First(), 11);
    EXPECT_EQ(view.Last(), 52);
    EXPECT_EQ(view.Data() + 2, &view[2]);
}

// =============================================================================
// Allocation failure
// =============================================================================

TEST(DynamicArray, AllocationFailure_LeavesArrayUnchanged) {
    CheckedAllocator allocator;
    Counted::ResetCounts();
    {
        DynamicArray<Counted> array(allocator);
        for (int i = 0; i < 8; ++i) ASSERT_TRUE(array.EmplaceBack(i));
        ASSERT_EQ(array.Size(), array.Capacity());
        const Counted* data = array.Data();
        DynamicArray<Counted> larger;
        ASSERT_TRUE(larger.Resize(9));
        Counted value(42);
        Counted::ResetCounts();

        allocator.failing = true;
        EXPECT_FALSE(array.PushBack(value));
        EXPECT_FALSE(array.PushBack(core::Move(value)));
        EXPECT_EQ(array.EmplaceBack(1), nullptr);
        EXPECT_FALSE(array.Reserve(9));
        EXPECT_FALSE(array.Resize(9));
        EXPECT_FALSE(array.CopyFrom(larger));
        EXPECT_EQ(allocator.failedRequests, 6u);

        EXPECT_EQ(Counted::constructed + Counted::copied + Counted::moved + Counted::destroyed, 0u);
        EXPECT_EQ(value.Value(), 42);
        EXPECT_EQ(array.Data(), data);
        EXPECT_EQ(array.Capacity(), 8u);
        ASSERT_EQ(array.Size(), 8u);
        for (int i = 0; i < 8; ++i) EXPECT_EQ(array[i].Value(), i);

        array.PopBack();
        EXPECT_FALSE(array.ShrinkToFit());
        EXPECT_EQ(array.Data(), data);
        EXPECT_EQ(array.Size(), 7u);
        EXPECT_TRUE(array.EmplaceBack(8)); // Fits without the allocator
        allocator.failing = false;
        EXPECT_TRUE(array.EmplaceBack(9));
    }
}

TEST(DynamicArray, ImpossibleSize_FailsWithoutCallingAllocator) {
    CheckedAllocator allocator;
    DynamicArray<core::u64> array(allocator);
    ASSERT_TRUE(array.PushBack(1));
    const auto allocations = allocator.allocations;
    EXPECT_FALSE(array.Reserve(core::UsizeMax() / 4)); // The size in bytes overflows
    EXPECT_FALSE(array.Resize(core::UsizeMax()));
    EXPECT_EQ(allocator.allocations, allocations);
    EXPECT_EQ(array.Size(), 1u);
    EXPECT_EQ(array[0], 1u);
}

// =============================================================================
// Random operations against std::vector
// =============================================================================

template <typename T>
T MakeValue(core::u32 value);
template <>
core::u32 MakeValue(core::u32 value) { return value; }
template <>
std::string MakeValue(core::u32 value) { return std::string(value % 40, static_cast<char>('a' + value % 26)); }
template <>
std::unique_ptr<core::u32> MakeValue(core::u32 value) { return std::make_unique<core::u32>(value); }

template <typename T>
bool SameValue(const T& a, const T& b) { return a == b; }
bool SameValue(const std::unique_ptr<core::u32>& a, const std::unique_ptr<core::u32>& b) {
    return a && b ? *a == *b : !a && !b;
}

template <typename T>
class DynamicArrayRandom : public testing::Test {};
// A plain value, a type with its own memory, and a move-only type.
using RandomTypes = testing::Types<core::u32, std::string, std::unique_ptr<core::u32>>;
TYPED_TEST_SUITE(DynamicArrayRandom, RandomTypes);

TYPED_TEST(DynamicArrayRandom, MatchesStdVector) {
    for (core::u32 seed = 0; seed < 20; ++seed) {
        std::mt19937 rng(seed);
        CheckedAllocator allocator;
        DynamicArray<TypeParam> array(allocator);
        std::vector<TypeParam> expected;
        for (int i = 0; i < 2000; ++i) {
            const core::u32 value = static_cast<core::u32>(rng());
            switch (rng() % 16) {
                case 0:
                    if (expected.empty()) break;
                    array.PopBack();
                    expected.pop_back();
                    break;
                case 1: case 2: {
                    if (expected.empty()) break;
                    const size_t index = value % expected.size();
                    array.RemoveSwap(index);
                    if (index + 1 != expected.size()) expected[index] = std::move(expected.back());
                    expected.pop_back();
                    break;
                }
                case 3: {
                    const size_t size = value % (expected.size() + 10);
                    ASSERT_TRUE(array.Resize(size));
                    expected.resize(size);
                    break;
                }
                case 4:
                    ASSERT_TRUE(array.Reserve(value % 200));
                    EXPECT_GE(array.Capacity(), value % 200);
                    break;
                case 5:
                    ASSERT_TRUE(array.ShrinkToFit());
                    EXPECT_EQ(array.Capacity(), expected.size());
                    break;
                case 6:
                    if (value % 20) break;
                    array.Clear();
                    expected.clear();
                    break;
                case 7: {
                    DynamicArray<TypeParam> moved(core::Move(array));
                    array = core::Move(moved);
                    break;
                }
                case 8: case 9:
                    ASSERT_TRUE(array.EmplaceBack(MakeValue<TypeParam>(value)));
                    expected.emplace_back(MakeValue<TypeParam>(value));
                    break;
                default:
                    ASSERT_TRUE(array.PushBack(MakeValue<TypeParam>(value)));
                    expected.push_back(MakeValue<TypeParam>(value));
            }
            ASSERT_EQ(array.Size(), expected.size());
            ASSERT_LE(allocator.LiveBlocks(), 1u);
            for (size_t j = 0; j < expected.size(); ++j) {
                ASSERT_TRUE(SameValue(array[j], expected[j])) << "seed " << seed << " step " << i << " index " << j;
            }
        }
    }
}

// =============================================================================
// Wrong use
// =============================================================================

#if CORE_ASSERT_ENABLED && GTEST_HAS_DEATH_TEST
TEST(DynamicArrayDeathTest, InvalidAccess_Asserts) {
    DynamicArray<int> array;
    ASSERT_TRUE(array.Reserve(4));
    EXPECT_DEATH(array.First(), "");
    EXPECT_DEATH(array.Last(), "");
    EXPECT_DEATH(array.PopBack(), "");
    ASSERT_TRUE(array.PushBack(1));
    EXPECT_DEATH(array[1], "");
    const auto& view = array;
    EXPECT_DEATH(view[1], "");
    EXPECT_DEATH(array.RemoveSwap(1), "");
}
#endif

} // namespace
