# Upstream Contribution Assessment (`N900x4/HauntingGround-Recomp-Project`)

[简体中文](UPSTREAM_CONTRIBUTION.md) | **English**

> **Upstream repository**: [`N900x4/HauntingGround-Recomp-Project`](https://github.com/N900x4/HauntingGround-Recomp-Project) (GPL-3.0; active open issues include **#5 Russian localization** and **#7 portable mode**).  
> **Note**: Upstream PRs, Issues, and Commits should be written in **English only**, follow **GPL-3.0**, and omit personal credit hooks.

## 1. Strongly Recommended Upstream PRs (High Value, Zero Copyright Risk)

| Candidate | Upstream Need | Packaging Guidance |
| :--- | :--- | :--- |
| **1. Generic UTF-8 / TTF / TSV localization overlay framework** (`zh_text.h/c`, `zh_render.c`, `vk/zh_blend.comp`, `keycaps_on_fn_line` chaining) | **Issue #5** (Russian & non-Latin localization) | Rename to a language-neutral `i18n_overlay`, strip the personal title credit hook (`0x1bb010`) and hard-coded `zh_cn/` paths, and accept any `.ttf` + `.tsv` (supports Cyrillic, CJK, etc.). |
| **2. Rendering, Vulkan & widescreen bug fixes** (`VK_IMAGE_USAGE_TRANSFER_DST_BIT` on `fimg[2]`, `NFR` triple-buffered `zbuf`, true widescreen center `cx = gs_wide_disp_w() * 0.5`, `alpha == 0` fade flash fix) | Vulkan validation, DMA safety & widescreen alignment | **Best first PR**: tiny diff, clear technical win, zero translation or copyright dependencies. |
| **3. Portable `host_exe_dir()` resolution** (`GetModuleFileNameW`) | **Issue #7** (portable layout) | Small standalone PR anchoring `iso/`, `hg.ini`, `saves/`, and optional language packs beside the executable. |
| **4. Text-engine & `.PAC` findings write-up** | Community localization authors | Open an English Issue/Discussion sharing `FN_LINE (0x382d30)`, `{C:0x02}`/`{C:0x0F:}`/`{ACT:n}`, `MSG_BASE.TEX` symbols, and `.PAC` backward-table findings before submitting larger PRs. |

## 2. Conditional Candidates (Discuss With Maintainer First)

| Candidate | Consideration |
| :--- | :--- |
| **Enhanced Options UI translations (`i18n/pc_extra.tsv`)** | These 55 strings belong to upstream's own open-source `options.c` / `settings.c` (zero Capcom story text). Low risk to ship as a sample localization file (e.g. `lang/zh_CN/options.tsv`). |
| **Full story translation (local `dict.tsv`, 1,555 entries)** | Local `dict.tsv` keys on **plaintext English Capcom dialogue**, which should not be committed directly to a GPL-3.0 repo. If upstream wants community translation packs, switch keys to **message IDs or SHA-256/CRC32 hashes** (`hash\ttranslation`) or keep the loader upstream and packs downstream. |

## 3. Do NOT Submit Upstream

- Personal credit hook (`0x1bb010`, `HG_ZH_CREDIT`) and downstream release notices;
- Personal API batch-translation helper (`tools/api_translate_batch.py`);
- Bundled `HarmonyOS_Sans_SC_Medium.ttf` font binary (~8 MB — let users supply their own);
- Any `.iso`, `.chd`, `DATA.CVM`, `SLUS_210.75`, or test save files.

## 4. Suggested PR Sequence

1. **PR 1 (fixes only)**: Vulkan `TRANSFER_DST` + `zbuf` triple-buffer + `cx = gs_wide_disp_w() * 0.5` + `alpha == 0` fix;
2. **PR 2 (portability)**: `host_exe_dir()` relative paths (references Issue #7);
3. **Discussion → PR 3 (i18n loader)**: Propose the generic UTF-8/TTF/TSV overlay (references Issue #5), align on module naming, hash-keyed dictionaries, and optional `options.tsv` inclusion.
