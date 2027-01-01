# 补丁说明与应用指南（`patches/`）

**简体中文** | [English](README.en.md)

> [!IMPORTANT]
> **许可说明**：本目录下的 `hg_zh_mvp.patch` 与 `files/` 为针对 GPL-3.0 上游项目 [`N900x4/HauntingGround-Recomp-Project`](https://github.com/N900x4/HauntingGround-Recomp-Project) 的衍生补丁与新增源码，**沿用上游 GPL-3.0 许可**。

## 一、基准版本与内容清单

- **上游基准提交**：`1db0f0c`（`N900x4/HauntingGround-Recomp-Project`，`main`）
- **文件清单**：
  - `hg_zh_mvp.patch`（`353` 行）：修改 `recomp/Makefile`、`recomp/game/keycaps.c`、`recomp/game/options.c`、`recomp/gs.c`、`recomp/gsvk.c`、`recomp/host_sdl.c`、`recomp/overrides.c`、`recomp/runtime.c`。
  - `files/game/zh_text.h`、`files/game/zh_text.c`：`FN_LINE (0x382d30)` 主机侧拦截、链式转发、双缓冲、多页 `{C:0x02}` 与 `{ACT:n}` 动态按键展开。
  - `files/game/zh_render.c`：`stb_truetype.h` 矢量渲染、`1280×896` RGBA8 覆盖层、谜题符号自绘、右边界自动折行与顶部署名。
  - `files/vk/zh_blend.comp`：Vulkan compute shader Alpha 混合着色器。
  - `files/play_zh.bat`：开发调试用全相对路径启动脚本。

## 二、应用步骤

1. 在本地克隆上游仓库并检出基准提交：
   ```bash
   git clone https://github.com/N900x4/HauntingGround-Recomp-Project.git
   cd HauntingGround-Recomp-Project
   git checkout 1db0f0c
   ```
2. 拷贝新增文件并准备单头文件依赖 **`stb_truetype.h`**（本仓库不代为打包第三方库，请从 [`nothings/stb`](https://github.com/nothings/stb) 取得并放置于 `recomp/third_party/stb_truetype.h`）：
   - 将 `patches/files/game/*` 拷贝至 `recomp/game/`
   - 将 `patches/files/vk/zh_blend.comp` 拷贝至 `recomp/vk/`
   - 将 `patches/files/play_zh.bat` 拷贝至 `recomp/`
3. 预检并应用补丁：
   ```bash
   git apply --check /path/to/patches/hg_zh_mvp.patch
   git apply /path/to/patches/hg_zh_mvp.patch
   ```
4. 使用 **MSYS2 UCRT64**（GCC、`make`、`glslangValidator`、`vulkan-headers`/`vulkan-loader`、`sdl2-compat`）在 `recomp/` 执行编译：
   ```bash
   cd recomp && make -j4
   ```
   （已验证编译 `exit 0`、零新增警告，生成 `recomp/hgboot.exe` 与 5 个 SPIR-V shader 头文件。）
5. 运行前自备：
   - 美版 `SLUS-21075` v1.01 已校验解包文件放于 `recomp/iso/`；
   - `HarmonyOS_Sans_SC_Medium.ttf` 与本地生成/翻译的 `dict.tsv` 放于 `recomp/zh_cn/`；
   - 如需极简单 exe 便携目录布局，用 MinGW 编译 `../tools/launcher_zh.c` 为 `HauntingGround.exe` 并放入 `dist/`。

## 三、常用运行时环境变量

| 变量名 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `HG_ZH_ENABLE` | `1` | 设为 `0` 临时关闭中文拦截，回退原版英文对照 |
| `HG_ZH_DUMP` | `0` | 设为 `1` 开启精确去重运行时抓词，追加写入 `zh_captured.tsv` |
| `HG_ZH_DUAL` | `0` | 设为 `1` 开启双语对照调试 |
| `HG_ZH_CREDIT` | `1` | 设为 `0` 关闭标题画面顶部黑边署名 |
| `HG_ZH_DICT` | `zh_cn/dict.tsv` | 自定义中英对照词典路径 |
| `HG_ZH_FONT` | `zh_cn/HarmonyOS_Sans_SC_Medium.ttf` | 自定义 TTF 字体路径 |
