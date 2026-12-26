// modsync_game.h — MHGURecomp 0.21.4/0.21.4.1 通用联机表现同步基础层（游戏侧）
//
// 依赖：modsync_proto.h
// 通道：游戏自带的 nn::socket 虚拟局域网（runtime/net/vsock.c + ldn.c）。
//   - 插件用 `_ZN2nn6socket*` HLE 符号直接收发，和 lagcomp.nro / Forge socket 走同一条虚拟网络；
//   - 每个 mod 绑定同一个 UDP 端口（默认 47350），向 255.255.255.255 广播；
//   - 运行时 LDN 会把广播转发给 Hub 内所有成员（t0214: ldn.c host_route / ldn_send）。
//   - 0.21.4 已实测：forge_socket_create/bind 存在；_ZN2nn6socket6SendTo / RecvFrom 在 HLE 中;
//     vsock 允许 SOCK_DGRAM 重复绑定同一端口，广播会投递给所有匹配 socket（vsock_deliver 的 all 分支）。
//
// 注意：
//   - 只做“表现同步”：不改伤害/命中/任务判定归属；
//   - 调用 msync_poll() 必须放在游戏线程（onUpdate / 玩家 update hook），每帧一次即可；
//   - 收包必须校验 actor/slot/区域，不要信任 body 里的任意指针。
#ifndef MODSYNC_GAME_H
#define MODSYNC_GAME_H

#include "modsync_proto.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- 默认端口 ----
#define MSYNC_PORT 47350u

// ---- MHGU 1.4.0 游戏运行时地址（与 runtime/net/emsync.c、hitsync.c 一致） ----
#define MSYNC_G_GC 0x1a8ca48u     // sGameContext*: +0x30 = 本地玩家槽位 (0..3)
#define MSYNC_G_SPLAYER 0x1a85b58u // sPlayer*: +0x1c + 4*slot = 该槽位 hunter actor
#define MSYNC_GC_LOCAL_SLOT 0x30u
#define MSYNC_SPLAYER_SLOT0 0x1cu

// ---- 玩家 actor 字段偏移（seikret.c / mobile_medicine.c / rise-escape 共用） ----
#define MSYNC_ACTOR_AREA 0x1054u
#define MSYNC_ACTOR_MOTION 0x4b4u
#define MSYNC_ACTOR_FRAME 0x500u
#define MSYNC_ACTOR_SPEED 0x50cu
#define MSYNC_ACTOR_ACTION_GROUP 0x2506u
#define MSYNC_ACTOR_ACTION_NO 0x250au

// ---- 内存读写（recomp 把游戏内存映射在低地址；与现有插件一致） ----
static inline uint32_t msync_ld32(uint32_t a) { return *(volatile uint32_t *)(uintptr_t)a; }
static inline uint16_t msync_ld16(uint32_t a) { return *(volatile uint16_t *)(uintptr_t)a; }
static inline uint8_t msync_ld8(uint32_t a) { return *(volatile uint8_t *)(uintptr_t)a; }
static inline float msync_ldf32(uint32_t a) { return *(volatile float *)(uintptr_t)a; }

static inline bool msync_ptr_ok(uint32_t p) {
    return p >= 0x04000000u && p < 0xf0000000u && (p & 3u) == 0;
}

// ---- 玩家槽位 / actor ----
// 本地玩家槽位 0..3；无有效上下文时返回 0xff。
static inline uint8_t msync_local_slot(void) {
    uint32_t gc = msync_ld32(MSYNC_G_GC);
    if (!msync_ptr_ok(gc)) return 0xffu;
    uint32_t slot = msync_ld32(gc + MSYNC_GC_LOCAL_SLOT);
    return slot < 4u ? (uint8_t)slot : 0xffu;
}

static inline uint32_t msync_actor_for_slot(uint8_t slot) {
    if (slot >= 4u) return 0;
    uint32_t sp = msync_ld32(MSYNC_G_SPLAYER);
    if (!msync_ptr_ok(sp)) return 0;
    uint32_t p = msync_ld32(sp + MSYNC_SPLAYER_SLOT0 + 4u * (uint32_t)slot);
    return msync_ptr_ok(p) ? p : 0;
}

// 本地 hunter actor；无则 0。
static inline uint32_t msync_local_actor(void) {
    uint8_t slot = msync_local_slot();
    return slot < 4u ? msync_actor_for_slot(slot) : 0;
}

// 指定槽位的远端 hunter actor（排除本地槽位/无效槽位）；无则 0。
static inline uint32_t msync_remote_actor(uint8_t slot) {
    if (slot >= 4u) return 0;
    if (slot == msync_local_slot()) return 0;
    return msync_actor_for_slot(slot);
}

static inline uint8_t msync_actor_area(uint32_t actor) {
    return actor ? msync_ld8(actor + MSYNC_ACTOR_AREA) : 0xffu;
}

static inline uint16_t msync_actor_action_group(uint32_t actor) {
    return actor ? msync_ld16(actor + MSYNC_ACTOR_ACTION_GROUP) : 0xffffu;
}

static inline uint16_t msync_actor_action_no(uint32_t actor) {
    return actor ? msync_ld16(actor + MSYNC_ACTOR_ACTION_NO) : 0xffffu;
}

// 本地与远端是否在同一个区域。注意：0 是合法区域（营地/据点/任务区域 0 都可能是 0），
// 无效情况用 actor 为空或 0xff 表示；这里只要求两者区域字节相同且不是 0xff。
static inline bool msync_same_quest_area(uint32_t local, uint32_t remote) {
    if (!local || !remote) return false;
    uint8_t a = msync_actor_area(local);
    return a != 0xffu && a == msync_actor_area(remote);
}

// ---- 虚拟局域网 UDP socket（nn::socket HLE 符号；0.21.4 与 fork 均已包含） ----
typedef struct {
    uint8_t len;    // 0x10
    uint8_t family; // AF_INET = 2
    uint8_t port[2]; // 网络序（大端）
    uint8_t addr[4];
    uint8_t zero[8];
} MsyncSockAddr;

#if defined(__arm__) || defined(__arm)
#define MSYNC_IMPORT(name) __asm__(name)
#else
// 主机上做语法检查/单元测试时可定义 MSYNC_HOST_STUB 提供桩函数（见 test/）。
#define MSYNC_IMPORT(name)
#endif

extern int msync_nn_socket(int domain, int type, int protocol)
    MSYNC_IMPORT("_ZN2nn6socket6SocketEiii");
extern int msync_nn_close(int fd) MSYNC_IMPORT("_ZN2nn6socket5CloseEi");
extern int msync_nn_bind(int fd, const MsyncSockAddr *addr, uint32_t len)
    MSYNC_IMPORT("_ZN2nn6socket4BindEiPK8sockaddrj");
extern int msync_nn_sendto(int fd, const void *buf, uint32_t len, int flags,
                           const MsyncSockAddr *addr, uint32_t alen)
    MSYNC_IMPORT("_ZN2nn6socket6SendToEiPKvjiPK8sockaddrj");
extern int msync_nn_recvfrom(int fd, void *buf, uint32_t len, int flags, MsyncSockAddr *from,
                             uint32_t *fromlen)
    MSYNC_IMPORT("_ZN2nn6socket8RecvFromEiPvjiP8sockaddrPj");

#define MSYNC_AF_INET 2
#define MSYNC_SOCK_DGRAM 2
#define MSYNC_MSG_DONTWAIT 0x80
#define MSYNC_ADDR_LEN 0x10u

static inline void msync_addr_set(MsyncSockAddr *a, uint8_t b0, uint8_t b1, uint8_t b2,
                                  uint8_t b3, uint16_t port) {
    for (int i = 0; i < 16; i++) ((uint8_t *)a)[i] = 0;
    a->len = (uint8_t)MSYNC_ADDR_LEN;
    a->family = MSYNC_AF_INET;
    a->port[0] = (uint8_t)(port >> 8);
    a->port[1] = (uint8_t)(port & 0xffu);
    a->addr[0] = b0;
    a->addr[1] = b1;
    a->addr[2] = b2;
    a->addr[3] = b3;
}

typedef struct {
    int fd; // <0 未打开
    uint8_t mod_id;
    uint16_t seq;
    uint16_t port;
    uint32_t tx_count;
    uint32_t rx_count;
    uint32_t rx_bad;
    uint32_t rx_other_mod;
    uint32_t rx_self;
    uint32_t tx_fail;
} Msync;

typedef void (*MsyncRxFn)(void *ctx, Msync *m, const MsyncHead *h, const uint8_t *body);

// 打开并绑定广播端口。成功返回 0；失败 <0（可稍后重试）。幂等：已打开直接返回 0。
static inline int msync_open(Msync *m, uint8_t mod_id, uint16_t port) {
    if (!m) return -1;
    if (m->fd > 0) return 0;
    m->mod_id = mod_id;
    m->seq = 0;
    m->port = port ? port : (uint16_t)MSYNC_PORT;
    m->tx_count = 0;
    m->rx_count = 0;
    m->rx_bad = 0;
    m->rx_other_mod = 0;
    m->rx_self = 0;
    m->tx_fail = 0;
    int fd = msync_nn_socket(MSYNC_AF_INET, MSYNC_SOCK_DGRAM, 0);
    if (fd < 0) {
        m->fd = -1;
        return -1;
    }
    MsyncSockAddr any;
    msync_addr_set(&any, 0, 0, 0, 0, m->port);
    if (msync_nn_bind(fd, &any, MSYNC_ADDR_LEN) < 0) {
        msync_nn_close(fd);
        m->fd = -1;
        return -2;
    }
    m->fd = fd;
    return 0;
}

static inline void msync_close(Msync *m) {
    if (m && m->fd > 0) {
        msync_nn_close(m->fd);
        m->fd = -1;
    }
}

// 广播一帧。body 可为空；返回发送字节数，失败返回负值。
static inline int msync_send(Msync *m, uint8_t kind, uint8_t slot, const void *body,
                             uint16_t body_len) {
    if (!m || m->fd <= 0) return -1;
    uint8_t buf[MSYNC_PACKET_MAX];
    m->seq = (uint16_t)(m->seq + 1u);
    uint16_t n = msync_build(buf, m->mod_id, kind, slot, m->seq, body, body_len);
    if (!n) return -2;
    MsyncSockAddr bc;
    msync_addr_set(&bc, 255, 255, 255, 255, m->port);
    int r = msync_nn_sendto(m->fd, buf, n, 0, &bc, MSYNC_ADDR_LEN);
    if (r == (int)n) m->tx_count++;
    else m->tx_fail++;
    return r;
}

// 非阻塞收包并分发，最多处理 max_packets 帧。返回本次交给回调的帧数；<0 表示 socket 未打开。
// 自动过滤：非法帧、其它 mod 的帧、自己广播回来的帧（slot == 本地槽位）、无效 slot。
static inline int msync_poll(Msync *m, MsyncRxFn fn, void *ctx, int max_packets) {
    if (!m || m->fd <= 0) return -1;
    if (max_packets <= 0) max_packets = 16;
    uint8_t buf[MSYNC_PACKET_MAX + 16];
    int delivered = 0;
    for (int i = 0; i < max_packets; i++) {
        MsyncSockAddr from;
        for (int k = 0; k < 16; k++) ((uint8_t *)&from)[k] = 0;
        uint32_t fromlen = MSYNC_ADDR_LEN;
        int n = msync_nn_recvfrom(m->fd, buf, sizeof buf, MSYNC_MSG_DONTWAIT, &from, &fromlen);
        if (n < 0) break; // EAGAIN：没有更多包
        m->rx_count++;
        MsyncHead h;
        const uint8_t *body = 0;
        if (n < (int)MSYNC_HEADER_SIZE || !msync_parse(buf, (uint16_t)n, &h, &body)) {
            m->rx_bad++;
            continue;
        }
        if (h.mod_id != m->mod_id) {
            m->rx_other_mod++;
            continue;
        }
        uint8_t me = msync_local_slot();
        if (h.slot >= 4u || (me < 4u && h.slot == me)) {
            m->rx_self++;
            continue;
        }
        delivered++;
        if (fn) fn(ctx, m, &h, body);
    }
    return delivered;
}

#endif // MODSYNC_GAME_H
