# Field Experience & Troubleshooting Notes

[简体中文](EXPERIENCE.md) | **English**

> Status: PC Enhanced Edition **verified on real Windows hardware**.  
> Upstream baseline: `N900x4/HauntingGround-Recomp-Project` (HEAD `1db0f0c`, US `SLUS-21075` v1.01).  
> Related patch: [../patches/hg_zh_mvp.patch](../patches/hg_zh_mvp.patch) · Source copies: [../patches/files/](../patches/files/)

## 1. Architecture: Zero Disc Mod + Host-Side Hook + HD CJK Overlay
- **No ISO/CVM repacking**: Intercepts EE text calls at runtime and looks up translations from a local `zh_cn/dict.tsv`.
- **Bypass custom fan-TL encoding**: The Japanese fan-TL (`SLPM-65913`) uses custom `.TEX` glyph-page codes (`0x1A..0x1D`). Rather than emulating that table, we rasterize vector CJK directly using `stb_truetype.h` and `HarmonyOS_Sans_SC_Medium.ttf`.
- **Dedicated alpha overlay**: Upstream's F3 debug overlay is only `320×176` opaque `0x00BBGGRR`. A dedicated `1280×896` RGBA8 overlay (`vk/zh_blend.comp`, plus `host_sdl.c` software fallback) eliminates 1x text blur.

## 2. Static Extraction Traps (Recovered +469 Strings)
- Strings live in `/SUBSCR/MSG_BASE.BIN`, `MSG_END.BIN`, `MSG_SUB.BIN`, and **`117/168` `ST_*/ST_*.PAC`** embedded blocks (`SLUS_210.75` holds zero game dialogue).
- **Two `.PAC` offset-table traps**:
  1. Do **not** terminate traversal early when encountering offset `0`;
  2. Several stages (`ST_011`, `ST_021`, `ST_027`, `ST_032`, `ST_037`) use **reused backward-jumping tables** that naive monotonic checks reject.
- Fixing both raised unique English strings from `1,029` to `1,498` (`1,555` total locally with 55 PC Options strings; full script corpora are excluded from this repo).

## 3. Runtime Text Engine & Hook Traps
- **Hook the master entry**: Hook `0x382d30` (`FN_LINE`) instead of `0x384650` (`FN_TEXT`) to catch examine lines, monologues, and cutscenes alike.
- **Chain-forward to avoid overwrites**: Upstream `runtime.c:set_hook` replaces same-address hooks directly. Chain with `keycaps.c` (`keycaps_on_fn_line`) and protect against re-entrancy (`zh_in_prev`).
- **Control codes, paging, highlights & dynamic keys**:
  - `{C:0x02}` multi-page split: raised `MAX_PG` to `128` (covers 40-page cutscenes); `zh_dict_insert()` uses `overwrite=1` so explicit dictionary entries beat auto-split pages; sync `obj+44` typewriter progress and draw vector `▼`.
  - `{C:0x12}` / `{C:0x14}` alignment; `{C:0x0F:XXXX}` option highlight cursor `▶` (bounds-check `p[8..11]` for non-`\0`).
  - `{VAR:n}` runtime variable substitution; `{ACT:n}` captured at `0x13 <idx>` and expanded to `{BTN:<Name>}` (`expanded` buffer enlarged to `2048` B).
  - Alchemy / puzzle glyphs: mapped `MSG_BASE.TEX` `0xCB..0xD3` — Unicode-covered symbols (`☉`/`♂`/`♀`) go straight into the dictionary, while `{0xCF..0xD3}` are drawn via `draw_puzzle_symbol()`.
  - Long diary pages without `{NL}`: auto-wrap at right boundary `ZH_OV_W - 64`.
- **QA lessons**: Enforce strict preservation of `{C:0x02}` / `{C:0x0F:}` / `{C:0x12}` / `{C:0x14}` during batch translation; sanitize stray `{2` typos (`PlayStation{2`, `DUALSHOCK{2`) and keep item names consistent.

## 4. Widescreen, Optical Sizing & Vulkan Pitfalls
- **Constant `-63 px` widescreen left drift**: True widescreen scaling center is `cx = gs_wide_disp_w() * 0.5 = 320` (not `256`). With `wide_k = 0.8040`, the CJK layer aligns accurately with native boxes.
- **Optical height**: Measure `'国'` visible ink height with `stbtt_GetCodepointBox` (`target_ink_h = size * 2.0 * 1.00`) to match native English cap height.
- **EE/UI thread safety**: `gsvk_present()` runs on the UI thread while hooks run on the EE thread. Use a mutex double-buffer committed at `0x1b86a0` (`frame_begin`).
- **Three Vulkan pitfalls**:
  1. `fimg[2]` needs `VK_IMAGE_USAGE_TRANSFER_DST_BIT` (otherwise non-FSR blit violates usage flags);
  2. `zbuf` requires `NFR` triple-buffering indexed by frame slot `f` to avoid DMA races;
  3. Fix `alpha == 0` mistakenly bumped to `128`, which caused a 1-frame white flash on fades.

## 5. Image-Based Title Screen (Bypassing Text Hooks)
- `PRESS START BUTTON` uses `TITLE.TEX` rather than `FN_TEXT`. Hooking `0x1bb010` (`TITLE_BACK.BIN` upload) safely renders a centered top-bar line that clears the logo and copyright notice and auto-hides inside `options.c` (disable with `HG_ZH_CREDIT=0`).

## 6. Portable Launcher & SSD Care
- [../tools/launcher_zh.c](../tools/launcher_zh.c) anchors `app\`, `iso\`, `zh_cn\`, `saves\`, and `hg.ini` to the executable directory via `GetModuleFileNameW` — zero absolute paths and zero writes to `C:`.
- Large disc files use NTFS hardlinks to avoid unnecessary SSD duplication.

## 7. Future Android Port Notes (Snapdragon 865 / Android 13)
- Allow `VK_SUBOPTIMAL_KHR` through under Android `IDENTITY preTransform` instead of setting `sc_stale = 1`.
- Add `sched_call_on_main_stack` for ARM64 fiber JNI.
- The standalone `1280×896` RGBA8 overlay is ready to reuse cleanly on high-DPI mobile screens.
