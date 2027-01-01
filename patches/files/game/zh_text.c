/*
 * HauntingGround-Recomp-Project 主机侧中文文本 Hook 核心 (recomp/game/zh_text.c)
 * 与 keycaps.c 链式共存，双缓冲线程安全，全相对路径优先。
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ee_runtime.h"
#include "hle.h"
#include "game/guest.h"
#include "game/zh_text.h"

void set_hook(uint32_t a, RecHook h);

enum {
    ZH_FN_LINE    = 0x382d30,
    ZH_BANKS      = 0x1991ec0,
    ZH_VARS       = 0x1991ed0,
    ZH_BUTTONS    = 0x1991f50,
    ZH_LANG       = 0x47b350
};

#define ZH_MAX_VARS      8
#define ZH_DICT_BUCKETS  8192
#define ZH_DUMP_BUCKETS  8192
#define ZH_KEY_CAP       4096
#define ZH_LINE_CAP      16384

typedef struct ZhEntry {
    char *en;
    char *zh;
    struct ZhEntry *next;
} ZhEntry;

typedef struct ZhStrNode {
    char *s;
    struct ZhStrNode *next;
} ZhStrNode;

static ZhEntry *zh_dict[ZH_DICT_BUCKETS];
static ZhStrNode *zh_dumped[ZH_DUMP_BUCKETS];

static int zh_enabled = 1;
static int zh_suppress_guest = 1;   /* 覆盖层已接入：默认隐藏原版英文，HG_ZH_DUAL=1 可双显对照 */
static int zh_dump_on = 0;
static int zh_dbg_on = 0;
static int zh_dbg_n = 0;
static int zh_credit_on = 1;
static int zh_is_title_frame = 0;
static int zh_in_options_frame = 0;
static FILE *zh_dump_fp = NULL;
static const char ZH_CREDIT_TEXT[] = "哔哩哔哩：metalmouse 移植/汉化   免费分享/请勿商用";

void zh_text_mark_title(void)   { zh_is_title_frame = 1; }
void zh_text_mark_options(void) { zh_in_options_frame = 1; }
static RecHook zh_prev_fn_line = NULL;
static int zh_in_prev = 0;

static pthread_mutex_t zh_mx = PTHREAD_MUTEX_INITIALIZER;
static ZhDrawCmd zh_staging[ZH_MAX_CMDS];
static int zh_staging_n = 0;
static ZhDrawCmd zh_published[ZH_MAX_CMDS];
static int zh_published_n = 0;
static uint64_t zh_pub_seq = 0;

static uint32_t fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

static const char *zh_btn_name(uint8_t g) {
    switch (g) {
    case 0xC0: return "Circle";
    case 0xC1: return "Triangle";
    case 0xC2: return "Square";
    case 0xC3: return "Cross";
    case 0xC4: return "L1";
    case 0xC5: return "L2";
    case 0xC6: return "R1";
    case 0xC7: return "R2";
    case 0xC8: return "Select";
    case 0xC9: return "Start";
    default:   return NULL;
    }
}

static int zh_has_alnum_outside_tags(const char *s) {
    int in_b = 0;
    for (; *s; s++) {
        if (*s == '{') in_b = 1;
        else if (*s == '}') in_b = 0;
        else if (!in_b && ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9')))
            return 1;
    }
    return 0;
}

static void zh_dict_insert_opt(const char *en, const char *zh, int overwrite) {
    if (!en || !*en || !zh || !*zh) return;
    uint32_t b = fnv1a(en) & (ZH_DICT_BUCKETS - 1);
    for (ZhEntry *e = zh_dict[b]; e; e = e->next) {
        if (strcmp(e->en, en) == 0) {
            if (!overwrite) return;
            char *nz = strdup(zh);
            if (nz) { free(e->zh); e->zh = nz; }
            return;
        }
    }
    ZhEntry *e = (ZhEntry *)malloc(sizeof(ZhEntry));
    if (!e) return;
    e->en = strdup(en);
    e->zh = strdup(zh);
    if (!e->en || !e->zh) { free(e->en); free(e->zh); free(e); return; }
    e->next = zh_dict[b];
    zh_dict[b] = e;
}

static void zh_dict_insert(const char *en, const char *zh) {
    zh_dict_insert_opt(en, zh, 1);
}

static void zh_dict_insert_if_absent(const char *en, const char *zh) {
    zh_dict_insert_opt(en, zh, 0);
}

/* 对含 {C:0x02} 的多页词条自动注册各级后缀页（供翻页后 obj+40 精准匹配）与单页兜底 */
static void zh_register_pages(const char *en, const char *zh) {
    static const char PTAG[] = "{C:0x02}";
    enum { PTLEN = 8, MAX_PG = 128 };
    const char *epos[MAX_PG], *zpos[MAX_PG];
    int ec = 0, zc = 0;

    for (const char *p = en; (p = strstr(p, PTAG)) != NULL && ec < MAX_PG; p += PTLEN)
        epos[ec++] = p;
    for (const char *p = zh; (p = strstr(p, PTAG)) != NULL && zc < MAX_PG; p += PTLEN)
        zpos[zc++] = p;
    if (ec == 0 || ec != zc) return;

    /* 注册后缀页：从第 i 个 {C:0x02} 之后直至末尾 */
    for (int i = 0; i < ec; i++) {
        const char *et = epos[i] + PTLEN;
        const char *zt = zpos[i] + PTLEN;
        if (*et && *zt && zh_has_alnum_outside_tags(et))
            zh_dict_insert_if_absent(et, zt);
    }

    /* 注册每一单页片段作为兜底（不覆盖显式整条翻译） */
    int total = ec + 1;
    char *eb = (char *)malloc(ZH_KEY_CAP);
    char *zb = (char *)malloc(ZH_KEY_CAP);
    if (!eb || !zb) { free(eb); free(zb); return; }
    for (int i = 0; i < total; i++) {
        const char *es = (i == 0) ? en : epos[i - 1] + PTLEN;
        const char *ee = (i < ec) ? epos[i] : en + strlen(en);
        const char *zs = (i == 0) ? zh : zpos[i - 1] + PTLEN;
        const char *ze = (i < zc) ? zpos[i] : zh + strlen(zh);
        size_t el = (size_t)(ee - es), zl = (size_t)(ze - zs);
        if (el == 0 || zl == 0 || el >= ZH_KEY_CAP || zl >= ZH_KEY_CAP) continue;
        memcpy(eb, es, el); eb[el] = 0;
        memcpy(zb, zs, zl); zb[zl] = 0;
        if (zh_has_alnum_outside_tags(eb))
            zh_dict_insert_if_absent(eb, zb);
    }
    free(eb);
    free(zb);
}

static const char *zh_dict_lookup(const char *en) {
    uint32_t b = fnv1a(en) & (ZH_DICT_BUCKETS - 1);
    for (ZhEntry *e = zh_dict[b]; e; e = e->next) {
        if (strcmp(e->en, en) == 0) return e->zh;
    }
    return NULL;
}

static void zh_load_dict(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        L("zh_text: 未找到词典 %s（保持原版英文 / 仅抓词模式）\n", path);
        return;
    }
    char *line = (char *)malloc(ZH_LINE_CAP);
    if (!line) { fclose(f); return; }
    int count = 0, lineno = 0;
    while (fgets(line, ZH_LINE_CAP, f)) {
        lineno++;
        char *p = line;
        if (lineno == 1 && (uint8_t)p[0] == 0xEF && (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) p += 3;
        char *nl = strpbrk(p, "\r\n");
        if (nl) *nl = 0;
        if (!p[0] || p[0] == '#') continue;
        char *tab = strchr(p, '\t');
        if (!tab) continue;
        *tab = 0;
        char *zh = tab + 1;
        if (zh[0] == '\t' || zh[0] == 0) continue;
        char *note = strchr(zh, '\t');
        if (note) *note = 0;
        if (!zh[0]) continue;
        zh_dict_insert(p, zh);
        zh_register_pages(p, zh);
        count++;
    }
    free(line);
    fclose(f);
    L("zh_text: 已加载 %d 条中文词典 (%s)\n", count, path);
}

static int zh_dump_seen(const char *key) {
    uint32_t b = fnv1a(key) & (ZH_DUMP_BUCKETS - 1);
    for (ZhStrNode *n = zh_dumped[b]; n; n = n->next) {
        if (strcmp(n->s, key) == 0) return 1;
    }
    ZhStrNode *n = (ZhStrNode *)malloc(sizeof(ZhStrNode));
    if (!n) return 0;
    n->s = strdup(key);
    if (!n->s) { free(n); return 0; }
    n->next = zh_dumped[b];
    zh_dumped[b] = n;
    return 0;
}

static void zh_dump_record(const char *key, int x, int y, int size, int height, uint32_t col) {
    if (!zh_dump_fp || !key || !*key) return;
    if (zh_dump_seen(key)) return;
    fprintf(zh_dump_fp, "%s\t\t# x=%d y=%d sz=%d h=%d col=0x%x\n", key, x, y, size, height, col);
    fflush(zh_dump_fp);
}

typedef struct {
    char vals[ZH_MAX_VARS][64];
    int used;
    uint8_t act_btns[ZH_MAX_VARS];
    int act_used;
} ZhVarCap;

static uint8_t zh_read_action_btn(uint32_t p) {
    for (int i = 0; i < 8; i++) {
        uint8_t b = rd8(p + i);
        if (!b) break;
        if (b >= 0xC0 && b <= 0xC9) return b;
    }
    return 0;
}

static void zh_read_guest_cstr(uint32_t p, char *dst, int cap) {
    int n = 0;
    while (n + 1 < cap) {
        uint8_t b = rd8(p++);
        if (!b) break;
        if (b >= 0x20 && b < 0x7F) dst[n++] = (char)b;
    }
    dst[n] = 0;
}

static int zh_flatten_key(uint32_t p, char *out, int cap, ZhVarCap *vc) {
    uint32_t ret[4];
    int depth = 0, n = 0;
    if (vc) memset(vc, 0, sizeof *vc);
    while (n + 32 < cap) {
        uint8_t b = rd8(p);
        if (b == 0) {
            if (!depth) { out[n] = 0; return n; }
            p = ret[--depth];
            continue;
        }
        if (b == 1) { n += snprintf(out + n, cap - n, "{NL}"); p += 1; continue; }
        if (b == 3) {
            uint8_t col = rd8(p + 1);
            uint8_t g = rd8(p + 2);
            const char *bn = zh_btn_name(g);
            if (bn && rd8(p + 3) == 4) {
                n += snprintf(out + n, cap - n, "{BTN:%s:c%u}", bn, (unsigned)col);
                p += 4; continue;
            }
            n += snprintf(out + n, cap - n, "{COL:%u}", (unsigned)col);
            p += 2; continue;
        }
        if (b == 4) { n += snprintf(out + n, cap - n, "{/COL}"); p += 1; continue; }
        if (b == 8) {
            uint8_t idx = rd8(p + 1);
            if (vc && idx < ZH_MAX_VARS) {
                zh_read_guest_cstr(ZH_VARS + idx * 0x20, vc->vals[idx], sizeof vc->vals[idx]);
                vc->used |= (1 << idx);
            }
            n += snprintf(out + n, cap - n, "{VAR:%u}", (unsigned)idx);
            p += 2; continue;
        }
        if (b == 0x13) {
            uint8_t idx = rd8(p + 1);
            if (vc && idx < ZH_MAX_VARS) {
                uint8_t g = zh_read_action_btn(ZH_BUTTONS + idx * 8);
                if (g) {
                    vc->act_btns[idx] = g;
                    vc->act_used |= (1 << idx);
                }
            }
            n += snprintf(out + n, cap - n, "{ACT:%u}", (unsigned)idx);
            p += 2; continue;
        }
        if (b == 0x11 || b == 0x15) {
            uint32_t id = (b == 0x11)
                ? ((uint32_t)rd8(p + 1) << 8 | rd8(p + 2))
                : ((((uint32_t)rd8(p + 1) << 8 | rd8(p + 2)) + 0x8100) & 0xFFFF);
            int lang = rd8(ZH_LANG);
            if (id & 0x8000) { id &= 0x7FFF; lang = 0; }
            uint32_t bank = rd32(ZH_BANKS + lang * 4);
            if (!bank) break;
            if (b == 0x15) {
                if (depth == 4) break;
                ret[depth++] = p + 3;
            }
            p = bank + rd16(bank + id * 2 + 2);
            continue;
        }
        if (b == 2 || b == 5 || b == 6 || b == 0xD || b == 0x12 || b == 0x14 || b == 0x16 || b == 0x17 || b == 0x18) {
            n += snprintf(out + n, cap - n, "{C:0x%02X}", (unsigned)b);
            p += 1; continue;
        }
        if (b == 7 || b == 9 || b == 0xA || b == 0xC || b == 0x10 || (b >= 0x1A && b <= 0x1D)) {
            n += snprintf(out + n, cap - n, "{C:0x%02X:%02X}", (unsigned)b, (unsigned)rd8(p + 1));
            p += 2; continue;
        }
        if (b == 0xB || b == 0xE || b == 0xF || b == 0x19) {
            n += snprintf(out + n, cap - n, "{C:0x%02X:%02X%02X}", (unsigned)b, (unsigned)rd8(p + 1), (unsigned)rd8(p + 2));
            p += 3; continue;
        }
        if (b >= 0x20 && b < 0x7F) {
            out[n++] = (char)b;
        } else {
            const char *bn = zh_btn_name(b);
            if (bn) n += snprintf(out + n, cap - n, "{BTN:%s}", bn);
            else n += snprintf(out + n, cap - n, "{0x%02X}", (unsigned)b);
        }
        p += 1;
    }
    out[n] = 0;
    return n;
}

/* 按 0x3821f0 / keycaps.c 步进规则计算当前页（直至 0x00 或 0x02）的原版元素数，匹配 obj+44 (T_COUNT) */
static int zh_count_page_elems(uint32_t p) {
    uint32_t ret[4];
    int depth = 0, elems = 0;
    while (elems < 4096) {
        uint8_t b = rd8(p);
        if (b == 0) {
            if (!depth) break;
            p = ret[--depth];
            elems++;
            continue;
        }
        if (b == 2) break; /* 分页符，当前页到此为止 */
        if (b == 8) {
            if (depth == 4) break;
            ret[depth++] = p + 2;
            p = ZH_VARS + rd8(p + 1) * 0x20;
            elems++;
            continue;
        }
        if (b == 0x13) {
            if (depth == 4) break;
            ret[depth++] = p + 2;
            p = ZH_BUTTONS + rd8(p + 1) * 8;
            elems++;
            continue;
        }
        if (b == 0x11 || b == 0x15) {
            uint32_t id = (b == 0x11)
                ? ((uint32_t)rd8(p + 1) << 8 | rd8(p + 2))
                : ((((uint32_t)rd8(p + 1) << 8 | rd8(p + 2)) + 0x8100) & 0xFFFF);
            int lang = rd8(ZH_LANG);
            if (id & 0x8000) { id &= 0x7FFF; lang = 0; }
            uint32_t bank = rd32(ZH_BANKS + lang * 4);
            if (!bank) break;
            if (b == 0x15) {
                if (depth == 4) break;
                ret[depth++] = p + 3;
            }
            p = bank + rd16(bank + id * 2 + 2);
            elems++;
            continue;
        }
        switch (b) {
        case 1: case 4: case 5: case 6: case 0xd: case 0x12: case 0x14: case 0x16: case 0x17: case 0x18:
            p += 1; break;
        case 3: case 7: case 9: case 0xa: case 0xc: case 0x10: case 0x1a: case 0x1b: case 0x1c: case 0x1d:
            p += 2; break;
        case 0xb: case 0xe: case 0xf: case 0x19:
            p += 3; break;
        default:
            p += 1; break;
        }
        elems++;
    }
    return elems;
}

/* 统计当前页译文（至首个 {C:0x02} 或结束）的可见字符数，用于打字机比例同步 */
static int zh_count_visible_cp(const char *s) {
    int n = 0;
    while (*s) {
        if (strncmp(s, "{C:0x02}", 8) == 0) break;
        if (strncmp(s, "{NL}", 4) == 0) { s += 4; continue; }
        if (strncmp(s, "{/COL}", 6) == 0) { s += 6; continue; }
        if (strncmp(s, "{COL:", 5) == 0 || strncmp(s, "{C:", 3) == 0) {
            const char *end = strchr(s, '}');
            if (end) { s = end + 1; continue; }
        }
        if (strncmp(s, "{BTN:", 5) == 0 || strncmp(s, "{ACT:", 5) == 0 || strncmp(s, "{0x", 3) == 0) {
            const char *end = strchr(s, '}');
            if (end) { n++; s = end + 1; continue; }
        }
        uint8_t c = (uint8_t)*s;
        if (c < 0x80) s += 1;
        else if ((c & 0xE0) == 0xC0) s += 2;
        else if ((c & 0xF0) == 0xE0) s += 3;
        else if ((c & 0xF8) == 0xF0) s += 4;
        else s += 1;
        n++;
    }
    return n;
}

static void zh_expand_vars(const char *tmpl, const ZhVarCap *vc, ZhDrawCmd *cmd) {
    cmd->has_expanded = 0;
    cmd->utf8 = tmpl;
    int need_var = (vc && (vc->used || vc->act_used) && (strstr(tmpl, "{VAR:") || strstr(tmpl, "{ACT:")));
    const char *pg_end = strstr(tmpl, "{C:0x02}");
    if (!need_var && !pg_end) return;

    char *dst = cmd->expanded;
    size_t cap = sizeof cmd->expanded, o = 0;
    for (const char *s = tmpl; *s && o + 24 < cap; ) {
        if (strncmp(s, "{C:0x02}", 8) == 0) break; /* 仅展开当前页 */
        if (need_var && strncmp(s, "{VAR:", 5) == 0 && s[5] >= '0' && s[5] <= '7' && s[6] == '}') {
            int idx = s[5] - '0';
            const char *v = vc->vals[idx];
            const char *vzh = (v && v[0]) ? zh_dict_lookup(v) : NULL;
            const char *rep = vzh ? vzh : v;
            int w = snprintf(dst + o, cap - o, "%s", rep ? rep : "");
            if (w < 0) break;
            if ((size_t)w >= cap - o) { o = cap - 1; break; }
            o += (size_t)w;
            s += 7;
        } else if (need_var && strncmp(s, "{ACT:", 5) == 0 && s[5] >= '0' && s[5] <= '7' && s[6] == '}') {
            int idx = s[5] - '0';
            const char *bn = (vc->act_used & (1 << idx)) ? zh_btn_name(vc->act_btns[idx]) : NULL;
            int w = bn ? snprintf(dst + o, cap - o, "{BTN:%s}", bn)
                       : snprintf(dst + o, cap - o, "[按键]");
            if (w < 0) break;
            if ((size_t)w >= cap - o) { o = cap - 1; break; }
            o += (size_t)w;
            s += 7;
        } else {
            dst[o++] = *s++;
        }
    }
    dst[o] = 0;
    cmd->has_expanded = 1;
    cmd->utf8 = cmd->expanded;
}

void zh_text_commit_frame(void) {
    pthread_mutex_lock(&zh_mx);
    if (zh_credit_on && zh_is_title_frame && !zh_in_options_frame && zh_staging_n < ZH_MAX_CMDS) {
        ZhDrawCmd *cr = &zh_staging[zh_staging_n++];
        memset(cr, 0, sizeof *cr);
        cr->x = ZH_CENTER_X;
        cr->y = 14;
        cr->cx = 256;
        cr->box_w = 512;
        cr->size = 11;
        cr->height = 18;
        cr->colour = 0x00;
        cr->alpha = 115;
        cr->prio = 255;
        cr->visible_chars = -1;
        cr->choice_sel = -1;
        cr->show_wait_arrow = 0;
        cr->utf8 = ZH_CREDIT_TEXT;
    }
    zh_is_title_frame = 0;
    zh_in_options_frame = 0;
    int changed = (zh_staging_n != zh_published_n);
    if (!changed && zh_staging_n > 0) {
        for (int i = 0; i < zh_staging_n; i++) {
            const ZhDrawCmd *a = &zh_staging[i], *b = &zh_published[i];
            if (a->x != b->x || a->y != b->y || a->cx != b->cx || a->box_w != b->box_w ||
                a->size != b->size || a->height != b->height ||
                a->colour != b->colour || a->alpha != b->alpha ||
                a->choice_sel != b->choice_sel || a->show_wait_arrow != b->show_wait_arrow ||
                a->visible_chars != b->visible_chars ||
                a->has_expanded != b->has_expanded ||
                (a->has_expanded ? strcmp(a->expanded, b->expanded) != 0 : a->utf8 != b->utf8)) {
                changed = 1;
                break;
            }
        }
    }
    if (changed) {
        if (zh_staging_n > 0) memcpy(zh_published, zh_staging, (size_t)zh_staging_n * sizeof(ZhDrawCmd));
        zh_published_n = zh_staging_n;
        for (int i = 0; i < zh_published_n; i++) {
            if (zh_published[i].has_expanded) zh_published[i].utf8 = zh_published[i].expanded;
        }
        zh_pub_seq++;
    }
    zh_staging_n = 0;
    pthread_mutex_unlock(&zh_mx);
}

int zh_text_snapshot(ZhDrawCmd *dst, int max_cmds, uint64_t *out_seq) {
    pthread_mutex_lock(&zh_mx);
    int n = zh_published_n < max_cmds ? zh_published_n : max_cmds;
    if (n > 0) memcpy(dst, zh_published, (size_t)n * sizeof(ZhDrawCmd));
    for (int i = 0; i < n; i++) {
        if (dst[i].has_expanded) dst[i].utf8 = dst[i].expanded;
    }
    if (out_seq) *out_seq = zh_pub_seq;
    pthread_mutex_unlock(&zh_mx);
    return n;
}

void zh_text_set_prev_hook(RecHook prev) { zh_prev_fn_line = prev; }
void zh_text_set_suppress(int on) { zh_suppress_guest = on ? 1 : 0; }

static int zh_text_on_fn_line(Ctx *c) {
    if (!zh_enabled && !zh_dump_on) return 0;
    const uint32_t obj = c->r[4].u32[0];
    if (!obj) return 0;
    const uint32_t str = rd32(obj + 40);
    if (!str) return 0;

    const uint8_t state  = rd8(obj + 16);
    const uint16_t count = rd16(obj + 44);
    if (count == 0 && state != 2) return 0;

    const int box_w      = (int)rd16(obj + 30);
    const int box_h      = (int)rd16(obj + 32);
    const int cx         = (int)(int16_t)rd16(obj + 26);
    const int cy         = (int)(int16_t)rd16(obj + 28);
    const int x          = cx - (box_w >> 1);
    const int y          = cy - (box_h >> 1) + 4;
    const uint32_t col   = rd8(obj + 20);
    const uint32_t alpha = rd8(obj + 22);
    const uint32_t prio  = rd8(obj + 23);
    const int size       = (int)rd16(obj + 34);
    int height           = (int)rd16(obj + 36);
    if (height <= 0 || height > 128) height = size > 0 ? size : 21;
    const int8_t choice_sel = (state == 2) ? (int8_t)rd8(obj + 72) : -1;

    char key[ZH_KEY_CAP];
    ZhVarCap vc;
    if (zh_flatten_key(str, key, sizeof key, &vc) <= 0) return 0;

    if (zh_dump_on) zh_dump_record(key, x, y, size, height, col);
    if (!zh_enabled) return 0;

    /* 判定当前帧是否处于标题主菜单（仅在标题主菜单底部显示署名，不干扰设置页与游戏本体） */
    if (zh_credit_on && (
            strstr(key, "Begin a new game.") ||
            strstr(key, "Load a saved game.") ||
            strstr(key, "Change various game options.") ||
            strcmp(key, "NEW GAME") == 0 ||
            strcmp(key, "LOAD GAME") == 0 ||
            strcmp(key, "OPTIONS") == 0 ||
            strstr(key, "PRESS START") != NULL)) {
        zh_is_title_frame = 1;
    }

    const int has_next_page = (strstr(key, "{C:0x02}") != NULL);
    const char *zh = zh_dict_lookup(key);
    if (!zh && has_next_page) {
        const char *pg = strstr(key, "{C:0x02}");
        size_t flen = (size_t)(pg - key);
        if (flen > 0 && flen < sizeof key) {
            char first_key[ZH_KEY_CAP];
            memcpy(first_key, key, flen);
            first_key[flen] = 0;
            zh = zh_dict_lookup(first_key);
        }
    }
    if (!zh) return 0;

    if (zh_dbg_on && zh_dbg_n < 40) {
        static uint32_t dbg_h[40];
        uint32_t kh = fnv1a(key) ^ ((uint32_t)x * 131u) ^ ((uint32_t)y * 977u);
        int dup = 0;
        for (int i = 0; i < zh_dbg_n; i++) if (dbg_h[i] == kh) { dup = 1; break; }
        if (!dup) {
            dbg_h[zh_dbg_n++] = kh;
            L("zh_dbg: [%d] key=\"%s\" x=%d y=%d cx=%d bw=%d st=%u cnt=%u sz=%d h=%d col=0x%x alpha=%u\n",
              zh_dbg_n, key, x, y, cx, box_w, state, count, size, height, col, alpha);
        }
    }

    const int page_elems = (state != 2) ? zh_count_page_elems(str) : 0;

    pthread_mutex_lock(&zh_mx);
    if (zh_staging_n < ZH_MAX_CMDS) {
        ZhDrawCmd *cmd = &zh_staging[zh_staging_n++];
        cmd->x = x;
        cmd->y = y;
        cmd->cx = cx;
        cmd->box_w = box_w;
        cmd->size = size;
        cmd->height = height;
        cmd->colour = col;
        cmd->alpha = alpha;
        cmd->prio = prio;
        cmd->text_obj = obj;
        cmd->choice_sel = choice_sel;
        cmd->visible_chars = -1;
        cmd->show_wait_arrow = 0;
        zh_expand_vars(zh, &vc, cmd);
        if (state != 2 && page_elems > 0 && count < page_elems) {
            int zh_cp = zh_count_visible_cp(cmd->utf8);
            if (zh_cp > 0) {
                int vis = (zh_cp * (int)count) / page_elems;
                if (vis < 1) vis = 1;
                cmd->visible_chars = vis;
            }
        }
        cmd->show_wait_arrow = (has_next_page && cmd->visible_chars < 0 && state != 3 && state != 2) ? 1 : 0;
    }
    pthread_mutex_unlock(&zh_mx);

    return zh_suppress_guest ? 1 : 0;
}

static int hk_zh_line_chained(Ctx *c) {
    if (zh_in_prev) return 0; /* 放行 keycaps_on_fn_line 内部 guest_call(FN_LINE) */
    if (zh_text_on_fn_line(c)) return 1;
    if (!zh_prev_fn_line) return 0;
    zh_in_prev = 1;
    int r = zh_prev_fn_line(c);
    zh_in_prev = 0;
    return r;
}

extern const char *host_exe_dir(void);

const char *zh_text_default_font_path(void) {
    const char *env = getenv("HG_ZH_FONT");
    if (env && env[0]) return env;
    static char path_buf[1088];
    snprintf(path_buf, sizeof path_buf, "%s/zh_cn/HarmonyOS_Sans_SC_Medium.ttf", host_exe_dir());
    FILE *f = fopen(path_buf, "rb");
    if (f) { fclose(f); return path_buf; }
    static const char *const candidates[] = {
        "zh_cn/HarmonyOS_Sans_SC_Medium.ttf",
        "../zh_cn/HarmonyOS_Sans_SC_Medium.ttf",
        NULL
    };
    for (int i = 0; candidates[i]; i++) {
        f = fopen(candidates[i], "rb");
        if (f) { fclose(f); return candidates[i]; }
    }
    return path_buf;
}

static const char *zh_default_dict_path(void) {
    const char *env = getenv("HG_ZH_DICT");
    if (env && env[0]) return env;
    static char path_buf[1088];
    snprintf(path_buf, sizeof path_buf, "%s/zh_cn/dict.tsv", host_exe_dir());
    FILE *f = fopen(path_buf, "rb");
    if (f) { fclose(f); return path_buf; }
    return "zh_cn/dict.tsv";
}

void zh_text_init(void) {
    const char *en = getenv("HG_ZH_ENABLE");
    if (en && strcmp(en, "0") == 0) zh_enabled = 0;

    const char *dual = getenv("HG_ZH_DUAL");
    if (dual && strcmp(dual, "1") == 0) zh_suppress_guest = 0;

    const char *cr = getenv("HG_ZH_CREDIT");
    if (cr && strcmp(cr, "0") == 0) zh_credit_on = 0;

    const char *dbg = getenv("HG_ZH_DBG");
    if (dbg && strcmp(dbg, "1") == 0) zh_dbg_on = 1;

    const char *dp = getenv("HG_ZH_DUMP");
    if (dp && strcmp(dp, "1") == 0) {
        zh_dump_on = 1;
        zh_dump_fp = fopen("zh_captured.tsv", "a");
        L("zh_text: 已开启精确去重运行时抓词 -> zh_captured.tsv\n");
    }

    zh_load_dict(zh_default_dict_path());
    L("zh_text: 默认中文字体 -> %s (suppress=%d)\n", zh_text_default_font_path(), zh_suppress_guest);

    set_hook(ZH_FN_LINE, hk_zh_line_chained);
}
