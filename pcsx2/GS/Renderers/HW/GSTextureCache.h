// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "GS/Renderers/Common/GSRenderer.h"
#include "GS/Renderers/Common/GSFastList.h"
#include "GS/Renderers/HW/OrbisPool.h" // vk-285-125: node free lists for the hash containers and Sources
#include "GS/Renderers/Common/GSDirtyRect.h"

#include <unordered_set>
#include <utility>
#include <limits>

class GSHwHack;

// Only for debugging. Reads back every target to local memory after drawing, effectively
// disabling caching between draws.
//#define DISABLE_HW_TEXTURE_CACHE

class GSTextureCache
{
public:
	friend GSHwHack;

	enum
	{
		RenderTarget,
		DepthStencil
	};

	constexpr static u32 MAX_BP = 0x3fff;

	constexpr static GSVector4 FullSrcRect = GSVector4::cxpr(0.0f, 0.0f, 1.0f, 1.0f);

	constexpr static bool CheckOverlap(const u32 a_bp, const u32 a_bp_end, const u32 b_bp, const u32 b_bp_end) noexcept
	{
		u32 b_bp_start_synced = b_bp;
		u32 b_bp_end_synced = b_bp_end;

		// Check for wrapping
		if (a_bp_end > GS_MAX_BLOCKS && b_bp_end < a_bp)
		{
			b_bp_start_synced += GS_MAX_BLOCKS;
			b_bp_end_synced += GS_MAX_BLOCKS;
		}

		const bool valid = a_bp <= a_bp_end && b_bp_start_synced <= b_bp_end_synced;
		const bool overlap = a_bp <= b_bp_end_synced && a_bp_end >= b_bp_start_synced;
		return valid && overlap;
	}

	struct SourceRegion
	{
		u64 bits;

		bool HasX() const { return static_cast<u32>(bits) != 0; }
		bool HasY() const { return static_cast<u32>(bits >> 32) != 0; }
		bool HasEither() const { return (bits != 0); }

		void ClearX() { bits &= ~0xFFFFFFFFULL; }
		void ClearY() { bits &= 0xFFFFFFFFULL; }

		void SetX(s32 min, s32 max) { bits |= (static_cast<u64>(static_cast<u16>(min)) | (static_cast<u64>(static_cast<u16>(max) << 16))); }
		void SetY(s32 min, s32 max) { bits |= ((static_cast<u64>(static_cast<u16>(min)) << 32) | (static_cast<u64>(static_cast<u16>(max)) << 48)); }

		s32 GetMinX() const { return static_cast<s16>(bits); }
		s32 GetMaxX() const { return static_cast<s16>((bits >> 16) & 0xFFFFu); }
		s32 GetMinY() const { return static_cast<s16>((bits >> 32) & 0xFFFFu); }
		s32 GetMaxY() const { return static_cast<s16>(bits >> 48); }

		s32 GetWidth() const { return (GetMaxX() - GetMinX()); }
		s32 GetHeight() const { return (GetMaxY() - GetMinY()); }

		/// Returns true if the area of the region exceeds the TW/TH size (i.e. "fixed tex0").
		bool IsFixedTEX0(GIFRegTEX0 TEX0) const;
		bool IsFixedTEX0(int tw, int th) const;
		bool IsFixedTEX0W(int tw) const;
		bool IsFixedTEX0H(int th) const;

		/// Returns the size that the region occupies.
		GSVector2i GetSize(int tw, int th) const;

		/// Returns the rectangle relative to the texture base pointer that the region occupies.
		GSVector4i GetRect(int tw, int th) const;

		/// When TW/TH is less than the extents covered by the region ("fixed tex0"), returns the offset
		/// which should be applied to any coordinates to relocate them to the actual region.
		GSVector4i GetOffset(int tw, int th) const;

		/// Reduces the range of texels relative to the specified mipmap level.
		SourceRegion AdjustForMipmap(u32 level) const;

		/// Adjusts the texture base pointer and block width relative to the region.
		void AdjustTEX0(GIFRegTEX0* TEX0) const;

		/// Creates a new source region based on the CLAMP register.
		static SourceRegion Create(GIFRegTEX0 TEX0, GIFRegCLAMP CLAMP);
	};

	using HashType = u64;

	struct HashCacheKey
	{
		HashType TEX0Hash, CLUTHash;
		GIFRegTEX0 TEX0;
		GIFRegTEXA TEXA;
		u32 region_width;
		u32 region_height;

		HashCacheKey();

		static HashCacheKey Create(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const u32* clut, const GSVector2i* lod, SourceRegion region);

		HashCacheKey WithRemovedCLUTHash() const;
		void RemoveCLUTHash();

		__fi bool operator==(const HashCacheKey& e) const { return std::memcmp(this, &e, sizeof(*this)) == 0; }
		__fi bool operator!=(const HashCacheKey& e) const { return std::memcmp(this, &e, sizeof(*this)) != 0; }
		__fi bool operator<(const HashCacheKey& e) const { return std::memcmp(this, &e, sizeof(*this)) < 0; }
	};
	static_assert(sizeof(HashCacheKey) == 40, "HashCacheKey has no padding");

	struct HashCacheKeyHash
	{
		u64 operator()(const HashCacheKey& key) const;
	};

	struct HashCacheEntry
	{
		GSTexture* texture;
		u32 refcount;
		u16 age;
		std::pair<u8, u8> alpha_minmax;
		bool valid_alpha_minmax;
		bool is_replacement;
	};

	// vk-285-125 (PS5 port): nodes from OrbisPool.h's free lists (GS thread only).
	using HashCacheMap = std::unordered_map<HashCacheKey, HashCacheEntry, HashCacheKeyHash, std::equal_to<HashCacheKey>,
		OrbisNodeAllocator<std::pair<const HashCacheKey, HashCacheEntry>>>;

	class Surface : public GSAlignedClass<32>
	{
	protected:
		Surface();
		~Surface();

		bool OverlapsHelper(u32 start_block0, u32 end_block0, u32 bp, u32 bw, u32 psm, const GSVector4i& rect) const;
	public:
		GSTexture* m_texture = nullptr;
		GIFRegTEX0 m_TEX0 = {};
		GIFRegTEXA m_TEXA = {};
		GSVector2i m_unscaled_size = {};
		float m_scale = 0.0f;
		int m_age = 0;
		u32 m_end_block = MAX_BP; // Hint of the surface area.
		bool m_32_bits_fmt = false; // Allow to detect the casting of 32 bits as 16 bits texture
		bool m_was_dst_matched = false;
		bool m_shared_texture = false;

		__fi GSTexture* GetTexture() const { return m_texture; }
		__fi int GetUnscaledWidth() const { return m_unscaled_size.x; }
		__fi int GetUnscaledHeight() const { return m_unscaled_size.y; }
		__fi const GSVector2i& GetUnscaledSize() const { return m_unscaled_size; }
		__fi GSVector4i GetUnscaledRect() const { return GSVector4i::loadh(m_unscaled_size); }
		__fi float GetScale() const { return m_scale; }

		/// Returns true if the target wraps around the end of GS memory.
		bool Wraps() const { return (m_end_block < m_TEX0.TBP0); }

		/// Returns the end block for the target, but doesn't wrap at 0x3FFF.
		/// Can be used for overlap tests.
		u32 UnwrappedEndBlock() const { return (m_end_block + (Wraps() ? GS_MAX_BLOCKS : 0)); }

		bool Inside(u32 bp, u32 bw, u32 psm, const GSVector4i& rect) const;
		bool Overlaps(u32 bp, u32 bw, u32 psm, const GSVector4i& rect) const;
	};

	struct PaletteKey
	{
		const u32* clut;
		u16 pal;
	};

	class Palette
	{
	private:
		u32* m_clut;
		GSTexture* m_tex_palette;
		u16 m_pal;
		std::pair<u8, u8> m_alpha_minmax;

	public:
		Palette(const u32* clut, u16 pal, bool need_gs_texture);
		~Palette();

		__fi std::pair<u8, u8> GetAlphaMinMax() const { return m_alpha_minmax; }
		std::pair<u8, u8> GetAlphaMinMax(u8 min_index, u8 max_index) const;

		// Disable copy constructor and copy operator
		Palette(const Palette&) = delete;
		Palette& operator=(const Palette&) = delete;

		// Disable move constructor and move operator
		Palette(const Palette&&) = delete;
		Palette& operator=(const Palette&&) = delete;

		GSTexture* GetPaletteGSTexture();

		PaletteKey GetPaletteKey();

		void InitializeTexture();
	};

	struct PaletteKeyHash
	{
		// Calculate hash
		u64 operator()(const PaletteKey& key) const;
	};

	struct PaletteKeyEqual
	{
		// Compare pal value and clut contents
		bool operator()(const PaletteKey& lhs, const PaletteKey& rhs) const;
	};

	struct TempZAddress
	{
		u32 ZBP;
		int offset;
		int rt_offset;
		GSVector4i rect_since;
	};

	class Target : public Surface
	{
	public:
		const int m_type = 0;
		int m_alpha_max = 0;
		int m_alpha_min = 0;
		bool m_alpha_range = false;

		// Valid alpha means "we have rendered to the alpha channel of this target".
		// A false value means that the alpha in local memory is still valid/up-to-date.
		bool m_valid_alpha_low = false;
		bool m_valid_alpha_high = false;
		bool m_valid_rgb = false;
		bool m_rt_alpha_scale = false;
		bool m_downscaled = false;
		u64 m_last_draw = 0;

		bool m_is_frame = false;
		bool m_used = false;
		float OffsetHack_modxy = 0.0f;
		GSDirtyRectList m_dirty;
		GSVector4i m_valid{};
		GSVector4i m_drawn_since_read{};
		int readbacks_since_draw = 0;

	public:
		Target(GIFRegTEX0 TEX0, int type, const GSVector2i& unscaled_size, float scale, GSTexture* texture);
		~Target();

		static Target* Create(GIFRegTEX0 TEX0, int w, int h, float scale, int type, bool clear);

		bool OverlapsValid(u32 bp, u32 bw, u32 psm, const GSVector4i& rect) const;

		__fi bool HasValidAlpha() const { return (m_valid_alpha_low || m_valid_alpha_high); }
		bool HasValidBitsForFormat(u32 psm, bool req_color, bool req_alpha, bool width_match);

		void ResizeDrawn(const GSVector4i& rect);
		void UpdateDrawn(const GSVector4i& rect, bool can_resize = true);
		void ResizeValidity(const GSVector4i& rect);
		void UpdateValidity(const GSVector4i& rect, bool can_resize = true);

		void ScaleRTAlpha();
		void UnscaleRTAlpha();

		void Update(bool cannot_scale = false);

		/// Updates the target, if the dirty area intersects with the specified rectangle.
		void UpdateIfDirtyIntersects(const GSVector4i& rc);

		/// Updates the valid alpha flag, based on PSM and fbmsk.
		void UpdateValidChannels(u32 psm, u32 fbmsk);

		/// Resizes target texture, DOES NOT RESCALE.
		bool ResizeTexture(int new_unscaled_width, int new_unscaled_height, bool recycle_old = true, bool require_new_rect = false, GSVector4i new_rect = GSVector4i::zero(), bool keep_old = false);

	private:
		void UpdateTextureDebugName();
	};

	class Source : public Surface
	{
		struct
		{
			GSVector4i* rect;
			u32 count;
		} m_write = {};
		// vk-285-125 (PS5 port): Write's three rectangles live here instead of in an _aligned_malloc block per Source.
		alignas(16) GSVector4i m_write_rects[3];

		void PreloadLevel(int level);

		void Write(const GSVector4i& r, int layer, const GSOffset& off);
		void Flush(u32 count, int layer, const GSOffset& off);

	public:
		HashCacheEntry* m_from_hash_cache = nullptr;
		std::shared_ptr<Palette> m_palette_obj;
		std::unique_ptr<u32[]> m_valid; // each u32 bits map to the 32 blocks of that page
		GSTexture* m_palette = nullptr;
		s32 m_forja_slot = -1; // 579 in the app: its place in m_forja_tags; -1: in m_src
		GSVector4i m_valid_rect = {};
		GSVector2i m_lod = {};
		SourceRegion m_region = {};
		u8 m_valid_hashes = 0;
		u8 m_complete_layers = 0;
		bool m_target = false;
		bool m_target_direct = false;
		bool m_repeating = false;
		bool m_valid_alpha_minmax = false;
		std::pair<u8, u8> m_alpha_minmax = {0u, 255u};
		std::vector<GSVector2i>* m_p2t = nullptr;
		// Keep a trace of the target origin. There is no guarantee that pointer will
		// still be valid on future. However it ought to be good when the source is created
		// so it can be used to access un-converted data for the current draw call.
		Target* m_from_target = nullptr;
		GIFRegTEX0 m_from_target_TEX0 = {}; // TEX0 of the target texture, if any, else equal to texture TEX0
		GIFRegTEX0 m_layer_TEX0[7] = {}; // Detect already loaded value
		HashType m_layer_hash[7] = {};
		// Keep a GSTextureCache::SourceMap::m_map iterator to allow fast erase
		// Deliberately not initialized to save cycles.
		std::array<u16, GS_MAX_PAGES> m_erase_it;
		GSOffset::PageLooper m_pages;

	public:
		Source(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA);
		virtual ~Source();

		// vk-285-125 (PS5 port): Sources come and go by the thousand when a game streams textures (every upload over a
		// hash-cached source removes it); their blocks go through a free list (OrbisPool.h) instead of the system's
		// aligned malloc and free. GS thread only, like the rest of the texture cache.
		static void* operator new(size_t size);
		static void operator delete(void* p);

		__fi bool CanPreload() const { return CanPreloadTextureSize(m_TEX0.TW, m_TEX0.TH); }
		__fi bool IsFromTarget() const { return m_target; }
		bool IsPaletteFormat() const;

		__fi const SourceRegion& GetRegion() const { return m_region; }
		__fi GSVector2i GetRegionSize() const { return m_region.GetSize(m_unscaled_size.x, m_unscaled_size.y); }
		__fi GSVector4i GetRegionRect() const { return m_region.GetRect(m_unscaled_size.x, m_unscaled_size.y); }
		__fi const std::pair<u8, u8> GetAlphaMinMax() const { return m_alpha_minmax; }

		void SetPages();

		void Update(const GSVector4i& rect, int layer = 0);
		void UpdateLayer(const GIFRegTEX0& TEX0, const GSVector4i& rect, int layer = 0);

		bool ClutMatch(const PaletteKey& palette_key);
	};

	class PaletteMap
	{
	private:
		static const u16 MAX_CACHED_PALETES = 4096; // Max size of each map.

		// Array of 2 maps, the first for 64B palettes and the second for 1024B palettes.
		// Each map stores the key PaletteKey (clut copy, pal value) pointing to the relevant shared pointer to Palette object.
		// There is one PaletteKey per Palette, and the hashing and comparison of PaletteKey is done with custom operators PaletteKeyHash and PaletteKeyEqual.
		std::array<std::unordered_map<PaletteKey, std::shared_ptr<Palette>, PaletteKeyHash, PaletteKeyEqual,
					   OrbisNodeAllocator<std::pair<const PaletteKey, std::shared_ptr<Palette>>>>,
			2>
			m_maps; // vk-285-125: OrbisPool.h nodes

	public:
		PaletteMap();

		// Retrieves a shared pointer to a valid Palette from m_maps or creates a new one adding it to the data structure
		std::shared_ptr<Palette> LookupPalette(u16 pal, bool need_gs_texture);
		std::shared_ptr<Palette> LookupPalette(const u32* clut, u16 pal, bool need_gs_texture);

		void Clear(); // Clears m_maps, thus deletes Palette objects
	};

	class SourceMap
	{
	public:
		std::unordered_set<Source*, std::hash<Source*>, std::equal_to<Source*>, OrbisNodeAllocator<Source*>> m_surfaces; // vk-285-125
		std::array<FastList<Source*>, GS_MAX_PAGES> m_map;
		// 385 in the app: the pages whose list above isn't empty. Every draw asks about its target's pages one by one (~60 of them, nearly
		// always empty), and each list is a pointer to memory of its own: two cache lines a page to learn there's nothing there.
		std::array<u64, GS_MAX_PAGES / 64> m_forja_used{};
		__fi bool Any(u32 page) const { return ((m_forja_used[page >> 6] >> (page & 63)) & 1) != 0; }

		void Add(Source* s, const GIFRegTEX0& TEX0);
		void SwapTexture(GSTexture* old_tex, GSTexture* new_tex);
		void RemoveAll();
		void RemoveAt(Source* s);
	};

	struct TargetHeightElem
	{
		union
		{
			u32 bits;

			struct
			{
				u32 bp : 14;
				u32 fbw : 6;
				u32 psm : 6;
				u32 pad : 6;
			};
		};

		s32 width;
		s32 height;
		u32 age;
	};

	struct SurfaceOffsetKeyElem
	{
		u32 psm;
		u32 bp;
		u32 bw;
		GSVector4i rect;
	};

	struct SurfaceOffsetKey
	{
		std::array<SurfaceOffsetKeyElem, 2> elems; // A and B elems.
	};

	struct SurfaceOffset
	{
		bool is_valid;
		GSVector4i b2a_offset; // B to A offset in B coords.
	};

	struct SurfaceOffsetKeyHash
	{
		std::size_t operator()(const SurfaceOffsetKey& key) const;
	};

	struct SurfaceOffsetKeyEqual
	{
		bool operator()(const SurfaceOffsetKey& lhs, const SurfaceOffsetKey& rhs) const;
	};

protected:
	PaletteMap m_palette_map;
	SourceMap m_src;
	u64 m_source_memory_usage = 0;
	HashCacheMap m_hash_cache;
	u32 m_forja_hash_vsyncs = 0; // 715 in the app: since the last AgeHashCache
	u64 m_hash_cache_memory_usage = 0;
	u64 m_hash_cache_replacement_memory_usage = 0;

	FastList<Target*> m_dst[2];
	FastList<TargetHeightElem> m_target_heights;
	u64 m_target_memory_usage = 0;

	int m_expected_src_bp = -1;
	int m_remembered_src_bp = -1;
	int m_expected_dst_bp = -1;
	int m_remembered_dst_bp = -1;

	constexpr static size_t S_SURFACE_OFFSET_CACHE_MAX_SIZE = std::numeric_limits<u16>::max();
	std::unordered_map<SurfaceOffsetKey, SurfaceOffset, SurfaceOffsetKeyHash, SurfaceOffsetKeyEqual,
		OrbisNodeAllocator<std::pair<const SurfaceOffsetKey, SurfaceOffset>>>
		m_surface_offset_cache; // vk-285-125: OrbisPool.h nodes

	// 579 in the app, "Subidas por contenido" (GS/ForjaSubidas.h). A Source whose texture is known by what the uploads left in its blocks isn't
	// in m_src: writing on its memory doesn't take it away, it only stops being the one of that address, until the same bytes are there again.
	// `recent` is what m_src's lists were for them: the Source last found for some registers and palette, good while nothing has been written or
	// drawn in its pages (Drop: where InvalidateVideoMem used to remove them). The rest is found by the blocks' names, as long as no target
	// touches its pages; then, or with any block unknown, everything goes the way it always did.
	struct ForjaTagged
	{
		u64 key = 0; // the registers, the palette and the blocks' names
		u64 hash = 0; // its TEX0Hash, to compare with
		Source* s = nullptr;
		GSTexture* texture = nullptr; // the one it was kept with
		u32 seen = 0; // the last frame it was found, without counting its ForjaRecent's
		u32 recent = 0; // where its ForjaRecent goes
		u16 first = 0, last = 0; // its pages, as SetPages says
	};
	struct ForjaRecent // all that a draw after another with the same texture looks at: half a line
	{
		u64 key = 0; // the registers and the palette
		Source* s = nullptr;
		u64 stamp = 0;
		u32 seen = 0;
		u16 first = 0, last = 0; // pages
	};
	struct ForjaDraw // a draw's memory by its first and last block, which InvalidateVideoMem compares with each Source's
	{
		u64 stamp;
		u32 start, end, half, psm;
		u32 page, pages; // the lists it goes over
	};
	struct ForjaTags
	{
		static constexpr u32 kKept = 4096, kRecent = 1024, kHashes = 2048;
		static constexpr u32 kAge = 8; // frames; a Source of m_src lasts 3 and comes back with every upload
		alignas(64) ForjaTagged kept[kKept];
		alignas(64) ForjaRecent recent[kRecent];
		u64 hashes[kHashes][2] = {}; // the blocks' names -> the texture's TEX0Hash
		u64 page[GS_MAX_PAGES] = {}; // when it was last dropped
		u8 used[GS_MAX_PAGES] = {}; // some `recent` counts on it
		u64 stamp = 0;
		ForjaDraw draws[16] = {};
		u32 draws_n = 0;
		u32 frame = 0, turn = 0;
		u32 count = 0;
		std::vector<Source*> dead; // put out of their place: a draw may still be using them
		// The pages some target is on, worked out again when s_forja_where says that they aren't where they were.
		u64 target_pages[GS_MAX_PAGES / 64] = {};
		u64 where = ~0ull;
		// What ForjaTagFind left for the CreateSource right behind it.
		u64 make = 0, make_recent = 0, make_tex0 = 0, make_hash = 0;

		__fi void Drop(u32 p)
		{
			if (used[p])
			{
				used[p] = 0;
				page[p] = ++stamp;
			}
		}
	};
	std::unique_ptr<ForjaTags> m_forja_tags = std::make_unique<ForjaTags>();
	Source* ForjaTagFind(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const SourceRegion& region, const GSVector2i& lod);
	u64 ForjaTagKey(const GIFRegTEX0& TEX0, const GSVector2i& lod);
	ForjaRecent* ForjaTagRecent(u64 key);
	void ForjaTagForRegion(const GIFRegTEX0& TEX0, const GSVector2i& lod);
	Source* ForjaTagUse(u32 slot, u64 recent_key);
	bool ForjaTagKeep(Source* s, u64 tag);
	void ForjaTagRelease(Source* s); // to m_src, as if it had always been there
	void ForjaTagFree(ForjaTagged& e, bool now);
	void ForjaTagForget(ForjaTagged& e);
	void ForjaTagAge();
	void ForjaTagClear();
	static void ForjaDeleteSource(Source* s);
	bool ForjaNoTargets(u32 first_page, u32 last_page);
	bool ForjaNoTargetsLook(u32 first_page, u32 last_page) const; // the same, one by one
	inline static u64 s_forja_where = 0; // a target was made, deleted, moved, or ends somewhere else

	Source* m_temporary_source = nullptr; // invalidated after the draw
	GSTexture* m_temporary_z = nullptr; // invalidated after the draw
	TempZAddress m_temporary_z_info;

	std::unique_ptr<GSDownloadTexture> m_color_download_texture;
	std::unique_ptr<GSDownloadTexture> m_uint16_download_texture;
	std::unique_ptr<GSDownloadTexture> m_uint32_download_texture;

	Source* CreateSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, Target* t, int x_offset, int y_offset, const GSVector2i* lod, const GSVector4i* src_range, GSTexture* gpu_clut, SourceRegion region, bool force_temporary = false);

	bool PreloadTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, bool is_frame,
		bool preload, bool preserve_target, const GSVector4i draw_rect, Target* dst, GSTextureCache::Source* src = nullptr, const Target* in_hand = nullptr);

	// Returns scaled texture size.
	static GSVector2i ScaleRenderTargetSize(const GSVector2i& sz, float scale);

	/// Expands a target when the block pointer for a display framebuffer is within another target, but the read offset
	/// plus the height is larger than the current size of the target.
	void ScaleTargetForDisplay(Target* t, const GIFRegTEX0& dispfb, int real_w, int real_h);

	/// Resizes the download texture if needed.
	bool PrepareDownloadTexture(u32 width, u32 height, GSTexture::Format format, std::unique_ptr<GSDownloadTexture>* tex);

	HashCacheEntry* LookupHashCache(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, bool& paltex, const u32* clut, const GSVector2i* lod, SourceRegion region);
	HashCacheMap::iterator RemoveFromHashCache(HashCacheMap::iterator it);
	void AgeHashCache();

	static void PreloadTexture(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, SourceRegion region, GSLocalMemory& mem, bool paltex, GSTexture* tex, u32 level, std::pair<u8, u8>* alpha_minmax);
	static HashType HashTexture(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, SourceRegion region);

	// TODO: virtual void Write(Source* s, const GSVector4i& r) = 0;
	// TODO: virtual void Write(Target* t, const GSVector4i& r) = 0;

	Source* CreateMergedSource(GIFRegTEX0 TEX0, GIFRegTEXA TEXA, SourceRegion region, float scale);

	// Used in target lookup functions to determine new sizes of targets.
	struct RescaleHelper
	{
		RescaleHelper(const GSVector2i& size, float scale);
		void CalcRescale(const Target* tgt);
		void SetNewSize(const GSVector2i& new_size, float scale);

		const GSVector2i m_size;
		float m_scale;
		GSVector2i m_new_size{};
		GSVector2i m_new_scaled_size{};
		GSVector4 m_dRect{};
		bool m_clear = true;
	};
public:
	// vk-285-125 (PS5 port): sizes for the [tcstat] line.
	size_t OrbisSourceCount() const { return m_src.m_surfaces.size(); }
	size_t OrbisHashCacheCount() const { return m_hash_cache.size(); }
	size_t OrbisSurfaceOffsetCount() const { return m_surface_offset_cache.size(); }

	// 322 in the app (test version), "Dibujo repetido" (pcsx2/ForjaGsRepeat.h): a count of the targets' structural changes. Bumped when
	// a target is created, deleted, moved to another address or its texture resized, a source's texture swapped or replaced, the
	// temporary Z recycled, and a GS setting changed.
	// 340: nothing kept by GSRendererHW points into the cache any more. Every draw finds its source and its targets again, in the
	// cheap way below, so textures and targets can come and go; this count only says when the targets have to be looked for again.
	inline static u64 s_forja_rep_epoch = 0;
	inline static u64 s_forja_rep_bumps[6] = {}; // ForjaGsRepeat::Bump
	static __fi void ForjaRepBump(int why)
	{
		s_forja_rep_epoch++;
		s_forja_where++; // 579
		s_forja_rep_bumps[why]++;
	}
	// 445 in the app: a target's memory ends somewhere else. Only textureInsideRT looks at that (ForjaRepWalkTargets).
	static void ForjaRepEndMoved();
	// 340: the target of a type that starts at an address, and what was last worked out about it. The answers are compared with the
	// target as it is now (its areas, its size) or with the pages' number, so a new target in the same memory is no trouble.
	struct ForjaRepTarget
	{
		GSVector4i valid = GSVector4i::cxpr(-1); // the valid area as the short way last left it, with the three below
		Target* target = nullptr;
		u64 epoch = ~0ull; // s_forja_rep_epoch when it was looked for
		u64 tex0 = 0;
		GSVector2i unscaled = {};
		u32 end_block = 0;
		u32 bp = ~0u;
		u32 count = 0; // how many of this type start there: 0, 1 or 2 (several)
	};
	ForjaRepTarget m_forja_rep_target[2][64];
	__fi ForjaRepTarget& ForjaRepFindTarget(int type, u32 bp)
	{
		ForjaRepTarget& e = m_forja_rep_target[type][((bp >> 5) ^ (bp >> 11)) & 63];
		if (e.epoch != s_forja_rep_epoch || e.bp != bp) [[unlikely]]
			ForjaRepWalkTargets(e, type, bp);
		return e;
	}
	void ForjaRepWalkTargets(ForjaRepTarget& e, int type, u32 bp);
	// 340: LookupSource's look in the pages' lists, with the same choices. A target's source, or a match that depends on the area the draw
	// reads when it was not given, is not returned: found says which.
	enum ForjaRepFound : int
	{
		ForjaRepNone = 0, // no source: LookupSource would make one, or look in the targets
		ForjaRepUsable,
		ForjaRepFromTarget,
		ForjaRepNeedsArea,
	};
	Source* ForjaRepFindSource(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector2i& lod,
		const GSVector4i* area, int& found);
	__fi bool ForjaRepIsTemporary(const Source* src) const { return src == m_temporary_source; }
	// 330: the pages some draw found without any source (its targets' memory: nothing to invalidate there after the draw). A source added
	// on one of them changes the number and all look again.
	inline static u32 s_forja_rep_page_gen = 1;
	inline static u8 s_forja_rep_page[GS_MAX_PAGES] = {};
	struct ForjaRepUnder // 340: by address
	{
		u32 bp = ~0u;
		u32 gen = 0; // s_forja_rep_page_gen when no source was found in the pages from bp
		u32 pages = 0;
		u32 wait = 0; // draws before looking again when there was one
	};
	ForjaRepUnder m_forja_rep_under[64];
	bool ForjaRepNoSources(u32 first_page, u32 pages);
	// 330: the size GetTargetSize gives is already the targets' own (max) for any draw up to bound, so nothing grows: only the list's
	// order and the age, done here. False: work it out.
	bool ForjaRepSizeSettled(u32 bp, u32 fbw, u32 psm, const GSVector2i& bound, const GSVector2i& max);
	// 592 in the app, "Mirada corta": the same when it's the last one asked for: already in front.
	__fi bool ForjaRepSizeFront(u32 bp, u32 fbw, u32 psm, const GSVector2i& bound, const GSVector2i& max)
	{
		const auto it = m_target_heights.begin();
		if (it != m_target_heights.end()) [[likely]]
		{
			TargetHeightElem& elem = const_cast<TargetHeightElem&>(*it);
			if (elem.bits == (bp | (fbw << 14) | (psm << 20))) [[likely]]
			{
				if (elem.width < bound.x || elem.height < bound.y || elem.width > max.x || elem.height > max.y)
					return false;
				elem.age = 0;
				return true;
			}
		}
		return ForjaRepSizeSettled(bp, fbw, psm, bound, max);
	}
	// 592: the key a texture was found with (ForjaTagKey), 0 when it isn't one of those; the key of these registers with the palette in place; the
	// texture with that key, nullptr if the lists have a say or it has to be made; and its place on its way to the cache.
	u64 ForjaTagKeyOf(const Source* src) const;
	u64 ForjaTagKeyNow(const GIFRegTEX0& TEX0, const GSVector2i& lod) { return ForjaTagKey(TEX0, lod); }
	Source* ForjaTagAgain(const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector2i& lod, u64 key);
	__fi void ForjaTagAhead(u64 key) const { __builtin_prefetch(&m_forja_tags->recent[key & (ForjaTags::kRecent - 1)]); }
	// GetTargetSize without its side effects (the list's order, the age, the size it grows to).
	GSVector2i ForjaRepPeekTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand) const;
	// The short way leaves the lists as the lookups would: the targets to the front (the source: ForjaRepFindSource).
	void ForjaRepTouch(Target* rt, Target* ds, bool ds_used);

	GSTextureCache();
	~GSTextureCache();

	__fi u64 GetHashCacheMemoryUsage() const { return m_hash_cache_memory_usage; }
	__fi u64 GetHashCacheReplacementMemoryUsage() const { return m_hash_cache_replacement_memory_usage; }
	__fi u64 GetTotalHashCacheMemoryUsage() const { return (m_hash_cache_memory_usage + m_hash_cache_replacement_memory_usage); }
	__fi u64 GetSourceMemoryUsage() const { return m_source_memory_usage; }
	__fi u64 GetTargetMemoryUsage() const { return m_target_memory_usage; }

	void Read(Target* t, const GSVector4i& r);
	void Read(Source* t, const GSVector4i& r);
	void RemoveAll(bool sources, bool targets, bool hash_cache);
	void ReadbackAll();
	static void AddDirtyRectTarget(Target* target, GSVector4i rect, u32 psm, u32 bw, RGBAMask rgba, bool req_linear = false);
	void ResizeTarget(Target* t, GSVector4i rect, u32 tbp, u32 psm, u32 tbw);
	static bool FullRectDirty(Target* target, u32 rgba_mask);
	static bool FullRectDirty(Target* target);
	bool CanTranslate(u32 bp, u32 bw, u32 spsm, GSVector4i r, u32 dbp, u32 dpsm, u32 dbw);
	GSVector4i TranslateAlignedRectByPage(u32 tbp, u32 tebp, u32 tbw, u32 tpsm, GSVector4i t_r, u32 sbp, u32 spsm, u32 sbw, GSVector4i src_r, bool is_invalidation = false);
	GSVector4i TranslateAlignedRectByPage(Target* t, u32 sbp, u32 spsm, u32 sbw, GSVector4i src_r, bool is_invalidation = false);
	void DirtyRectByPage(u32 sbp, u32 spsm, u32 sbw, Target* t, GSVector4i src_r);
	void DirtyRectByPageOld(u32 sbp, u32 spsm, u32 sbw, Target* t, GSVector4i src_r);
	GSTexture* LookupPaletteSource(u32 CBP, u32 CPSM, u32 CBW, GSVector2i& offset, float* scale, const GSVector2i& size);
	std::shared_ptr<Palette> LookupPaletteObject(const u32* clut, u16 pal, bool need_gs_texture);

	Source* LookupSource(const bool is_color, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const GSVector2i* lod, const bool possible_shuffle, const bool linear, const GIFRegFRAME& frame, bool req_color = true, bool req_alpha = true);
	Source* LookupDepthSource(const bool is_depth, const GIFRegTEX0& TEX0, const GIFRegTEXA& TEXA, const GIFRegCLAMP& CLAMP, const GSVector4i& r, const bool possible_shuffle, const bool linear, const GIFRegFRAME& frame, bool req_color = true, bool req_alpha = true, bool palette = false);

	Target* FindTargetOverlap(Target* target, int type, int psm);
	void CombineAlignedInsideTargets(Target* target, GSTextureCache::Source* src = nullptr);

private:
	Target* ProcessTargetAfterLookup(RescaleHelper& rescaler, Target* dst, GIFRegTEX0 TEX0, const GSVector2i& size, int type,
		bool used, u32 fbmask, bool is_frame, bool preload, bool preserve_rgb = true, bool preserve_alpha = true,
		const GSVector4i draw_rc = GSVector4i::zero(), bool is_shuffle = false, bool possible_clear = false,
		bool preserve_scale = false, GSTextureCache::Source* src = nullptr, GSTextureCache::Target* ds = nullptr, int offset = -1);

public:
	/// in_hand: the draw's other target, already found. It can be in the same place (FBP = ZBP), and it is never deleted to make room (589 in the app).
	Target* CreateTarget(GIFRegTEX0 TEX0, const GSVector2i& size, const GSVector2i& valid_size, float scale, int type, bool used = true,
		u32 fbmask = 0, bool is_frame = false, bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_target = true,
		const GSVector4i draw_rc = GSVector4i::zero(), GSTextureCache::Source* src = nullptr, const Target* in_hand = nullptr);

	Target* LookupDisplayTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, bool is_feedback);

	/// ds: the draw's other target, already found (the colour one when it is the depth that is looked up): never deleted here (589 in the app).
	Target* LookupDrawTarget(GIFRegTEX0 TEX0, const GSVector2i& size, float scale, int type, bool used = true, u32 fbmask = 0,
		bool preload = GSConfig.PreloadFrameWithGSData, bool preserve_rgb = true, bool preserve_alpha = true,
		const GSVector4i draw_rc = GSVector4i::zero(), bool is_shuffle = false, bool possible_clear = false, bool preserve_scale = false, GSTextureCache::Source* src = nullptr, GSTextureCache::Target* ds = nullptr, int offset = -1);

	/// Looks up a target in the cache, and only returns it if the BP/BW match exactly.
	Target* GetExactTarget(u32 BP, u32 BW, int type, u32 end_bp);
	Target* GetTargetWithSharedBits(u32 BP, u32 PSM) const;
	Target* FindOverlappingTarget(GSTextureCache::Target* target) const;
	Target* FindOverlappingTarget(u32 BP, u32 end_bp) const;
	Target* FindOverlappingTarget(u32 BP, u32 BW, u32 PSM, GSVector4i rc) const;

	GSVector2i GetTargetSize(u32 bp, u32 fbw, u32 psm, s32 min_width, s32 min_height, bool can_expand = true);
	bool HasTargetInHeightCache(u32 bp, u32 fbw, u32 psm, u32 max_age = std::numeric_limits<u32>::max(), bool move_front = true);
	bool Has32BitTarget(u32 bp);

	void InvalidateContainedTargets(u32 start_bp, u32 end_bp, u32 write_psm = PSMCT32, u32 write_bw = 1, u32 fb_mask = 0x00000000, bool ignore_exact = false);
	void InvalidateVideoMemType(int type, u32 bp, u32 write_psm = PSMCT32, u32 write_fbmsk = 0, bool dirty_only = false);
	void InvalidateVideoMemSubTarget(GSTextureCache::Target* rt);
	void InvalidateVideoMem(const GSOffset& off, const GSVector4i& r, bool target = true);
	void InvalidateLocalMem(const GSOffset& off, const GSVector4i& r, bool full_flush = false);

	/// Removes any sources which point to the specified target.
	void InvalidateSourcesFromTarget(const Target* t);

	/// Removes any sources which point to the same address as a new target.
	void ReplaceSourceTexture(Source* s, GSTexture* new_texture, float new_scale, const GSVector2i& new_unscaled_size,
		HashCacheEntry* hc_entry, bool new_texture_is_shared);

	/// Converts single color value to depth using the specified shader expression.
	static float ConvertColorToDepth(u32 c, u32 src_bpp, u32 dst_bpp);

	/// Converts single depth value to colour using the specified shader expression.
	static u32 ConvertDepthToColor(float d, u32 dst_bpp);

	/// Copies RGB channels from depth target to a color target.
	bool CopyRGBFromDepthToColor(Target* dst, Target* depth_src);

	bool Move(u32 SBP, u32 SBW, u32 SPSM, int sx, int sy, u32 DBP, u32 DBW, u32 DPSM, int dx, int dy, int w, int h);
	bool ShuffleMove(u32 BP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h);
	bool PageMove(u32 SBP, u32 DBP, u32 BW, u32 PSM, int sx, int sy, int dx, int dy, int w, int h);
	void CopyPages(Target* src, u32 sbw, u32 src_offset, Target* dst, u32 dbw, u32 dst_offset, u32 num_pages,
		ShaderConvert shader = ShaderConvert::COPY);

	void IncAge();

	static const char* to_string(int type)
	{
		return (type == DepthStencil) ? "Depth" : "Color";
	}

	void AttachPaletteToSource(Source* s, u16 pal, bool need_gs_texture, bool update_alpha_minmax);
	void AttachPaletteToSource(Source* s, GSTexture* gpu_clut);
	SurfaceOffset ComputeSurfaceOffset(const GSOffset& off, const GSVector4i& r, const Target* t);
	SurfaceOffset ComputeSurfaceOffset(const uint32_t bp, const uint32_t bw, const uint32_t psm, const GSVector4i& r, const Target* t);
	SurfaceOffset ComputeSurfaceOffset(const SurfaceOffsetKey& sok);

	/// Invalidates a temporary source, a partial copy only created from the current RT/DS for the current draw.
	void InvalidateTemporarySource();
	void SetTemporaryZ(GSTexture* temp_z);
	GSTexture* GetTemporaryZ();
	TempZAddress GetTemporaryZInfo();
	void SetTemporaryZInfo(u32 address, u32 offset, u32 rt_offset);
	void SetTemporaryZInfo(TempZAddress address_info);
	/// Invalidates a temporary Z, a partial copy only created from the current DS for the current draw when Z is not offset but RT is.
	void InvalidateTemporaryZ();

	/// Injects a texture into the hash cache, by using GSTexture::Swap(), transitively applying to all sources. Ownership of tex is transferred.
	void InjectHashCacheTexture(const HashCacheKey& key, GSTexture* tex, const std::pair<u8, u8>& alpha_minmax);
};

extern std::unique_ptr<GSTextureCache> g_texture_cache;

// vk-285-125 (PS5 port, AI-assisted): the texture cache's counters for the [tcstat] line (GS thread only).
struct OrbisTCStats
{
	unsigned long long src_new = 0, src_del = 0, inval = 0, dirty_page = 0, hc_lookup = 0, hc_miss = 0;
};
extern OrbisTCStats g_orbis_tcstat;
void OrbisPrintTCStats();
