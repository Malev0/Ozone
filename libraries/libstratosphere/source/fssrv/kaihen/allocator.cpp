// SPDX-License-Identifier: GPL-2.0-only
#include "allocator.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

namespace LayeredFs {

// Each block starts with its size, for reallocate.
constexpr std::size_t HeaderSize = alignof(std::max_align_t);

void* allocate(std::size_t size) {
    if (size > SIZE_MAX - HeaderSize) return nullptr;
    void* block = ::operator new(HeaderSize + size, std::nothrow);
    if (!block) return nullptr;
    std::memcpy(block, &size, sizeof(size));
    return static_cast<char*>(block) + HeaderSize;
}

void* reallocate(void* pointer, std::size_t size) {
    void* grown = allocate(size);
    if (!grown || !pointer) return grown;
    std::size_t old_size;
    std::memcpy(&old_size, static_cast<char*>(pointer) - HeaderSize,
                sizeof(old_size));
    std::memcpy(grown, pointer, old_size < size ? old_size : size);
    release(pointer);
    return grown;
}

void* allocateZeroed(std::size_t count, std::size_t size) {
    if (size && count > SIZE_MAX / size) return nullptr;
    void* pointer = allocate(count * size);
    if (pointer) std::memset(pointer, 0, count * size);
    return pointer;
}

void release(void* pointer) {
    // FS's operator delete takes no null pointer.
    if (pointer)
        ::operator delete(static_cast<char*>(pointer) - HeaderSize);
}

} // namespace LayeredFs
