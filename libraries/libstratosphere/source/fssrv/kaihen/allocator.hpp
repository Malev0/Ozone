// SPDX-License-Identifier: GPL-2.0-only
// FS has no malloc: kaiHEN's code allocates from FS's own heap here.
#pragma once

#include <cstddef>

namespace LayeredFs {

void* allocate(std::size_t size);
void* allocateZeroed(std::size_t count, std::size_t size);
void* reallocate(void* pointer, std::size_t size);
void release(void* pointer);

} // namespace LayeredFs
