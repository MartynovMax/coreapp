#pragma once

// =============================================================================
// priority_queue.hpp
// Binary heap that always gives access to the element that comes first.
//
// Layout:
//   - The elements form a complete binary tree stored in a DynamicArray
//   - The children of element i are at 2i + 1 and 2i + 2
//   - No child comes before its parent, so the first element is at index 0
//
// Ordering:
//   - Compare(a, b) returns true when a must leave the queue before b.
//     A "less than" comparison therefore returns the smallest element first.
//     This is the opposite of std::priority_queue
//   - Compare must be a strict weak ordering
//   - Equal elements leave in an unspecified order, not in insertion order. The
//     order depends only on the sequence of operations, so it is the same on
//     every platform. Use a key without ties when the order has a meaning
//
// Complexity for n elements:
//   - Top() is O(1). Push() and Pop() are O(log n)
//   - Push() compares at most floor(log2(n + 1)) times, Pop() at most
//     2 * floor(log2(n)) times
//
// Ownership, allocation, and failure follow DynamicArray. Elements also need
// move assignment. Push() and Pop() invalidate references to elements.
// A moved-from queue is usable only if Compare works after it was moved from.
//
// Thread-safety: NOT thread-safe
// =============================================================================

#include "../base/core_assert.hpp"
#include "../base/core_types.hpp"
#include "../base/utility.hpp"
#include "../memory/core_allocator.hpp"
#include "dynamic_array.hpp"

namespace core {

template <typename T, typename Compare>
class PriorityQueue final {
public:
    PriorityQueue() noexcept : PriorityQueue(GetDefaultAllocator()) {}
    explicit PriorityQueue(IAllocator& allocator) noexcept : PriorityQueue(Compare(), allocator) {}
    explicit PriorityQueue(Compare compare, IAllocator& allocator = GetDefaultAllocator()) noexcept
        : _elements(allocator)
        , _compare(Move(compare))
    {}

    // Makes room for at least capacity elements in total.
    CORE_NODISCARD bool Reserve(usize capacity) noexcept {
        return _elements.Reserve(capacity);
    }

    // Returns false when the allocation fails. The queue is then unchanged.
    CORE_NODISCARD bool Push(const T& value) noexcept {
        if (!_elements.PushBack(value)) {
            return false;
        }
        MoveLastUp();
        return true;
    }
    CORE_NODISCARD bool Push(T&& value) noexcept {
        if (!_elements.PushBack(Move(value))) {
            return false;
        }
        MoveLastUp();
        return true;
    }

    // Removes the first element and returns it.
    T Pop() noexcept {
        ASSERT(!IsEmpty());
        T first = Move(_elements.First());
        if (Size() > 1) {
            MoveLastToRoot();
        }
        _elements.PopBack();
        return first;
    }

    // The element that Pop() returns next.
    const T& Top() const noexcept {
        ASSERT(!IsEmpty());
        return _elements.First();
    }

    // Removes all elements. Keeps the capacity.
    void Clear() noexcept { _elements.Clear(); }

    usize Size() const noexcept { return _elements.Size(); }
    usize Capacity() const noexcept { return _elements.Capacity(); }
    bool IsEmpty() const noexcept { return _elements.IsEmpty(); }

private:
    // Both functions move a hole through the tree and fill it once at the end.
    // This takes one move per level instead of the three moves of a swap.

    void MoveLastUp() noexcept {
        usize hole = _elements.Size() - 1;
        if (hole == 0) {
            return;
        }
        T value = Move(_elements[hole]);
        while (hole > 0) {
            const usize parent = (hole - 1) / 2;
            if (!_compare(value, _elements[parent])) {
                break;
            }
            _elements[hole] = Move(_elements[parent]);
            hole = parent;
        }
        _elements[hole] = Move(value);
    }

    // The root is the initial hole. Leaves the last element moved from.
    void MoveLastToRoot() noexcept {
        const usize size = _elements.Size() - 1;
        T& value = _elements[size];
        usize hole = 0;
        // Comparing with size / 2 keeps 2 * hole + 2 from wrapping.
        while (hole < size / 2) {
            usize child = 2 * hole + 1;
            if (child + 1 < size && _compare(_elements[child + 1], _elements[child])) {
                ++child;
            }
            if (!_compare(_elements[child], value)) {
                break;
            }
            _elements[hole] = Move(_elements[child]);
            hole = child;
        }
        _elements[hole] = Move(value);
    }

    DynamicArray<T> _elements;
    Compare _compare;
};

} // namespace core
