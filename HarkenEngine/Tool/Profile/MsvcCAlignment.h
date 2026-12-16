#pragma once
// MSVC's C library exposes max_align_t in C++ mode only. The Win64
// allocator guarantees 16-byte alignment to the decoder's C11 arena.
#if defined(_MSC_VER) && !defined(__clang__) && !defined(__cplusplus)
typedef struct __declspec(align(16)) HarkenNativeMaxAlign { double words[2]; } max_align_t;
#endif
