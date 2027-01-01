#ifndef GAME_ZH_TEXT_H
#define GAME_ZH_TEXT_H
#include <stdint.h>

#define ZH_MAX_CMDS 256
#define ZH_OV_W     1280
#define ZH_OV_H     896
#define ZH_CENTER_X (-9999)

typedef struct {
    int x, y, size, height;
    int cx, box_w;          /* 原版 obj+26 与 obj+30，用于 {C:0x12} 居中与 {C:0x14} 右对齐 */
    uint32_t colour, alpha, prio;
    uint32_t text_obj;
    int visible_chars;
    int8_t choice_sel;      /* obj+16==2 时为 obj+72 当前选中项索引，否则 -1 */
    uint8_t show_wait_arrow;/* 到达 {C:0x02} 且非打字/非选择态时显示翻页提示 ▼ */
    const char *utf8;
    char expanded[2048];
    uint8_t has_expanded;
} ZhDrawCmd;

/* Hook & queue API (zh_text.c) */
void zh_text_init(void);
void zh_text_commit_frame(void);
int  zh_text_snapshot(ZhDrawCmd *dst, int max_cmds, uint64_t *out_seq);
const char *zh_text_default_font_path(void);

/* Rasterizer & overlay API (zh_render.c) */
const uint32_t *zh_overlay_build(int *out_w, int *out_h, uint64_t *out_ver);
void zh_overlay_paint_rgba(uint32_t *dst, int dw, int dh, double display_aspect);

#endif
