/*
 * HauntingGround-Recomp-Project 中文覆盖层光栅化渲染器 (recomp/game/zh_render.c)
 * 使用 stb_truetype.h 加载 HarmonyOS_Sans_SC_Medium.ttf，输出 1280x896 RGBA8 透明层，
 * 供 Vulkan (vk/zh_blend.comp) 与 SDL 软件回退路径共用。
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include "hle.h"
#include "game/zh_text.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/stb_truetype.h"

/* ------------------------------------------------------------------ 字体与字形缓存 */
static unsigned char *font_buf;
static stbtt_fontinfo font_info;
static int font_state;   /* 0 未初始化, 1 就绪, -1 失败 */
static float font_cjk_mid_norm = 0.36f;   /* '中' 字形光学中心相对基线的高度比例 */
static float font_cjk_h_norm = 0.78f;     /* '中' 字形实际可见高度占 em 的比例 */
static pthread_mutex_t ren_mx = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    uint32_t cp;
    int px;
    int w, h, xoff, yoff, adv;
    uint8_t *bmp;
} GlyphSlot;

#define GLYPH_SLOTS 2048
static GlyphSlot gcache[GLYPH_SLOTS];

static uint32_t *ov_rgba;
static uint64_t ov_last_seq = ~0ull;
static uint64_t ov_ver = 0;
static int ov_has_pixels = 0;

static int ensure_font(void) {
    if (font_state != 0) return font_state > 0;
    const char *path = zh_text_default_font_path();
    FILE *f = fopen(path, "rb");
    if (!f) {
        L("zh_render: 无法打开字体 %s\n", path);
        font_state = -1;
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 64 * 1024 * 1024) {
        fclose(f);
        font_state = -1;
        return 0;
    }
    font_buf = (unsigned char *)malloc((size_t)sz);
    if (!font_buf || fread(font_buf, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(font_buf);
        font_buf = NULL;
        font_state = -1;
        return 0;
    }
    fclose(f);
    int off = stbtt_GetFontOffsetForIndex(font_buf, 0);
    if (off < 0 || !stbtt_InitFont(&font_info, font_buf, off)) {
        L("zh_render: stbtt_InitFont 失败 (%s)\n", path);
        free(font_buf);
        font_buf = NULL;
        font_state = -1;
        return 0;
    }
    font_state = 1;
    /* 测量常用汉字 '国' 的实际字面高度与光学中心，精确匹配原版英文字高 */
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0, asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&font_info, &asc, &desc, &gap);
    int em = asc - desc;
    if (em > 0 && stbtt_GetCodepointBox(&font_info, 0x56FD /* 国 */, &bx0, &by0, &bx1, &by1)) {
        font_cjk_h_norm = (float)(by1 - by0) / (float)em;
        font_cjk_mid_norm = (float)(by0 + by1) * 0.5f / (float)em;
    }
    L("zh_render: 已加载中文字体 %s (%.2f MB, cjk_h=%.3f, cjk_mid=%.3f)\n", path, sz / (1024.0 * 1024.0), font_cjk_h_norm, font_cjk_mid_norm);
    return 1;
}

static const GlyphSlot *get_glyph(uint32_t cp, int px) {
    if (px < 12) px = 12;
    if (px > 96) px = 96;
    uint32_t h = (cp * 2654435761u) ^ ((uint32_t)px * 40503u);
    uint32_t idx = h & (GLYPH_SLOTS - 1);
    for (int i = 0; i < 8; i++) {
        GlyphSlot *g = &gcache[(idx + i) & (GLYPH_SLOTS - 1)];
        if (g->cp == cp && g->px == px && g->bmp) return g;
        if (!g->cp) { idx = (idx + i) & (GLYPH_SLOTS - 1); break; }
    }
    GlyphSlot *g = &gcache[idx];
    if (g->bmp) { stbtt_FreeBitmap(g->bmp, NULL); g->bmp = NULL; }
    float scale = stbtt_ScaleForPixelHeight(&font_info, (float)px);
    int adv = 0, lsb = 0, w = 0, bh = 0, xoff = 0, yoff = 0;
    stbtt_GetCodepointHMetrics(&font_info, (int)cp, &adv, &lsb);
    uint8_t *bmp = stbtt_GetCodepointBitmap(&font_info, 0, scale, (int)cp, &w, &bh, &xoff, &yoff);
    g->cp = cp;
    g->px = px;
    g->w = w;
    g->h = bh;
    g->xoff = xoff;
    g->yoff = yoff;
    g->adv = (int)(adv * scale + 0.5f);
    g->bmp = bmp;
    return g;
}

/* ------------------------------------------------------------------ UTF-8 解码与像素混合 */
static uint32_t utf8_next(const char **p) {
    const uint8_t *s = (const uint8_t *)*p;
    if (!*s) return 0;
    if (s[0] < 0x80) { *p += 1; return s[0]; }
    if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *p += 2;
        return ((uint32_t)(s[0] & 0x1F) << 6) | (uint32_t)(s[1] & 0x3F);
    }
    if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *p += 3;
        return ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (uint32_t)(s[2] & 0x3F);
    }
    if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *p += 4;
        return ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
               ((uint32_t)(s[2] & 0x3F) << 6) | (uint32_t)(s[3] & 0x3F);
    }
    *p += 1;
    return '?';
}

/* RGBA8 (小端 0xAABBGGRR) 源over目标混合 */
static inline void blend_px(uint32_t *buf, int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if ((unsigned)x >= ZH_OV_W || (unsigned)y >= ZH_OV_H || a == 0) return;
    uint32_t *dstp = &buf[y * ZH_OV_W + x];
    uint32_t d = *dstp;
    uint8_t da = (uint8_t)(d >> 24);
    if (da == 0 || a == 255) {
        *dstp = ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
        return;
    }
    uint32_t inv = 255u - a;
    uint32_t out_a = a + (da * inv + 127u) / 255u;
    uint32_t dr = d & 0xFFu, dg = (d >> 8) & 0xFFu, db = (d >> 16) & 0xFFu;
    uint32_t out_r = (r * a + dr * da * inv / 255u + out_a / 2u) / out_a;
    uint32_t out_g = (g * a + dg * da * inv / 255u + out_a / 2u) / out_a;
    uint32_t out_b = (b * a + db * da * inv / 255u + out_a / 2u) / out_a;
    *dstp = (out_a << 24) | (out_b << 16) | (out_g << 8) | out_r;
}

static void draw_glyph(uint32_t *buf, const GlyphSlot *g, int pen_x, int baseline_y, uint8_t r, uint8_t gr, uint8_t b, uint8_t alpha, int shadow) {
    if (!g || !g->bmp || g->w <= 0 || g->h <= 0) return;
    int gx = pen_x + g->xoff;
    int gy = baseline_y + g->yoff;
    if (shadow) {
        uint8_t sa = (uint8_t)((uint32_t)alpha * 210u / 255u);
        for (int yy = 0; yy < g->h; yy++) {
            for (int xx = 0; xx < g->w; xx++) {
                uint8_t cov = g->bmp[yy * g->w + xx];
                if (!cov) continue;
                uint8_t a = (uint8_t)((uint32_t)cov * sa / 255u);
                blend_px(buf, gx + xx + 2, gy + yy + 2, 0, 0, 0, a);
                blend_px(buf, gx + xx + 1, gy + yy + 1, 0, 0, 0, a);
            }
        }
    }
    for (int yy = 0; yy < g->h; yy++) {
        for (int xx = 0; xx < g->w; xx++) {
            uint8_t cov = g->bmp[yy * g->w + xx];
            if (!cov) continue;
            uint8_t a = (uint8_t)((uint32_t)cov * alpha / 255u);
            blend_px(buf, gx + xx, gy + yy, r, gr, b, a);
        }
    }
}

/* ------------------------------------------------------------------ 颜色映射与命令渲染 */
static void palette_rgb(uint32_t col, int sub, uint8_t *r, uint8_t *g, uint8_t *b) {
    uint32_t idx = col & 0x7Fu;
    if (sub) {
        /* 羊皮纸菜单：深褐墨色为主，高亮用暗红/琥珀 */
        switch (idx) {
        case 1: *r = 160; *g = 38; *b = 26; return;
        case 2: *r = 128; *g = 62; *b = 22; return;
        case 3: *r = 42;  *g = 68; *b = 110; return;
        default:*r = 42;  *g = 29; *b = 18; return;
        }
    } else {
        /* 暗底字幕/对话框：柔和纯白为主，关键高亮用暖金/浅蓝/浅红 */
        switch (idx) {
        case 1: *r = 246; *g = 204; *b = 104; return;
        case 2: *r = 238; *g = 118; *b = 104; return;
        case 3: *r = 148; *g = 206; *b = 246; return;
        case 7: *r = 140; *g = 230; *b = 170; return;
        default:*r = 246; *g = 243; *b = 235; return;
        }
    }
}

static const char *match_btn_tag(const char *s, int *consumed) {
    static const struct { const char *tag; const char *disp; } map[] = {
        { "{BTN:Circle",   "[○]" },
        { "{BTN:Triangle", "[△]" },
        { "{BTN:Square",   "[□]" },
        { "{BTN:Cross",    "[×]" },
        { "{BTN:L1",       "[L1]" },
        { "{BTN:L2",       "[L2]" },
        { "{BTN:R1",       "[R1]" },
        { "{BTN:R2",       "[R2]" },
        { "{BTN:Select",   "[SELECT]" },
        { "{BTN:Start",    "[START]" },
    };
    for (int i = 0; i < (int)(sizeof map / sizeof map[0]); i++) {
        size_t len = strlen(map[i].tag);
        if (strncmp(s, map[i].tag, len) == 0) {
            const char *end = strchr(s + len, '}');
            if (end) {
                *consumed = (int)(end - s + 1);
                return map[i].disp;
            }
        }
    }
    return NULL;
}

static int draw_puzzle_symbol(uint32_t *buf, int code, int pen_x, int baseline_y, int px,
                              uint8_t r, uint8_t g, uint8_t b, uint8_t a, int shadow);

static void draw_triangle_down(uint32_t *buf, float cx, float cy, int px,
                               uint8_t r, uint8_t g, uint8_t b, uint8_t a, int shadow) {
    float hh = (float)px * 0.22f;
    float hw = (float)px * 0.24f;
    if (hh < 4.0f) hh = 4.0f;
    if (hw < 4.5f) hw = 4.5f;
    for (int pass = shadow ? 0 : 1; pass < 2; pass++) {
        float ox = pass == 0 ? 1.5f : 0.0f;
        float oy = pass == 0 ? 1.5f : 0.0f;
        uint8_t cr = pass == 0 ? 0 : r, cg = pass == 0 ? 0 : g, cb = pass == 0 ? 0 : b;
        uint8_t ca = pass == 0 ? (uint8_t)((uint32_t)a * 200u / 255u) : a;
        int y0 = (int)(cy - hh + oy), y1 = (int)(cy + hh + oy);
        for (int yy = y0; yy <= y1; yy++) {
            float t = (y1 > y0) ? (float)(yy - y0) / (float)(y1 - y0) : 1.0f;
            float span = hw * (1.0f - t);
            int x0 = (int)(cx + ox - span + 0.5f), x1 = (int)(cx + ox + span + 0.5f);
            for (int xx = x0; xx <= x1; xx++) blend_px(buf, xx, yy, cr, cg, cb, ca);
        }
    }
}

static void draw_triangle_right(uint32_t *buf, float cx, float cy, int px,
                                uint8_t r, uint8_t g, uint8_t b, uint8_t a, int shadow) {
    float hw = (float)px * 0.20f;
    float hh = (float)px * 0.24f;
    if (hw < 4.0f) hw = 4.0f;
    if (hh < 4.5f) hh = 4.5f;
    for (int pass = shadow ? 0 : 1; pass < 2; pass++) {
        float ox = pass == 0 ? 1.5f : 0.0f;
        float oy = pass == 0 ? 1.5f : 0.0f;
        uint8_t cr = pass == 0 ? 0 : r, cg = pass == 0 ? 0 : g, cb = pass == 0 ? 0 : b;
        uint8_t ca = pass == 0 ? (uint8_t)((uint32_t)a * 200u / 255u) : a;
        int x0 = (int)(cx - hw + ox), x1 = (int)(cx + hw + ox);
        for (int xx = x0; xx <= x1; xx++) {
            float t = (x1 > x0) ? (float)(xx - x0) / (float)(x1 - x0) : 1.0f;
            float span = hh * (1.0f - t);
            int y0 = (int)(cy + oy - span + 0.5f), y1 = (int)(cy + oy + span + 0.5f);
            for (int yy = y0; yy <= y1; yy++) blend_px(buf, xx, yy, cr, cg, cb, ca);
        }
    }
}

static int measure_line_px(const char *s, int px) {
    int w = 0;
    const char *p = s;
    while (*p) {
        if (strncmp(p, "{NL}", 4) == 0 || strncmp(p, "{C:0x02}", 8) == 0) break;
        if (strncmp(p, "{/COL}", 6) == 0) { p += 6; continue; }
        if (strncmp(p, "{COL:", 5) == 0) {
            const char *end = strchr(p + 5, '}');
            if (end) { p = end + 1; continue; }
        }
        int btn_used = 0;
        const char *btn_disp = match_btn_tag(p, &btn_used);
        if (btn_disp) {
            const char *bp = btn_disp;
            while (*bp) {
                uint32_t cp = utf8_next(&bp);
                const GlyphSlot *gl = get_glyph(cp, px);
                if (gl) w += gl->adv;
            }
            p += btn_used;
            continue;
        }
        if (strncmp(p, "{0x", 3) == 0 && p[3] && p[4] && p[5] == '}') {
            char hex[3] = { p[3], p[4], 0 };
            char *he = NULL;
            long code = strtol(hex, &he, 16);
            if (he == hex + 2 && code >= 0xCF && code <= 0xD3) {
                w += (int)((float)px * 0.72f * 1.15f + 0.5f);
                p += 6;
                continue;
            }
        }
        if (p[0] == '{' && (strncmp(p, "{C:", 3) == 0 || strncmp(p, "{ACT:", 5) == 0 || strncmp(p, "{0x", 3) == 0)) {
            const char *end = strchr(p, '}');
            if (end) { p = end + 1; continue; }
        }
        uint32_t cp = utf8_next(&p);
        if (!cp) break;
        const GlyphSlot *gl = get_glyph(cp, px);
        if (gl) w += gl->adv;
    }
    return w;
}

static void render_cmd(uint32_t *buf, const ZhDrawCmd *cmd) {
    const char *text = cmd->utf8;
    if (!text || !text[0]) return;
    if (cmd->alpha == 0) return;
    uint32_t a8 = cmd->alpha * 255u / 128u;
    if (a8 > 255u) a8 = 255u;
    if (a8 == 0) return;

    int sub = ((cmd->colour & 0x80u) != 0) && ((cmd->colour & 0x7Fu) < 4 || (cmd->colour & 0x7Fu) > 6);
    uint8_t base_r, base_g, base_b;
    palette_rgb(cmd->colour, sub, &base_r, &base_g, &base_b);
    uint8_t r = base_r, g = base_g, b = base_b;

    /* 512x448 -> 1280x896（X * 2.5，Y * 2.0）
     * 根据 '国' 实际可见字高对齐原版英文字高，解决中文字偏小偏高问题 */
    float target_ink_h = (float)(cmd->size > 0 ? cmd->size : 16) * 2.0f * 1.00f;
    float h_norm = font_cjk_h_norm > 0.4f ? font_cjk_h_norm : 0.78f;
    int px = (int)(target_ink_h / h_norm + 0.5f);
    if (px < 22) px = 22;
    if (px > 92) px = 92;
    int line_h = (cmd->height > 0 ? cmd->height : (cmd->size > 0 ? cmd->size + 5 : 21)) * 2;
    if (line_h < px + 4) line_h = px + 6;

    /* 光学垂直居中：将 CJK 字形中心对齐到原版行中心 (cmd->y + size * 0.48) */
    float target_mid_y = ((float)cmd->y + (float)(cmd->size > 0 ? cmd->size : 16) * 0.48f) * 2.0f;
    int start_x;
    if (cmd->x == ZH_CENTER_X) {
        int tw = measure_line_px(text, px);
        start_x = (ZH_OV_W - tw) / 2;
        if (start_x < 0) start_x = 0;
    } else {
        start_x = (int)(cmd->x * 2.5f + 0.5f);
    }
    int pen_x = start_x;
    int baseline_y = (int)(target_mid_y + font_cjk_mid_norm * (float)px + 0.5f);
    int choice_idx = 0;
    int drawn = 0;
    int hit_page_end = 0;

    const char *p = text;
    while (*p) {
        if (strncmp(p, "{C:0x02}", 8) == 0) {
            hit_page_end = 1;
            break;
        }
        if (strncmp(p, "{NL}", 4) == 0) {
            pen_x = start_x;
            baseline_y += line_h;
            p += 4;
            continue;
        }
        if (strncmp(p, "{C:0x12}", 8) == 0) {
            p += 8;
            int lw = measure_line_px(p, px);
            int cx_px = (int)((cmd->cx > 0 ? cmd->cx : 256) * 2.5f + 0.5f);
            pen_x = cx_px - lw / 2;
            if (pen_x < 16) pen_x = 16;
            continue;
        }
        if (strncmp(p, "{C:0x14}", 8) == 0) {
            p += 8;
            int lw = measure_line_px(p, px);
            int right_px = (cmd->box_w > 0)
                ? (int)((cmd->cx + (cmd->box_w >> 1)) * 2.5f + 0.5f)
                : (ZH_OV_W - 64);
            pen_x = right_px - lw;
            if (pen_x < start_x) pen_x = start_x;
            continue;
        }
        if (strncmp(p, "{C:0x0F:", 8) == 0 && p[8] && p[9] && p[10] && p[11] && p[12] == '}') {
            if (cmd->choice_sel >= 0) {
                if (choice_idx == cmd->choice_sel) {
                    if (sub) { r = 176; g = 36; b = 24; }
                    else     { r = 250; g = 212; b = 108; }
                    float cur_x = (float)pen_x - (float)px * 0.34f;
                    float cur_y = (float)baseline_y - font_cjk_mid_norm * (float)px;
                    if (cur_x >= 6.0f)
                        draw_triangle_right(buf, cur_x, cur_y, px, r, g, b, (uint8_t)a8, !sub);
                } else {
                    r = base_r; g = base_g; b = base_b;
                }
            }
            choice_idx++;
            p += 13;
            continue;
        }
        if (strncmp(p, "{COL:", 5) == 0) {
            char *end = NULL;
            long cv = strtol(p + 5, &end, 10);
            if (end && *end == '}') {
                palette_rgb((uint32_t)cv, sub, &r, &g, &b);
                p = end + 1;
                continue;
            }
        }
        if (strncmp(p, "{/COL}", 6) == 0) {
            r = base_r; g = base_g; b = base_b;
            p += 6;
            continue;
        }
        int btn_used = 0;
        const char *btn_disp = match_btn_tag(p, &btn_used);
        if (btn_disp) {
            if (cmd->visible_chars >= 0 && drawn >= cmd->visible_chars) break;
            const char *bp = btn_disp;
            while (*bp) {
                uint32_t cp = utf8_next(&bp);
                const GlyphSlot *gl = get_glyph(cp, px);
                draw_glyph(buf, gl, pen_x, baseline_y, r, g, b, (uint8_t)a8, !sub);
                pen_x += gl->adv;
            }
            drawn++;
            p += btn_used;
            continue;
        }
        /* 精确还原原版炼金/谜题符号 {0xCF}..{0xD3}（须先于通用跳过分支，形如 "{0xCF}" 共 6 字节） */
        if (strncmp(p, "{0x", 3) == 0 && p[3] && p[4] && p[5] == '}') {
            char hex[3] = { p[3], p[4], 0 };
            char *he = NULL;
            long code = strtol(hex, &he, 16);
            if (he == hex + 2 && code >= 0xCF && code <= 0xD3) {
                if (cmd->visible_chars >= 0 && drawn >= cmd->visible_chars) break;
                pen_x += draw_puzzle_symbol(buf, (int)code, pen_x, baseline_y, px, r, g, b, (uint8_t)a8, !sub);
                drawn++;
                p += 6;
                continue;
            }
        }
        /* 跳过未识别的 {C:...} / {ACT:...} / {0x...} 控制标记 */
        if (p[0] == '{' && (strncmp(p, "{C:", 3) == 0 || strncmp(p, "{ACT:", 5) == 0 || strncmp(p, "{0x", 3) == 0)) {
            const char *end = strchr(p, '}');
            if (end) { p = end + 1; continue; }
        }
        if (cmd->visible_chars >= 0 && drawn >= cmd->visible_chars) break;
        uint32_t cp = utf8_next(&p);
        if (!cp) break;
        const GlyphSlot *gl = get_glyph(cp, px);
        /* 超长无 {NL} 行自动折行，防止长档案文字冲出右边界 */
        if (cmd->x != ZH_CENTER_X && pen_x + gl->adv > ZH_OV_W - 64 && pen_x > start_x) {
            pen_x = start_x;
            baseline_y += line_h;
        }
        draw_glyph(buf, gl, pen_x, baseline_y, r, g, b, (uint8_t)a8, !sub);
        pen_x += gl->adv;
        drawn++;
    }

    if (cmd->show_wait_arrow && (hit_page_end || cmd->visible_chars < 0)) {
        float ax = (float)pen_x + (float)px * 0.42f;
        float ay = (float)baseline_y - font_cjk_mid_norm * (float)px + (float)px * 0.08f;
        if (ax > (float)(ZH_OV_W - 24)) ax = (float)(ZH_OV_W - 24);
        draw_triangle_down(buf, ax, ay, px, base_r, base_g, base_b, (uint8_t)a8, !sub);
    }
}

/* ------------------------------------------------------------------ 矢量符号绘制（0xCF..0xD3，精确还原原版字库贴图形状） */
static void draw_seg(uint32_t *buf, float x0, float y0, float x1, float y1, float thick, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    float dx = x1 - x0, dy = y1 - y0;
    int steps = (int)(sqrtf(dx * dx + dy * dy) * 2.0f) + 1;
    int rad = (int)ceilf(thick * 0.5f);
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / (float)steps;
        int cx = (int)(x0 + dx * t + 0.5f), cy = (int)(y0 + dy * t + 0.5f);
        for (int oy = -rad; oy <= rad; oy++) {
            for (int ox = -rad; ox <= rad; ox++) {
                if (ox * ox + oy * oy <= thick * thick * 0.28f)
                    blend_px(buf, cx + ox, cy + oy, r, g, b, a);
            }
        }
    }
}

static void draw_ring(uint32_t *buf, float cx, float cy, float rad, float thick, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    int n = (int)(rad * 12.0f) + 24;
    for (int i = 0; i < n; i++) {
        float ang = (float)i * 6.2831853f / (float)n;
        draw_seg(buf, cx + cosf(ang) * rad, cy + sinf(ang) * rad,
                 cx + cosf(ang) * rad, cy + sinf(ang) * rad, thick, r, g, b, a);
    }
}

/* 绘制原版炼金/谜题符号：0xCF(土星♄), 0xD0(木星♃), 0xD1(圆内竖线), 0xD2(空心圆), 0xD3(圆内竖线+右横线) */
static int draw_puzzle_symbol(uint32_t *buf, int code, int pen_x, int baseline_y, int px, uint8_t r, uint8_t g, uint8_t b, uint8_t a, int shadow) {
    float sz = (float)px * 0.72f;
    float cx = (float)pen_x + sz * 0.55f;
    float cy = (float)baseline_y - font_cjk_mid_norm * (float)px;
    float rad = sz * 0.44f;
    float th = sz * 0.11f;
    if (th < 2.2f) th = 2.2f;

    for (int pass = shadow ? 0 : 1; pass < 2; pass++) {
        float ox = pass == 0 ? 1.5f : 0.0f;
        float oy = pass == 0 ? 1.5f : 0.0f;
        uint8_t cr = pass == 0 ? 0 : r;
        uint8_t cg = pass == 0 ? 0 : g;
        uint8_t cb = pass == 0 ? 0 : b;
        uint8_t ca = pass == 0 ? (uint8_t)((uint32_t)a * 200u / 255u) : a;
        if (code == 0xD1) {
            /* 圆内竖线 */
            draw_ring(buf, cx + ox, cy + oy, rad, th, cr, cg, cb, ca);
            draw_seg(buf, cx + ox, cy - rad + oy, cx + ox, cy + rad + oy, th, cr, cg, cb, ca);
        } else if (code == 0xD2) {
            /* 空心圆 */
            draw_ring(buf, cx + ox, cy + oy, rad, th, cr, cg, cb, ca);
        } else if (code == 0xD3) {
            /* 圆内竖线 + 右半横线 */
            draw_ring(buf, cx + ox, cy + oy, rad, th, cr, cg, cb, ca);
            draw_seg(buf, cx + ox, cy - rad + oy, cx + ox, cy + rad + oy, th, cr, cg, cb, ca);
            draw_seg(buf, cx + ox, cy + oy, cx + rad + ox, cy + oy, th, cr, cg, cb, ca);
        } else if (code == 0xCF) {
            /* 土星 ♄：左竖十字 + 右下弯钩 */
            float lx = cx - rad * 0.35f + ox, ty = cy - rad + oy;
            draw_seg(buf, lx - rad * 0.45f, cy - rad * 0.50f + oy, lx + rad * 0.50f, cy - rad * 0.50f + oy, th, cr, cg, cb, ca);
            draw_seg(buf, lx, ty, lx, cy + rad * 0.45f + oy, th, cr, cg, cb, ca);
            draw_seg(buf, lx, cy + rad * 0.05f + oy, cx + rad * 0.55f + ox, cy - rad * 0.05f + oy, th, cr, cg, cb, ca);
            draw_seg(buf, cx + rad * 0.55f + ox, cy - rad * 0.05f + oy, cx + rad * 0.30f + ox, cy + rad * 0.85f + oy, th, cr, cg, cb, ca);
            draw_seg(buf, cx + rad * 0.30f + ox, cy + rad * 0.85f + oy, cx + rad * 0.72f + ox, cy + rad * 0.72f + oy, th, cr, cg, cb, ca);
        } else if (code == 0xD0) {
            /* 木星 ♃：左上2形 + 右下十字 */
            draw_seg(buf, cx - rad * 0.70f + ox, cy - rad * 0.60f + oy, cx - rad * 0.15f + ox, cy - rad * 0.85f + oy, th, cr, cg, cb, ca);
            draw_seg(buf, cx - rad * 0.15f + ox, cy - rad * 0.85f + oy, cx - rad * 0.05f + ox, cy - rad * 0.20f + oy, th, cr, cg, cb, ca);
            draw_seg(buf, cx - rad * 0.05f + ox, cy - rad * 0.20f + oy, cx - rad * 0.65f + ox, cy + rad * 0.25f + oy, th, cr, cg, cb, ca);
            draw_seg(buf, cx - rad * 0.65f + ox, cy + rad * 0.25f + oy, cx + rad * 0.85f + ox, cy + rad * 0.25f + oy, th, cr, cg, cb, ca);
            draw_seg(buf, cx + rad * 0.35f + ox, cy - rad * 0.85f + oy, cx + rad * 0.35f + ox, cy + rad * 0.90f + oy, th, cr, cg, cb, ca);
        }
    }
    return (int)(sz * 1.15f + 0.5f);
}

/* ------------------------------------------------------------------ 对外接口 */
const uint32_t *zh_overlay_build(int *out_w, int *out_h, uint64_t *out_ver) {
    static ZhDrawCmd cmds[ZH_MAX_CMDS];
    uint64_t seq = 0;
    int n = zh_text_snapshot(cmds, ZH_MAX_CMDS, &seq);

    pthread_mutex_lock(&ren_mx);
    if (n <= 0) {
        ov_has_pixels = 0;
        ov_last_seq = seq;
        pthread_mutex_unlock(&ren_mx);
        return NULL;
    }
    if (!ensure_font()) {
        pthread_mutex_unlock(&ren_mx);
        return NULL;
    }
    if (!ov_rgba) {
        ov_rgba = (uint32_t *)calloc((size_t)ZH_OV_W * ZH_OV_H, sizeof(uint32_t));
        if (!ov_rgba) { pthread_mutex_unlock(&ren_mx); return NULL; }
    }
    if (seq != ov_last_seq) {
        memset(ov_rgba, 0, (size_t)ZH_OV_W * ZH_OV_H * sizeof(uint32_t));
        for (int i = 0; i < n; i++) render_cmd(ov_rgba, &cmds[i]);
        ov_last_seq = seq;
        ov_has_pixels = 1;
        ov_ver++;
    }
    const uint32_t *ret = ov_has_pixels ? ov_rgba : NULL;
    if (out_w) *out_w = ZH_OV_W;
    if (out_h) *out_h = ZH_OV_H;
    if (out_ver) *out_ver = ov_ver;
    pthread_mutex_unlock(&ren_mx);
    return ret;
}

/* SDL 软件回退路径：按 4:3 安全区将 1280x896 中文覆盖层 Alpha 混合到帧缓冲 */
void zh_overlay_paint_rgba(uint32_t *dst, int dw, int dh, double display_aspect) {
    int ow = 0, oh = 0;
    const uint32_t *ov = zh_overlay_build(&ow, &oh, NULL);
    if (!ov || dw <= 0 || dh <= 0) return;

    extern int gs_wide_disp_w(void);
    extern float gs_wide_factor(void);
    double wk = (double)gs_wide_factor();
    double cx = (double)gs_wide_disp_w() * 0.5;
    int rw = (int)(dw * wk + 0.5);
    int rx = (int)(dw * (cx / 512.0) * (1.0 - wk) + 0.5);
    if (rx < 0) rx = 0;
    if (rx + rw > dw) rw = dw - rx;
    if (rw <= 0) return;

    for (int y = 0; y < dh; y++) {
        int sy = y * oh / dh;
        const uint32_t *srow = ov + sy * ow;
        uint32_t *drow = dst + y * dw;
        for (int x = 0; x < rw; x++) {
            int sx = x * ow / rw;
            uint32_t p = srow[sx];
            uint32_t a = p >> 24;
            if (!a) continue;
            uint32_t d = drow[rx + x];
            uint32_t inv = 255u - a;
            uint32_t r = ((p & 0xFFu) * a + (d & 0xFFu) * inv + 127u) / 255u;
            uint32_t g = (((p >> 8) & 0xFFu) * a + ((d >> 8) & 0xFFu) * inv + 127u) / 255u;
            uint32_t b = (((p >> 16) & 0xFFu) * a + ((d >> 16) & 0xFFu) * inv + 127u) / 255u;
            drow[rx + x] = 0xFF000000u | (b << 16) | (g << 8) | r;
        }
    }
}
