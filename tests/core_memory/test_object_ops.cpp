// <new> comes after the Core header to check that they can be used together.
#include "core/memory/object_ops.hpp"
#include <new>
#include <gtest/gtest.h>
#include <memory>
#include <string>

namespace {

template <typename T, core::usize N>
struct Storage {
    T* Ptr() { return reinterpret_cast<T*>(bytes); }
    alignas(T) core::u8 bytes[sizeof(T) * N];
};

} // namespace

TEST(ObjectOps, ConstructObject_ForwardsArguments) {
    Storage<std::pair<std::string, std::unique_ptr<int>>, 1> storage;
    std::string name = "name";
    auto* object = core::ConstructObject(storage.Ptr(), name, std::make_unique<int>(4));
    EXPECT_EQ(static_cast<void*>(object), storage.bytes);
    EXPECT_EQ(object->first, "name");
    EXPECT_EQ(name, "name");
    EXPECT_EQ(*object->second, 4);
    core::DestroyObject(object);
}

TEST(ObjectOps, ConstructObject_WithoutArgumentsIsZero) {
    Storage<int, 1> storage;
    storage.bytes[0] = 0xff;
    EXPECT_EQ(*core::ConstructObject(storage.Ptr()), 0);
}

TEST(ObjectOps, StandardPlacementNew_StillWorks) {
    Storage<int, 1> storage;
    int* value = new (static_cast<void*>(storage.bytes)) int(6);
    EXPECT_EQ(*value, 6);
}

TEST(ObjectOps, ConstructArray_ValueInitializes) {
    Storage<int, 4> storage;
    for (auto& byte : storage.bytes) byte = 0xff;
    core::ConstructArray(storage.Ptr(), 3);
    EXPECT_EQ(storage.Ptr()[0], 0);
    EXPECT_EQ(storage.Ptr()[2], 0);
    EXPECT_EQ(storage.Ptr()[3], -1); // Outside the range
}

TEST(ObjectOps, CopyArray_KeepsSource) {
    Storage<std::string, 2> source, copy;
    core::ConstructObject(source.Ptr(), 50u, 'a');
    core::ConstructObject(source.Ptr() + 1, "b");
    core::CopyArray(copy.Ptr(), source.Ptr(), 2);
    EXPECT_EQ(source.Ptr()[0], std::string(50, 'a'));
    EXPECT_EQ(copy.Ptr()[0], std::string(50, 'a'));
    EXPECT_EQ(copy.Ptr()[1], "b");
    core::DestroyArray(source.Ptr(), 2);
    core::DestroyArray(copy.Ptr(), 2);
}

// A leak or a double free is reported by the sanitizer builds.
TEST(ObjectOps, RelocateArray_EndsSourceLifetime) {
    Storage<std::shared_ptr<int>, 2> source, target;
    const auto value = std::make_shared<int>(1);
    core::ConstructObject(source.Ptr(), value);
    core::ConstructObject(source.Ptr() + 1, value);
    EXPECT_EQ(value.use_count(), 3);
    core::RelocateArray(target.Ptr(), source.Ptr(), 2);
    EXPECT_EQ(value.use_count(), 3);
    EXPECT_EQ(target.Ptr()[1], value);
    core::DestroyArray(target.Ptr(), 2);
    EXPECT_EQ(value.use_count(), 1);

    const int numbers[] = {1, 2, 3};
    int from[] = {1, 2, 3}, to[3] = {};
    core::RelocateArray(to, from, 3);
    for (int i = 0; i < 3; ++i) EXPECT_EQ(to[i], numbers[i]);
}
