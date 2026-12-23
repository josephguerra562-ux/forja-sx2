#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
typedef uint8_t u8; typedef uint32_t u32; typedef int32_t s32; typedef uint64_t u64; typedef uintptr_t uptr; typedef intptr_t sptr; typedef unsigned int uint;
#define __fi inline __attribute__((always_inline))
#define pxAssert(c) do { if (!(c)) { std::printf("pxAssert %s, linea %d\n", #c, __LINE__); std::exit(1); } } while (0)
static constexpr bool IsDevBuild = false;
#define __inline inline
