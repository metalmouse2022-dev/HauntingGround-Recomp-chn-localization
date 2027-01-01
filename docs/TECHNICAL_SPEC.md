# 技术规格书：`SLUS_210.75` 文本引擎与 `DATA.CVM` 结构

**简体中文** | [English](TECHNICAL_SPEC.en.md)

> **源码基准**：`N900x4/HauntingGround-Recomp-Project`（v0.1 / v0.2 测试版，`1db0f0c`，GPL-3.0）  
> **参考上游文档**：`docs/options-menu.md`、`docs/building.md`、`docs/textures.md`、`recomp/game/keycaps.c`

## 一、光盘镜像与校验规格

### 1. 必选主盘（唯一受支持版本）
- **版本**：*Haunting Ground*（PS2 北美版，NTSC-U，**`SLUS-21075` v1.01**），未压缩纯 `.iso`。
- **官方校验值**（源自上游 `tools/release/disc.json`）：
  - `SLUS_210.75`：`3,650,608` bytes，SHA-256 = `3b374d53a499d2c17b205274ee9eb34280768f294f970ebf6ae6731f6a2dacb8`
  - `DATA.CVM`：`1,577,156,608` bytes，SHA-256 = `308f99c32f65f72f649a978956379433d13ba2e26b8f654b1385fb651bac658c`
- **注意**：欧版（`SLES-52877`）与日版（`Demento`, `SLPM-65913`）可执行文件布局不同，**不可作为主盘**。

### 2. 参考盘说明（可选，仅作译文校对参考）
- 民间日版简体中文版（`SLPM-65913`）使用自定义 `.TEX` 字库页编码（`0x1A..0x1D`），不可替换美版 `DATA.CVM`。

## 二、`DATA.CVM` 容器与文本分布

- **容器格式**：CRI CVM，头部占 3 个扇区（`3 × 2048 = 6144` 字节）；偏移 `0x1800` 起为标准 **ISO9660** 文件系统（PVD 位于内部扇区 16，即文件偏移 `(16 + 3) × 2048`）。
- **运行时挂载**：上游 `recomp/hle.c` 与 `recomp/iop_kernel.c` 将 `game/DATA.CVM` 映射到虚拟扇区 `CVM_LSN = 0x1000`（支持环境变量 `HG_CVM`）。
- **已验证文本路径**：
  - `/SUBSCR/MSG_BASE.BIN`：429 条（130 条有效非空英文）。
  - `/SUBSCR/MSG_SUB.BIN`：1,034 条（988 条有效非空英文）。
  - `/SUBSCR/MSG_END.BIN`：47 条（30 条有效非空英文）。
  - `ST_*/ST_*.PAC`：`117/168` 个关卡包内嵌消息段（`SLUS_210.75` 主程序内无游戏台词）。
  - `/SUBSCR/MSG_BASE.TEX` 等：4-bit 索引色（`PSM=0x14`）原版拉丁字库与特殊谜题符号 `0xCB..0xD3`。

## 三、美版 `SLUS_210.75` 文本引擎精确地址表

| 符号 / 常量 | 虚拟地址 | 作用与参数签名 |
| :--- | :--- | :--- |
| `FN_TEXT` | `0x384650` | 顶层绘制入口：`void fn(text_obj, x, y, colour, str_ptr, alpha, prio, size, [sp] height)`；基于 `512 × 448` 逻辑画布（显示拉伸为 `640 × 448`）。 |
| `FN_LINE` | **`0x382d30`** | **唯一单行总入口**：`void fn(text_obj)`；读取 `obj+0x28`（字符串指针）与 `obj+0x2c`（打字机进度 `u16`）。**推荐 Hook 点。** |
| `FN_WIDTH` | `0x382730` | 计算行宽：`u32 fn(text_obj, walk_blk)`。 |
| `FN_GLYPH` | `0x381bb0` | 绘制单字符：`void fn(text_obj, x, y, size, h, colour, char_ptr)`。 |
| `FN_MSG_GET` | `0x384b00` | 根据消息 ID 获取文本：`void fn(text_obj, msg_id)`。 |
| `FN_PARSE` | `0x3821f0` | 内部字符串步进解析器。 |
| `BANKS` | `0x1991ec0` | 语言消息库指针数组。 |
| `VARS` | `0x1991ed0` | `0x08 n` 动态变量槽（每槽 32 字节）。 |
| `BUTTONS` | `0x1991f50` | `0x13 n` 手柄按键宏槽（每槽 8 字节）。 |
| `LANG` | `0x47b350` | 当前语言索引（`u8`）。 |
| `WIDTH_TABLE` | `0x44ad00` | 单字节字宽与纵移表：`width = 16 - (b >> 4)`，`y_shift = b & 15`。 |
| `DLIST` | `0x44e4f0` | 显示列表管理器。 |
| `FRAME_BEGIN` | `0x1b86a0` | 每帧开始点（提交双缓冲中文绘制快照）。 |
| `TITLE_BACK` | `0x1bb010` | `TITLE_BACK.BIN` 每帧上传点（用于图片标题页署名避让）。 |

### 核心控制码规格
- `0x00`：字符串结束（嵌套调用栈内返回上一层）。
- `0x01`：换行（导出键 `{NL}`）。
- `0x02`：分页符（导出键 `{C:0x02}`，需同步打字机进度与翻页提示 `▼`）。
- `0x03 <c> <g> 0x04`：按键图标（`0xc0`=○, `0xc1`=△, `0xc2`=□, `0xc3`=×, `0xc4`=L1, `0xc5`=L2, `0xc6`=R1, `0xc7`=R2, `0xc8`=Select, `0xc9`=Start）。
- `0x05` / `0x06`：空操作（被上游 `keycaps.c` 借用为键盘键帽起止标记）。
- `0x08 <idx>`：动态变量槽（导出键 `{VAR:n}`）。
- `0x0F <4B>`：选项高亮/光标控制（导出键 `{C:0x0F:XXXX}`，解析必做边界检查）。
- `0x11 <hi> <lo>`：跳转消息 ID（`0x8000` 置位强制取 `lang=0`）。
- `0x12` / `0x14`：对齐控制（导出键 `{C:0x12}` / `{C:0x14}`）。
- `0x13 <idx>`：动作按键宏（导出键 `{ACT:n}`，运行时展开为 `{BTN:<Name>}`）。
- `0x15 <hi> <lo>`：带返回栈调用消息 ID。

## 四、主机侧高清渲染管线与贴图替换锚点

1. **EE 线程捕获**（`recomp/game/zh_text.c`）：拦截 `FN_LINE (0x382d30)`（链式转发 `keycaps_on_fn_line`），展开控制码并查 `zh_cn/dict.tsv`，命中则写入互斥锁双缓冲队列并返回 `1` 跳过原英文绘制。
2. **坐标与宽屏映射**：逻辑画布 `512 × 448` 映射至 `640 × 448` 安全区；宽屏下取真实中心 `cx = gs_wide_disp_w() * 0.5 = 320`，确保中文字层与原版文本框严格对齐。
3. **光栅化与合成**（`recomp/game/zh_render.c` + `recomp/vk/zh_blend.comp`）：`stb_truetype.h` 输出 `1280 × 896` RGBA8 透明层，经 Vulkan compute shader（及 `host_sdl.c` 软件回退）Alpha 混合输出。
4. **增强版设置菜单**（`recomp/game/options.c`）：11 行新增 PC 设置项同样经文本引擎绘制，收录进词典即可自动汉化（词表见 `../i18n/pc_extra.tsv`）。
5. **图片类文字**：上游自带 `recomp/hdtex.c` 高清贴图替换机制（`<texel_crc32>_<clut_crc32>.png`），如需汉化标题 Logo 等 `.TEX` 图片无需修改 `DATA.CVM`。
