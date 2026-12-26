// modsync_mirror.c — MHGURecomp 通用表现同步 (MSYNC port 47350, mod_id=8)
#include "../modsync_game.h"

#define MIRROR_MOD_ID 8u
#define MIRROR_KIND_STATE 1u
#define MIRROR_KIND_SKEL 3u
#define MIRROR_KIND_ITEMFX 4u
#define MIRROR_KIND_EXTRA 5u
#define MIRROR_KIND_COMP 6u
#define MIRROR_BODY_LEN 32u
#define ITEMFX_BODY_LEN 8u
#define ITEMFX_QUEUE_MAX 4u
#define SKEL_MODELS_MAX 12u
#define SKEL_ENTRY_MAX 96u
#define EXTRA_MODELS_MAX 2u
#define EXTRA_ENTRY_MAX 160u
#define EXTRA_CHUNK_ENTRIES 100u
#define EXTRA_DEPS_MAX 4u
#define EXTRA_NAME_MAX 64u
#define EXTRA_BODY_MIN 92u
#define EXTRA_STORE_SIZE 0xfd0u
#define EXTRA_ACTIVE_AGE 0.60f
#define COMP_HEADER_LEN 48u
#define COMP_ACTIVE_AGE 0.60f

typedef uint32_t U;
typedef struct { uint16_t major, minor, patch; char name[64]; } PluginInitParam;
typedef struct { void *target, *detour, *original, *context; void **cell; bool has_context; } Hook;
extern U forge_mem_getMainTextAddr(void);
extern void forge_log(int level, const char *fmt, ...);
extern Hook forge_hook_create(void *target, void *detour, void **original);

#define EXPORT __attribute__((visibility("default")))
#define FIELD(type, obj, off) (*(volatile type *)(uintptr_t)((obj) + (off)))

typedef U (__attribute__((pcs("aapcs-vfp"))) *LayerFn)(U actor, U layer, U motion, U flags,
                                                       float blend, float frame, float speed);
typedef void (*DrawModelFn)(void *model, U ctx);
typedef U (*EvalPoseFn)(void *actor, U b, U c, U d);
typedef U (*MedicineFxFn)(U actor, U b, U c, U d);
typedef void (*ActorDrawFn)(U actor, U ctx);
typedef U (*GetResourceFn)(U mgr, U dti, const char *name, U flags);
typedef void (*ReleaseResFn)(U res);

static U base;
static U start_clip_addr;
static Msync sync_state;
static bool sync_ready;
static DrawModelFn orig_draw_model;
static EvalPoseFn orig_eval_a, orig_eval_b;
static MedicineFxFn orig_medicine_fx;

// 额外模型（坐骑等）通用镜像基础：
// 发送端在本地玩家 actor 绘制期间捕获额外 model 对象；接收端按资源名重建代理模型，
// 用 0x739da4 actor draw ctx 在远端玩家绘制前用 0xb3b124 画出。
static ActorDrawFn orig_actor_draw;
static GetResourceFn orig_get_resource;
static int draw_cur_slot = -1;
static U draw_cur_actor, draw_cur_ctx;
struct ProbeRes {
    U ptr, type;
    char name[EXTRA_NAME_MAX];
    uint8_t dep_n;
    U dep_type[EXTRA_DEPS_MAX];
    char dep_name[EXTRA_DEPS_MAX][EXTRA_NAME_MAX];
};
static struct ProbeRes probe_resmap[64];
static uint32_t probe_resmap_n;
static struct { U type; char name[EXTRA_NAME_MAX]; } probe_recent_deps[EXTRA_DEPS_MAX];
static uint8_t probe_recent_n;
static uint32_t probe_res_hook_tries;
static U probe_last_res_fn;

// 原生道具效果分发 (base+0x2fafc4) 时机同步：
// Rise Mobile Medicine 把本地生效推迟到加速后的 elapsed；而远端副本会在原始时机触发一次。
// 发送端在真正调用 native_medicine_effect 时广播 kind=4；接收端先扣住远端副本的提前调用，
// 收到事件后再用相同参数调用原生函数，使特效/音效/HP 条出现时间与喝药方一致。
struct PendingFx {
    uint8_t active;
    U actor, b, c, d;
};
static struct PendingFx fx_native[4];
static uint8_t fx_events[4];
static uint8_t fx_last_valid[4];
static uint16_t fx_last_seq[4];
static uint16_t fx_tx_seq[4];
static U fx_actor_seen[4];

struct PeerMotion {
    uint8_t valid;
    uint16_t motion, last_seq;
    float frame, speed, age;
    float x, y, z;
    uint16_t heading, target;
};
static struct PeerMotion peers[4];

struct SkelEntry { uint8_t kind; U mat[16]; };
struct SkelModel { uint8_t id, count; U root[16]; };
struct SkelState {
    uint8_t valid, nm;
    uint16_t seq;
    float age;
    struct SkelModel m[SKEL_MODELS_MAX];
    struct SkelEntry e[SKEL_ENTRY_MAX];
};
static struct SkelState skel_rx[4];
static struct SkelState skel_live;
static struct SkelState eval_tx;
static uint8_t eval_tx_valid;
static uint8_t skel_tx_buf[MSYNC_BODY_MAX];


// kind=5 extra model state
struct ExtraSrc {
    uint8_t used, meta_ok;
    U ptr, res;
    uint32_t seen_frame;
    char name[EXTRA_NAME_MAX + 1];
    U type;
    uint8_t dep_n;
    U dep_type[EXTRA_DEPS_MAX];
    char dep_name[EXTRA_DEPS_MAX][EXTRA_NAME_MAX + 1];
};
static struct ExtraSrc extra_src[4][EXTRA_MODELS_MAX];
static uint32_t extra_frame_id;

struct ExtraRx {
    uint8_t valid, chunks, got_mask, name_len, dep_n;
    float age;
    uint16_t total, reserved;
    char name[EXTRA_NAME_MAX + 1];
    U model_type;
    U dep_type[EXTRA_DEPS_MAX];
    char dep_name[EXTRA_DEPS_MAX][EXTRA_NAME_MAX + 1];
    U masks[3];
    U root[16];
    struct SkelEntry e[EXTRA_ENTRY_MAX];
};
static struct ExtraRx extra_rx[4][EXTRA_MODELS_MAX];
static U extra_actor_seen[4];

struct ExtraProxy {
    uint8_t state; // 0 none, 1 loading, 2 ready
    uint8_t dep_n;
    U resource;
    U dep_res[EXTRA_DEPS_MAX];
    uint32_t wait_ticks;
    char name[EXTRA_NAME_MAX + 1];
    U model_type;
    U dep_type[EXTRA_DEPS_MAX];
    char dep_name[EXTRA_DEPS_MAX][EXTRA_NAME_MAX + 1];
};
static struct ExtraProxy extra_proxy[4][EXTRA_MODELS_MAX];
static uint8_t extra_proxy_storage[4][EXTRA_MODELS_MAX][EXTRA_STORE_SIZE] __attribute__((aligned(16)));

// kind=6 companion (palico) actor mirror
struct CompRx {
    uint8_t valid, nm;
    uint16_t seq;
    float age;
    U sig;
    float x, y, z;
    float q[4];
    float s[3];
    uint16_t heading;
    uint8_t area;
    struct SkelModel m[SKEL_MODELS_MAX];
    struct SkelEntry e[SKEL_ENTRY_MAX];
};
static struct CompRx comp_rx[4];
static struct SkelState comp_live;
static uint8_t comp_tx_buf[MSYNC_BODY_MAX];

static U comp_cats[4][4];
static uint8_t comp_cat_cnt[4];
static uint32_t comp_sig_logs;

static int actor_slot(U actor) {
    for (int i = 0; i < 4; i++)
        if (actor && msync_actor_for_slot((uint8_t)i) == actor) return i;
    return -1;
}

// ---- kind=1 body/root ----
static void apply_motion(U actor, const struct PeerMotion *p) {
    if (!actor || !p->valid || !p->motion || p->motion == 0xffffu) return;
    if (!(p->speed >= 0.f && p->speed <= 8.f)) return;
    if (!(p->frame >= 0.f && p->frame <= 100000.f)) return;
    if ((p->motion >> 8) == 5u) {
        U avt = FIELD(U, actor, 0u);
        U layer_fn = avt ? FIELD(U, avt, 0xc4u) : 0u;
        if (layer_fn)
            ((LayerFn)(uintptr_t)layer_fn)(actor, 0u, 5000u + (p->motion & 0xffu), 0x81u,
                                           0.f, p->frame, p->speed);
        else
            ((LayerFn)(uintptr_t)(base + 0x954640u))(actor, 0u, p->motion, 0u, 0.f, p->frame, p->speed);
    } else {
        ((LayerFn)(uintptr_t)(base + 0x954640u))(actor, 0u, p->motion, 0u, 0.f, p->frame, p->speed);
    }
    FIELD(float, actor, 0x40u) = p->x;
    FIELD(float, actor, 0x44u) = p->y;
    FIELD(float, actor, 0x48u) = p->z;
    FIELD(uint16_t, actor, 0xfecu) = p->heading;
    FIELD(uint16_t, actor, 0x14a0u) = p->target;
}

// ---- kind=3 generic skeleton mirror ----
// +0x498 = uint8 map[kind] -> record index (0xff none)
// +0x494 = 160-byte records, posed matrix at record +0x10, root matrix at +0xb0
static uint16_t skel_pack_model(U obj, U *root_out, struct SkelEntry *out, uint16_t max) {
    if (!obj) return 0;
    U map = FIELD(U, obj, 0x498u), recs = FIELD(U, obj, 0x494u), count = FIELD(U, obj, 0x490u);
    if (!map || !recs || !count || count > 256u || max == 0) return 0;
    for (int k = 0; k < 16; k++) root_out[k] = FIELD(U, obj, 0xb0u + 4u * (unsigned)k);
    uint16_t n = 0;
    for (U kind = 0; kind < 256u && n < max; kind++) {
        U idx = FIELD(uint8_t, map, kind);
        if (idx == 0xffu || idx >= count) continue;
        U rec = recs + 160u * idx + 0x10u;
        out[n].kind = (uint8_t)kind;
        for (int k = 0; k < 16; k++) out[n].mat[k] = FIELD(U, rec, 4u * (unsigned)k);
        n++;
    }
    return n;
}

static U model_ptr(U actor, uint8_t id) {
    if (!actor) return 0;
    if (id == 0) return actor;
    if (id <= 9) { // parts 0..8 are themselves model objects (actor+0x2384[no]); part0==actor
        return FIELD(U, actor, 0x2384u + 4u * (unsigned)(id - 1));
    }
    return 0;
}

// build model list state from actor's parts (ids 1..9 dedup with id0)
static void skel_build_state(U actor, struct SkelState *st) {
    st->nm = 0;
    st->valid = 0;
    if (!actor) return;
    U used[SKEL_MODELS_MAX];
    uint16_t used_n = 0, total = 0;
    uint8_t nm = 0;
    for (uint8_t id = 0; id <= 9u; id++) {
        U obj = model_ptr(actor, id);
        if (!obj) continue;
        int dup = 0;
        for (uint16_t j = 0; j < used_n; j++) if (used[j] == obj) dup = 1;
        if (dup) continue;
        U root[16];
        uint16_t cnt = skel_pack_model(obj, root, st->e + total, (uint16_t)(SKEL_ENTRY_MAX - total));
        if (!cnt) continue;
        if (nm >= SKEL_MODELS_MAX) break;
        st->m[nm].id = id;
        st->m[nm].count = (uint8_t)cnt;
        for (int k = 0; k < 16; k++) st->m[nm].root[k] = root[k];
        used[used_n++] = obj;
        total += cnt;
        nm++;
    }
    st->nm = nm;
    st->valid = nm ? 1 : 0;
}

static void skel_send_actor(U actor, uint8_t slot) {
    if (!actor) return;
    struct SkelState *src;
    if (eval_tx_valid && eval_tx.nm) src = &eval_tx;
    else { skel_build_state(actor, &skel_live); src = &skel_live; }
    if (!src->nm) return;
    uint8_t *b = skel_tx_buf;
    uint16_t off = 1;
    uint8_t nm = src->nm;
    if (nm > SKEL_MODELS_MAX) nm = SKEL_MODELS_MAX;
    uint16_t total = 0;
    uint8_t out_nm = 0;
    for (uint8_t j = 0; j < nm; j++) {
        uint8_t cnt = src->m[j].count;
        uint16_t need = (uint16_t)(4u + 64u + (uint32_t)cnt * 65u);
        if (off + need > MSYNC_BODY_MAX) break;
        b[off++] = src->m[j].id;
        b[off++] = cnt;
        b[off++] = 0; b[off++] = 0;
        for (int k = 0; k < 16; k++) msync_put32(b + off + 4 * k, src->m[j].root[k]);
        off += 64;
        for (uint8_t i = 0; i < cnt; i++) {
            b[off++] = src->e[total + i].kind;
            for (int k = 0; k < 16; k++) msync_put32(b + off + 4 * k, src->e[total + i].mat[k]);
            off += 64;
        }
        total += cnt;
        out_nm++;
    }
    if (!out_nm) return;
    b[0] = out_nm;
    msync_send(&sync_state, MIRROR_KIND_SKEL, slot, b, off);
}

static void skel_apply_model(U obj, const U root[16], const struct SkelEntry *e, uint8_t n) {
    if (!obj) return;
    U map = FIELD(U, obj, 0x498u), recs = FIELD(U, obj, 0x494u), count = FIELD(U, obj, 0x490u);
    if (!map || !recs || !count || count > 256u) return;
    for (int k = 0; k < 16; k++) FIELD(U, obj, 0xb0u + 4u * (unsigned)k) = root[k];
    for (uint8_t i = 0; i < n; i++) {
        U idx = FIELD(uint8_t, map, e[i].kind);
        if (idx == 0xffu || idx >= count) continue;
        U rec = recs + 160u * idx + 0x10u;
        for (int k = 0; k < 16; k++) FIELD(U, rec, 4u * (unsigned)k) = e[i].mat[k];
    }
}

static void skel_apply_remote(U remote, const struct SkelState *sk) {
    if (!remote) return;
    for (uint8_t j = 0; j < sk->nm; j++) {
        U obj = model_ptr(remote, sk->m[j].id);
        if (!obj) continue;
        // compute entry offset by scanning prior counts
        uint16_t first = 0;
        for (uint8_t q = 0; q < j; q++) first += sk->m[q].count;
        skel_apply_model(obj, sk->m[j].root, sk->e + first, sk->m[j].count);
    }
}

static void start_clip(U actor, U motion, float blend, float frame, float speed) {
    ((LayerFn)(uintptr_t)(base + 0x954640u))(actor, 0u, motion, 0u, blend, frame, speed);
}

// ---- kind=4 item effect timing ----
// 规则：发送端真实 native 调用发事件；接收端远端副本的原生 0x2fafc4 一律扣下
//（只保存参数），每个事件恰好重放一次原生调用。这样无论观察端原生调用本来
//偏早还是偏晚，都不会出现第二次生效。
static U medicine_fx_hook(U actor, U b, U c, U d) {
    U a = actor;
    int slot = actor_slot(a);
    uint8_t me = msync_local_slot();
    if (slot >= 0 && (uint8_t)slot == me) {
        if (sync_ready && sync_state.fd > 0) {
            uint16_t item = a ? FIELD(uint16_t, a, 0x2520u) : 0u;
            uint16_t grp = a ? FIELD(uint16_t, a, 0x2506u) : 0u;
            uint16_t act = a ? FIELD(uint16_t, a, 0x250au) : 0u;
            uint16_t seq = ++fx_tx_seq[slot];
            if (!seq) seq = ++fx_tx_seq[slot];
            uint8_t body[ITEMFX_BODY_LEN];
            msync_put16(body, seq);
            msync_put16(body + 2, item);
            msync_put16(body + 4, grp);
            msync_put16(body + 6, act);
            for (int k = 0; k < 5; k++)
                msync_send(&sync_state, MIRROR_KIND_ITEMFX, (uint8_t)slot, body, ITEMFX_BODY_LEN);
        }
        return orig_medicine_fx ? orig_medicine_fx(actor, b, c, d) : 0u;
    }
    if (slot >= 0 && (uint8_t)slot != me) {
        uint8_t s = (uint8_t)slot;
        fx_native[s].active = 1;
        fx_native[s].actor = a;
        fx_native[s].b = b;
        fx_native[s].c = c;
        fx_native[s].d = d;
        return 0u;
    }
    return orig_medicine_fx ? orig_medicine_fx(actor, b, c, d) : 0u;
}

static int probe_is_part(U actor, U model) {
    if (!actor || !model) return 0;
    for (uint8_t id = 0; id <= 9u; id++)
        if (model_ptr(actor, id) == model) return 1;
    return 0;
}

static int probe_name(char *out, int max, U p) {
    if (!out || max <= 1 || !p || p < 0x1000u || p >= 0xfffffff0u) return 0;
    int i = 0;
    for (; i < max - 1; i++) {
        uint8_t c = msync_ld8(p + (U)i);
        if (!c) { out[i] = 0; return i; }
        if (c < 0x20u || c > 0x7eu) return 0;
        out[i] = (char)c;
    }
    out[i] = 0;
    return i;
}

static int probe_streq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void probe_copy_str(char *dst, const char *src, int max) {
    int i = 0;
    if (!dst || max <= 0) return;
    if (src) for (; src[i] && i < max - 1; i++) dst[i] = src[i];
    for (; i < max; i++) dst[i] = 0;
}

static void probe_recent_add(U type, const char *name) {
    if (!name || !name[0]) return;
    int found = -1;
    for (uint8_t i = 0; i < probe_recent_n; i++)
        if (probe_streq(probe_recent_deps[i].name, name)) { found = (int)i; break; }
    if (found >= 0) {
        for (uint8_t i = (uint8_t)found; i + 1u < probe_recent_n; i++) {
            probe_recent_deps[i].type = probe_recent_deps[i + 1u].type;
            probe_copy_str(probe_recent_deps[i].name, probe_recent_deps[i + 1u].name, EXTRA_NAME_MAX);
        }
        probe_recent_n--;
    }
    if (probe_recent_n >= EXTRA_DEPS_MAX) {
        for (uint8_t i = 0; i + 1u < EXTRA_DEPS_MAX; i++) {
            probe_recent_deps[i].type = probe_recent_deps[i + 1u].type;
            probe_copy_str(probe_recent_deps[i].name, probe_recent_deps[i + 1u].name, EXTRA_NAME_MAX);
        }
        probe_recent_n = EXTRA_DEPS_MAX - 1u;
    }
    uint8_t n = probe_recent_n++;
    probe_recent_deps[n].type = type;
    probe_copy_str(probe_recent_deps[n].name, name, EXTRA_NAME_MAX);
}

static const struct ProbeRes *probe_find_res(U ptr) {
    if (!ptr) return 0;
    uint32_t n = probe_resmap_n < 64u ? probe_resmap_n : 64u;
    if (probe_resmap_n > 64u) n = 64u;
    for (uint32_t i = 0; i < n; i++)
        if (probe_resmap[i].ptr == ptr && probe_resmap[i].name[0]) return &probe_resmap[i];
    return 0;
}

static U get_resource_hook(U mgr, U dti, const char *name, U flags) {
    U r = orig_get_resource ? orig_get_resource(mgr, dti, name, flags) : 0u;
    if (name && (dti == 0x2324df0u || dti == 0x23251c8u || dti == 0x2325210u)) {
        char buf[EXTRA_NAME_MAX];
        int ok = probe_name(buf, (int)sizeof buf, (U)(uintptr_t)name);
        if (ok > 0) {
            if (dti == 0x2324df0u) probe_recent_add(dti, buf);
            if (r) {
                uint32_t i = (probe_resmap_n++) & 63u;
                struct ProbeRes *pr = &probe_resmap[i];
                pr->ptr = r;
                pr->type = dti;
                probe_copy_str(pr->name, buf, EXTRA_NAME_MAX);
                pr->dep_n = 0;
                if (dti != 0x2324df0u) {
                    pr->dep_n = probe_recent_n;
                    for (uint8_t k = 0; k < probe_recent_n && k < EXTRA_DEPS_MAX; k++) {
                        pr->dep_type[k] = probe_recent_deps[k].type;
                        probe_copy_str(pr->dep_name[k], probe_recent_deps[k].name, EXTRA_NAME_MAX);
                    }
                }
            }
        }
    }
    return r;
}

static void extra_fill_meta(struct ExtraSrc *e, U res) {
    if (!e) return;
    e->meta_ok = 0;
    if (!res) return;
    const struct ProbeRes *pr = probe_find_res(res);
    if (!pr) return;
    probe_copy_str(e->name, pr->name, EXTRA_NAME_MAX + 1);
    e->type = pr->type;
    e->dep_n = pr->dep_n;
    for (uint8_t k = 0; k < EXTRA_DEPS_MAX; k++) {
        if (k < pr->dep_n) {
            e->dep_type[k] = pr->dep_type[k];
            probe_copy_str(e->dep_name[k], pr->dep_name[k], EXTRA_NAME_MAX + 1);
        } else {
            e->dep_type[k] = 0;
            e->dep_name[k][0] = 0;
        }
    }
    e->meta_ok = e->name[0] ? 1 : 0;
}

static void extra_register_local(U mm) {
    int s = draw_cur_slot;
    if (s < 0 || s >= 4 || !mm) return;
    U res = FIELD(U, mm, 0xf0u);
    int found = -1;
    for (uint32_t k = 0; k < EXTRA_MODELS_MAX; k++) {
        if (extra_src[s][k].used && extra_src[s][k].ptr == mm) { found = (int)k; break; }
    }
    if (found < 0) {
        for (uint32_t k = 0; k < EXTRA_MODELS_MAX; k++) {
            if (!extra_src[s][k].used) { found = (int)k; break; }
        }
        if (found < 0) {
            uint32_t best = extra_src[s][0].seen_frame;
            found = 0;
            for (uint32_t k = 1; k < EXTRA_MODELS_MAX; k++) {
                if (extra_src[s][k].seen_frame < best) { best = extra_src[s][k].seen_frame; found = (int)k; }
            }
        }
        struct ExtraSrc *ne = &extra_src[s][found];
        ne->used = 1; ne->meta_ok = 0; ne->ptr = mm; ne->res = 0;
        ne->seen_frame = 0; ne->name[0] = 0; ne->dep_n = 0; ne->type = 0;
    }
    struct ExtraSrc *e = &extra_src[s][found];
    e->seen_frame = extra_frame_id;
    if (e->res != res) { e->res = res; e->meta_ok = 0; }
    if (!e->meta_ok && res) extra_fill_meta(e, res);
}

static void extra_collect_kinds(U obj, uint8_t *kinds, uint16_t *out_total) {
    U map = FIELD(U, obj, 0x498u), cnt = FIELD(U, obj, 0x490u);
    uint16_t total = 0;
    if (!map || !cnt || cnt > 256u) { *out_total = 0; return; }
    for (U kind = 0; kind < 256u; kind++) {
        U idx = FIELD(uint8_t, map, kind);
        if (idx != 0xffu && idx < cnt) {
            if (total < EXTRA_ENTRY_MAX) kinds[total] = (uint8_t)kind;
            total++;
        }
    }
    *out_total = total;
}

static void extra_send_local(uint8_t slot) {
    if (slot >= 4u || !sync_ready || sync_state.fd <= 0) return;
    for (uint32_t id = 0; id < EXTRA_MODELS_MAX; id++) {
        struct ExtraSrc *e = &extra_src[slot][id];
        if (!e->used) continue;
        if ((uint32_t)(extra_frame_id - e->seen_frame) > 1u) continue;
        U obj = e->ptr;
        if (!obj) continue;
        U res = FIELD(U, obj, 0xf0u);
        if (res && res != e->res) { e->res = res; e->meta_ok = 0; }
        if (!e->meta_ok && e->res) extra_fill_meta(e, e->res);
        if (!e->meta_ok || !e->name[0]) continue;
        U map = FIELD(U, obj, 0x498u), recs = FIELD(U, obj, 0x494u), cnt = FIELD(U, obj, 0x490u);
        if (!map || !recs || !cnt || cnt > 256u) continue;
        uint8_t kinds[EXTRA_ENTRY_MAX];
        uint16_t total = 0;
        extra_collect_kinds(obj, kinds, &total);
        if (!total || total > EXTRA_ENTRY_MAX) continue;
        uint8_t chunks = (uint8_t)((total + EXTRA_CHUNK_ENTRIES - 1u) / EXTRA_CHUNK_ENTRIES);
        if (chunks < 1u) chunks = 1u;
        if (chunks > 4u) chunks = 4u;
        uint8_t name_len = 0;
        while (e->name[name_len] && name_len < EXTRA_NAME_MAX) name_len++;
        for (uint8_t ch = 0; ch < chunks; ch++) {
            uint16_t first = (uint16_t)(ch * EXTRA_CHUNK_ENTRIES);
            uint16_t n = (uint16_t)(total - first);
            if (n > EXTRA_CHUNK_ENTRIES) n = EXTRA_CHUNK_ENTRIES;
            uint8_t body[MSYNC_BODY_MAX];
            body[0] = (uint8_t)id;
            body[1] = 1u; // active
            body[2] = ch;
            body[3] = chunks;
            body[4] = name_len;
            body[5] = e->dep_n;
            msync_put16(body + 6, total);
            msync_put16(body + 8, first);
            msync_put16(body + 10, n);
            for (int k = 0; k < 3; k++) msync_put32(body + 12 + 4 * k, FIELD(U, obj, 0x110u + 4u * (U)k));
            for (int k = 0; k < 16; k++) msync_put32(body + 24 + 4 * k, FIELD(U, obj, 0xb0u + 4u * (U)k));
            msync_put32(body + 88, e->type);
            uint16_t off = EXTRA_BODY_MIN;
            for (uint8_t k = 0; k < name_len; k++) body[off++] = (uint8_t)e->name[k];
            for (uint8_t d = 0; d < e->dep_n && d < EXTRA_DEPS_MAX; d++) {
                msync_put32(body + off, e->dep_type[d]);
                off += 4u;
                uint8_t dl = 0;
                while (e->dep_name[d][dl] && dl < EXTRA_NAME_MAX) dl++;
                body[off++] = dl;
                for (uint8_t k = 0; k < dl; k++) body[off++] = (uint8_t)e->dep_name[d][k];
            }
            for (uint16_t i = 0; i < n; i++) {
                uint8_t kind = kinds[first + i];
                U idx = FIELD(uint8_t, map, kind);
                U rec = recs + 160u * idx + 0x10u;
                body[off++] = kind;
                for (int k = 0; k < 16; k++) msync_put32(body + off + 4 * k, FIELD(U, rec, 4u * (U)k));
                off += 64;
            }
            if (off > MSYNC_BODY_MAX) continue;
            msync_send(&sync_state, MIRROR_KIND_EXTRA, slot, body, off);
        }
    }
}

static U extra_get_resource(U type, const char *name) {
    U mgr = msync_ld32(0x2326a64u);
    if (!mgr || !name || !name[0]) return 0u;
    if (orig_get_resource) return orig_get_resource(mgr, type, name, 2u);
    U vt = msync_ld32(mgr);
    U fn = vt ? msync_ld32(vt + 0x30u) : 0u;
    if (!fn || (fn & 3u)) return 0u;
    U w = msync_ld32(fn);
    if ((w & 0xff000000u) == 0xea000000u) {
        U off = w & 0x00ffffffu;
        if (off & 0x00800000u) off |= 0xff000000u;
        U dst = fn + 8u + (off << 2);
        if (dst && (dst & 3u) == 0u) fn = dst;
    }
    return ((GetResourceFn)(uintptr_t)fn)(mgr, type, name, 2u);
}

static void extra_destroy_proxy(uint8_t s, uint8_t id) {
    if (s >= 4u || id >= EXTRA_MODELS_MAX) return;
    struct ExtraProxy *p = &extra_proxy[s][id];
    U obj = (U)(uintptr_t)extra_proxy_storage[s][id];
    if (p->state == 2u && obj && base) {
        ((void (*)(U))(uintptr_t)(base + 0x93992cu))(obj);
    }
    if (p->resource) {
        if (base) ((ReleaseResFn)(uintptr_t)(base + 0x887660u))(p->resource);
        p->resource = 0;
    }
    for (uint32_t i = 0; i < EXTRA_DEPS_MAX; i++) {
        if (p->dep_res[i]) {
            if (base) ((ReleaseResFn)(uintptr_t)(base + 0x887660u))(p->dep_res[i]);
            p->dep_res[i] = 0;
        }
    }
    p->state = 0;
    p->dep_n = 0;
    p->model_type = 0;
    p->wait_ticks = 0;
    p->name[0] = 0;
}

static void extra_proxy_start(uint8_t s, uint8_t id, const struct ExtraRx *rx) {
    struct ExtraProxy *p = &extra_proxy[s][id];
    extra_destroy_proxy(s, id);
    p->state = 1;
    p->model_type = rx->model_type;
    p->dep_n = rx->dep_n;
    probe_copy_str(p->name, rx->name, EXTRA_NAME_MAX + 1);
    for (uint8_t d = 0; d < EXTRA_DEPS_MAX; d++) {
        p->dep_res[d] = 0;
        if (d < rx->dep_n) {
            p->dep_type[d] = rx->dep_type[d];
            probe_copy_str(p->dep_name[d], rx->dep_name[d], EXTRA_NAME_MAX + 1);
        } else {
            p->dep_type[d] = 0;
            p->dep_name[d][0] = 0;
        }
    }
    p->wait_ticks = 0;
}

static void extra_proxy_step(uint8_t s, uint8_t id) {
    struct ExtraRx *rx = &extra_rx[s][id];
    struct ExtraProxy *p = &extra_proxy[s][id];
    if (!rx->name[0]) return;
    if (p->state == 0u || p->model_type != rx->model_type || !probe_streq(p->name, rx->name)) {
        extra_proxy_start(s, id, rx);
    }
    if (p->state != 1u) return;
    if (!orig_get_resource) return;
    p->wait_ticks++;
    for (uint8_t d = 0; d < p->dep_n && d < EXTRA_DEPS_MAX; d++) {
        if (!p->dep_res[d]) p->dep_res[d] = extra_get_resource(p->dep_type[d], p->dep_name[d]);
        U dr = p->dep_res[d];
        if (!dr || !(FIELD(U, dr, 0x50u) & 1u)) {
            if (p->wait_ticks == 600u)
                forge_log(1, "[mhgu-visual-sync] extra proxy dep wait slot=%u id=%u dep=%s res=%08x",
                          (unsigned)s, (unsigned)id, p->dep_name[d], (unsigned)dr);
            return;
        }
    }
    if (!p->resource)
        p->resource = extra_get_resource(p->model_type ? p->model_type : 0x23251c8u, p->name);
    U r = p->resource;
    if (!r || !(FIELD(U, r, 0x50u) & 1u)) {
        if (p->wait_ticks == 900u)
            forge_log(1, "[mhgu-visual-sync] extra proxy model wait slot=%u id=%u name=%s res=%08x",
                      (unsigned)s, (unsigned)id, p->name, (unsigned)r);
        return;
    }
    U obj = (U)(uintptr_t)extra_proxy_storage[s][id];
    for (U i = 0; i < EXTRA_STORE_SIZE; i++) *(volatile uint8_t *)(uintptr_t)(obj + i) = 0;
    ((void (*)(U))(uintptr_t)(base + 0x9396a8u))(obj);
    ((void (*)(U, U))(uintptr_t)(base + 0x939da4u))(obj, r);
    if (FIELD(U, obj, 0xf0u) == r && FIELD(U, obj, 0x490u)) {
        p->state = 2u;
    } else {
        forge_log(1, "[mhgu-visual-sync] extra proxy init failed slot=%u id=%u name=%s got=%08x cnt=%u",
                  (unsigned)s, (unsigned)id, p->name,
                  (unsigned)FIELD(U, obj, 0xf0u), (unsigned)FIELD(U, obj, 0x490u));
        extra_destroy_proxy(s, id);
    }
}

static void extra_draw_slot(uint8_t s, U ctx) {
    if (s >= 4u || !orig_draw_model) return;
    for (uint32_t id = 0; id < EXTRA_MODELS_MAX; id++) {
        struct ExtraRx *r = &extra_rx[s][id];
        struct ExtraProxy *p = &extra_proxy[s][id];
        if (p->state != 2u || !r->valid || r->age > EXTRA_ACTIVE_AGE) continue;
        U obj = (U)(uintptr_t)extra_proxy_storage[s][id];
        U map = FIELD(U, obj, 0x498u), recs = FIELD(U, obj, 0x494u), cnt = FIELD(U, obj, 0x490u);
        if (!map || !recs || !cnt || cnt > 256u) continue;
        for (int k = 0; k < 3; k++) FIELD(U, obj, 0x110u + 4u * (U)k) = r->masks[k];
        for (int k = 0; k < 16; k++) FIELD(U, obj, 0xb0u + 4u * (U)k) = r->root[k];
        uint16_t n = r->total;
        if (n > EXTRA_ENTRY_MAX) n = EXTRA_ENTRY_MAX;
        for (uint16_t i = 0; i < n; i++) {
            U kind = r->e[i].kind;
            U idx = FIELD(uint8_t, map, kind);
            if (idx == 0xffu || idx >= cnt) continue;
            U rec = recs + 160u * idx + 0x10u;
            for (int k = 0; k < 16; k++) FIELD(U, rec, 4u * (U)k) = r->e[i].mat[k];
        }
        orig_draw_model((void *)(uintptr_t)obj, ctx);
    }
}

static void extra_update(float step) {
    for (uint8_t s = 0; s < 4u; s++) {
        U rem = msync_remote_actor(s);
        if (rem && rem != extra_actor_seen[s]) {
            extra_actor_seen[s] = rem;
            for (uint8_t id = 0; id < EXTRA_MODELS_MAX; id++) {
                extra_destroy_proxy(s, id);
                extra_rx[s][id].valid = 0;
                extra_rx[s][id].got_mask = 0;
                extra_rx[s][id].name[0] = 0;
                extra_rx[s][id].age = 0.f;
            }
        }
        for (uint8_t id = 0; id < EXTRA_MODELS_MAX; id++) {
            struct ExtraRx *rx = &extra_rx[s][id];
            if (rx->name[0] || rx->valid) {
                rx->age += step;
                if (rx->age > 2.0f) {
                    extra_destroy_proxy(s, id);
                    rx->valid = 0;
                    rx->got_mask = 0;
                    rx->name[0] = 0;
                }
            }
            if (rx->name[0] && rx->age <= 2.0f) extra_proxy_step(s, id);
        }
    }
}

static U cat_signature(U cat) {
    if (!cat) return 0u;
    U h = 2166136261u;
    for (uint8_t id = 0; id <= 9u; id++) {
        U part = model_ptr(cat, id);
        if (!part) continue;
        U res = FIELD(U, part, 0xf0u);
        h ^= (U)id; h *= 16777619u;
        if (res) {
            char path[64];
            int n = probe_name(path, (int)sizeof path, res + 0x8u);
            if (n > 0) {
                for (int k = 0; k < n; k++) { h ^= (uint8_t)path[k]; h *= 16777619u; }
            } else {
                h ^= 0xffu; h *= 16777619u;
            }
        }
    }
    return h;
}

static void comp_apply_cat(U actor, uint8_t slot) {
    struct CompRx *c = &comp_rx[slot];
    if (!actor || !c->valid) return;
    FIELD(float, actor, 0x40u) = c->x;
    FIELD(float, actor, 0x44u) = c->y;
    FIELD(float, actor, 0x48u) = c->z;
    FIELD(float, actor, 0x50u) = c->q[0];
    FIELD(float, actor, 0x54u) = c->q[1];
    FIELD(float, actor, 0x58u) = c->q[2];
    FIELD(float, actor, 0x5cu) = c->q[3];
    FIELD(float, actor, 0x60u) = c->s[0];
    FIELD(float, actor, 0x64u) = c->s[1];
    FIELD(float, actor, 0x68u) = c->s[2];
    FIELD(uint16_t, actor, 0xfecu) = c->heading;
    uint16_t first = 0;
    for (uint8_t j = 0; j < c->nm; j++) {
        U obj = model_ptr(actor, c->m[j].id);
        if (obj) skel_apply_model(obj, c->m[j].root, c->e + first, c->m[j].count);
        first += c->m[j].count;
    }
}

static void comp_send_local(uint8_t slot, U local) {
    if (slot >= 4u || !local || !sync_ready || sync_state.fd <= 0) return;
    U mgr = msync_ld32(0x1a85468u);
    if (!mgr) return;
    U cats[2];
    cats[0] = msync_ld32(mgr + 0x1cu);
    cats[1] = msync_ld32(mgr + 0x20u);
    for (int ci = 0; ci < 2; ci++) {
        U cat = cats[ci];
        if (!cat || FIELD(U, cat, 0u) != 0x1946ff0u) continue;
        U ctrl = FIELD(U, cat, 0x3328u);
        if (!ctrl || FIELD(U, ctrl, 0x6f0u) != local) continue;
        uint16_t mot = FIELD(uint16_t, cat, 0x4b4u);
        uint8_t bank = (uint8_t)(mot >> 8);
        if (bank < 6u || bank == 0xffu) continue; // normal Palico bank is 5; companion uses a spare bank >=6
        if (!FIELD(U, cat, 0x494u)) continue;
        skel_build_state(cat, &comp_live);
        if (!comp_live.nm) continue;
        U sig = cat_signature(cat);
        uint8_t *b = comp_tx_buf;
        msync_put32(b + 0, sig);
        msync_putf32(b + 4, FIELD(float, cat, 0x40u));
        msync_putf32(b + 8, FIELD(float, cat, 0x44u));
        msync_putf32(b + 12, FIELD(float, cat, 0x48u));
        msync_putf32(b + 16, FIELD(float, cat, 0x50u));
        msync_putf32(b + 20, FIELD(float, cat, 0x54u));
        msync_putf32(b + 24, FIELD(float, cat, 0x58u));
        msync_putf32(b + 28, FIELD(float, cat, 0x5cu));
        msync_putf32(b + 32, FIELD(float, cat, 0x60u));
        msync_putf32(b + 36, FIELD(float, cat, 0x64u));
        msync_putf32(b + 40, FIELD(float, cat, 0x68u));
        msync_put16(b + 44, FIELD(uint16_t, cat, 0xfecu));
        b[46] = FIELD(uint8_t, cat, 0x1054u);
        b[47] = 0;
        uint16_t off = COMP_HEADER_LEN + 1u;
        uint8_t nm = comp_live.nm;
        if (nm > SKEL_MODELS_MAX) nm = SKEL_MODELS_MAX;
        uint16_t total = 0;
        uint8_t out_nm = 0;
        for (uint8_t j = 0; j < nm; j++) {
            uint8_t cnt = comp_live.m[j].count;
            uint16_t need = (uint16_t)(4u + 64u + (uint32_t)cnt * 65u);
            if (off + need > MSYNC_BODY_MAX) break;
            b[off++] = comp_live.m[j].id;
            b[off++] = cnt;
            b[off++] = 0; b[off++] = 0;
            for (int k = 0; k < 16; k++) msync_put32(b + off + 4 * k, comp_live.m[j].root[k]);
            off += 64;
            for (uint8_t i = 0; i < cnt; i++) {
                b[off++] = comp_live.e[total + i].kind;
                for (int k = 0; k < 16; k++) msync_put32(b + off + 4 * k, comp_live.e[total + i].mat[k]);
                off += 64;
            }
            total += cnt;
            out_nm++;
        }
        if (!out_nm) continue;
        b[COMP_HEADER_LEN] = out_nm;
        msync_send(&sync_state, MIRROR_KIND_COMP, slot, b, off);
    }
}

static void actor_draw_hook(U actor, U ctx) {
    int s = actor_slot(actor);
    uint8_t local = msync_local_slot();
    if (s >= 0 && s < 4 && (uint8_t)s != local) {
        U loc = msync_local_actor();
        if (loc && actor && msync_same_quest_area(loc, actor)) extra_draw_slot((uint8_t)s, ctx);
    }
    if (actor && FIELD(U, actor, 0u) == 0x1946ff0u) {
        U ctrl = FIELD(U, actor, 0x3328u);
        U owner = ctrl ? FIELD(U, ctrl, 0x6f0u) : 0u;
        int os = actor_slot(owner);
        if (os >= 0 && os < 4) {
            int seen = -1;
            for (uint8_t k = 0; k < comp_cat_cnt[os]; k++)
                if (comp_cats[os][k] == actor) { seen = (int)k; break; }
            if (seen < 0 && comp_cat_cnt[os] < 4u) comp_cats[os][comp_cat_cnt[os]++] = actor;
            if ((uint8_t)os != local && comp_rx[os].valid && comp_rx[os].age < COMP_ACTIVE_AGE) {
                U sig = cat_signature(actor);
                int match = (sig == comp_rx[os].sig);
                if (!match && comp_cat_cnt[os] == 1u) match = 1;
                if (match) {
                    comp_apply_cat(actor, (uint8_t)os);
                } else if (comp_sig_logs < 4u) {
                    comp_sig_logs++;
                    forge_log(3, "[mhgu-visual-sync] companion signature mismatch slot=%d actor=%08x got=%08x rx=%08x",
                              os, (unsigned)actor, (unsigned)sig, (unsigned)comp_rx[os].sig);
                }
            }
        }
    }
    int prev_slot = draw_cur_slot;
    U prev_actor = draw_cur_actor, prev_ctx = draw_cur_ctx;
    draw_cur_slot = s;
    draw_cur_actor = actor;
    draw_cur_ctx = ctx;
    if (orig_actor_draw) orig_actor_draw(actor, ctx);
    draw_cur_slot = prev_slot;
    draw_cur_actor = prev_actor;
    draw_cur_ctx = prev_ctx;
}

static void draw_model_hook(void *model, U ctx) {
    if (model) {
        U mm = (U)(uintptr_t)model;
        U mrec = FIELD(U, mm, 0x494u);
        if (draw_cur_slot >= 0 && draw_cur_slot == (int)msync_local_slot() &&
            draw_cur_actor && !probe_is_part(draw_cur_actor, mm)) {
            extra_register_local(mm);
        }
        uint8_t me = msync_local_slot();
        for (int i = 0; i < 4; i++) {
            if ((uint8_t)i == me || !skel_rx[i].valid || skel_rx[i].age >= 0.75f) continue;
            U remote = msync_actor_for_slot((uint8_t)i);
            if (!remote) continue;
            const struct SkelState *sk = &skel_rx[i];
            uint16_t first = 0;
            for (uint8_t j = 0; j < sk->nm; j++) {
                const struct SkelModel *sm = &sk->m[j];
                U obj = model_ptr(remote, sm->id);
                if (obj) {
                    U orec = FIELD(U, obj, 0x494u);
                    if (mm == obj || (mrec && orec && mrec == orec))
                        skel_apply_model(mm, sm->root, sk->e + first, sm->count);
                }
                first += sm->count;
            }
        }
    }
    if (orig_draw_model) orig_draw_model(model, ctx);
}

// ---- RX ----
static void on_rx(void *ctx, Msync *m, const MsyncHead *h, const uint8_t *body) {
    (void)ctx; (void)m;
    if (h->slot >= 4u) return;
    if (h->kind == MIRROR_KIND_STATE && h->body_len == MIRROR_BODY_LEN) {
        struct PeerMotion *p = &peers[h->slot];
        if (p->valid && p->age < 0.4f && !msync_seq_newer(h->seq, p->last_seq)) return;
        p->motion = msync_get16(body);
        p->frame = msync_getf32(body + 2);
        p->speed = msync_getf32(body + 6);
        p->x = msync_getf32(body + 14);
        p->y = msync_getf32(body + 18);
        p->z = msync_getf32(body + 22);
        p->heading = msync_get16(body + 26);
        p->target = msync_get16(body + 28);
        p->last_seq = h->seq;
        p->age = 0.f;
        p->valid = 1;
    } else if (h->kind == MIRROR_KIND_SKEL && h->body_len >= 1u) {
        struct SkelState *sk = &skel_rx[h->slot];
        if (sk->valid && sk->age < 0.4f && !msync_seq_newer(h->seq, sk->seq)) return;
        uint8_t nm = body[0];
        if (nm == 0 || nm > SKEL_MODELS_MAX) return;
        uint16_t off = 1, total = 0;
        struct SkelState tmp;
        tmp.nm = nm;
        for (uint8_t j = 0; j < nm; j++) {
            if ((uint32_t)off + 4u > (uint32_t)h->body_len) return;
            uint8_t id = body[off], cnt = body[off + 1];
            off += 4;
            if (total + cnt > SKEL_ENTRY_MAX || (uint32_t)off + 64u + (uint32_t)cnt * 65u > (uint32_t)h->body_len) return;
            tmp.m[j].id = id;
            tmp.m[j].count = cnt;
            for (int k = 0; k < 16; k++) tmp.m[j].root[k] = msync_get32(body + off + 4 * k);
            off += 64;
            for (uint8_t i = 0; i < cnt; i++) {
                tmp.e[total + i].kind = body[off++];
                for (int k = 0; k < 16; k++) tmp.e[total + i].mat[k] = msync_get32(body + off + 4 * k);
                off += 64;
            }
            total += cnt;
        }
        tmp.seq = h->seq;
        tmp.age = 0.f;
        tmp.valid = 1;
        // shallow copy without struct assignment (avoid memcpy import)
        sk->valid = 1; sk->nm = nm; sk->seq = h->seq; sk->age = 0.f;
        for (uint8_t j = 0; j < nm; j++) {
            sk->m[j].id = tmp.m[j].id; sk->m[j].count = tmp.m[j].count;
            for (int k = 0; k < 16; k++) sk->m[j].root[k] = tmp.m[j].root[k];
        }
        for (uint16_t i = 0; i < total; i++) {
            sk->e[i].kind = tmp.e[i].kind;
            for (int k = 0; k < 16; k++) sk->e[i].mat[k] = tmp.e[i].mat[k];
        }
    } else if (h->kind == MIRROR_KIND_ITEMFX && h->body_len == ITEMFX_BODY_LEN) {
        uint8_t s = h->slot;
        uint16_t ev = msync_get16(body);
        if (fx_last_valid[s] && (int16_t)(ev - fx_last_seq[s]) <= 0) return;
        fx_last_valid[s] = 1;
        fx_last_seq[s] = ev;
        if (fx_events[s] < 8u) fx_events[s]++;
    } else if (h->kind == MIRROR_KIND_EXTRA) {
        const uint8_t *b = body;
        uint16_t bl = h->body_len;
        if (bl < EXTRA_BODY_MIN) return;
        uint8_t id = b[0], chunk = b[2], chunks = b[3], name_len = b[4], dep_n = b[5];
        uint16_t total = msync_get16(b + 6), first = msync_get16(b + 8), count = msync_get16(b + 10);
        U model_type = msync_get32(b + 88);
        if (id >= EXTRA_MODELS_MAX || chunks < 1u || chunks > 4u || chunk >= chunks ||
            name_len == 0u || name_len > EXTRA_NAME_MAX || dep_n > EXTRA_DEPS_MAX ||
            total == 0u || total > EXTRA_ENTRY_MAX || (uint32_t)first + count > total ||
            count > EXTRA_CHUNK_ENTRIES) return;
        uint16_t off = EXTRA_BODY_MIN;
        if ((uint32_t)off + name_len > bl) return;
        char name[EXTRA_NAME_MAX + 1];
        for (uint8_t i = 0; i < name_len; i++) name[i] = (char)b[off + i];
        name[name_len] = 0;
        off = (uint16_t)(off + name_len);
        U dt[EXTRA_DEPS_MAX];
        char dn[EXTRA_DEPS_MAX][EXTRA_NAME_MAX + 1];
        for (uint8_t d = 0; d < dep_n; d++) {
            if ((uint32_t)off + 5u > bl) return;
            dt[d] = msync_get32(b + off);
            off = (uint16_t)(off + 4u);
            uint8_t dl = b[off++];
            if (dl > EXTRA_NAME_MAX || (uint32_t)off + dl > bl) return;
            for (uint8_t i = 0; i < dl; i++) dn[d][i] = (char)b[off + i];
            dn[d][dl] = 0;
            off = (uint16_t)(off + dl);
        }
        if ((uint32_t)off + (uint32_t)count * 65u > bl) return;
        struct ExtraRx *rx = &extra_rx[h->slot][id];
        int changed = (rx->name[0] == 0) || rx->chunks != chunks || rx->total != total ||
                      rx->model_type != model_type || rx->name_len != name_len ||
                      !probe_streq(rx->name, name) || rx->dep_n != dep_n;
        if (!changed) {
            for (uint8_t d = 0; d < dep_n; d++) {
                if (rx->dep_type[d] != dt[d] || !probe_streq(rx->dep_name[d], dn[d])) { changed = 1; break; }
            }
        }
        if (changed) {
            rx->valid = 0;
            rx->got_mask = 0;
            rx->chunks = chunks;
            rx->total = total;
            rx->name_len = name_len;
            rx->model_type = model_type;
            rx->dep_n = dep_n;
            probe_copy_str(rx->name, name, EXTRA_NAME_MAX + 1);
            for (uint8_t d = 0; d < EXTRA_DEPS_MAX; d++) {
                if (d < dep_n) {
                    rx->dep_type[d] = dt[d];
                    probe_copy_str(rx->dep_name[d], dn[d], EXTRA_NAME_MAX + 1);
                } else {
                    rx->dep_type[d] = 0;
                    rx->dep_name[d][0] = 0;
                }
            }
        }
        for (int k = 0; k < 3; k++) rx->masks[k] = msync_get32(b + 12 + 4 * k);
        for (int k = 0; k < 16; k++) rx->root[k] = msync_get32(b + 24 + 4 * k);
        for (uint16_t i = 0; i < count; i++) {
            uint8_t kind = b[off++];
            uint16_t idx = (uint16_t)(first + i);
            rx->e[idx].kind = kind;
            for (int k = 0; k < 16; k++) rx->e[idx].mat[k] = msync_get32(b + off + 4 * k);
            off = (uint16_t)(off + 64u);
        }
        rx->got_mask |= (uint8_t)(1u << chunk);
        rx->age = 0.f;
        if (rx->got_mask == (uint8_t)((1u << chunks) - 1u)) rx->valid = 1;
    } else if (h->kind == MIRROR_KIND_COMP) {
        uint8_t s = h->slot;
        const uint8_t *b = body;
        uint16_t bl = h->body_len;
        if (bl < COMP_HEADER_LEN + 1u) return;
        if (comp_rx[s].valid && comp_rx[s].age < 0.4f &&
            !msync_seq_newer(h->seq, comp_rx[s].seq)) return;
        uint8_t nm = b[COMP_HEADER_LEN];
        if (nm == 0u || nm > SKEL_MODELS_MAX) return;
        static struct CompRx tmp;
        tmp.nm = nm;
        tmp.sig = msync_get32(b + 0);
        tmp.x = msync_getf32(b + 4);
        tmp.y = msync_getf32(b + 8);
        tmp.z = msync_getf32(b + 12);
        tmp.q[0] = msync_getf32(b + 16);
        tmp.q[1] = msync_getf32(b + 20);
        tmp.q[2] = msync_getf32(b + 24);
        tmp.q[3] = msync_getf32(b + 28);
        tmp.s[0] = msync_getf32(b + 32);
        tmp.s[1] = msync_getf32(b + 36);
        tmp.s[2] = msync_getf32(b + 40);
        tmp.heading = msync_get16(b + 44);
        tmp.area = b[46];
        uint16_t off = (uint16_t)(COMP_HEADER_LEN + 1u), total = 0;
        for (uint8_t j = 0; j < nm; j++) {
            if ((uint32_t)off + 4u > (uint32_t)bl) return;
            uint8_t id = b[off], cnt = b[off + 1];
            off = (uint16_t)(off + 4u);
            if (total + cnt > SKEL_ENTRY_MAX ||
                (uint32_t)off + 64u + (uint32_t)cnt * 65u > (uint32_t)bl) return;
            tmp.m[j].id = id;
            tmp.m[j].count = cnt;
            for (int k = 0; k < 16; k++) tmp.m[j].root[k] = msync_get32(b + off + 4 * k);
            off = (uint16_t)(off + 64u);
            for (uint8_t i = 0; i < cnt; i++) {
                tmp.e[total + i].kind = b[off++];
                for (int k = 0; k < 16; k++) tmp.e[total + i].mat[k] = msync_get32(b + off + 4 * k);
                off = (uint16_t)(off + 64u);
            }
            total += cnt;
        }
        struct CompRx *dst = &comp_rx[s];
        dst->valid = 1; dst->nm = nm; dst->seq = h->seq; dst->age = 0.f;
        dst->sig = tmp.sig;
        dst->x = tmp.x; dst->y = tmp.y; dst->z = tmp.z;
        for (int k = 0; k < 4; k++) dst->q[k] = tmp.q[k];
        for (int k = 0; k < 3; k++) dst->s[k] = tmp.s[k];
        dst->heading = tmp.heading; dst->area = tmp.area;
        for (uint8_t j = 0; j < nm; j++) {
            dst->m[j].id = tmp.m[j].id;
            dst->m[j].count = tmp.m[j].count;
            for (int k = 0; k < 16; k++) dst->m[j].root[k] = tmp.m[j].root[k];
        }
        for (uint16_t i = 0; i < total; i++) {
            dst->e[i].kind = tmp.e[i].kind;
            for (int k = 0; k < 16; k++) dst->e[i].mat[k] = tmp.e[i].mat[k];
        }
    }
}

EXPORT void forge_onLoad(PluginInitParam *p) {
    p->major = 2; p->minor = 0; p->patch = 0;
    const char *t = "MHGURecomp Multiplayer Visual Sync";
    int i = 0;
    for (; t[i] && i < 63; i++) p->name[i] = t[i];
    for (; i < 64; i++) p->name[i] = 0;
}

// skeleton pose evaluator hook (Rise Mobile Medicine drink pose): capture local final records only
static U eval_hook_common(EvalPoseFn orig, void *actor, U b, U c, U d) {
    U a = (U)(uintptr_t)actor;
    U r = orig ? orig(actor, b, c, d) : 0u;
    int slot = actor_slot(a);
    if (slot >= 0 && (uint8_t)slot == msync_local_slot()) {
        skel_build_state(a, &eval_tx);
        eval_tx_valid = eval_tx.nm ? 1 : 0;
    }
    return r;
}
static U eval_hook_a(void *actor, U b, U c, U d) { return eval_hook_common(orig_eval_a, actor, b, c, d); }
static U eval_hook_b(void *actor, U b, U c, U d) { return eval_hook_common(orig_eval_b, actor, b, c, d); }

EXPORT void forge_onInit(void) {
    base = forge_mem_getMainTextAddr();
    if (!base) return;
    start_clip_addr = base + 0x954640u;
    forge_hook_create((void *)(uintptr_t)(base + 0x93b124u), (void *)draw_model_hook, (void **)&orig_draw_model);
    forge_hook_create((void *)(uintptr_t)(base + 0x955c84u), (void *)eval_hook_a, (void **)&orig_eval_a);
    forge_hook_create((void *)(uintptr_t)(base + 0x956aa0u), (void *)eval_hook_b, (void **)&orig_eval_b);
    forge_hook_create((void *)(uintptr_t)(base + 0x2fafc4u), (void *)medicine_fx_hook, (void **)&orig_medicine_fx);
    forge_hook_create((void *)(uintptr_t)(base + 0x539da4u), (void *)actor_draw_hook, (void **)&orig_actor_draw);
    for (int i = 0; i < 4; i++) {
        fx_native[i].active = 0;
        fx_native[i].actor = 0;
        fx_events[i] = 0;
        fx_last_valid[i] = 0;
        fx_last_seq[i] = 0;
        fx_tx_seq[i] = 0;
        fx_actor_seen[i] = 0;
    }
    forge_log(1, "[mhgu-visual-sync] mirror init base=%08x start_clip=%08x draw=%u eval=%u/%u fx=%u actor=%u",
              base, start_clip_addr, orig_draw_model != 0, orig_eval_a != 0, orig_eval_b != 0,
              orig_medicine_fx != 0, orig_actor_draw != 0);
}

EXPORT void forge_onUpdate(float dt) {
    if (!base) return;
    if (!sync_ready) {
        int r = msync_open(&sync_state, MIRROR_MOD_ID, MSYNC_PORT);
        if (r != 0) return;
        sync_ready = true;
        forge_log(1, "[mhgu-visual-sync] channel open port=%u mod=%u", (unsigned)MSYNC_PORT, MIRROR_MOD_ID);
    }
    if (!orig_get_resource && probe_res_hook_tries < 20000u) {
        probe_res_hook_tries++;
        U mgr = msync_ld32(0x2326a64u);
        if (mgr && mgr < 0xf0000000u) {
            U vt = msync_ld32(mgr);
            U fn = vt ? msync_ld32(vt + 0x30u) : 0u;
            U real = fn;
            if (fn && (fn & 3u) == 0u) {
                U w = msync_ld32(fn);
                if ((w & 0xff000000u) == 0xea000000u) {
                    U off = w & 0x00ffffffu;
                    if (off & 0x00800000u) off |= 0xff000000u;
                    U dst = fn + 8u + (off << 2);
                    if (dst && (dst & 3u) == 0u) real = dst;
                }
            }
            if (real && (real & 3u) == 0u && real != probe_last_res_fn) {
                probe_last_res_fn = real;
                forge_hook_create((void *)(uintptr_t)real, (void *)get_resource_hook, (void **)&orig_get_resource);
                if (!orig_get_resource)
                    forge_log(3, "[mhgu-visual-sync] resource hook failed fn=%08x", (unsigned)real);
            }
        }
    }
    float step = dt;
    if (!(step > 0.f) || step > 0.5f) step = 1.f / 60.f;
    extra_frame_id++;
    for (int i = 0; i < 4; i++) {
        if (peers[i].valid) { peers[i].age += step; if (peers[i].age > 0.75f) peers[i].valid = 0; }
        if (skel_rx[i].valid) { skel_rx[i].age += step; if (skel_rx[i].age > 0.75f) skel_rx[i].valid = 0; }
        if (comp_rx[i].valid) { comp_rx[i].age += step; if (comp_rx[i].age > 0.75f) comp_rx[i].valid = 0; }
    }
    msync_poll(&sync_state, on_rx, 0, 16);

    // item effect events: each synced sender event replays exactly one native call
    for (int i = 0; i < 4; i++) {
        uint8_t s = (uint8_t)i;
        U rem = msync_remote_actor(s);
        if (rem && rem != fx_actor_seen[s]) {
            fx_actor_seen[s] = rem;
            fx_last_valid[s] = 0;
            fx_last_seq[s] = 0;
            fx_events[s] = 0;
            fx_native[s].active = 0;
            fx_native[s].actor = 0;
        }
        while (fx_events[s]) {
            fx_events[s]--;
            U cur = msync_remote_actor(s);
            U loc = msync_local_actor();
            if (!orig_medicine_fx || !cur || !loc || !msync_same_quest_area(loc, cur)) continue;
            U b = 0u, c = 0u, d = 0u;
            if (fx_native[s].active && fx_native[s].actor == cur) {
                b = fx_native[s].b;
                c = fx_native[s].c;
                d = fx_native[s].d;
            }
            fx_native[s].active = 0;
            fx_native[s].actor = 0;
            orig_medicine_fx(cur, b, c, d);
        }
    }
    extra_update(step);

    U local = msync_local_actor();
    uint8_t slot = msync_local_slot();
    uint8_t area = local ? msync_ld8(local + MSYNC_ACTOR_AREA) : 0;
    if (local && slot < 4u && area != 0xffu) {
        uint16_t motion = msync_ld16(local + MSYNC_ACTOR_MOTION);
        float frame = msync_ldf32(local + MSYNC_ACTOR_FRAME);
        float speed = msync_ldf32(local + MSYNC_ACTOR_SPEED);
        if (motion && motion != 0xffffu && frame >= 0.f && speed >= 0.f && speed <= 8.f) {
            uint8_t body[MIRROR_BODY_LEN];
            msync_put16(body, motion);
            msync_putf32(body + 2, frame);
            msync_putf32(body + 6, speed);
            msync_put16(body + 10, msync_ld16(local + MSYNC_ACTOR_ACTION_GROUP));
            msync_put16(body + 12, msync_ld16(local + MSYNC_ACTOR_ACTION_NO));
            msync_putf32(body + 14, msync_ldf32(local + 0x40u));
            msync_putf32(body + 18, msync_ldf32(local + 0x44u));
            msync_putf32(body + 22, msync_ldf32(local + 0x48u));
            msync_put16(body + 26, msync_ld16(local + 0xfecu));
            msync_put16(body + 28, msync_ld16(local + 0x14a0u));
            msync_put16(body + 30, 0);
            msync_send(&sync_state, MIRROR_KIND_STATE, slot, body, MIRROR_BODY_LEN);
        }
        skel_send_actor(local, slot);
        extra_send_local(slot);
        comp_send_local(slot, local);
        eval_tx_valid = 0;
        for (int i = 0; i < 4; i++) {
            if (i == (int)slot) continue;
            U remote = msync_remote_actor((uint8_t)i);
            if (!remote) continue;
            if (!msync_same_quest_area(local, remote)) continue;
            if (peers[i].valid) apply_motion(remote, &peers[i]);
            if (skel_rx[i].valid && skel_rx[i].age < 0.75f)
                skel_apply_remote(remote, &skel_rx[i]);
        }
    }
}
