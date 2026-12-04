/*
 * Online play: rollback netcode over a direct UDP link (netplay.h; docs/DEVELOPING.md, "Online play").
 *
 * Frames and controls. plat_vblank calls netplay_vblank() at every frame boundary (service_events, after the
 * frame counter went up). "Frame F's controls" are the ones the game sees from boundary F to boundary F+1;
 * the sound / I-O board reads them during that time. A player's controls read at boundary F are used for
 * frame F + delay and are sent at once, so with a connection faster than the delay the other side has them
 * in time and nothing is ever guessed.
 *
 * States. At a boundary the whole machine can be saved (gamestate.h) unless an interrupt handler is running:
 * its memory, and the stacks of the game's threads (coro.h), so a state can be put back from any later
 * boundary. This runs on the program's own stack with every game thread parked (coro_host_call); after a
 * rollback the game goes on from the boundary the state was saved at.
 *
 * Guessing. Frame F may be played with a guess for the other player only while a state from a frame no later
 * than the first unconfirmed one is kept (so a wrong guess can be undone), and no more than MAX_PRED frames
 * are unconfirmed. Otherwise the game waits for the real controls.
 *
 * Replays. The frames played again after a rollback are not shown; their drawing is deferred (gpu_replay:
 * only what the game reads back is drawn) except the last two, whose picture is shown next. The sound board
 * is part of the machine and is played again too; its output during a replay is thrown away (main.c).
 *
 * Checks. Every CHECK_EVERY frames, once a frame is settled (both players' real controls known up to it), each
 * side fingerprints main RAM in its saved state for that frame and sends it; the other compares. Differing
 * fingerprints mean the two games have gone out of step, and the session ends with a message.
 */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "netplay.h"
#include "../core/gamestate.h"
#pragma clang section bss="" data=""      /* (gamestate.h switches to the machine's sections) */
#include "../core/bios.h"
#include "../core/gpu.h"
#include "../core/gte_precise.h"
#include "../core/coro.h"
#include "../core/hw.h"
#include "../core/log.h"
#include "../core/recomp.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern uint64_t g_frame;
extern int g_uncensored, g_unlock_all;
extern int32_t g_gte_wide_want;      /* gte.c */
void gte_wide_env(void);

#define MAGIC 0x31594C52u            /* "RLY1" */
#define PROTO 1
/* Both players need the same emulation: change this whenever the machine's behaviour changes. The exe itself
 * is compared too (exe_hash), so in practice both must run the same release. */
static const char BUILD[24] = "ReLayer netplay 1";
#define MAX_PRED 8                   /* frames played on a guess, at most */
#define RING 24                      /* saved states kept (6.7 MB each) */
#define HIST 1024u                   /* frames of controls remembered (a power of two) */
#define CHECK_EVERY 60u              /* frames between the two games comparing their memory */
#define FRAME_MS (1000.0 / 60.0)
#define TIMEOUT_MS 10000.0
#define EE_SIZE 0x800

enum { T_HELLO = 1, T_CONFIG, T_EE, T_READY, T_START, T_INPUT, T_BYE };

#pragma pack(push, 1)
typedef struct { uint32_t magic; uint8_t type; } Hdr;
typedef struct { Hdr h; uint32_t proto; uint64_t content, exe; char build[24]; } Hello;
typedef struct { Hdr h; uint8_t ok, delay, uncensored, unlock; int64_t clock; int32_t wide; char reason[96]; } Config;
typedef struct { Hdr h; uint16_t index, len; uint8_t data[1024]; } EeChunk;
typedef struct { uint32_t frame; uint64_t hash; } Check;
typedef struct {
    Hdr h;
    uint32_t frame;        /* the sender's current frame */
    uint32_t ack;          /* the sender has the receiver's controls up to this frame */
    uint32_t first;        /* frame of in[0] */
    uint32_t t_send;       /* sender's clock (ms), echoed back for the ping */
    uint32_t t_echo;       /* the receiver's t_send most recently seen, and */
    uint16_t hold;         /*   how long ago that was (ms) */
    uint8_t count, flags;  /* flags 1: the sender's memory went out of step with ours (it saw a different fingerprint) */
    Check checks[3];       /* the sender's latest memory fingerprints */
    uint16_t in[64];
} InputPkt;
#pragma pack(pop)

static double now_ms(void) {
    static LARGE_INTEGER freq, start;
    LARGE_INTEGER t;
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&start); }
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - start.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

/* ---------------------------------------------------------------- the link */
static SOCKET g_sock = INVALID_SOCKET;
static struct sockaddr_in g_peer;
static int g_have_peer;

/* FGT_NET_SIM=delay_ms,jitter_ms,loss_percent[,seed]: a bad connection for tests, applied to what this copy
 * sends. */
static struct { int on; double delay, jitter, loss; uint64_t rng; } g_sim = {0, 0, 0, 0, 0x9E3779B97F4A7C15ull};
typedef struct { double at; int len; uint8_t data[sizeof(InputPkt) + 16]; } Delayed;
#define SIM_MAX 512
static Delayed g_delayed[SIM_MAX];
static int g_ndelayed;
static double sim_rand(void) {
    g_sim.rng ^= g_sim.rng << 13; g_sim.rng ^= g_sim.rng >> 7; g_sim.rng ^= g_sim.rng << 17;
    return (double)(g_sim.rng >> 11) / (double)(1ull << 53);
}
static void raw_send(const void *p, int len) {
    if (g_have_peer) sendto(g_sock, (const char *)p, len, 0, (const struct sockaddr *)&g_peer, sizeof g_peer);
}
static void send_pkt(const void *p, int len) {
    if (!g_sim.on || len > (int)sizeof g_delayed[0].data) { raw_send(p, len); return; }
    if (sim_rand() * 100.0 < g_sim.loss) return;
    if (g_ndelayed == SIM_MAX) return;                 /* (a full queue is a lost packet) */
    Delayed *d = &g_delayed[g_ndelayed++];
    d->at = now_ms() + g_sim.delay + sim_rand() * g_sim.jitter;
    d->len = len;
    memcpy(d->data, p, (size_t)len);
}
static void flush_sim(void) {
    if (!g_ndelayed) return;
    double t = now_ms();
    for (int i = 0; i < g_ndelayed;) {
        if (g_delayed[i].at <= t) {
            raw_send(g_delayed[i].data, g_delayed[i].len);
            g_delayed[i] = g_delayed[--g_ndelayed];   /* (jitter reorders packets anyway) */
        } else i++;
    }
}
static int recv_pkt(uint8_t *buf, int cap, struct sockaddr_in *from) {
    int fl = sizeof *from;
    int got = recvfrom(g_sock, (char *)buf, cap, 0, (struct sockaddr *)from, &fl);
    return got > 0 ? got : 0;     /* nothing waiting, or an error such as "port unreachable" from an earlier send */
}
static int same_addr(const struct sockaddr_in *a, const struct sockaddr_in *b) {
    return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}
static void hdr(Hdr *h, uint8_t type) { h->magic = MAGIC; h->type = type; }

/* ---------------------------------------------------------------- the session */
/* A saved state: the machine (buf), its threads' stacks (stk), and where the vertex cache's journal was (pmark) */
typedef struct { uint32_t frame; int valid; uint8_t *buf; uint8_t *stk; size_t stk_n, stk_cap; uint64_t pmark; } Slot;
typedef struct { uint32_t frame; uint8_t count; } Told;

static struct {
    int active, host, replaying, peer_left, out_of_step;
    int delay;
    int64_t clock;
    long max_frames;
    /* controls, by frame */
    uint16_t local[HIST], remote[HIST], used[HIST];
    uint32_t local_have;     /* our controls are known up to this frame */
    uint32_t remote_have;    /* theirs have arrived up to this frame */
    uint32_t peer_ack;       /* they have ours up to this frame */
    uint32_t applied;        /* newest frame whose controls the game has been given (on this timeline) */
    uint32_t wrong_from;     /* earliest frame played with a wrong guess (0 = none) */
    uint32_t sampled;        /* newest boundary where our controls were read */
    uint32_t replay_until;
    uint16_t frame_in[2];
    Slot ring[RING];
    size_t state_size, ram_offset;
    /* the other side's clock and the ping */
    uint32_t peer_frame; double peer_frame_at;
    uint32_t echo_t; double echo_at;
    double rtt, last_recv, next_tick;
    /* memory fingerprints */
    Check mine[16], theirs[16];
    uint32_t mine_n, theirs_n, last_check, compared, checks_ok, checks_bad, first_bad;
    /* statistics */
    uint32_t rollbacks, replayed, deepest, waits, saves, deep_rollbacks;
    double wait_ms, replay_ms, replay_t0, save_ms, replay_worst;
    uint32_t final_frame;
} n;

static uint64_t ram_fingerprint(const uint8_t *p) {
    /* four interleaved FNV-style lanes over 64-bit words (fast: this runs on 4 MB once a second) */
    uint64_t h[4] = {1469598103934665603ull, 0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull};
    for (uint32_t i = 0; i + 32 <= RAM_SIZE; i += 32) {
        uint64_t w[4];
        memcpy(w, p + i, 32);
        for (int k = 0; k < 4; k++) h[k] = (h[k] ^ w[k]) * 1099511628211ull;
    }
    return h[0] ^ (h[1] * 3) ^ (h[2] * 5) ^ (h[3] * 7);
}

static void bye(void) {
    if (!n.active || !g_have_peer) return;
    Hdr b;
    hdr(&b, T_BYE);
    for (int i = 0; i < 3; i++) raw_send(&b, sizeof b);
}

static void report(void) {
    rt_log("netplay: %s, delay %d: %u rollbacks, %u frames replayed (deepest %u, %.2f ms a frame, longest rollback %.1f ms), "
           "waited %u times (%.0f ms in all), ping %.0f ms, %u saves (%.2f ms each), %u rollbacks over 20 frames",
           n.host ? "host" : "joined", n.delay, n.rollbacks, n.replayed, n.deepest,
           n.replayed ? n.replay_ms / n.replayed : 0.0, n.replay_worst, n.waits, n.wait_ms, n.rtt < 0 ? 0.0 : n.rtt,
           n.saves, n.saves ? n.save_ms / n.saves : 0.0, n.deep_rollbacks);
    rt_log("netplay: memory compared with the other player %u times: %u the same, %u different (first at frame %u)",
           n.checks_ok + n.checks_bad, n.checks_ok, n.checks_bad, n.first_bad);
}

/* At exit, however the program ends: the session's numbers in the log, and a goodbye to the other player. */
static void finish(void) {
    static int done;
    if (done || !n.active) return;
    done = 1;
    report();
    bye();
}

/* The session is over: say so, and go back to ordinary play (which means starting the game again). */
static void stop(const char *why) {
    rt_log("netplay: %s (frame %u)", why, (unsigned)g_frame);
    fprintf(stderr, "[netplay] %s (frame %u)\n", why, (unsigned)g_frame);
    finish();
    plat_netplay_ended(why);
}

static void compare_checks(void) {
    for (uint32_t i = 0; i < 16; i++) {
        const Check *a = &n.mine[i];
        if (!a->frame || a->frame <= n.compared) continue;
        for (uint32_t j = 0; j < 16; j++) {
            if (n.theirs[j].frame != a->frame) continue;
            if (n.theirs[j].hash == a->hash) n.checks_ok++;
            else if (!n.checks_bad++) {
                n.first_bad = a->frame;
                n.out_of_step = 1;
                rt_log("netplay: OUT OF STEP: the two games' memory differs at frame %u", a->frame);
                fprintf(stderr, "[netplay] OUT OF STEP: the two games' memory differs at frame %u\n", a->frame);
            }
            if (a->frame > n.compared) n.compared = a->frame;
        }
    }
}

static void handle(const uint8_t *buf, int len) {
    Hdr h;
    if (len < (int)sizeof h) return;
    memcpy(&h, buf, sizeof h);
    if (h.magic != MAGIC) return;
    if (h.type == T_BYE) { n.peer_left = 1; return; }
    if (h.type != T_INPUT) return;
    InputPkt p;
    int fixed = (int)offsetof(InputPkt, in);
    if (len < fixed) return;
    memset(&p, 0, sizeof p);
    memcpy(&p, buf, (size_t)(len < (int)sizeof p ? len : (int)sizeof p));
    if (p.count > 64 || len < fixed + p.count * 2) return;
    double t = now_ms();
    n.last_recv = t;
    if (p.flags & 1) n.out_of_step = 1;
    if (p.frame >= n.peer_frame) { n.peer_frame = p.frame; n.peer_frame_at = t; }
    if (p.ack > n.peer_ack && p.ack <= n.local_have) n.peer_ack = p.ack;
    if (p.t_echo) {
        double sample = (double)(uint32_t)((uint32_t)t - p.t_echo) - p.hold;
        if (sample >= 0 && sample < 5000) n.rtt = n.rtt < 0 ? sample : n.rtt * 0.9 + sample * 0.1;
    }
    n.echo_t = p.t_send; n.echo_at = t;
    for (int i = 0; i < p.count; i++) {
        uint32_t f = p.first + (uint32_t)i;
        if (f != n.remote_have + 1) continue;          /* already have it, or a gap (it will be sent again) */
        n.remote[f % HIST] = p.in[i];
        n.remote_have = f;
        if (f <= n.applied && n.used[f % HIST] != p.in[i] && (!n.wrong_from || f < n.wrong_from)) n.wrong_from = f;
    }
    for (int i = 0; i < 3; i++) {
        const Check *c = &p.checks[i];
        if (!c->frame) continue;
        int known = 0;
        for (int k = 0; k < 16; k++) known |= n.theirs[k].frame == c->frame;
        if (!known) n.theirs[n.theirs_n++ % 16] = *c;
    }
    compare_checks();
}

static void poll_net(void) {
    flush_sim();
    uint8_t buf[2048];
    struct sockaddr_in from;
    for (int got; (got = recv_pkt(buf, sizeof buf, &from)) > 0;)
        if (g_have_peer && same_addr(&from, &g_peer)) handle(buf, got);
}

static void send_inputs(uint32_t frame) {
    InputPkt p;
    memset(&p, 0, sizeof p);
    hdr(&p.h, T_INPUT);
    double t = now_ms();
    p.frame = frame;
    p.ack = n.remote_have;
    p.first = n.peer_ack + 1;
    uint32_t count = n.local_have - n.peer_ack;
    if (count > 64) count = 64;
    p.count = (uint8_t)count;
    for (uint32_t i = 0; i < count; i++) p.in[i] = n.local[(p.first + i) % HIST];
    p.t_send = (uint32_t)t ? (uint32_t)t : 1;
    p.t_echo = n.echo_t;
    double hold = t - n.echo_at;
    p.hold = (uint16_t)(hold < 0 ? 0 : hold > 65535 ? 65535 : hold);
    p.flags = n.out_of_step ? 1 : 0;
    for (uint32_t i = 0; i < 3 && i < n.mine_n; i++) p.checks[i] = n.mine[(n.mine_n - 1 - i) % 16];
    send_pkt(&p, (int)offsetof(InputPkt, in) + (int)count * 2);
}

/* The two players' controls for frame f: ours (always known), and theirs, or a guess: the last ones seen. */
static void set_inputs(uint32_t f) {
    uint16_t mine = f <= n.local_have ? n.local[f % HIST] : 0;
    uint16_t theirs = n.remote[(f <= n.remote_have ? f : n.remote_have) % HIST];
    n.used[f % HIST] = theirs;
    n.applied = f;
    n.frame_in[n.host ? 0 : 1] = mine;
    n.frame_in[n.host ? 1 : 0] = theirs;
}

/* The state a wrong guess at or after frame `limit` is undone from: the newest one not later than it. */
static Slot *newest_at_or_before(uint32_t limit) {
    Slot *best = NULL;
    for (int i = 0; i < RING; i++) {
        Slot *s = &n.ring[i];
        if (s->valid && s->frame <= limit && (!best || s->frame > best->frame)) best = s;
    }
    return best;
}

/* A state a rollback may need: any in the frames played on a guess, and the newest one before them. */
static int needed(const Slot *s, uint32_t limit) {
    return s->valid && (s->frame > limit || s == newest_at_or_before(limit));
}

static void save_slot(uint32_t frame) {
    /* Replace an unused state, or the oldest one no rollback needs, or failing that the oldest of all but the
     * newest that could be needed. */
    uint32_t limit = n.wrong_from ? n.wrong_from : n.remote_have + 1;
    const Slot *newest = newest_at_or_before(limit);
    Slot *victim = NULL, *fallback = NULL;
    for (int i = 0; i < RING; i++) {
        Slot *s = &n.ring[i];
        if (s->valid && s->frame == frame) { victim = s; break; }
        if (!s->valid) { victim = s; break; }
        if (s != newest && (!fallback || s->frame < fallback->frame)) fallback = s;
        if (needed(s, limit)) continue;
        if (!victim || s->frame < victim->frame) victim = s;
    }
    if (!victim) victim = fallback;
    if (!victim) return;
    double t = now_ms();
    gpu_replay_flush();          /* drawing a replay deferred: VRAM must be complete in a state */
    gamestate_save(victim->buf);
    size_t k = coro_snapshot_size();
    if (k > victim->stk_cap) {
        uint8_t *b = realloc(victim->stk, k);
        if (!b) { victim->valid = 0; return; }
        victim->stk = b;
        victim->stk_cap = k;
    }
    coro_snapshot(victim->stk);
    victim->stk_n = k;
    victim->pmark = gte_precise_mark();
    victim->frame = frame; victim->valid = 1;
    n.saves++; n.save_ms += now_ms() - t;
}

/* A state at a check frame holds the true game once every frame before it has the other player's real
 * controls and none of them was guessed wrong (a wrong guess makes later states invalid at the rollback). */
static void run_checks(void) {
    for (int i = 0; i < RING; i++) {
        Slot *s = &n.ring[i];
        if (!s->valid || s->frame % CHECK_EVERY || s->frame <= n.last_check) continue;
        if (s->frame > n.remote_have + 1 || (n.wrong_from && n.wrong_from < s->frame)) continue;
        n.last_check = s->frame;
        Check c = {s->frame, ram_fingerprint(s->buf + n.ram_offset)};
        n.mine[n.mine_n++ % 16] = c;
        compare_checks();
    }
}

static void rollback(Slot *s, uint32_t now_frame) {
    n.replay_t0 = now_ms();
    gamestate_load(s->buf);                     /* the frame counter is s->frame again */
    coro_restore(s->stk);                       /* and the game's threads are parked as they were then */
    gte_precise_rewind(s->pmark);               /* and the high-resolution picture's vertex cache as it was */
    gpu_replay_discard();
    for (int i = 0; i < RING; i++) if (n.ring[i].valid && n.ring[i].frame > s->frame) n.ring[i].valid = 0;
    n.rollbacks++;
    n.replayed += now_frame - s->frame;
    if (now_frame - s->frame > n.deepest) n.deepest = now_frame - s->frame;
    if (now_frame - s->frame > 20) n.deep_rollbacks++;
    n.replaying = 1;
    n.replay_until = now_frame;
    n.wrong_from = 0;
    /* The last two frames played again are drawn in full: the picture shown next is the one the game drew two
     * frames before (it draws into one buffer while the other is on screen), and the high-resolution renderer
     * redraws it from what was drawn, which a deferred replay does not record. */
    gpu_replay(now_frame - s->frame >= 3);
    set_inputs(s->frame);
}

/* Keep to the arcade's frame rate when there is no window doing it (tests), and let the other side catch up
 * when this copy is ahead of it (each side works that out for itself from the frame numbers in the packets).
 * g_pace: 0 = a window (the display sets the pace), 1 = 60 frames a second by the clock, 2 = as fast as it can. */
static int g_pace;
static void pace(uint32_t frame) {
    double t = now_ms();
    if (g_pace == 1) {
        if (n.next_tick < t - 100) n.next_tick = t;
        while (now_ms() < n.next_tick) { poll_net(); Sleep(1); }
        n.next_tick += FRAME_MS;
    }
    if (g_pace != 2 && n.rtt >= 0 && n.peer_frame) {
        double theirs = n.peer_frame + (now_ms() - n.peer_frame_at + n.rtt / 2) / FRAME_MS;
        double ahead = (double)frame - theirs;
        if (ahead > 0.5) Sleep((DWORD)(ahead * 3.0 > 8.0 ? 8.0 : ahead * 3.0));
    }
}

static uint64_t exe_hash(void) {
    char path[MAX_PATH];
    GetModuleFileNameA(NULL, path, sizeof path);
    FILE *f = fopen(path, "rb");
    uint64_t h = 1469598103934665603ull;
    if (!f) return 0;
    static uint8_t buf[1 << 16];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0)
        for (size_t i = 0; i < got; i++) { h ^= buf[i]; h *= 1099511628211ull; }
    fclose(f);
    return h;
}

int netplay_active(void) { return n.active; }
int netplay_replaying(void) { return n.replaying; }
int netplay_is_host(void) { return n.host; }
int64_t netplay_clock(uint64_t frame) { return n.clock + (int64_t)(frame / 60); }
void netplay_inputs(uint16_t bits[2]) { bits[0] = n.frame_in[0]; bits[1] = n.frame_in[1]; }

void netplay_idle(void) {
    static double last;
    if (!n.active || n.replaying) return;
    poll_net();
    double t = now_ms();
    if (t - last < 50) return;
    last = t;
    send_inputs(n.sampled);
}

const char *netplay_status(void) {
    static char s[128];
    if (!n.active) return "Not connected";
    if (n.rtt < 0) snprintf(s, sizeof s, "Connected: you are player %d", n.host ? 1 : 2);
    else snprintf(s, sizeof s, "Player %d    ping %.0f ms    %u rollbacks", n.host ? 1 : 2, n.rtt, n.rollbacks);
    return s;
}

int netplay_ping(void) { return n.active && n.rtt >= 0 ? (int)(n.rtt + 0.5) : -1; }

/* This PC's address on its own network: the one a packet to the internet would leave from. (Asking Windows
 * which that is sends nothing.) */
const char *netplay_local_address(void) {
    static char ip[64] = "unknown";
    static double checked = -1e9;
    if (now_ms() - checked < 5000) return ip;
    checked = now_ms();
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return ip;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != INVALID_SOCKET) {
        struct sockaddr_in to, me;
        memset(&to, 0, sizeof to); memset(&me, 0, sizeof me);
        to.sin_family = AF_INET; to.sin_port = htons(53);
        inet_pton(AF_INET, "192.0.2.1", &to.sin_addr);
        int len = sizeof me;
        if (!connect(s, (struct sockaddr *)&to, sizeof to) && !getsockname(s, (struct sockaddr *)&me, &len) && me.sin_addr.s_addr)
            inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
        closesocket(s);
    }
    WSACleanup();
    return ip;
}

static const char *g_error = "";
static int failed(const char *msg) {
    g_error = msg;
    if (g_sock != INVALID_SOCKET) { closesocket(g_sock); g_sock = INVALID_SOCKET; }
    g_have_peer = 0;
    return 0;
}

int netplay_start(const NetplayOptions *opt, const char **error) {
    static char reason[200];
    *error = "";
    {
        const char *e = getenv("FGT_NET_SIM");
        unsigned long long seed = 0;
        if (e && sscanf(e, "%lf,%lf,%lf,%llu", &g_sim.delay, &g_sim.jitter, &g_sim.loss, &seed) >= 1) {
            g_sim.on = 1;
            g_sim.rng ^= seed * 0x2545F4914F6CDD1Dull + GetCurrentProcessId();
            rt_log("netplay: simulated connection: %.0f ms + up to %.0f ms, %.0f%% of packets lost", g_sim.delay, g_sim.jitter, g_sim.loss);
        }
        /* Without a window: 60 frames a second, or with FGT_NET_PACE=0 as fast as possible (tests). */
        g_pace = opt->headless ? 1 : 0;
        e = getenv("FGT_NET_PACE");
        if (opt->headless && e && !atoi(e)) g_pace = 2;
    }
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) { *error = "Windows networking could not be started."; return 0; }
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) { *error = "A network connection could not be opened."; return 0; }
    u_long nonblocking = 1;
    ioctlsocket(g_sock, FIONBIO, &nonblocking);

    uint64_t content = plat_rom_hash(), exe = exe_hash();
    uint8_t buf[2048];
    struct sockaddr_in from;
    double t0 = now_ms();
    uint8_t *ee = eeprom_data();

    if (opt->host) {
        struct sockaddr_in me;
        memset(&me, 0, sizeof me);
        me.sin_family = AF_INET; me.sin_addr.s_addr = htonl(INADDR_ANY); me.sin_port = htons((u_short)opt->port);
        if (bind(g_sock, (struct sockaddr *)&me, sizeof me)) {
            snprintf(reason, sizeof reason, "Port %d is already in use on this PC,\nperhaps by another copy of the game.", opt->port);
            *error = reason;
            return failed(reason);
        }
        rt_log("netplay: hosting on UDP port %d, waiting for the other player", opt->port);
        static char lobby[400];
        snprintf(lobby, sizeof lobby,
                 "Waiting for the other player to join.\n \n"
                 "On the same network, they join:    %s\n"
                 "Over the internet they need your public address, and your\n"
                 "router must forward UDP port %d to this PC.", netplay_local_address(), opt->port);
        Config cfg;
        memset(&cfg, 0, sizeof cfg);
        hdr(&cfg.h, T_CONFIG);
        cfg.ok = 1;
        cfg.delay = (uint8_t)(opt->delay < 0 ? 0 : opt->delay > 15 ? 15 : opt->delay);
        cfg.uncensored = (uint8_t)g_uncensored;
        cfg.unlock = (uint8_t)g_unlock_all;
        gte_wide_env();
        cfg.wide = g_gte_wide_want;                         /* widescreen: the host's choice, for both games */
        {
            const char *fc = getenv("FGT_CLOCK");          /* tests: a fixed clock, as the ordinary run uses */
            if (fc && *fc) cfg.clock = _atoi64(fc);
            else {
                time_t now = time(NULL);
                struct tm lt;
                localtime_s(&lt, &now);
                cfg.clock = (int64_t)_mkgmtime(&lt);       /* the host's local time, as if it were UTC */
            }
        }
        double last = -1e9;
        for (int ready = 0; !ready;) {
            for (int got; (got = recv_pkt(buf, sizeof buf, &from)) > 0;) {
                Hdr h;
                if (got < (int)sizeof h) continue;
                memcpy(&h, buf, sizeof h);
                if (h.magic != MAGIC) continue;
                if (h.type == T_HELLO && got >= (int)sizeof(Hello) && !g_have_peer) {
                    Hello he;
                    memcpy(&he, buf, sizeof he);
                    Config no;
                    memset(&no, 0, sizeof no);
                    hdr(&no.h, T_CONFIG);
                    if (he.proto != PROTO || memcmp(he.build, BUILD, sizeof BUILD) || he.exe != exe)
                        snprintf(no.reason, sizeof no.reason, "The two players have different versions of ReLayer.");
                    else if (he.content != content)
                        snprintf(no.reason, sizeof no.reason, "The two players' game files differ.");
                    if (no.reason[0]) {
                        rt_log("netplay: turned a player away: %s", no.reason);
                        sendto(g_sock, (const char *)&no, sizeof no, 0, (struct sockaddr *)&from, sizeof from);
                        continue;
                    }
                    g_peer = from; g_have_peer = 1;
                    char ip[64] = "";
                    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
                    rt_log("netplay: a player is joining from %s", ip);
                } else if (h.type == T_READY && g_have_peer && same_addr(&from, &g_peer)) ready = 1;
            }
            if (g_have_peer && now_ms() - last > 200) {
                last = now_ms();
                raw_send(&cfg, sizeof cfg);
                for (int i = 0; i < EE_SIZE / 1024; i++) {
                    EeChunk c;
                    memset(&c, 0, sizeof c);
                    hdr(&c.h, T_EE);
                    c.index = (uint16_t)i; c.len = 1024;
                    memcpy(c.data, ee + i * 1024, 1024);
                    raw_send(&c, sizeof c);
                }
            }
            if (plat_netplay_lobby("HOSTING AN ONLINE GAME", lobby)) return failed("");
            if (opt->max_frames && now_ms() - t0 > 60000) { *error = "Nobody joined."; return failed("Nobody joined."); }
        }
        Hdr start;
        hdr(&start, T_START);
        for (int i = 0; i < 3; i++) raw_send(&start, sizeof start);
        n.delay = cfg.delay; n.clock = cfg.clock;
    } else {
        char addr[128];
        snprintf(addr, sizeof addr, "%s", opt->join ? opt->join : "");
        int port = opt->port;
        char *colon = strrchr(addr, ':');
        if (colon) { port = atoi(colon + 1); *colon = 0; }
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
        char portstr[16];
        snprintf(portstr, sizeof portstr, "%d", port);
        if (!addr[0] || getaddrinfo(addr, portstr, &hints, &res) || !res) {
            snprintf(reason, sizeof reason, "The address \"%s\" was not found.", addr);
            *error = reason;
            return failed(reason);
        }
        memcpy(&g_peer, res->ai_addr, sizeof g_peer);
        freeaddrinfo(res);
        g_have_peer = 1;
        rt_log("netplay: joining %s, port %d", addr, port);
        static char lobby[300];
        snprintf(lobby, sizeof lobby, "Looking for the game at  %s  (port %d).\n \nThe host should be on the waiting screen.", addr, port);
        Hello he;
        memset(&he, 0, sizeof he);
        hdr(&he.h, T_HELLO);
        he.proto = PROTO; he.content = content; he.exe = exe; memcpy(he.build, BUILD, sizeof BUILD);
        Config cfg;
        memset(&cfg, 0, sizeof cfg);
        int have_cfg = 0, have_chunk[EE_SIZE / 1024] = {0}, started = 0;
        static uint8_t eebuf[EE_SIZE];
        double last = -1e9;
        while (!started) {
            for (int got; (got = recv_pkt(buf, sizeof buf, &from)) > 0;) {
                Hdr h;
                if (got < (int)sizeof h || !same_addr(&from, &g_peer)) continue;
                memcpy(&h, buf, sizeof h);
                if (h.magic != MAGIC) continue;
                if (h.type == T_CONFIG && got >= (int)sizeof(Config)) {
                    memcpy(&cfg, buf, sizeof cfg);
                    cfg.reason[sizeof cfg.reason - 1] = 0;
                    if (!cfg.ok) { snprintf(reason, sizeof reason, "%s", cfg.reason); *error = reason; return failed(reason); }
                    have_cfg = 1;
                } else if (h.type == T_EE && got >= (int)sizeof(EeChunk)) {
                    EeChunk c;
                    memcpy(&c, buf, sizeof c);
                    if (c.index < EE_SIZE / 1024 && c.len == 1024) { memcpy(eebuf + c.index * 1024, c.data, 1024); have_chunk[c.index] = 1; }
                } else if ((h.type == T_START || h.type == T_INPUT) && have_cfg) started = 1;
            }
            int all = have_cfg;
            for (int i = 0; i < EE_SIZE / 1024; i++) all &= have_chunk[i];
            if (now_ms() - last > (all ? 100 : 250)) {
                last = now_ms();
                if (all) { Hdr r; hdr(&r, T_READY); raw_send(&r, sizeof r); }
                else raw_send(&he, sizeof he);
            }
            if (!all) started = 0;
            if (now_ms() - t0 > 30000) {
                *error = "There was no answer from that address.\n \nCheck the address, that the host is on the waiting screen,\nand (over the internet) that their router lets the port through.";
                return failed(*error);
            }
            if (plat_netplay_lobby("JOINING AN ONLINE GAME", lobby)) return failed("");
        }
        memcpy(ee, eebuf, EE_SIZE);                 /* the host's settings memory (kept in memory only) */
        g_uncensored = cfg.uncensored;
        g_unlock_all = cfg.unlock;
        g_gte_wide_want = cfg.wide == 3072 ? 3072 : 4096;
        n.delay = cfg.delay; n.clock = cfg.clock;
    }

    n.host = opt->host;
    n.max_frames = opt->max_frames;
    n.local_have = n.remote_have = n.peer_ack = (uint32_t)n.delay;   /* frames 1..delay: nothing pressed, by agreement */
    n.rtt = -1;
    n.last_recv = now_ms();
    n.state_size = gamestate_size();
    {
        uint8_t *d, *b; size_t dn, bn;
        gamestate_blocks(&d, &dn, &b, &bn);
        n.ram_offset = dn + (size_t)((uint8_t *)g_ram - b);
    }
    for (int i = 0; i < RING; i++) {
        n.ring[i].buf = malloc(n.state_size);
        if (!n.ring[i].buf) { *error = "Not enough memory for online play."; bye(); return failed(*error); }
    }
    n.active = 1;
    gte_precise_journal(1);
    atexit(finish);
    rt_log("netplay: connected: %s, input delay %d frames, uncensored %d, unlock all %d, widescreen %d",
           n.host ? "hosting (player 1)" : "joined (player 2)", n.delay, g_uncensored, g_unlock_all,
           g_gte_wide_want != 4096);
    return 1;
}

/* At every frame boundary, on the program's own stack with the game's threads parked (coro_host_call). */
static void boundary(void) {
    uint32_t frame = (uint32_t)g_frame;
    int saveable = bios_can_save();             /* not inside an interrupt handler */

    if (n.replaying) {
        if (frame < n.replay_until) {
            if (frame + 2 == n.replay_until) gpu_replay(0);    /* the last two frames played again are drawn in full */
            /* Only the state a later rollback starts from (the first frame still played on a guess; later wrong
             * guesses can go back there too, or to the states saved after the replay), and memory checks. Each
             * state saved here makes the replay draw everything so far, which is most of what a frame costs. */
            if (saveable && (frame == n.remote_have + 1 || frame % CHECK_EVERY == 0)) save_slot(frame);
            set_inputs(frame);
            return;
        }
        n.replaying = 0;                        /* back at the present */
        double took = now_ms() - n.replay_t0;
        n.replay_ms += took;
        if (took > n.replay_worst) n.replay_worst = took;
    }

    if (n.sampled < frame) {                    /* first time at this boundary: our controls, for frame + delay */
        n.sampled = frame;
        pace(frame);
        uint16_t bits = plat_netplay_local_input();
        for (uint32_t f = n.local_have + 1; f <= frame + (uint32_t)n.delay; f++) n.local[f % HIST] = bits;
        n.local_have = frame + (uint32_t)n.delay;
    }
    send_inputs(frame);

    int last = n.max_frames && (long)frame >= n.max_frames;
    double t0 = now_ms(), resent = t0, settled_at = 0;
    int waited = 0;
    for (;;) {
        poll_net();
        run_checks();
        if (n.out_of_step && !last) stop("The two games went out of step, so the online game has ended.\n(This should not happen: please report it, with both players' fgtlayer.log.)");
        /* A wrong guess: put the machine back and play the frames again. */
        if (n.wrong_from && n.wrong_from < frame) {
            Slot *s = newest_at_or_before(n.wrong_from);
            if (s) { rollback(s, frame); break; }
            if (!last) stop("The two games went out of step (a guess could not be undone), so the online game has ended.\n(This should not happen: please report it, with both players' fgtlayer.log.)");
        }
        if (last) {
            /* Tests (--frames): finish only when every frame before this one is settled on both sides. */
            int settled = n.remote_have + 1 >= frame && (!n.wrong_from || n.wrong_from >= frame);
            if (settled && !settled_at) settled_at = now_ms();
            if (settled && (n.peer_ack + 1 >= frame || n.peer_left || now_ms() - settled_at > 3000)) break;
            if (n.wrong_from && n.wrong_from < frame && now_ms() - t0 > 3000) {
                rt_log("netplay: the last frame cannot be settled here: the result is not final");
                break;
            }
        } else {
            if (n.peer_left) stop("The other player left the game.");
            if (frame <= n.remote_have) break;                                    /* the real controls are here */
            /* play on with a guess, if a state to undo it from is kept (or is about to be saved here) */
            int anchor = (saveable && frame <= n.remote_have + 1) || newest_at_or_before(n.remote_have + 1);
            if (anchor && frame - n.remote_have <= (uint32_t)MAX_PRED) break;
        }
        waited = 1;
        double t = now_ms();
        if (t - resent > 8) { send_inputs(frame); resent = t; }
        if (t - n.last_recv > TIMEOUT_MS && !last) stop("The connection to the other player was lost.");
        if (t - t0 > 400 && !last) plat_netplay_stall("Waiting for the other player");   /* long enough to be worth saying */
        else { plat_netplay_stall(NULL); Sleep(1); }
    }
    if (waited) { n.waits++; n.wait_ms += now_ms() - t0; plat_netplay_stall(NULL); }
    if (n.replaying) return;                    /* a rollback has just started (its first frame is set up) */

    if (last && !n.final_frame) {
        n.final_frame = frame;
        send_inputs(frame);
    }
    if (saveable) save_slot(frame);
    set_inputs(frame);
}

void netplay_vblank(void) {
    if (n.active) coro_host_call(boundary);
}
