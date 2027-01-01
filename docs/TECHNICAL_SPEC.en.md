# Technical Specification: `SLUS_210.75` Text Engine & `DATA.CVM`

[简体中文](TECHNICAL_SPEC.md) | **English**

> **Upstream baseline**: `N900x4/HauntingGround-Recomp-Project` (v0.1 / v0.2 beta, `1db0f0c`, GPL-3.0)  
> **Upstream references**: `docs/options-menu.md`, `docs/building.md`, `docs/textures.md`, `recomp/game/keycaps.c`

## 1. Supported Disc Image & Hashes

### Required Base Disc (Only Supported Version)
- **Release**: *Haunting Ground* (PS2 North America, NTSC-U, **`SLUS-21075` v1.01**), uncompressed plain `.iso`.
- **Expected SHA-256** (from upstream `tools/release/disc.json`):
  - `SLUS_210.75`: `3,650,608` bytes, SHA-256 = `3b374d53a499d2c17b205274ee9eb34280768f294f970ebf6ae6731f6a2dacb8`
  - `DATA.CVM`: `1,577,156,608` bytes, SHA-256 = `308f99c32f65f72f649a978956379433d13ba2e26b8f654b1385fb651bac658c`
- **Note**: European (`SLES-52877`) and Japanese (*Demento*, `SLPM-65913`) builds have different executable layouts and are **not** supported as base discs.

### Fan-TL Reference Disc Note (Optional)
- The Japanese fan-translated build (`SLPM-65913`) uses custom `.TEX` glyph-page encoding (`0x1A..0x1D`) and cannot replace US `DATA.CVM`.

## 2. `DATA.CVM` Container & Text Layout

- **Container**: CRI CVM with a 3-sector header (`3 × 2048 = 6144` bytes). A standard **ISO9660** filesystem begins at offset `0x1800` (PVD at internal sector 16, file offset `(16 + 3) × 2048`).
- **Runtime mount**: Upstream `recomp/hle.c` and `recomp/iop_kernel.c` mount `game/DATA.CVM` at virtual sector `CVM_LSN = 0x1000` (overridable via `HG_CVM`).
- **Verified text locations**:
  - `/SUBSCR/MSG_BASE.BIN`: 429 entries (130 non-empty).
  - `/SUBSCR/MSG_SUB.BIN`: 1,034 entries (988 non-empty).
  - `/SUBSCR/MSG_END.BIN`: 47 entries (30 non-empty).
  - `ST_*/ST_*.PAC`: embedded message blocks across `117/168` level packs (`SLUS_210.75` itself holds no game dialogue).
  - `/SUBSCR/MSG_BASE.TEX`, etc.: 4-bit indexed (`PSM=0x14`) Latin glyphs plus puzzle symbols `0xCB..0xD3`.

## 3. US `SLUS_210.75` Text Engine Address Table

| Symbol / Constant | Virtual Addr | Role & Signature |
| :--- | :--- | :--- |
| `FN_TEXT` | `0x384650` | Top-level draw entry: `void fn(text_obj, x, y, colour, str_ptr, alpha, prio, size, [sp] height)`; `512 × 448` logical canvas (stretched to `640 × 448`). |
| `FN_LINE` | **`0x382d30`** | **Sole master line-draw entry**: `void fn(text_obj)`; reads `obj+0x28` (string ptr) and `obj+0x2c` (typewriter count `u16`). **Preferred hook point.** |
| `FN_WIDTH` | `0x382730` | Line width calculation: `u32 fn(text_obj, walk_blk)`. |
| `FN_GLYPH` | `0x381bb0` | Single-glyph emitter: `void fn(text_obj, x, y, size, h, colour, char_ptr)`. |
| `FN_MSG_GET` | `0x384b00` | Lookup string by message ID: `void fn(text_obj, msg_id)`. |
| `FN_PARSE` | `0x3821f0` | Internal string stepper/parser. |
| `BANKS` | `0x1991ec0` | Per-language message bank pointer table. |
| `VARS` | `0x1991ed0` | `0x08 n` dynamic variable slots (32 bytes each). |
| `BUTTONS` | `0x1991f50` | `0x13 n` controller button macro slots (8 bytes each). |
| `LANG` | `0x47b350` | Current language index (`u8`). |
| `WIDTH_TABLE` | `0x44ad00` | Single-byte width/y-shift table: `width = 16 - (b >> 4)`, `y_shift = b & 15`. |
| `DLIST` | `0x44e4f0` | Display list manager. |
| `FRAME_BEGIN` | `0x1b86a0` | Per-frame commit point for double-buffered overlay snapshot. |
| `TITLE_BACK` | `0x1bb010` | `TITLE_BACK.BIN` upload point (used for image-based title-screen handling). |

### Key Control Codes
- `0x00`: End of string (pops nested call stack if active).
- `0x01`: Line break (`{NL}`).
- `0x02`: Page break (`{C:0x02}`; requires typewriter sync and `▼` indicator).
- `0x03 <c> <g> 0x04`: Controller icon (`0xc0`=○, `0xc1`=△, `0xc2`=□, `0xc3`=×, `0xc4`=L1, `0xc5`=L2, `0xc6`=R1, `0xc7`=R2, `0xc8`=Select, `0xc9`=Start).
- `0x05` / `0x06`: No-ops reused by upstream `keycaps.c` as keyboard keycap delimiters.
- `0x08 <idx>`: Dynamic variable slot (`{VAR:n}`).
- `0x0F <4B>`: Option highlight / cursor tag (`{C:0x0F:XXXX}`; bounds-check before parsing).
- `0x11 <hi> <lo>`: Jump to message ID (`0x8000` forces `lang=0`).
- `0x12` / `0x14`: Alignment tags (`{C:0x12}` / `{C:0x14}`).
- `0x13 <idx>`: Action-key macro (`{ACT:n}`, expanded at runtime to `{BTN:<Name>}`).
- `0x15 <hi> <lo>`: Call message ID with return stack.

## 4. Host-Side Overlay Pipeline & Texture Hook

1. **EE-thread capture** (`recomp/game/zh_text.c`): Hooks `FN_LINE (0x382d30)` chained with `keycaps_on_fn_line`, flattens control codes, queries `zh_cn/dict.tsv`, and returns `1` to suppress original English drawing when matched.
2. **Widescreen coordinate mapping**: Logical `512 × 448` maps to the centered `640 × 448` safe area; use real widescreen center `cx = gs_wide_disp_w() * 0.5 = 320` so overlay glyphs stay locked to native boxes.
3. **Rasterization & compositing** (`recomp/game/zh_render.c` + `recomp/vk/zh_blend.comp`): `stb_truetype.h` renders into a `1280 × 896` RGBA8 overlay composited via Vulkan compute shader (plus `host_sdl.c` software fallback).
4. **Enhanced Options UI** (`recomp/game/options.c`): All 11 added PC option rows draw through the same text path and translate automatically via `../i18n/pc_extra.tsv`.
5. **Texture-based text**: Upstream `recomp/hdtex.c` supports `<texel_crc32>_<clut_crc32>.png` replacements for `TITLE.TEX` and other UI bitmaps without modifying `DATA.CVM`.
