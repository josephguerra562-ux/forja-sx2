// Forja SX2, 426 in the app: the EE's additions with the masks from a table (pcsx2/x86/ForjaSumas.h) against the ones with jumps
// (iFPU.cpp, FPU_ADD_SUB), step by step, in the four rounding modes. On the PC, in WSL:
//   clang++-21 -std=c++20 -O2 -mavx -I. tools/sumas/prueba.cpp -o /tmp/sumas && /tmp/sumas
#include <immintrin.h>
#include <cstdio>
#include <cstring>
#include <random>
#include "pcsx2/x86/ForjaSumas.h"

alignas(64) static constexpr ForjaSumas tabla;

static __m128 Bits(u32 v) { return _mm_castsi128_ps(_mm_cvtsi32_si128(static_cast<int>(v))); }
static u32 Bits(__m128 v) { return static_cast<u32>(_mm_cvtsi128_si32(_mm_castps_si128(v))); }

__attribute__((noinline)) static u32 Antes(u32 d, u32 t, bool sub)
{
	const int diff = static_cast<int>((d >> 23) & 0xff) - static_cast<int>((t >> 23) & 0xff);
	if (diff >= 25)
		t &= 0x80000000u;
	else if (diff > 0)
		t &= 0xffffffffu << (diff - 1);
	else if (diff == 0)
		;
	else if (diff <= -25)
		d &= 0x80000000u;
	else
		d &= 0xffffffffu << (-diff - 1);
	return Bits(sub ? _mm_sub_ss(Bits(d), Bits(t)) : _mm_add_ss(Bits(d), Bits(t)));
}

__attribute__((noinline)) static u32 Ahora(u32 d, u32 t, bool sub)
{
	const __m128i exponent = _mm_set1_epi32(0x7f800000);
	__m128i a = _mm_and_si128(_mm_castps_si128(Bits(d)), exponent);
	const __m128i b = _mm_and_si128(_mm_castps_si128(Bits(t)), exponent);
	a = _mm_srli_epi32(_mm_sub_epi32(a, b), 21);
	const u64 at = static_cast<u32>(_mm_cvtsi128_si32(a));
	const __m128 x = _mm_and_ps(Bits(d), _mm_loadu_ps(reinterpret_cast<const float*>(reinterpret_cast<const char*>(tabla.d) + at)));
	const __m128 y = _mm_and_ps(Bits(t), _mm_loadu_ps(reinterpret_cast<const float*>(reinterpret_cast<const char*>(tabla.t) + at)));
	return Bits(sub ? _mm_sub_ss(x, y) : _mm_add_ss(x, y));
}

// 445: with "FPU exacto" (iFPUd.cpp) what goes on is the two operands, added in double precision: they must be the same, not only their sum.
static bool MismosOperandos(u32 d, u32 t)
{
	const int diff = static_cast<int>((d >> 23) & 0xff) - static_cast<int>((t >> 23) & 0xff);
	const u32 d1 = diff >= 0 ? d : diff <= -25 ? (d & 0x80000000u) : (d & (0xffffffffu << (-diff - 1)));
	const u32 t1 = diff <= 0 ? t : diff >= 25 ? (t & 0x80000000u) : (t & (0xffffffffu << (diff - 1)));
	const u32 at = ((d & 0x7f800000u) - (t & 0x7f800000u)) >> 21; // bytes, as the generated code
	return d1 == (d & tabla.d[at / 4]) && t1 == (t & tabla.t[at / 4]);
}

int main()
{
	std::mt19937 azar(426);
	unsigned long long hechas = 0, malas = 0;
	const u32 bordes[] = {0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x00800000, 0x3f800000, 0xbf800000, 0x3f7fffff, 0x3f800001, 0x7f7fffff, 0xff7fffff,
		0x7f800000, 0xff800000, 0x7fc00000, 0x7fffffff, 0xffffffff};
	const auto prueba = [&](u32 d, u32 t) {
		if (!MismosOperandos(d, t) && malas++ < 10)
			std::printf("MAL: los operandos de %08x y %08x\n", d, t);
		for (int sub = 0; sub < 2; sub++)
		{
			const u32 x = Antes(d, t, sub), y = Ahora(d, t, sub);
			hechas++;
			if (x != y && malas++ < 10)
				std::printf("MAL: %08x %c %08x: antes %08x, ahora %08x\n", d, sub ? '-' : '+', t, x, y);
		}
	};
	for (u32 modo = 0; modo < 4; modo++)
	{
		_mm_setcsr(0x9fc0 | (modo << 13)); // as the EE's: denormals are zero, no exceptions
		for (u32 a : bordes)
			for (u32 b : bordes)
				prueba(a, b);
		for (int ed = 0; ed < 256; ed++)
			for (int et = 0; et < 256; et++)
				for (int i = 0; i < 24; i++)
				{
					const u32 a = azar(), b = azar();
					prueba((a & 0x807fffff) | (static_cast<u32>(ed) << 23), (b & 0x807fffff) | (static_cast<u32>(et) << 23));
				}
		for (int i = 0; i < 4000000; i++)
		{
			const u32 a = azar(), b = azar();
			prueba(a, i & 1 ? b : (b & 0x807fffff) | ((a & 0x7f800000) ^ ((b & 15) << 23)));
		}
	}
	std::printf(malas ? "MAL: %llu de %llu\n" : "BIEN: %2$llu sumas y restas iguales\n", malas, hechas);
	return malas != 0;
}
