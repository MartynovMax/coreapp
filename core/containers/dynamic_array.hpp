#pragma once

// =============================================================================
// dynamic_array.hpp
// Growable array that keeps its elements in one contiguous block of memory.
//
// Ownership:
//   - The array owns its elements and its memory block
//   - The allocator is not owned and must outlive the array. It must accept
//     deallocations in any order, because growth allocates the new block before
//     it frees the old one. With a LIFO allocator, call Reserve() once instead
//   - Moving an array is O(1). The block and the allocator move together, and
//     the source stays empty and usable
//   - Copying is explicit, see CopyFrom()
//
// Allocation:
//   - An empty array allocates nothing
//   - Reserve(), Resize(), and CopyFrom() allocate exactly what they need. Do not
//     call them for every appended element, because each call may copy the array
//   - PushBack() and EmplaceBack() multiply a full capacity by 1.5, starting at
//     kMinGrowCapacity. Appending n elements costs O(n) in total
//   - Removing elements keeps the capacity. ShrinkToFit() releases it
//
// Failure:
//   - Operations that allocate report failure to the caller and leave the array
//     and its elements unchanged
//   - Invalid indices and access to a missing element are checked with ASSERT
//
// Pointer validity:
//   - Growth, ShrinkToFit(), and CopyFrom() invalidate every pointer to an element
//   - PopBack(), RemoveSwap(), Resize(), and Clear() invalidate pointers to the
//     removed elements. RemoveSwap() also invalidates pointers to the last one
//   - Moving the array keeps pointers to elements valid
//
// Element types:
//   - Move-only types are supported. Constructors must not throw
//   - is_trivially_relocatable types move to a new block with one byte copy
//
// Thread-safety: NOT thread-safe
// =============================================================================

#include "../base/core_assert.hpp"
#include "../base/core_types.hpp"
#include "../base/utility.hpp"
#include "../memory/core_allocator.hpp"
#include "../memory/object_ops.hpp"

namespace core {

template <typename T>
class DynamicArray final {
public:
    static constexpr usize kMinGrowCapacity = 8;

    DynamicArray() noexcept : DynamicArray(GetDefaultAllocator()) {}
    explicit DynamicArray(IAllocator& allocator) noexcept : _allocator(&allocator) {}

    ~DynamicArray() noexcept {
        Release();
    }

    DynamicArray(const DynamicArray&) = delete;
    DynamicArray& operator=(const DynamicArray&) = delete;

    DynamicArray(DynamicArray&& other) noexcept : _allocator(other._allocator) {
        TakeBlock(other);
    }

    DynamicArray& operator=(DynamicArray&& other) noexcept {
        if (this != &other) {
            // other may be stored inside an element that Release() destroys.
            DynamicArray taken(Move(other));
            Release();
            _allocator = taken._allocator;
            TakeBlock(taken);
        }
        return *this;
    }

    // ------------------------------------------------------------------------
    // Capacity
    // ------------------------------------------------------------------------

    // Makes room for at least capacity elements in total.
    CORE_NODISCARD bool Reserve(usize capacity) noexcept {
        return capacity <= _capacity || Reallocate(capacity);
    }

    // Removes elements from the end, or appends value-initialized ones.
    CORE_NODISCARD bool Resize(usize size) noexcept {
        if (size > _size) {
            if (!Reserve(size)) {
                return false;
            }
            ConstructArray(_data + _size, size - _size);
        } else {
            DestroyArray(_data + size, _size - size);
        }
        _size = size;
        return true;
    }

    // Returns unused capacity to the allocator.
    CORE_NODISCARD bool ShrinkToFit() noexcept {
        if (_size == 0) {
            Release();
            return true;
        }
        return _size == _capacity || Reallocate(_size);
    }

    // Replaces the content with a copy of other. Keeps the allocator.
    // other must not be stored inside an element of this array.
    CORE_NODISCARD bool CopyFrom(const DynamicArray& other) noexcept {
        if (this == &other) {
            return true;
        }
        if (other._size > _capacity) {
            T* data = AllocateArray<T>(*_allocator, other._size);
            if (data == nullptr) {
                return false;
            }
            Release();
            _data = data;
            _capacity = other._size;
        } else {
            Clear();
        }
        CopyArray(_data, other._data, other._size);
        _size = other._size;
        return true;
    }

    // ------------------------------------------------------------------------
    // Elements
    // ------------------------------------------------------------------------

    // The value may be an element of this array.
    CORE_NODISCARD bool PushBack(const T& value) noexcept {
        return EmplaceBack(value) != nullptr;
    }

    // On failure the value is not moved from.
    CORE_NODISCARD bool PushBack(T&& value) noexcept {
        return EmplaceBack(Move(value)) != nullptr;
    }

    // Returns the new element, or nullptr when the allocation fails.
    template <typename... Args>
    CORE_NODISCARD T* EmplaceBack(Args&&... args) noexcept {
        if (CORE_UNLIKELY(_size == _capacity)) {
            return GrowAndEmplaceBack(Forward<Args>(args)...);
        }
        T* element = ConstructObject(_data + _size, Forward<Args>(args)...);
        ++_size;
        return element;
    }

    void PopBack() noexcept {
        ASSERT(_size > 0);
        --_size;
        DestroyObject(_data + _size);
    }

    // Removes one element in O(1). The last element takes its place.
    void RemoveSwap(usize index) noexcept {
        ASSERT(index < _size);
        --_size;
        DestroyObject(_data + index);
        if (index != _size) {
            RelocateArray(_data + index, _data + _size, 1);
        }
    }

    // Removes all elements. Keeps the capacity.
    void Clear() noexcept {
        DestroyArray(_data, _size);
        _size = 0;
    }

    // ------------------------------------------------------------------------
    // Access
    // ------------------------------------------------------------------------

    T& operator[](usize index) noexcept {
        ASSERT(index < _size);
        return _data[index];
    }
    const T& operator[](usize index) const noexcept {
        ASSERT(index < _size);
        return _data[index];
    }

    T& First() noexcept { return (*this)[0]; }
    const T& First() const noexcept { return (*this)[0]; }
    T& Last() noexcept { return (*this)[_size - 1]; }
    const T& Last() const noexcept { return (*this)[_size - 1]; }

    // nullptr when nothing is allocated.
    T* Data() noexcept { return _data; }
    const T* Data() const noexcept { return _data; }

    usize Size() const noexcept { return _size; }
    usize Capacity() const noexcept { return _capacity; }
    bool IsEmpty() const noexcept { return _size == 0; }
    IAllocator& Allocator() const noexcept { return *_allocator; }

    T* begin() noexcept { return _data; }
    T* end() noexcept { return _data + _size; }
    const T* begin() const noexcept { return _data; }
    const T* end() const noexcept { return _data + _size; }

private:
    usize NextCapacity() const noexcept {
        if (_capacity < kMinGrowCapacity) {
            return kMinGrowCapacity;
        }
        // Cannot wrap, because no block fills two thirds of the address space.
        return _capacity + _capacity / 2;
    }

    // capacity must be at least _size.
    bool Reallocate(usize capacity) noexcept {
        T* data = AllocateArray<T>(*_allocator, capacity);
        if (data == nullptr) {
            return false;
        }
        ReplaceBlock(data, capacity);
        return true;
    }

    template <typename... Args>
    CORE_NO_INLINE T* GrowAndEmplaceBack(Args&&... args) noexcept {
        const usize capacity = NextCapacity();
        T* data = AllocateArray<T>(*_allocator, capacity);
        if (data == nullptr) {
            return nullptr;
        }
        // Arguments may refer to an element, so construct before moving the old ones.
        T* element = ConstructObject(data + _size, Forward<Args>(args)...);
        ReplaceBlock(data, capacity);
        ++_size;
        return element;
    }

    void ReplaceBlock(T* data, usize capacity) noexcept {
        RelocateArray(data, _data, _size);
        DeallocateArray(*_allocator, _data, _capacity);
        _data = data;
        _capacity = capacity;
    }

    void Release() noexcept {
        Clear();
        DeallocateArray(*_allocator, _data, _capacity);
        _data = nullptr;
        _capacity = 0;
    }

    void TakeBlock(DynamicArray& other) noexcept {
        _data = other._data;
        _size = other._size;
        _capacity = other._capacity;
        other._data = nullptr;
        other._size = 0;
        other._capacity = 0;
    }

    T* _data = nullptr;
    usize _size = 0;
    usize _capacity = 0;
    IAllocator* _allocator;
};

} // namespace core
