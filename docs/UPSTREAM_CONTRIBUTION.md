# 向上游 `N900x4/HauntingGround-Recomp-Project` 提交回馈评估

**简体中文** | [English](UPSTREAM_CONTRIBUTION.en.md)

> **上游仓库**：[`N900x4/HauntingGround-Recomp-Project`](https://github.com/N900x4/HauntingGround-Recomp-Project)（GPL-3.0，当前已知活跃 Issue 包含 **#5 俄语本地化需求**、**#7 便携化需求**）。  
> **说明**：向下游自建仓库发布请用中英双语 + `MITNC-1.1`；若实际向上游提 PR / Issue / Commit，请**仅使用英文**并遵循上游 **GPL-3.0** 协议，不含个人署名 Hook。

## 一、强烈推荐向上游提交（高价值、低争议）

| 候选内容 | 对应上游痛点 | 拆包与提交建议 |
| :--- | :--- | :--- |
| **1. 通用 UTF-8 / TTF / TSV 多语言覆盖层框架**（`zh_text.h/c` + `zh_render.c` + `vk/zh_blend.comp` + `keycaps_on_fn_line` 链式转发） | **Issue #5**（俄语等非拉丁语系本地化） | 将模块重命名为语言无关的 `i18n_overlay`（或 `l10n`），移除硬编码的中文标题署名 Hook（`0x1bb010`）与 `zh_cn/` 默认路径，支持任意 `.ttf` + `.tsv`（俄语西里尔字母、简繁中文、日韩语均开箱即用）。 |
| **2. Vulkan / 渲染器与宽屏精确修复**（`fimg[2]` 补 `VK_IMAGE_USAGE_TRANSFER_DST_BIT`、`zbuf` `NFR` 三缓冲防 DMA 竞态、宽屏缩放中心 `cx = gs_wide_disp_w() * 0.5`、`alpha == 0` 白闪修复） | 稳定性 / 宽屏 UI 偏移 / Vulkan 校验合规 | **最适合作为独立小 PR 先行提交**，改动极小、收益明确、零版权风险、不依赖任何翻译文件。 |
| **3. 便携路径锚定 `host_exe_dir()` 与环境变量开关**（`GetModuleFileNameW`） | **Issue #7**（便携模式需求） | 独立 PR，使 `iso/`、`hg.ini`、`saves/` 与外部语言包均可相对 exe 目录解析，不污染用户系统目录。 |
| **4. 文本控制码与 `.PAC` 解析经验文档** | 社区多语言开发者协作 | 可先开一篇英文 Issue / Discussion 分享 `FN_LINE (0x382d30)`、`{C:0x02}`/`{C:0x0F:}`/`{ACT:n}`、`MSG_BASE.TEX` 符号及 `.PAC` 回跳偏移表的逆向结论，与作者确认 PR 拆分方向。 |

## 二、有条件可提交（需先与作者确认策略）

| 候选内容 | 风险与处理建议 |
| :--- | :--- |
| **PC 增强版设置菜单翻译（`i18n/pc_extra.tsv`）** | 这 55 条文本全部源自上游开源 `options.c` / `settings.c`（**不含任何 Capcom 剧情台词**），版权风险极低，可作为多语言示例随 PR 提交（建议改成上游认可的 `lang/zh_CN/options.tsv`）。 |
| **完整游戏剧情中文翻译（本地 `dict.tsv`，1,555 条）** | 本地 `dict.tsv` 以**明文英文原文**作为键，直接提 PR 会把 Capcom 版权台词带进 GPL-3.0 仓库！若作者希望托管社区翻译包，建议**改用消息 ID 或 SHA-256/CRC32 哈希键**（`hash\t译文`），或者仅在外部语言包仓库分发、上游仅收加载器代码。 |

## 三、明确不适合提交回上游

- 标题画面个人署名 Hook（`0x1bb010`、`HG_ZH_CREDIT`）与中文发布文案；
- 个人 API 批量初翻脚本（`tools/api_translate_batch.py`）；
- 本机 `HarmonyOS_Sans_SC_Medium.ttf` 字体二进制（体积 ~8 MB，且应由用户自备或走包管理）；
- 任何 `.iso`、`.chd`、`DATA.CVM`、`SLUS_210.75` 或测试存档。

## 四、推荐推进顺序

1. **PR 1（最小纯修复）**：Vulkan `TRANSFER_DST` + `zbuf` 三缓冲 + `cx = gs_wide_disp_w() * 0.5` + `alpha == 0` 修复；
2. **PR 2（便携路径）**：`host_exe_dir()` 相对路径支持（关联 Issue #7）；
3. **Issue / Discussion（先沟通）**：向作者汇报通用 UTF-8/TTF/TSV 覆盖层框架（关联 Issue #5），确认命名、哈希键格式与 `pc_extra.tsv` 收录方式后再提 **PR 3**。
