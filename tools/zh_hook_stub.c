/*
 * HauntingGround-Recomp-Project 主机侧中文文本 Hook 核心骨架 (recomp/game/zh_text.c)
 *
 * 设计要点（已核对上游 HEAD 1db0f0c）：
 *   1. runtime.c 的 set_hook() 为单槽覆盖，不可与 keycaps.c 各自调用 set_hook(FN_TEXT)。
 *      接入时由 keycaps.c 或 overrides.c 做统一转发：
 *        - 在 keycaps.c 的 hk_text() 末尾调用 zh_text_on_fn_text(c)（若返回 1 则跳过原版英文绘制）；
 *        - 或通过 zh_text_set_prev_hook() 链式调用先前的 FN_TEXT hook。
 *   2. gsvk_present() 运行在 UI 线程，本文件 Hook 运行在游戏 EE 线程。
 *      使用 pthread_mutex_t + 双缓冲（staging / published）保证无撕裂，
 *      并在 60/120/240Hz 重复呈现同一游戏帧时保持文字稳定不闪烁。
 *   3. 键格式与 tools/cvm_msg_extractor.py 保持一致（{NL}, {BTN:Circle:c1}, {COL:n}, {/COL}, {VAR:n}, {ACT:n}），
 *      并支持在运行时捕获 {VAR:n} 的英文值、代入译文模板后再交由 stb_truetype 渲染。
 *
 * 环境变量:
 *   HG_ZH_ENABLE=0        临时关闭中文拦截（回退原版英文对照）
 *   HG_ZH_DUMP=1          开启运行时抓词：精确字符串去重追加写入 zh_captured.tsv
 *   HG_ZH_DICT=path       指定中英对照 TSV 词典路径（默认 zh_cn/dict.tsv）
 *   HG_ZH_FONT=path       指定中文字体路径（默认 zh_cn/HarmonyOS_Sans_SC_Medium.ttf）
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ee_runtime.h"
#include "hle.h"
#include "game/guest.h"

void set_hook(uint32_t a, RecHook h);

/* 美版 SLUS_210.75 已知文本引擎地址（已与 recomp/game/keycaps.c 核对一致） */
enum {
    ZH_FN_TEXT    = 0x384650,   /* (text, x, y, colour, str, alpha, prio, size, [sp] height) */
    ZH_FN_LINE    = 0x382d30,   /* (text): 绘制单行，含 obj+0x2c 打字机进度 */
    ZH_FN_WIDTH   = 0x382730,   /* (text, walk_blk): 宽度计算（居中与文本框） */
    ZH_BANKS      = 0x1991ec0,  /* 各语言消息表指针数组 */
    ZH_VARS       = 0x1991ed0,  /* 0x08 n: 32-byte 动态变量字符串 */
    ZH_BUTTONS    = 0x1991f50,  /* 0x13 n: 8-byte 手柄按键宏 */
    ZH_LANG       = 0x47b350,   /* 当前语言索引 */
    ZH_FRAME_BEG  = 0x1b86a0    /* game frame_begin（见 overrides.c:55） */
};

#define ZH_MAX_CMDS      256
#define ZH_MAX_VARS      8
#define ZH_DICT_BUCKETS  8192
#define ZH_DUMP_BUCKETS  8192
#define ZH_KEY_CAP       4096
#define ZH_LINE_CAP      16384

/* ------------------------------------------------------------------ 公开绘制命令结构 */
typedef struct {
    int x, y, size, height;
    uint32_t colour, alpha, prio;
    uint32_t text_obj;
    int visible_chars;          /* -1 表示全句显示；>=0 表示打字机进度 */
    const char *utf8;           /* 指向不可变词典或渲染缓冲（如展开 {VAR:n}） */
    char expanded[1024];        /* 含 {VAR:n} 替换后的最终 UTF-8（若 var_mask != 0） */
    uint8_t has_expanded;
} ZhDrawCmd;

/* ------------------------------------------------------------------ 简易哈希表 */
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
static int zh_suppress_guest = 0;   /* 接入 stb_truetype 覆盖层后置为 1 跳过原版英文绘制 */
static int zh_dump_on = 0;
static FILE *zh_dump_fp = NULL;
static RecHook zh_prev_fn_text = NULL;

/* 双缓冲绘制队列（EE 线程写入 staging，frame_begin 或提交时发布至 published，UI 线程只读拷贝） */
static pthread_mutex_t zh_mx = PTHREAD_MUTEX_INITIALIZER;
static ZhDrawCmd zh_staging[ZH_MAX_CMDS];
static int zh_staging_n = 0;
static ZhDrawCmd zh_published[ZH_MAX_CMDS];
static int zh_published_n = 0;
static uint64_t zh_last_seq = 0;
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

/* ------------------------------------------------------------------ 词典加载与查询 */
static void zh_dict_insert(const char *en, const char *zh) {
    if (!en || !*en || !zh || !*zh) return;
    uint32_t b = fnv1a(en) & (ZH_DICT_BUCKETS - 1);
    for (ZhEntry *e = zh_dict[b]; e; e = e->next) {
        if (strcmp(e->en, en) == 0) return;
    }
    ZhEntry *e = (ZhEntry *)malloc(sizeof(ZhEntry));
    if (!e) return;
    e->en = strdup(en);
    e->zh = strdup(zh);
    if (!e->en || !e->zh) { free(e->en); free(e->zh); free(e); return; }
    e->next = zh_dict[b];
    zh_dict[b] = e;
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
        /* 若是抓词模板行 "<en>\t\t# x=..."（第二列为空，第三列为注释）则跳过 */
        if (zh[0] == '\t' || zh[0] == 0) continue;
        /* 剥离可选第三列备注（格式: "<en>\t<zh>\t# ..."） */
        char *note = strchr(zh, '\t');
        if (note) *note = 0;
        if (!zh[0]) continue;

        zh_dict_insert(p, zh);
        count++;
    }
    free(line);
    fclose(f);
    L("zh_text: 已加载 %d 条中文词典 (%s)\n", count, path);
}

/* ------------------------------------------------------------------ 运行时抓词（精确去重，无哈希碰撞漏词） */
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

/* ------------------------------------------------------------------ 统一键名扁平化（与 cvm_msg_extractor.py 一致） */
typedef struct {
    char vals[ZH_MAX_VARS][64];
    int used;
} ZhVarCap;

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
    if (vc) { memset(vc, 0, sizeof *vc); }
    while (n + 32 < cap) {
        uint8_t b = rd8(p);
        if (b == 0) {
            if (!depth) { out[n] = 0; return n; }
            p = ret[--depth];
            continue;
        }
        if (b == 1) {
            n += snprintf(out + n, cap - n, "{NL}");
            p += 1; continue;
        }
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
        if (b == 4) {
            n += snprintf(out + n, cap - n, "{/COL}");
            p += 1; continue;
        }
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

/* 将译文模板中的 {VAR:n} 替换为运行时变量值（如存在中文变量译文则先查词典） */
static void zh_expand_vars(const char *tmpl, const ZhVarCap *vc, ZhDrawCmd *cmd) {
    cmd->has_expanded = 0;
    cmd->utf8 = tmpl;
    if (!vc || !vc->used || !strstr(tmpl, "{VAR:")) return;

    char *dst = cmd->expanded;
    int cap = (int)sizeof cmd->expanded, o = 0;
    for (const char *s = tmpl; *s && o + 2 < cap; ) {
        if (strncmp(s, "{VAR:", 5) == 0 && s[5] >= '0' && s[5] <= '7' && s[6] == '}') {
            int idx = s[5] - '0';
            const char *v = vc->vals[idx];
            const char *vzh = (v && v[0]) ? zh_dict_lookup(v) : NULL;
            const char *rep = vzh ? vzh : v;
            o += snprintf(dst + o, cap - o, "%s", rep ? rep : "");
            s += 7;
        } else {
            dst[o++] = *s++;
        }
    }
    dst[o] = 0;
    cmd->has_expanded = 1;
    cmd->utf8 = cmd->expanded;
}

/* ------------------------------------------------------------------ 线程安全双缓冲接口 */
/* 游戏线程在每帧开始前调用（提交上一帧的完整中文绘制队列并清空 staging） */
void zh_text_commit_frame(void) {
    pthread_mutex_lock(&zh_mx);
    memcpy(zh_published, zh_staging, (size_t)zh_staging_n * sizeof(ZhDrawCmd));
    zh_published_n = zh_staging_n;
    zh_staging_n = 0;
    zh_pub_seq++;
    pthread_mutex_unlock(&zh_mx);
}

/* UI 线程在呈现前调用：原子拷贝最近一帧完整的中文命令队列（不清空，防高刷屏闪烁） */
int zh_text_snapshot(ZhDrawCmd *dst, int max_cmds, uint64_t *out_seq) {
    pthread_mutex_lock(&zh_mx);
    int n = zh_published_n < max_cmds ? zh_published_n : max_cmds;
    if (n > 0) memcpy(dst, zh_published, (size_t)n * sizeof(ZhDrawCmd));
    if (out_seq) *out_seq = zh_pub_seq;
    pthread_mutex_unlock(&zh_mx);
    return n;
}

/* ------------------------------------------------------------------ FN_TEXT (0x384650) 拦截逻辑 */
void zh_text_set_prev_hook(RecHook prev) { zh_prev_fn_text = prev; }
void zh_text_set_suppress(int on) { zh_suppress_guest = on ? 1 : 0; }

int zh_text_on_fn_text(Ctx *c) {
    if (!zh_enabled && !zh_dump_on) return 0;
    const uint32_t obj = c->r[4].u32[0];
    const uint32_t str = c->r[8].u32[0];
    if (!str) return 0;

    const int x          = (int32_t)c->r[5].u32[0];
    const int y          = (int32_t)c->r[6].u32[0];
    const uint32_t col   = c->r[7].u32[0];
    const uint32_t alpha = c->r[9].u32[0];
    const uint32_t prio  = c->r[10].u32[0];
    const int size       = (int32_t)c->r[11].u32[0];
    /* 第 9 个参数 height 在栈槽 [sp + 0]（见 recomp/game/options.c:34,93） */
    const uint32_t sp    = c->r[29].u32[0];
    int height           = sp ? (int32_t)rd32(sp) : size;
    if (height <= 0 || height > 128) height = size > 0 ? size : 21;

    char key[ZH_KEY_CAP];
    ZhVarCap vc;
    if (zh_flatten_key(str, key, sizeof key, &vc) <= 0) return 0;

    if (zh_dump_on) zh_dump_record(key, x, y, size, height, col);
    if (!zh_enabled) return 0;

    const char *zh = zh_dict_lookup(key);
    if (!zh) return 0;

    pthread_mutex_lock(&zh_mx);
    if (zh_staging_n < ZH_MAX_CMDS) {
        ZhDrawCmd *cmd = &zh_staging[zh_staging_n++];
        cmd->x = x;
        cmd->y = y;
        cmd->size = size;
        cmd->height = height;
        cmd->colour = col;
        cmd->alpha = alpha;
        cmd->prio = prio;
        cmd->text_obj = obj;
        cmd->visible_chars = -1;
        zh_expand_vars(zh, &vc, cmd);
    }
    zh_last_seq++;
    pthread_mutex_unlock(&zh_mx);

    return zh_suppress_guest ? 1 : 0;
}

static int hk_zh_text_chained(Ctx *c) {
    /* 先执行原链（如 keycaps.c 的键盘偏移逻辑），再做中文拦截 */
    if (zh_prev_fn_text && zh_prev_fn_text(c)) return 1;
    return zh_text_on_fn_text(c);
}

const char *zh_text_default_font_path(void) {
    const char *env = getenv("HG_ZH_FONT");
    if (env && env[0]) return env;
    static const char *const candidates[] = {
        "zh_cn/HarmonyOS_Sans_SC_Medium.ttf",
        NULL
    };
    for (int i = 0; candidates[i]; i++) {
        FILE *f = fopen(candidates[i], "rb");
        if (f) { fclose(f); return candidates[i]; }
    }
    return candidates[0];
}

void zh_text_init(void) {
    const char *en = getenv("HG_ZH_ENABLE");
    if (en && strcmp(en, "0") == 0) zh_enabled = 0;

    const char *dp = getenv("HG_ZH_DUMP");
    if (dp && strcmp(dp, "1") == 0) {
        zh_dump_on = 1;
        zh_dump_fp = fopen("zh_captured.tsv", "a");
        L("zh_text: 已开启精确去重运行时抓词 -> zh_captured.tsv\n");
    }

    const char *dict = getenv("HG_ZH_DICT");
    zh_load_dict(dict ? dict : "zh_cn/dict.tsv");
    L("zh_text: 默认中文字体 -> %s\n", zh_text_default_font_path());

    /* 注意：不要直接覆盖 keycaps.c 的 hook！应由 overrides.c/keycaps.c 显式传入 prev hook 并调用 */
    if (zh_prev_fn_text) {
        set_hook(ZH_FN_TEXT, hk_zh_text_chained);
    }
}
