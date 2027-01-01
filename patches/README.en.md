# Patch Guide (`patches/`)

[简体中文](README.md) | **English**

> [!IMPORTANT]
> **License notice**: `hg_zh_mvp.patch` and `files/` are derived modifications targeting the GPL-3.0 upstream repository [`N900x4/HauntingGround-Recomp-Project`](https://github.com/N900x4/HauntingGround-Recomp-Project) and remain licensed under **GPL-3.0**.

## 1. Baseline & Contents

- **Upstream base commit**: `1db0f0c` (`N900x4/HauntingGround-Recomp-Project`, `main`)
- **Files**:
  - `hg_zh_mvp.patch` (`353` lines): updates `recomp/Makefile`, `recomp/game/keycaps.c`, `recomp/game/options.c`, `recomp/gs.c`, `recomp/gsvk.c`, `recomp/host_sdl.c`, `recomp/overrides.c`, `recomp/runtime.c`.
  - `files/game/zh_text.h`, `files/game/zh_text.c`: `FN_LINE (0x382d30)` master hook, chained forwarding, mutex double-buffer, `{C:0x02}` multi-page splitting, and `{ACT:n}` dynamic button expansion.
  - `files/game/zh_render.c`: `stb_truetype.h` rasterizer, `1280×896` RGBA8 overlay, vector puzzle symbols, right-edge auto-wrap, and title credit bar.
  - `files/vk/zh_blend.comp`: Vulkan compute shader for alpha blending.
  - `files/play_zh.bat`: relative-path Windows dev launch script.

## 2. How to Apply & Build

1. Clone upstream and check out the base commit:
   ```bash
   git clone https://github.com/N900x4/HauntingGround-Recomp-Project.git
   cd HauntingGround-Recomp-Project
   git checkout 1db0f0c
   ```
2. Copy the added files and supply **`stb_truetype.h`** from [`nothings/stb`](https://github.com/nothings/stb) into `recomp/third_party/stb_truetype.h`:
   - Copy `patches/files/game/*` → `recomp/game/`
   - Copy `patches/files/vk/zh_blend.comp` → `recomp/vk/`
   - Copy `patches/files/play_zh.bat` → `recomp/`
3. Check and apply the patch:
   ```bash
   git apply --check /path/to/patches/hg_zh_mvp.patch
   git apply /path/to/patches/hg_zh_mvp.patch
   ```
4. Build under **MSYS2 UCRT64** (GCC, `make`, `glslangValidator`, `vulkan-headers`/`vulkan-loader`, `sdl2-compat`):
   ```bash
   cd recomp && make -j4
   ```
   (Verified exit 0 with zero new warnings, producing `recomp/hgboot.exe` and the SPIR-V headers.)
5. Runtime inputs (supply your own):
   - Verified US `SLUS-21075` v1.01 extracted disc files in `recomp/iso/`;
   - `HarmonyOS_Sans_SC_Medium.ttf` and your local `dict.tsv` in `recomp/zh_cn/`;
   - Optionally compile `../tools/launcher_zh.c` as `HauntingGround.exe` for the minimal portable folder layout.

## 3. Useful Runtime Environment Variables

| Variable | Default | Purpose |
| :--- | :--- | :--- |
| `HG_ZH_ENABLE` | `1` | Set to `0` to bypass localization and show original English |
| `HG_ZH_DUMP` | `0` | Set to `1` to dump deduplicated runtime strings into `zh_captured.tsv` |
| `HG_ZH_DUAL` | `0` | Set to `1` for bilingual debug display |
| `HG_ZH_CREDIT` | `1` | Set to `0` to hide the top-bar title-screen credit |
| `HG_ZH_DICT` | `zh_cn/dict.tsv` | Custom TSV dictionary path |
| `HG_ZH_FONT` | `zh_cn/HarmonyOS_Sans_SC_Medium.ttf` | Custom TTF font path |
