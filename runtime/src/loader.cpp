// Module loader and dynamic linker (what rtld does on Horizon), indirect-call dispatch and HLE thunks.
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <nx/game.h>
#include <nx/gamelib.h>
#include <nx/runtime.h>

#include "platform.h"
#include "frametrace.h"

namespace nx {

bool g_trace = false;
std::atomic<uint64_t> g_frame{0};

namespace {

std::mutex g_log_lock;
FILE* g_log_file = nullptr;

// Fixed storage: other threads look addresses up while an NRO is added. An NRO that was unloaded keeps its entry.
LoadedModule g_modules[kModuleSlots];
std::atomic<size_t> g_module_count{0};
std::mutex g_link_lock;  // map_nro against itself
std::unordered_map<std::string, uint64_t> g_exports;

struct Thunk {
    std::string name;
    HleFn fn;
};
std::vector<Thunk> g_thunks;
std::unordered_map<std::string, uint64_t> g_thunk_by_name;

std::unordered_map<std::string, HleFn>& registry() {
    static std::unordered_map<std::string, HleFn> r;
    return r;
}

thread_local const char* t_missing_name = nullptr;

}  // namespace

// ---- logging --------------------------------------------------------------------------------------------------

static void write_log_line(const char* buf) {
    std::lock_guard lk(g_log_lock);
    if (!g_log_file) {
        const char* path = std::getenv("NX_LOG");
#if defined(__ANDROID__)
        std::string def = plat::data_root() + "/nx.log";  // next to the data, readable from the phone
#elif defined(_WIN32)
        std::string def = plat::data_root() + "/nx.log";  // direct Explorer launch uses the same log location as the old batch launcher
#else
        // A developer's private/<game> keeps it at private/nx.log, where the test tools read it; a release's data
        // folder ($XDG_DATA_HOME/smp-recomp, a portable data/) keeps it inside, with everything else of the player's.
        const std::string root = plat::data_root();
        std::string def = root == game::kInfo.pc_data_root ? root + "/../nx.log" : root + "/nx.log";
#endif
        std::string file = path ? path : def;
        // Keep the previous session's log (a problem report should survive reopening the game).
        std::remove((file + ".prev").c_str());
        std::rename(file.c_str(), (file + ".prev").c_str());
        g_log_file = plat::fopen_utf8(file, "w");
    }
    plat::log_line(buf);
    if (g_log_file) {
        std::fprintf(g_log_file, "%s\n", buf);
        std::fflush(g_log_file);
    }
}

namespace {
#ifdef _WIN32
// Console writes and flushing nx.log can take several milliseconds on Windows. Keep
// their ordering, but do the I/O away from the replay and game threads.
struct LogWriter {
    std::mutex lock;
    std::condition_variable ready, idle;
    std::deque<std::string> lines;
    bool busy = false;
    LogWriter() {
        std::thread([this] {
            plat::set_thread_low_priority();
            for (;;) {
                std::string line;
                {
                    std::unique_lock lk(lock);
                    ready.wait(lk, [&] { return !lines.empty(); });
                    line = std::move(lines.front());
                    lines.pop_front();
                    busy = true;
                }
                write_log_line(line.c_str());
                {
                    std::lock_guard lk(lock);
                    busy = false;
                    if (lines.empty()) idle.notify_all();
                }
            }
        }).detach();
    }
};
std::atomic<LogWriter*> g_log_writer{nullptr};
LogWriter& log_writer() {
    static auto* writer = [] {
        auto* result = new LogWriter;  // lives until process exit, like the replay worker
        std::atexit(flush_log);
        return result;
    }();
    g_log_writer.store(writer, std::memory_order_release);
    return *writer;
}
#endif
}  // namespace

void flush_log() {
#ifdef _WIN32
    if (auto* writer = g_log_writer.load(std::memory_order_acquire)) {
        std::unique_lock lk(writer->lock);
        writer->idle.wait(lk, [&] { return writer->lines.empty() && !writer->busy; });
    }
#endif
}

void log(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#ifdef _WIN32
    static const bool synchronous = std::getenv("NX_SYNC_LOG") != nullptr;
    if (!synchronous) {
        auto& writer = log_writer();
        {
            std::lock_guard lk(writer.lock);
            writer.lines.emplace_back(buf);
            ft::add(ft::kLogLines);
        }
        writer.ready.notify_one();
        return;
    }
#endif
    ft::add(ft::kLogLines);
    write_log_line(buf);
}

void fatal(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    log("FATAL: %s", buf);
    plat::show_fatal_error(buf);
    plat::exit_process(1);
}

// ---- HLE registry ---------------------------------------------------------------------------------------------

HleRegistrar::HleRegistrar(const char* name, HleFn fn) { registry()[name] = fn; }

static std::unordered_map<std::string, HookFn>& hook_registry() {
    static std::unordered_map<std::string, HookFn> r;
    return r;
}

HookRegistrar::HookRegistrar(const char* name, HookFn fn) { hook_registry()[name] = fn; }

HookFn find_hook(const char* name) {
    static const bool off = std::getenv("NX_NO_HOOKS") != nullptr;  // bisecting: the game's functions as they are
    if (off) return nullptr;
    auto it = hook_registry().find(name);
    return it == hook_registry().end() ? nullptr : it->second;
}

HleFn hle_lookup(const char* name) {
    auto it = registry().find(name);
    return it == registry().end() ? nullptr : it->second;
}

static void missing_stub(CPU& c) {
    // Name comes from the thunk that dispatched here.
    log("missing import called: %s (lr %s) -> 0", t_missing_name, describe(c.x[30]).c_str());
    c.x[0] = 0;
}

uint64_t hle_address_or(const char* name, HleFn fallback) {
    static std::mutex lock;  // NVN hands out procs by name at run time, from any thread
    std::lock_guard lk(lock);
    // Other threads index g_thunks while we add to it: never reallocate (one entry per 16 bytes of the region).
    if (g_thunks.capacity() < kThunkSize / 16) g_thunks.reserve(kThunkSize / 16);
    auto it = g_thunk_by_name.find(name);
    if (it != g_thunk_by_name.end()) return it->second;
    if (g_thunks.size() == kThunkSize / 16) fatal("out of HLE thunks");
    HleFn fn = hle_lookup(name);
    uint64_t addr = kThunkBase + g_thunks.size() * 16;
    g_thunks.push_back({name, fn ? fn : fallback});
    g_thunk_by_name[name] = addr;
    return addr;
}

uint64_t hle_address(const char* name) { return hle_address_or(name, missing_stub); }

const char* hle_current_name() { return t_missing_name; }

// ---- dispatch -------------------------------------------------------------------------------------------------

const LoadedModule* module_at(uint64_t addr) {
    const size_t n = g_module_count.load(std::memory_order_acquire);
    for (size_t k = 0; k < n; k++)
        if (addr - g_modules[k].base < g_modules[k].size) return &g_modules[k];
    return nullptr;
}

std::string describe(uint64_t addr) {
    char buf[512];
    if (addr - kThunkBase < kThunkSize) {
        size_t i = (addr - kThunkBase) / 16;
        snprintf(buf, sizeof buf, "hle:%s", i < g_thunks.size() ? g_thunks[i].name.c_str() : "?");
        return buf;
    }
    const LoadedModule* m = module_at(addr);
    if (!m) {
        snprintf(buf, sizeof buf, "%llx", (unsigned long long)addr);
        return buf;
    }
    uint64_t off = addr - m->base;
    // Nearest preceding function symbol.
    const Symbol* best = nullptr;
    for (size_t k = 0; k < m->info->symbol_count; k++) {
        const Symbol& s = m->info->symbols[k];
        if (s.imported || s.type != 2 || s.value > off) continue;
        if (!best || s.value > best->value) best = &s;
    }
    if (best && off - best->value < 0x10000)
        snprintf(buf, sizeof buf, "%s+%llx (%s+%llx)", m->info->name, (unsigned long long)off, best->name,
                 (unsigned long long)(off - best->value));
    else
        snprintf(buf, sizeof buf, "%s+%llx", m->info->name, (unsigned long long)off);
    return buf;
}

void backtrace(CPU& c);

// Indirect calls (every blr of the game) look the target up here: the module of each 16 MiB slot of the region.
std::atomic<const LoadedModule*> g_slots[kModuleSlots];

void call(CPU& c, uint64_t t) {
    const uint64_t slot = (t - kModuleBase) / kModuleSlot;
    if (slot < kModuleSlots) [[likely]] {
        const LoadedModule* m = g_slots[slot].load(std::memory_order_acquire);
        if (m && t - m->base < m->info->text_size) [[likely]] {
            Fn fn = m->table[(t - m->base) >> 2];
            if (!fn) [[unlikely]] {
                for (int k = 0; k < 31; k += 4)
                    log("  x%-2d %016llx %016llx %016llx %016llx", k, (unsigned long long)c.x[k],
                        (unsigned long long)c.x[k + 1], (unsigned long long)c.x[k + 2],
                        (unsigned long long)(k + 3 < 31 ? c.x[k + 3] : c.x[31]));
                backtrace(c);
                fatal("call into the middle of a function: %s (lr %s)", describe(t).c_str(), describe(c.x[30]).c_str());
            }
            fn(c);
            return;
        }
    }
    uint64_t off = t - kThunkBase;
    if (off < kThunkSize && off / 16 < g_thunks.size()) {
        const Thunk& th = g_thunks[off / 16];
        if (g_trace) log("hle %s", th.name.c_str());
        const char* prev = t_missing_name;
        t_missing_name = th.name.c_str();
        th.fn(c);
        t_missing_name = prev;
        return;
    }
    for (uint64_t fp = c.x[29], k = 0; k < 16 && fp && (fp & 7) == 0 && fp >= kModuleBase; ++k) {
        const uint64_t lr = ld<uint64_t>(fp + 8);
        if (!lr) break;
        log("  #%llu  %s  (fp %llx)", (unsigned long long)k, describe(lr).c_str(), (unsigned long long)fp);
        const uint64_t next = ld<uint64_t>(fp);
        if (next <= fp) break;
        fp = next;
    }
    fatal("call to %llx (%s), lr %s", (unsigned long long)t, describe(t).c_str(), describe(c.x[30]).c_str());
}

void trace_sp(CPU& c, uint64_t pc) {
    log("sp %llx x19 %llx at %s", (unsigned long long)c.x[31], (unsigned long long)c.x[19], describe(pc).c_str());
}

[[noreturn]] void unimpl(CPU& c, uint64_t pc, const char* what) {
    for (int k = 0; k < 31; k += 4)
        log("  x%-2d %016llx %016llx %016llx %016llx", k, (unsigned long long)c.x[k], (unsigned long long)c.x[k + 1],
            (unsigned long long)c.x[k + 2], (unsigned long long)(k + 3 < 32 ? c.x[k + 3] : 0));
    backtrace(c);
    fatal("unimplemented instruction at %s: %s (lr %s)", describe(pc).c_str(), what, describe(c.x[30]).c_str());
}

// ---- loading and linking --------------------------------------------------------------------------------------

uint64_t find_symbol(const char* name) {
    auto it = g_exports.find(name);
    return it == g_exports.end() ? 0 : it->second;
}

static uint64_t mapped_size(const ModuleInfo& m) { return ((m.bss + m.bss_size) + 0xFFF) & ~0xFFFull; }

static const LoadedModule& add_module(const ModuleInfo& m) {
    const size_t n = g_module_count.load(std::memory_order_relaxed);
    if (n == kModuleSlots) fatal("too many modules");
    LoadedModule& lm = g_modules[n];
    lm = {&m, m.base, mapped_size(m), new Fn[m.text_size / 4]()};
    for (size_t k = 0; k < m.func_count; k++) {
        if (m.funcs[k].offset >= m.text_size)
            fatal("%s: function at %llx, outside its code", m.name, (unsigned long long)m.funcs[k].offset);
        lm.table[m.funcs[k].offset / 4] = m.funcs[k].fn;
    }
    g_module_count.store(n + 1, std::memory_order_release);
    const uint64_t first = (m.base - kModuleBase) / kModuleSlot;
    const uint64_t last = (m.base + lm.size - 1 - kModuleBase) / kModuleSlot;
    if (last >= kModuleSlots) fatal("module %s is outside the modules' region", m.name);
    for (uint64_t s = first; s <= last; s++) {
        if (g_slots[s].load(std::memory_order_relaxed)) fatal("module %s overlaps another one", m.name);
        g_slots[s].store(&lm, std::memory_order_release);
    }
    return lm;
}

struct LinkStats {
    size_t hle = 0, linked = 0, own = 0, missing = 0;
};

// Relocates a mapped module. Symbols are looked up as rtld does: HLE first (ours), then what the program's fixed modules
// export, then the module itself.
static LinkStats link_module(const LoadedModule& lm) {
    LinkStats st;
    const ModuleInfo* mi = lm.info;
    for (size_t k = 0; k < mi->reloc_count; k++) {
        const Reloc& r = mi->relocs[k];
        uint64_t* slot = reinterpret_cast<uint64_t*>(lm.base + r.offset);
        if (r.type == R_AARCH64_RELATIVE) {
            *slot = lm.base + uint64_t(r.addend);
            continue;
        }
        if (r.type != R_AARCH64_GLOB_DAT && r.type != R_AARCH64_JUMP_SLOT && r.type != R_AARCH64_ABS64) {
            log("%s: relocation type %u at %llx not handled", mi->name, r.type, (unsigned long long)r.offset);
            continue;
        }
        const Symbol& s = mi->symbols[r.sym];
        uint64_t target = 0;
        if ((s.type == 2 || s.imported) && hle_lookup(s.name)) {
            target = hle_address(s.name);
            st.hle++;
        }
        if (!target && (target = find_symbol(s.name))) st.linked++;
        if (!target && !s.imported) {
            target = lm.base + s.value;
            st.own++;
        }
        if (!target) {
            // Unresolved: a weak symbol nobody defines is null, as on the console (the caller tests it: main's
            // glslc*). Others get a logging stub.
            if (s.bind != 2 && s.name[0]) target = hle_address(s.name);
            st.missing++;
        }
        *slot = target + uint64_t(r.addend);
    }
    return st;
}

// What svcQueryMemory answers for a module. The segments follow each other with no gap, as whole pages do on the
// console: nn::ro walks from one to the next to find a module's bounds (the C++ unwinder asks it for each frame).
static void set_module_memory(const ModuleInfo& m, uint64_t size) {
    vm_set(m.base + m.text, m.ro - m.text, kMemCode, 5);
    vm_set(m.base + m.ro, m.data - m.ro, kMemCode, 1);
    vm_set(m.base + m.data, size - m.data, kMemCodeData, 3);
}

void load_modules(const ModuleInfo* const* mods, size_t count, const std::string& data_dir) {
    // Map every module first so symbols of all of them are known before relocating.
    for (size_t i = 0; i < count; i++) {
        const ModuleInfo* mi = mods[i];
        const uint64_t image = mi->data + mi->data_size, size = mapped_size(*mi);
        if (!commit(mi->base, size)) fatal("cannot commit module %s", mi->name);
        std::string path = data_dir + "/" + mi->name + ".bin";
        std::ifstream f(path, std::ios::binary);
        if (!f) fatal("missing %s (run tools/nso2bin.py)", path.c_str());
        f.read(reinterpret_cast<char*>(mi->base), std::streamsize(image));
        if (uint64_t(f.gcount()) != image) fatal("%s: expected %llx bytes", path.c_str(), (unsigned long long)image);
        set_module_memory(*mi, size);
        add_module(*mi);
        for (size_t k = 0; k < mi->symbol_count; k++) {
            const Symbol& s = mi->symbols[k];
            if (s.imported || !s.name[0] || s.bind == 0) continue;  // skip locals
            g_exports.try_emplace(s.name, mi->base + s.value);      // the first module to define it wins
        }
        log("loaded %s at %llx (%llu functions, %llu relocs)", mi->name, (unsigned long long)mi->base,
            (unsigned long long)mi->func_count, (unsigned long long)mi->reloc_count);
    }
    LinkStats all;
    for (size_t k = 0; k < count; k++) {
        const LinkStats st = link_module(g_modules[k]);
        all.hle += st.hle, all.linked += st.linked, all.own += st.own, all.missing += st.missing;
    }
    log("linked: %zu to HLE, %zu across modules, %zu unresolved", all.hle, all.linked, all.missing);
}

const ModuleInfo* map_nro(uint64_t nro) {
    constexpr uint64_t kMagic = 0x10, kSize = 0x18, kBuildId = 0x40;
    if (ld<uint32_t>(nro + kMagic) != 0x304F524E) return nullptr;  // "NRO0"
    const GameLib& lib = game_lib();
    const ModuleInfo* mi = nullptr;
    for (size_t k = 0; k < lib.module_count && !mi; k++)
        if (std::memcmp(lib.modules[k]->build_id, reinterpret_cast<const void*>(nro + kBuildId), 32) == 0)
            mi = lib.modules[k];
    if (!mi || ld<uint32_t>(nro + kSize) != mi->data + mi->data_size) return nullptr;

    std::lock_guard lk(g_link_lock);
    const LoadedModule* lm = nullptr;
    for (size_t k = 0; k < g_module_count.load(std::memory_order_relaxed); k++)
        if (g_modules[k].info == mi) lm = &g_modules[k];
    const uint64_t image = mi->data + mi->data_size, size = mapped_size(*mi);
    if (!commit(mi->base, size)) fatal("cannot commit module %s", mi->name);
    std::memcpy(reinterpret_cast<void*>(mi->base), reinterpret_cast<const void*>(nro), image);
    std::memset(reinterpret_cast<void*>(mi->base + image), 0, size - image);
    set_module_memory(*mi, size);
    if (!lm) lm = &add_module(*mi);
    const LinkStats st = link_module(*lm);
    log("%s mapped at %llx: %zu to HLE, %zu to the program, %zu its own, %zu unresolved", mi->name,
        (unsigned long long)mi->base, st.hle, st.linked, st.own, st.missing);
    return mi;
}

void unmap_nro(const ModuleInfo& m) {
    // The memory stays committed: its address is this module's alone, and map_nro writes all of it again.
    vm_set(m.base, mapped_size(m), kMemInaccessible, 0);
}

}  // namespace nx
