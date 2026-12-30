// SPDX-License-Identifier: GPL-3.0+
// Forja SX2 (588 in the app, AI-assisted): the copy of a run's pieces to Vulkan's buffers (GSDeviceVK::ForjaUploadFunde), for whoever makes it: the
// thread that draws or the GS recorder (GS/ForjaGsCopias.h). Only GSDeviceVK.cpp includes this file.
#pragma once

#include "GS/Renderers/Common/GSDevice.h"

#include <cstring>
#include <emmintrin.h>
#include <smmintrin.h>

namespace ForjaVkCopias
{
	// ForjaFunde::Piece and its levels, as they travel.
	struct Piece
	{
		u32 index, nindex;
		u16 a, b, nvertex; // b: kNoSecond
		u8 level[2];
	};
	static_assert(sizeof(Piece) == 16);
	static constexpr u16 kNoSecond = 0xffff; // (no piece begins there: it has three vertices at least)
	static __fi Piece Pack(const GSHWDrawConfig::Funde& funde, u32 k)
	{
		const ForjaFunde::Piece& p = funde.pieces[k];
		const u32 level = funde.levels ? funde.levels[k] : 0;
		return {p.index, p.nindex, static_cast<u16>(p.a), static_cast<u16>(p.b), static_cast<u16>(p.nvertex), {static_cast<u8>(level), static_cast<u8>(level >> 16)}};
	}

	// A draw's as they are (ForjaDrawKept).
	static void CopyWhole(void* vertices, void* indices, const GSVertex* RESTRICT verts, const u16* RESTRICT from, u32 nverts, u32 nindices)
	{
		const __m128i* RESTRICT v = reinterpret_cast<const __m128i*>(verts);
		__m128i* RESTRICT out = static_cast<__m128i*>(vertices);
		for (u32 i = 0; i < 512; i += 64)
			__builtin_prefetch(reinterpret_cast<const u8*>(from) + i);
		for (u32 i = 0; i < nverts; i++, v += 2, out += 2)
		{
			__builtin_prefetch(reinterpret_cast<const u8*>(v) + 512);
			_mm_stream_si128(out, _mm_loadu_si128(v));
			_mm_stream_si128(out + 1, _mm_loadu_si128(v + 1));
		}
		std::memcpy(indices, from, nindices * sizeof(u16));
	}

	// The pieces' vertices and indices, once and straight from where the packet has them. ahead: they come from the other cores' cache, and they're
	// asked for before they are needed (each piece's lines follow the ones of the piece before).
	template <bool ahead, typename Get>
	static void Copy(void* vertices, void* indices, const GSVertex* RESTRICT verts, const u16* RESTRICT from, u32 npieces, Get&& get)
	{
		static_assert(GSHWDrawConfig::Funde::VertexSize == 48 && sizeof(GSVertex) == 32 && offsetof(GSVertex, XYZ) == 16 && offsetof(GSVertex, UV) == 24);
		constexpr u32 AHEAD = 512;
		__m128i* RESTRICT vout = static_cast<__m128i*>(vertices);
		__m128i* RESTRICT iout = static_cast<__m128i*>(indices); // 8 at a time, each 16 bytes of the buffer written once
		alignas(16) u16 pending[8 + 8];
		u32 npending = 0;
		u32 base = 0;
		for (u32 k = 0; k < npieces; k++)
		{
			const Piece p = get(k);
			const __m128i* RESTRICT a = reinterpret_cast<const __m128i*>(verts + p.a);
			const u16* RESTRICT in = from + p.index;
			if constexpr (ahead)
			{
				for (u32 i = 0; i < AHEAD; i += 64)
					__builtin_prefetch(reinterpret_cast<const u8*>(in) + i);
			}
			const __m128i level = _mm_set1_epi32(p.level[0] | (p.level[1] << 16)); // in the UV's place
			if (p.b != kNoSecond) [[likely]]
			{
				const __m128i* RESTRICT b = reinterpret_cast<const __m128i*>(verts + p.b);
				for (u32 i = 0; i < p.nvertex; i++, a += 2, b += 2, vout += 3)
				{
					if constexpr (ahead)
					{
						__builtin_prefetch(reinterpret_cast<const u8*>(a) + AHEAD);
						__builtin_prefetch(reinterpret_cast<const u8*>(b) + AHEAD);
					}
					_mm_stream_si128(vout, _mm_loadu_si128(a));
					_mm_stream_si128(vout + 1, _mm_blend_epi16(_mm_loadu_si128(a + 1), level, 0x30));
					_mm_stream_si128(vout + 2, _mm_loadu_si128(b));
				}
			}
			else
			{
				for (u32 i = 0; i < p.nvertex; i++, a += 2, vout += 3)
				{
					if constexpr (ahead)
						__builtin_prefetch(reinterpret_cast<const u8*>(a) + AHEAD);
					_mm_stream_si128(vout, _mm_loadu_si128(a));
					_mm_stream_si128(vout + 1, _mm_blend_epi16(_mm_loadu_si128(a + 1), level, 0x30));
					_mm_stream_si128(vout + 2, _mm_setzero_si128());
				}
			}
			const __m128i add = _mm_set1_epi16(static_cast<s16>(base - p.a));
			u32 i = 0;
			if (npending != 0 && p.nindex >= 8)
			{
				// Fill the pending 16 bytes, then go on by whole ones.
				const u32 need = 8 - npending;
				_mm_storeu_si128(reinterpret_cast<__m128i*>(pending + npending), _mm_add_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in)), add));
				_mm_stream_si128(iout++, _mm_load_si128(reinterpret_cast<const __m128i*>(pending)));
				npending = 0;
				i = need;
			}
			if (npending == 0)
			{
				for (; i + 8 <= p.nindex; i += 8)
					_mm_stream_si128(iout++, _mm_add_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i)), add));
			}
			for (; i < p.nindex; i++)
			{
				pending[npending++] = static_cast<u16>(in[i] + base - p.a);
				if (npending == 8)
				{
					_mm_stream_si128(iout++, _mm_load_si128(reinterpret_cast<const __m128i*>(pending)));
					npending = 0;
				}
			}
			base += p.nvertex;
		}
		if (npending != 0)
			std::memcpy(iout, pending, npending * sizeof(u16));
	}
} // namespace ForjaVkCopias
