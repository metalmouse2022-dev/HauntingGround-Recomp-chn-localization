# 《狂城丽影》PC 静态重编译汉化实战经验总结

**简体中文** | [English](EXPERIENCE.en.md)

> 状态：PC 加强版已**实机验证通过**。  
> 上游基线：`N900x4/HauntingGround-Recomp-Project`（HEAD `1db0f0c`，美版 `SLUS-21075` v1.01）。  
> 对应补丁：[../patches/hg_zh_mvp.patch](../patches/hg_zh_mvp.patch) · 源码副本：[../patches/files/](../patches/files/)

## 1. 核心架构：零改原盘 + 主机侧 Hook + 独立高清中文层
- **不改原盘、不解包重封 ISO/CVM**：运行期拦截 EE 文本入口，查本地 `zh_cn/dict.tsv` 替换译文。
- **绕开民间中文盘私有编码**：日版民间中文版 `SLPM-65913` 使用自定义 `.TEX` 字库页编码（`0x1A..0x1D`），仅作参考；主方案直接用 `stb_truetype.h` 加载开源矢量字体 `HarmonyOS_Sans_SC_Medium.ttf`。
- **独立透明覆盖层**：原 F3 覆盖层仅 `320×176` `0x00BBGGRR` 不透明 blit；新增 `1280×896` RGBA8 Alpha 混合中文覆盖层（`vk/zh_blend.comp`），天然规避 PS2 1x 糊字，同时留给 `host_sdl.c` 软件渲染回退。

## 2. 静态提取独有坑（找回 469 条漏网文本）
- 文本分布在 `/SUBSCR/MSG_BASE.BIN`、`MSG_END.BIN`、`MSG_SUB.BIN` 及 **`117/168` 个 `ST_*/ST_*.PAC`** 内嵌消息段（`SLUS_210.75` 内无游戏台词）。
- **PAC 偏移表两大陷阱**：
  1. 遇到偏移 `0` 不可提前中止遍历；
  2. 部分关卡（`ST_011`/`ST_021`/`ST_027`/`ST_032`/`ST_037`）使用**回跳复用的偏移表**，不可误拒。
- 修复后去重有效英文从 `1,029` 增至 `1,498` 条；加上 55 条 PC 增强设置/按键提示，本地合并词典共 `1,555` 条（本仓库仅提供术语表、PC 设置词表与脱敏示例）。

## 3. 运行时文本引擎与 Hook 陷阱
- **必须挂总入口而非子入口**：改挂 `0x382d30`（`FN_LINE`）而非 `0x384650`（`FN_TEXT`），覆盖调查、床单独白、过场等全部通道。
- **链式转发防覆盖**：上游 `runtime.c:set_hook` 会直接覆盖同地址 Hook，必须与 `keycaps.c`（`keycaps_on_fn_line`）链式转发，并加防重入标志 `zh_in_prev`。
- **控制码与多页/高亮/变量**：
  - `{C:0x02}` 多页切分：`MAX_PG` 扩至 `128`（覆盖 40 页超长过场），`zh_dict_insert()` 使用 `overwrite=1` 让显式词条优先覆盖自动拆页；同步 `obj+44` 打字机进度并矢量绘制翻页提示 `▼`。
  - `{C:0x12}`/`{C:0x14}` 对齐；`{C:0x0F:XXXX}` 选项高亮光标 `▶`（解析必做 `p[8..11]` 非 `\0` 边界检查）。
  - `{VAR:n}` 运行时变量代入；`{ACT:n}` 在 `0x13 <idx>` 捕获动作按键并展开为 `{BTN:<Name>}`（`expanded` 缓冲扩至 `2048` B）。
  - 炼金/谜题符号：对照美版 `MSG_BASE.TEX` 字形 `0xCB..0xD3`，字体原生支持的 `☉`/`♂`/`♀` 直接入库，`{0xCF..0xD3}`（土星/木星/胶片旋钮）由 `draw_puzzle_symbol()` 矢量绘制。
  - 无 `{NL}` 的长日记：在 `ZH_OV_W - 64` 处做右边界自动折行。
- **批翻质量要点**：强制校验 `{C:0x02}`/`{C:0x0F:}`/`{C:0x12}`/`{C:0x14}` 控制码；清洗 `PlayStation{2`/`DUALSHOCK{2` 之类字面 `{2` 错译，统一 `板钥匙` 等高频道具名。

## 4. 宽屏、字号与 Vulkan 渲染避坑
- **宽屏恒定左偏 `-63 px` 根因**：真宽屏缩放中心是 `cx = gs_wide_disp_w() * 0.5 = 320` 而非 `256`，修正后 `wide_k = 0.8040` 下中文层与原版框体精确重合。
- **光学字号与垂直居中**：用 `stbtt_GetCodepointBox` 实测 `'国'` 可见高度对齐原版英文字高（`target_ink_h = size * 2.0 * 1.00`）。
- **EE/UI 线程安全**：`gsvk_present()` 在 UI 线程、游戏 Hook 在 EE 线程，渲染队列采用互斥锁双缓冲并在 `0x1b86a0`（`frame_begin`）提交快照。
- **Vulkan 三大暗坑**：
  1. `fimg[2]` 必须补 `VK_IMAGE_USAGE_TRANSFER_DST_BIT`（否则非 FSR 路径 blit 违规）；
  2. `zbuf` 改为 `NFR` 三缓冲按帧槽 `f` 偏移，消除 DMA 竞态；
  3. 淡入淡出时修复 `alpha == 0` 被误抬到 `128` 导致的 1 帧白闪。

## 5. 图片标题署名（非文本渲染通道）
- `PRESS START BUTTON` 画面使用 `TITLE.TEX` 图片而非 `FN_TEXT`：改挂 `0x1bb010`（`TITLE_BACK.BIN` 每帧上传）绘制顶部黑边居中安全单行署名，避开原版版权行与 Logo，并在 `options.c` 打开设置页时自动避让（`HG_ZH_CREDIT=0` 可关）。

## 6. 绿色便携启动器与护盘策略
- 根目录极简启动壳 [../tools/launcher_zh.c](../tools/launcher_zh.c)：用 `GetModuleFileNameW` 将 `app\`、`iso\`、`zh_cn\`、`saves\`、`hg.ini` 全部锚定到 exe 同目录，零绝对路径、零 C 盘写入。
- 大体积镜像文件全程使用 NTFS 硬链接零额外占盘。

## 7. 未来 Android 移植备忘（骁龙 865 / Android 13）
- `gsvk.c` 的 `VK_SUBOPTIMAL_KHR -> sc_stale = 1` 在安卓 `IDENTITY preTransform` 下需放行。
- ARM64 纤程 JNI 需补 `sched_call_on_main_stack`。
- 独立 `1280×896` RGBA8 中文层已天然规避高分屏 1x 糊字，可直接复用。
