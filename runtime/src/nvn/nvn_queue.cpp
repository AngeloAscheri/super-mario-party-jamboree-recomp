// NVN queues, command buffers, windows and syncs (docs/NVN.md, N3). Synchronously every command completes at
// submit: fences are signaled right away, the window hands out its textures in turn, and presents are counted. With
// NX_ASYNC_GPU a fence is the submit it follows, and waiting for it waits for that submit (nvn_frames.cpp). With
// NX_PIPELINED the GPU work is in flight when a submit returns but its compute results are in guest memory, so
// syncs and nvnQueueFinish have nothing to wait for, as synchronously (gpu_serial() is 0). Return
// values follow the SDK driver (nvnSyncWait sdk+45a960: 0 once the fence has passed; nvnWindowAcquireTexture
// sdk+45e050: 0 on success).
#include <algorithm>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <array>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <atomic>
#include <vector>

#include "nvn.h"
#include "nvn_ultrawide.h"
#include "platform.h"
#include "frametrace.h"
#include "play.h"
#include <nx/game.h>

namespace nx {
uint64_t vsync_wait(uint64_t target);  // hle_vi.cpp
}

namespace nx {
uint64_t vsync_wait(uint64_t target);  // hle_vi.cpp
}

namespace nx::nvn {

// Submits the game made and submits whose replay (and GPU work, write-backs) finished. The game records the next frame
// on one thread while another submits the last one, and our replay runs inside nvnQueueSubmitCommands: a fence the
// game waits on must not pass before the submits it follows were replayed, or the game rewrites the next frame's
// vertex and uniform data while this one is still read (the horizon band, exploded meshes, DEBUG.md #59).
// NX_SYNC_LOOSE=1: the old behaviour (fences passed at once).
namespace {
std::mutex g_sub_lock;
std::condition_variable g_sub_cv;
uint64_t g_sub_called = 0, g_sub_done = 0;
std::atomic<uint64_t> g_sub_blocked{0};

bool sync_loose() {
    static const bool on = std::getenv("NX_SYNC_LOOSE") != nullptr;
    return on;
}

void submit_done() {
    {
        std::lock_guard lk(g_sub_lock);
        g_sub_done++;
    }
    g_sub_cv.notify_all();
}

// Where the game waits for the replay (docs/nvn/android-perf/PHASE3.md I1): calls, the ones that blocked and for how
// long, per 600 presents; frame_ns is this main-thread frame's blocked time, for the hitch lines.
struct WaitSite {
    const char* name;
    std::atomic<uint64_t> calls{0}, blocked{0}, ns{0}, frame_ns{0};
};
WaitSite g_wait_sites[kWaitSites] = {{"sync wait"}, {"queue finish"}, {"pool invalidate"}, {"pool finalize"}};

// Waits until the submits up to `seq` were replayed. A slow one is logged and waited for: a first start compiles
// thousands of pipelines, and the memory the game is about to free is still read (it went on after 2 s before).
// After a minute without the replay getting there it is taken as hung.
void wait_submits(uint64_t seq, int site) {
    if (sync_loose() || !seq) return;
    WaitSite& w = g_wait_sites[site];
    w.calls++;
    std::unique_lock lk(g_sub_lock);
    if (g_sub_done >= seq) return;
    uint64_t n = ++g_sub_blocked;
    if (n == 1 || n % 1000 == 0) log("nvn: %llu CPU waits blocked on a submit still being replayed", (unsigned long long)n);
    uint64_t t0 = plat::monotonic_ns();
    for (int tries = 1; !g_sub_cv.wait_for(lk, std::chrono::seconds(2), [seq] { return g_sub_done >= seq; }); tries++) {
        if (plat::paused()) tries = 1;  // the replay waits too (pace_present)
        if (plat::paused() || (tries != 1 && tries != 30)) continue;
        log("nvn: a CPU wait %s after %d s on submit %llu (%llu done)", tries == 1 ? "goes on" : "gave up", tries * 2,
            (unsigned long long)seq, (unsigned long long)g_sub_done);
        if (tries == 30) break;
    }
    uint64_t dt = plat::monotonic_ns() - t0;
    w.blocked++, w.ns += dt, w.frame_ns += dt;
}

void log_wait_sites() {
    std::string line;
    for (WaitSite& w : g_wait_sites) {
        char b[128];
        std::snprintf(b, sizeof b, "; %s %llu calls, %llu blocked %.1f ms", w.name, (unsigned long long)w.calls.exchange(0),
                      (unsigned long long)w.blocked.exchange(0), double(w.ns.exchange(0)) / 1e6);
        line += b;
    }
    log("nvn: game waits on the replay over 600 presents%s", line.c_str());
}

uint64_t submits_called() {
    std::lock_guard lk(g_sub_lock);
    return g_sub_called;
}
}  // namespace

// MemoryPoolInvalidateMappedRange / Finalize (nvn_objects.cpp): the CPU reads or frees what submits made so far use.
void wait_submits_so_far(int site) { wait_submits(submits_called(), site); }

namespace {

// ---- syncs ------------------------------------------------------------------------------------------------------

struct Sync : Object {
    std::atomic<bool> signaled{false};
    std::atomic<uint64_t> serial{0};  // NX_ASYNC_GPU: the submit it waits for (0: none; always 0 otherwise)
    std::atomic<uint64_t> job{0};     // the replay-thread job that fences it (0: none)
    std::atomic<uint64_t> seq{0};     // the submits it follows (wait_submits); 0: none
};

void SyncInitialize(CPU& c) {  // NVNboolean (NVNsync*, NVNdevice*)
    make<Sync>(c.x[0]);
    c.x[0] = 1;
}

void SyncFinalize(CPU& c) { destroy(c.x[0]); }

void signal_sync(uint64_t guest) {
    if (auto* s = get<Sync>(guest)) s->serial = 0, s->job = 0, s->seq = 0, s->signaled = true;
}

// NVNsyncWaitResult (const NVNsync*, u64 timeout). Always 0 (already signaled), as before: a fenced submit is waited
// for whatever the timeout, 2 s at most (then the GPU hung and the process ends). Correct results before latency.
void SyncWait(CPU& c) {
    auto* s = get<Sync>(c.x[0]);
    if (s) wait_submits(s->seq.load(), kWaitSync);
    if (s) worker_wait(s->job);
    if (uint64_t serial = s ? s->serial.load() : 0) gpu_wait(serial);
    c.x[0] = 0;
}

// ---- queues -----------------------------------------------------------------------------------------------------

std::atomic<uint64_t> g_presents{0};
std::atomic<int> g_present_interval{1};

void QueueInitialize(CPU& c) { c.x[0] = 1; }  // NVNboolean (NVNqueue*, const NVNqueueBuilder*)
void QueueFinalize(CPU&) {}
void QueueSubmitCommands(CPU& c) {  // (NVNqueue*, int count, const NVNcommandHandle*)
    plat::perf_hint_thread();  // this thread replays: part of every frame (perf_hint.cpp)
    std::vector<std::shared_ptr<CmdList>> lists;
    static uint64_t submitted = 0, missing = 0;
    for (uint32_t k = 0; k < uint32_t(c.x[1]); k++) {
        submitted++;
        if (auto l = command_list(ld<uint64_t>(c.x[2] + 8 * k)))
            lists.push_back(std::move(l));
        else if (++missing <= 5)
            log("nvn: submitted handle %llx is unknown", (unsigned long long)ld<uint64_t>(c.x[2] + 8 * k));
    }
    static const bool trace_lists = std::getenv("NX_NVN_LISTS") != nullptr;
    if (trace_lists && g_presents > 900 && g_presents < 905)
        for (uint32_t k = 0; k < uint32_t(c.x[1]); k++) {
            auto l = command_list(ld<uint64_t>(c.x[2] + 8 * k));
            log("nvn list: submit %llx handle %llu (%zu cmds)", (unsigned long long)c.x[0],
                (unsigned long long)ld<uint64_t>(c.x[2] + 8 * k), l ? l->cmds.size() : 0);
        }
    if ((submitted & 1023) == 0) log("nvn: %llu handles submitted, %llu unknown", (unsigned long long)submitted, (unsigned long long)missing);
    // NX_DEFERRED_SNAPSHOT=1: read the Deferred arrays here; by default they are read when the submit is replayed.
    static const bool snap = std::getenv("NX_DEFERRED_SNAPSHOT") != nullptr;
    auto deferred = snap ? std::make_shared<const DeferredValues>(deferred_snapshot(lists)) : nullptr;
    std::vector<uint64_t> fences;
    for (const auto& l : lists) fences.insert(fences.end(), l->fences.begin(), l->fences.end());
    uint64_t seq;
    {
        std::lock_guard lk(g_sub_lock);
        seq = ++g_sub_called;
    }
    const uint64_t job = worker_run([lists = std::move(lists), deferred, fences] {
        gpu_submit(lists, deferred);
        for (uint64_t guest : fences)
            if (auto* s = get<Sync>(guest)) s->serial = gpu_serial();
        submit_done();
    });
    for (uint64_t guest : fences)
        if (auto* s = get<Sync>(guest)) s->signaled = true, s->seq = seq, s->job = job;
}
void QueueFlush(CPU&) {}
void QueueFinish(CPU&) {
    wait_submits(submits_called(), kWaitFinish);
    worker_finish();
    gpu_wait(gpu_serial());
}
// (NVNqueue*, NVNsync*, NVNsyncCondition, int flags): every condition taken as "all previous work complete".
void QueueFenceSync(CPU& c) {
    uint64_t guest = c.x[1];  // the fence goes after the work queued so far: its serial is taken on the replay thread
    if (auto* s = get<Sync>(guest)) {
        s->signaled = true;
        s->seq = submits_called();
        s->job = worker_run([guest] {
            if (auto* s = get<Sync>(guest)) s->serial = gpu_serial();
        });
    }
}
// (NVNcommandBuffer*, NVNsync*, NVNsyncCondition, int flags): fenced when its list is submitted, by the whole submit.
void CommandBufferFenceSync(CPU& c) { record_fence(c.x[0], c.x[1]); }
void QueueWaitSync(CPU& c) { c.x[0] = 1; }  // NVNboolean (NVNqueue*, const NVNsync*): one queue, in order

// ---- windows ----------------------------------------------------------------------------------------------------

void WindowInitialize(CPU& c) {  // NVNboolean (NVNwindow*, const NVNwindowBuilder*)
    uint64_t guest = c.x[0], builder = c.x[1];
    auto& w = make<Window>(guest);
    int n = int(driver(c, "nvnWindowBuilderGetNumTextures", {builder}));
    for (int k = 0; k < n; k++) {
        w.textures.push_back(driver(c, "nvnWindowBuilderGetTexture", {builder, uint64_t(k)}));
        if (auto* t = get<Texture>(w.textures.back())) t->window = true;  // before its image is made (HDR: RGBA16F)
    }
    w.active = int(driver(c, "nvnWindowBuilderGetNumActiveTextures", {builder}));
    if (w.active <= 0 || w.active > n) w.active = n;
    w.interval = int(driver(c, "nvnWindowBuilderGetPresentInterval", {builder}));
    g_present_interval.store(w.interval, std::memory_order_relaxed);
    log("nvn: window %llx: %d textures (%d active), present interval %d", (unsigned long long)guest, n, w.active, w.interval);
    c.x[0] = 1;
}

void WindowFinalize(CPU& c) { destroy(c.x[0]); }

// NVNwindowAcquireTextureResult (NVNwindow*, NVNsync* textureAvailableSync, int* textureIndex)
void WindowAcquireTexture(CPU& c) {
    auto* w = get<Window>(c.x[0]);
    int index = 0;
    if (w && w->active > 0) {
        index = w->next;
        w->next = (w->next + 1) % w->active;
    }
    if (c.x[2]) st<int32_t>(c.x[2], index);
    signal_sync(c.x[1]);
    c.x[0] = 0;
}

void WindowGetNumTextures(CPU& c) {
    auto* w = get<Window>(c.x[0]);
    c.x[0] = w ? w->textures.size() : 0;
}

void WindowGetNumActiveTextures(CPU& c) {
    auto* w = get<Window>(c.x[0]);
    c.x[0] = w ? uint64_t(w->active) : 0;
}

void WindowSetNumActiveTextures(CPU& c) {
    if (auto* w = get<Window>(c.x[0])) w->active = std::max(1, std::min(int(c.x[1]), int(w->textures.size())));
}

void WindowGetPresentInterval(CPU& c) {
    auto* w = get<Window>(c.x[0]);
    c.x[0] = w ? uint64_t(w->interval) : 1;
}

std::atomic<int> g_frame_cap{60};  // set_frame_cap: 30, 60, 90, 120, 144 or 240
std::atomic<int> g_cap_hold{0};    // hold_frame_cap: a lower cap for a moment the game needs at its own rate, 0: none
std::atomic<int> g_scene_cap_hold{0}; // a scene's own cap, independent of the temporary hold
int frame_cap_setting() {
    static const int forced = [] {
        const char* e = std::getenv("NX_FPS_CAP");
        if (!e) return 0;
        const int cap = std::atoi(e);
        return cap == 30 || cap == 60 || cap == 90 || cap == 120 || cap == 144 || cap == 240 ? cap : 60;
    }();
    // NX_FPS_CAP_UNTIL=<frame> (tests): 30 until that frame, then the setting, as a player switching back in the menu.
    static const uint64_t until = [] {
        const char* e = std::getenv("NX_FPS_CAP_UNTIL");
        return e ? uint64_t(std::strtoull(e, nullptr, 10)) : uint64_t(0);
    }();
    if (until && g_frame.load(std::memory_order_relaxed) < until) return 30;
    return forced ? forced : g_frame_cap.load(std::memory_order_relaxed);
}

void WindowSetPresentInterval(CPU& c) {
    if (auto* w = get<Window>(c.x[0])) {
        static int logged = 0;
        if (w->interval != int(c.x[1]) && logged++ < 50)
            log("nvn: window present interval %d -> %d (frame %llu)", w->interval, int(c.x[1]), (unsigned long long)g_frame.load());
        w->interval = int(c.x[1]);
        g_present_interval.store(w->interval, std::memory_order_relaxed);
    }
}

// (NVNqueue*, NVNwindow*, int textureIndex)
// Frame pacing: a present waits until the window's present interval in vsyncs (or host deadline for > 60 FPS caps)
// before vkQueuePresentKHR so submission/replay jitter is absorbed prior to display and intervals stay even.
uint64_t pace_present(int interval) {
    static const bool off = std::getenv("NX_NO_FRAME_LIMIT") != nullptr;
    static const int env_fps = [] {
        const char* value = std::getenv("NX_FPS_LIMIT");
        if (!value || !*value) return 0;
        const int fps = std::atoi(value);
        return fps == 90 || fps == 120 || fps == 144 || fps == 240 ? fps : 0;
    }();
    static uint64_t custom_next = 0;
    static int prev_fps = 0;
    while (plat::paused()) {
        plat::sleep_ns(20'000'000);
        custom_next = 0;
    }
    if (off || interval <= 0 || plat::fast_forward()) {
        custom_next = 0;
        return 0;
    }
    int custom_fps = env_fps ? env_fps : frame_cap();
    for (int hold : {g_cap_hold.load(std::memory_order_relaxed), g_scene_cap_hold.load(std::memory_order_relaxed)})
        if (hold && hold < custom_fps) custom_fps = hold;
    if (interval > 1) custom_fps = std::min(custom_fps, std::max(1, 60 / interval));
    if (custom_fps > 0) {
        const uint64_t period = 1'000'000'000ull / uint64_t(custom_fps);
        const uint64_t now = plat::monotonic_ns();
        if (!custom_next || prev_fps != custom_fps) {
            prev_fps = custom_fps;
            custom_next = now;
            return 0;
        }
        custom_next += period;
        if (now >= custom_next) {
            // Never sleep on an already-late frame (including FIFO vblank waits); clamp drift so the next frame
            // stays phase-locked instead of compounding with swapchain FIFO waits.
            if (now - custom_next > period / 4) custom_next = now;
            return 0;
        }
        const uint64_t wait_ns = custom_next - now;
        // High-res waitable timer wakes within ~0.5 ms (wider spin at >=120 FPS on Windows to absorb scheduler jitter).
#ifdef _WIN32
        const uint64_t kSpinMarginNs = custom_fps >= 120 ? 2'500'000ull : 500'000ull;
#else
        constexpr uint64_t kSpinMarginNs = 500'000ull;
#endif
        if (wait_ns > kSpinMarginNs) plat::sleep_ns(int64_t(wait_ns - kSpinMarginNs));
        while (plat::monotonic_ns() < custom_next) plat::yield();
        const uint64_t done = plat::monotonic_ns();
        return done > now ? done - now : 0;
    }
    custom_next = 0;
    return 0;
}

void QueuePresentTexture(CPU& c) {
    // The frame's work, from the end of the last present's pacing to now (perf_hint.cpp: ADPF on Android).
    static uint64_t work_from = 0;
    uint64_t t_in = plat::monotonic_ns();
    plat::perf_hint_thread();
    if (work_from) plat::perf_hint_frame(int64_t(t_in - work_from));
    if (auto* w = get<Window>(c.x[1])) {
        plat::overlay_game_interval(w->interval);
        g_present_interval.store(w->interval, std::memory_order_relaxed);
        // At most two presents queued: the game runs at most two frames ahead of the replay.
        static uint64_t queued[2] = {};
        static int next_slot = 0;
        const uint64_t t_wait = plat::monotonic_ns();
        worker_wait(queued[next_slot]);
        const uint64_t replay_wait_ns = plat::monotonic_ns() - t_wait;
        bool submitted_present = false;
        if (int(c.x[2]) >= 0 && size_t(c.x[2]) < w->textures.size()) {
            uint64_t texture = w->textures[size_t(c.x[2])];
            std::array<int32_t, 4> crop{w->crop[0], w->crop[1], w->crop[2], w->crop[3]};
            queued[next_slot] = worker_run([texture, crop] { gpu_present(texture, crop.data()); });
            next_slot ^= 1;
            submitted_present = true;
        }
        const uint64_t t_pace = plat::monotonic_ns();
        const uint64_t paced_ns = submitted_present ? 0 : pace_present_now();
        ft::guest_present(replay_wait_ns, paced_ns ? paced_ns : plat::monotonic_ns() - t_pace, w->interval);  // frametrace.h
    }
    work_from = plat::monotonic_ns();
    uint64_t n = ++g_presents;
    if (n == 1 || (n & (n - 1)) == 0) log("nvn: present #%llu (texture %d)", (unsigned long long)n, int(c.x[2]));
    game::frame_presented(plat::monotonic_ns(), [&] {
        if (auto* w = get<Window>(c.x[1])) return w->interval;
        return 1;
    }());
    g_frame++;
    play::frame();  // probe, anchors, scanner steps (play.cpp)
}

// (NVNwindow*, int x, int y, int width, int height): the part of the window textures shown. In handheld mode
// (NX_HANDHELD) the game renders 1280x720 into its 1920x1080 window textures and crops to it.
void WindowSetCrop(CPU& c) {
    if (auto* w = get<Window>(c.x[0])) {
        int32_t v[4] = {int32_t(c.x[1]), int32_t(c.x[2]), int32_t(c.x[3]), int32_t(c.x[4])};
        if (std::memcmp(v, w->crop, sizeof v) != 0) {
            static int logged = 0;
            if (logged++ < 20) log("nvn: window crop %d,%d %dx%d", v[0], v[1], v[2], v[3]);
            std::memcpy(w->crop, v, sizeof v);
        }
    }
}

}  // namespace

NX_HLE("nvnWindowSetCrop", WindowSetCrop);
NX_HLE("nvnSyncInitialize", SyncInitialize);
NX_HLE("nvnSyncFinalize", SyncFinalize);
NX_HLE("nvnSyncWait", SyncWait);
NX_HLE("nvnQueueInitialize", QueueInitialize);
NX_HLE("nvnQueueFinalize", QueueFinalize);
NX_HLE("nvnQueueSubmitCommands", QueueSubmitCommands);
NX_HLE("nvnQueueFlush", QueueFlush);
NX_HLE("nvnQueueFinish", QueueFinish);
NX_HLE("nvnQueueFenceSync", QueueFenceSync);
NX_HLE("nvnCommandBufferFenceSync", CommandBufferFenceSync);
NX_HLE("nvnQueueWaitSync", QueueWaitSync);
NX_HLE("nvnQueuePresentTexture", QueuePresentTexture);
NX_HLE("nvnWindowInitialize", WindowInitialize);
NX_HLE("nvnWindowFinalize", WindowFinalize);
NX_HLE("nvnWindowAcquireTexture", WindowAcquireTexture);
NX_HLE("nvnWindowGetNumTextures", WindowGetNumTextures);
NX_HLE("nvnWindowGetNumActiveTextures", WindowGetNumActiveTextures);
NX_HLE("nvnWindowSetNumActiveTextures", WindowSetNumActiveTextures);
NX_HLE("nvnWindowGetPresentInterval", WindowGetPresentInterval);
NX_HLE("nvnWindowSetPresentInterval", WindowSetPresentInterval);

int frame_cap() {
    int cap = frame_cap_setting();
    for (int hold : {g_cap_hold.load(std::memory_order_relaxed), g_scene_cap_hold.load(std::memory_order_relaxed)})
        if (hold && hold < cap) cap = hold;
    return cap;
}

uint64_t pace_present_now() { return pace_present(g_present_interval.load(std::memory_order_relaxed)); }

// A game asks for its own rate for a moment (hold_frame_cap): the cap drops to fps until released
// (0), the setting is untouched. held_frame_cap() is the hold in force (0: none).
void hold_frame_cap(int fps) {
    g_cap_hold.store(fps, std::memory_order_relaxed);
}
void hold_scene_frame_cap(int fps) {
    g_scene_cap_hold.store(fps, std::memory_order_relaxed);
}
int held_frame_cap() {
    const int setting = frame_cap_setting(), cap = frame_cap();
    return cap < setting ? cap : 0;
}

void set_frame_cap(int fps) {
    const int cap = fps == 30 || fps == 60 || fps == 90 || fps == 120 || fps == 144 || fps == 240 ? fps : 60;
    g_frame_cap.store(cap, std::memory_order_relaxed);
}

}  // namespace nx::nvn
