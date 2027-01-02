// SPDX-License-Identifier: GPL-3.0+
// Forja SX2, 322 in the app (test version), "Dibujo repetido": the GS keeps, per context (0 and 1), the last different draws that went
// the whole way through GSRendererHW::Draw (their targets, their texture and the Vulkan configuration they chose). Dragon Ball draws
// A, B, A, B with the same registers in each context and only new vertices; when the next draw of a context brings a kept state and
// the texture cache did not change its structure (nothing created, deleted, resized or swapped), the lookups and the configuration
// can be skipped.
// Modes ([Forja] GSDibujoRepetido, ps4/vm/main.cpp): 0 off (the 318 as it was), 1 only measures: counts the hits and compares the
// whole way's result with the kept one (never draws the short way), 2 the short way, 3 A/B: the short way on side B, two Performance
// windows each (AABB, ps4/vm/HostVM.cpp); side A is the normal way, only timed. Modes 2 and 3 turn themselves off for the
// session at the first difference.
// 330: usable in Dragon Ball Z Budokai Tenkaichi. The 322 left out every draw of a game with a draw hack, CPU CLUT rendering or
// native scaling (100 % of its draws on the PS4); now each draw is asked whether the hack would act on it.
// 330, second look: the check also compares the scissor, the drawn area, the vertices and the alpha ranges the short way would leave (it
// was blind to them); a setting changed mid-game drops the kept draws; the 1-in-N checks and timings use odd steps (Dragon Ball draws A,
// B, A, B: with 1 in 16 only one of the two contexts was ever looked at); and what a miss costs is timed too (miss_us).
// 340: for Shadow the Hedgehog, which repeats its draws from one frame to the next with hundreds in between and streams its textures: a
// table of 1,024 kept draws by a hash of their state, with nothing in it pointing to a texture or a target (they are found again for each
// draw), mipmaps, the second alpha pass and targets with their alpha scaled. The line "GS repeated draw table (340)" says how many draws
// there are, how many it follows and why not the others.
// The counters are written and read on the GS thread only (Host::OnPerformanceMetricsUpdated runs there).
#pragma once

#include <atomic>
#include <cstddef>

#include "common/Pcsx2Types.h"

namespace ForjaGsRepeat
{
	enum Counter : int
	{
		Draws = 0, // draws it follows: textured triangles, not a shuffle (340: the 183's joined draws too, each preparation)
		DrawsCtx0,
		DrawsCtx1,
		Hits, // the same state as a kept draw
		HitsCtx0,
		HitsCtx1,
		Fast, // drawn the short way
		Checked, // hits that went the whole way to be compared
		Verified, // ... and came out the same
		Mismatches, // ... and came out different (the configuration's bytes or the state)
		CheckLost, // ... and never reached the place where they are compared (the whole way left early)
		Saved, // whole-way draws kept for their context
		NotSaved, // whole-way draws that could not be kept (a case the short way never takes)
		TailLost, // kept, but the texture cache changed before the draw ended (the slot is dropped)
		MissEmpty, // nothing kept for that context yet
		MissKey, // the registers
		MissVtx, // what the vertices decide (330: by which, VtxFilter ... below)
		MissPalette, // the loaded palette is not the one the CPU coloured the texture with (340: never, another texture is looked for)
		MissEpoch, // the texture cache's structure changed (340: never; who changed it is still counted, g_forja_rep_epoch_by)
		MissSpecial, // a case it never takes (DATE, AA1, mipmaps, 16-bit frame, dumps, GPU palette, colclip, a hack that acts ...)
		MissResize, // a target would be resized
		MissDirty, // a target has dirty areas, or was already drawn in this draw
		MissRegion, // the draw goes outside a target's valid area, or covers all of it (the lookup would load, clear or reset it)
		MissZtest, // the whole way would drop the depth test with the Z buffer's top bits
		MissState, // the targets or the source changed (TEX0, scale, sizes)
		MissAlpha, // 330: the configuration depends on the target's or the texture's alpha range, and it changed (340: VtxAlpha)
		// 330, parts of the ones above: which special case, and what of the vertices (several can count for one draw).
		SpecialOi, // the game's draw hack: an unknown one, or Dragon Ball's on a draw of its size
		SpecialClut, // CPU or GPU CLUT rendering could act
		SpecialScale, // native scaling could act
		VtxFilter,
		VtxZ,
		VtxFlat,
		VtxColor,
		VtxAlpha,
		VtxOverlap,
		VtxBoundary,
		NewPalette, // textures whose palette was another one: fetched and hung on the source
		SkippedInval, // invalidations the short way left out (nothing under the target)
		Evicted, // kept draws thrown out for a new one (more than 4 states in turns in the same place of the table)
		// 340. Every Draw() while the mode is on, and the ones it does not follow, by class.
		Total,
		ClassShuffle,
		ClassSprite,
		ClassLine, // lines and points
		ClassUntextured,
		ClassAbCapture, // preparations of the 183's joined draws (two or four a joined draw): followed too, with their own line
		ClassAbPiece, // the pieces of one that could not be joined (followed as any draw)
		// Which special case (SpecialOi, SpecialClut and SpecialScale above are three more).
		SpecialDate,
		SpecialAa1,
		SpecialFrame16,
		SpecialDepthTex,
		SpecialSameBase, // the texture's address is the target's
		SpecialNoColor, // writes no colour
		SpecialNoTexture, // the texture's colour and alpha are not used
		SpecialEmpty, // outside the scissor
		SpecialMip, // a mipmapped texture outside the hash cache with a level still to upload (571; before, any of them)
		SpecialOther,
		// More misses.
		MissNoSource, // the texture has to be made, and nothing was drawn before with these registers
		MissTargetSource, // the texture is a render target
		MissTarget, // no target at the address, or several
		VtxLod, // the mipmap level
		FirstTime, // of the misses: a state seen once (kept when it comes back)
		KnownNotKept, // ... and one that could not be kept (tried again 1 in 16)
		SourceMade, // textures made before the look, to find the kept draw
		HitsMip,
		SavedSecondPass,
		SavedRta,
		TargetWalks, // the targets' lists gone through again: one was created, deleted, moved or resized
		Cold, // registers whose draws never repeat: only looked at 1 in 8
		AbRemembered, // joined draws prepared at once with the alpha range remembered from the last time (two preparations less)
		AbForgotten, // ... and ones that had to be prepared as before after trying it
		Straight, // 579 in the app, "Camino recto": the short way's draws that skipped RenderHW too
		StraightBack, // ... and the ones that didn't fit there and went through it
		Brief, // 592 in the app, "Mirada corta": of the short way's, the ones that were the draw expected
		BriefMade, // ... and what was noted to tell one the next time
		HitsReads, // 685 in the app: hits whose shader reads the target it draws on (one barrier before the draw)
		SavedReads, // ... and the kept ones
		HitsBare, // 686 in the app: hits without a texture
		SavedBare, // ... and the kept ones
		Nothing, // 687 in the app: hits that draw nothing (no colour and no depth is written in the end): only what Draw does around
		SavedNothing, // ... and the kept ones
		Count
	};

	// The texture cache's structural changes (GSTextureCache::ForjaRepBump).
	enum Bump : int
	{
		BumpCreate = 0, // a target created
		BumpDelete, // a target deleted (also RemoveAll)
		BumpResize, // a target's texture resized, or the target moved to another address
		BumpSwap, // a source's texture swapped or replaced
		BumpTemp, // the temporary Z recycled
		BumpConfig, // a GS setting changed (GSRendererHW::UpdateSettings): the kept configurations were chosen with the old ones
		BumpCount
	};

	// What else than the configuration's bytes can differ in a check (g_forja_rep_first_diff <= -2: -2 - this).
	enum StateField : int
	{
		StTargets = 0, // rt, ds or the source are other objects than the ones found before the draw
		StCtxPre, // the registers as Draw left them before DrawPrims
		StCtxPost, // ... and after DrawPrims
		StMasks, // fm/zm, no_rt/no_ds, can_expand, the scale asked for
		StTargetTex0, // the targets' TEX0
		StSizes, // the targets' and the texture's sizes, rtscale and the vertex scale
		StAlpha, // the target's alpha range before or after the draw
		StOther, // the decal fix, the LOD, the target offset, the source alpha
		StValid, // the whole way left the targets' valid or drawn areas other than the short way would (ForjaRepValidSame)
		StWholeWay, // the whole way did something the short way never does (resized, a new object, temporary Z, depth test dropped)
		StArea, // the scissor, the drawn area or the vertices' positions other than the short way's
		StCount
	};

	inline constexpr const char* kStateNames[StCount] = {"targets", "ctx_pre", "ctx_post", "masks", "target_tex0", "sizes", "alpha", "other",
		"valid", "whole_way", "area"};
	inline constexpr int kDiffSlots = 1024; // bytes of GSHWDrawConfig counted
	inline constexpr int kTicks = 14; // g_forja_rep_ticks
} // namespace ForjaGsRepeat

// pcsx2/GS/Renderers/HW/GSRendererHW.cpp
// 334 in the app: why a draw that went the whole way was not kept, in the order of the bits of ForjaRepPend and ForjaRepAfterSetup.
namespace ForjaGsRepeat
{
	constexpr const char* kNotKept[] = {"not_whole", "no_rt", "no_src", "src_target", "ztest_dropped", "in_target", "target_offset", "downscale", "lod", "epoch", "clamp", "rt_base", "rt_width", "ds_base", "ds_width", "ds_missing", "shuffle", "rect", "scissor", "tex", "rt_other", "ds_other", "ds_in_rt", "expand", "topology", "second_pass", "multi_pass", "full_barrier", "one_barrier", "drawlist", "ab", "feedback", "dest_alpha", "rov", "auto_lod", "rta", "cover", "colclip", "conf_tex", "conf_pal", "tex2", "conf_rt", "conf_ds", "shuffle_width", "temp_z", "tex0", "rt_swapped", "moved", "alpha"};
	constexpr int kNotKeptCount = static_cast<int>(sizeof(kNotKept) / sizeof(kNotKept[0]));
	static_assert(kNotKeptCount == 49);
} // namespace ForjaGsRepeat
extern u64 g_forja_rep_not_kept[ForjaGsRepeat::kNotKeptCount]; // every condition that failed
extern u64 g_forja_rep_not_kept_only[ForjaGsRepeat::kNotKeptCount]; // ... when it was the only one
extern std::atomic<int> g_forja_gs_rep_mode; // 0-3 (main.cpp, ApplyGameProfile)
extern std::atomic<int> g_forja_rep_ahead; // 579 in the app, "El que viene" (GSRendererHW::ForjaRepNext). 0: nothing is brought ahead
extern std::atomic<int> g_forja_rep_direct; // 579 in the app, "Camino recto" (GSDeviceVK's ForjaDrawKept). 0: RenderHW, as before
extern std::atomic<int> g_forja_rep_brief; // 592 in the app, "Mirada corta" (GSRendererHW::ForjaRepBriefTry). 0: every draw is looked up
extern std::atomic<int> g_forja_rep_palette; // 688 in the app: whether a draw paints a palette is asked for each one. 0: by its registers, as before
extern std::atomic<int> g_forja_rep_nothing; // 687 in the app: draws that end in nothing are known before working them out. 0: as before
extern std::atomic<int> g_forja_rep_bare; // 686 in the app: triangles without a texture are kept too. 0: they go the whole way, as before
extern std::atomic<int> g_forja_rep_reads; // 685 in the app: draws whose shader reads the target are kept too. 0: they go the whole way, as before
extern std::atomic<int> g_forja_gs_rep_side; // mode 3: 0 side A (measures), 1 side B (the short way); HostVM.cpp changes it
extern u64 g_forja_rep_n[ForjaGsRepeat::Count];
extern u64 g_forja_rep_brief_miss[8]; // 592: why a draw went to the long look (ForjaRepBriefTry's order)
extern u64 g_forja_rep_epoch_by[ForjaGsRepeat::BumpCount]; // epoch misses by who changed the cache (one miss can count in several)
// 330: rdtsc ticks and draws of the timed ones (1 in 17): [0] [1] the short way, [2] [3] the whole way (mode 1: hits;
// mode 3: every draw of side A), [4] [5] the draws it follows that are not a hit (modes 1, 2 and side B: the whole way plus the failed
// try). So side B's mean draw is (fast * short_us + (draws - fast) * miss_us) / draws, to compare with side A's whole_us.
// 340: [6]-[11] the same three for the preparations of the 183's joined draws; [12] [13] those joined draws whole (ForjaAbFlush, all of them).
extern u64 g_forja_rep_ticks[ForjaGsRepeat::kTicks];
// 340: the same counters, only for the preparations of the 183's joined draws, and why they were not kept.
extern u64 g_forja_rep_ab_n[ForjaGsRepeat::Count];
extern u64 g_forja_rep_ab_not_kept[ForjaGsRepeat::kNotKeptCount];
extern u32 g_forja_rep_kept_now; // 340: kept draws in the table
extern u32 g_forja_rep_diff_bytes[ForjaGsRepeat::kDiffSlots];
extern s32 g_forja_rep_first_diff; // -1 none; >= 0 the configuration's byte; <= -2 a StateField
extern bool g_forja_rep_off; // modes 2/3 found a difference: off until the game is started again (GSRendererHW's constructor)
// The GSHWDrawConfig field a byte offset falls in, as "name+0xNN" (for the log).
void ForjaGsRepeatField(u32 off, char* out, size_t size);
