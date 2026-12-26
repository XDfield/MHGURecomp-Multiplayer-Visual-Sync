// modsync_proto.h — MHGURecomp 联机 mod 表现同步的通用报文层（与平台/游戏无关，可独立测试）
//
// 端口：虚拟局域网 UDP 广播（默认 47350，见 modsync_game.h）
// 校验：magic/version/mod_id/长度全部校验；不依赖 libc，适合 freestanding Forge 插件。
//
// 报文格式（全部小端）：
//   偏移  长度  内容
//   0     4     magic  "MSYN" (4D 53 59 4E)
//   4     1     version = 1
//   5     1     mod_id（各 mod 分配，见 README）
//   6     1     kind（mod 自定义消息类型）
//   7     1     slot（发送方本地玩家槽位 0..3）
//   8     2     seq（发送方递增序号，回绕）
//   10    2     body_len（0..MSYNC_BODY_MAX = 8000）
//   12    N     body
#ifndef MODSYNC_PROTO_H
#define MODSYNC_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MSYNC_VERSION 1u
#define MSYNC_HEADER_SIZE 12u
#define MSYNC_BODY_MAX 8000u
#define MSYNC_PACKET_MAX (MSYNC_HEADER_SIZE + MSYNC_BODY_MAX)

// 每个 mod 固定一个编号；0 保留给探针/测试，不与正式 mod 混用。
enum {
    MSYNC_MOD_PROBE = 0,
    MSYNC_MOD_MOBILE_MEDICINE = 1,
    MSYNC_MOD_RISE_ESCAPE = 2,
    MSYNC_MOD_EROS_LS = 3,
    MSYNC_MOD_RISE_CHARGE_BLADE = 4,
    MSYNC_MOD_RIFT_LS_BLUEFIRE = 5,
    MSYNC_MOD_SEIKRET = 6,
    MSYNC_MOD_MIRROR = 8, // 通用主动作镜像插件 ModSync_Mirror
};

typedef struct {
    uint8_t version;
    uint8_t mod_id;
    uint8_t kind;
    uint8_t slot;
    uint16_t seq;
    uint16_t body_len;
} MsyncHead;

static inline void msync_put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)(v >> 8);
}

static inline uint16_t msync_get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline void msync_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static inline uint32_t msync_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void msync_putf32(uint8_t *p, float f) {
    union {
        float f;
        uint32_t u;
    } v;
    v.f = f;
    msync_put32(p, v.u);
}

static inline float msync_getf32(const uint8_t *p) {
    union {
        float f;
        uint32_t u;
    } v;
    v.u = msync_get32(p);
    return v.f;
}

// 组装一个报文。返回总长度（>0）；参数非法或 body_len 超限返回 0。
static inline uint16_t msync_build(uint8_t *out, uint8_t mod_id, uint8_t kind, uint8_t slot,
                                   uint16_t seq, const void *body, uint16_t body_len) {
    if (!out || body_len > MSYNC_BODY_MAX || (body_len && !body)) return 0;
    out[0] = 'M';
    out[1] = 'S';
    out[2] = 'Y';
    out[3] = 'N';
    out[4] = (uint8_t)MSYNC_VERSION;
    out[5] = mod_id;
    out[6] = kind;
    out[7] = slot;
    msync_put16(out + 8, seq);
    msync_put16(out + 10, body_len);
    const uint8_t *b = (const uint8_t *)body;
    for (uint16_t i = 0; i < body_len; i++) out[MSYNC_HEADER_SIZE + i] = b[i];
    return (uint16_t)(MSYNC_HEADER_SIZE + body_len);
}

// 解析一个报文；要求长度与 body_len 严格一致（拒绝截断/拼接/超长）。
static inline bool msync_parse(const uint8_t *buf, uint16_t len, MsyncHead *out,
                               const uint8_t **body) {
    if (!buf || !out || len < MSYNC_HEADER_SIZE) return false;
    if (buf[0] != 'M' || buf[1] != 'S' || buf[2] != 'Y' || buf[3] != 'N') return false;
    if (buf[4] != MSYNC_VERSION) return false;
    uint16_t bl = msync_get16(buf + 10);
    if (bl > MSYNC_BODY_MAX) return false;
    if ((uint32_t)MSYNC_HEADER_SIZE + (uint32_t)bl != (uint32_t)len) return false;
    out->version = buf[4];
    out->mod_id = buf[5];
    out->kind = buf[6];
    out->slot = buf[7];
    out->seq = msync_get16(buf + 8);
    out->body_len = bl;
    if (body) *body = buf + MSYNC_HEADER_SIZE;
    return true;
}

// 16 位回绕序号的新旧比较：a 比 b 新返回 true。
static inline bool msync_seq_newer(uint16_t a, uint16_t b) {
    return (int16_t)(uint16_t)(a - b) > 0;
}

#endif // MODSYNC_PROTO_H
