/* SPDX-License-Identifier: Apache-2.0
 * Freestanding clang --target=wasm32 uses bulk-memory instructions, no libc.
 */
#pragma once
#include <stddef.h>
#define memset __builtin_memset
#define memcpy __builtin_memcpy
