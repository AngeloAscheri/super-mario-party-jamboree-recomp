// nn::ro: the NROs the game loads while it runs (one per board, minigame and menu). Each was recompiled ahead of time for
// an address of its own (tools/recompile.py); loading one maps its data there, links it and runs its constructors.
// The registration of the .nrr (the list of hashes the console checks) has nothing to do here.
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <nx/module.h>
#include <nx/runtime.h>

#include "nvn/nvn_ultrawide.h"

namespace nx {

namespace {

constexpr uint32_t ro_result(uint32_t description) { return (description << 9) | 22u; }
constexpr uint32_t kRoNotLoaded = ro_result(2);
constexpr uint32_t kRoAlreadyLoaded = ro_result(3);
constexpr uint32_t kRoInvalidNro = ro_result(52);

std::mutex g_lock;
std::unordered_map<uint64_t, const ModuleInfo*> g_loaded;  // guest nn::ro::Module* -> what it holds

void ro_ok(CPU& c) { c.x[0] = 0; }

// The guest gives nn::ro this much memory for the module's bss. Ours has its own, so it is only kept page sized.
void GetBufferSize(CPU& c) {  // (size_t* out, const void* nro)
    const uint64_t nro = c.x[1];
    st<uint64_t>(c.x[0], (uint64_t(ld<uint32_t>(nro + 0x38)) + 0xFFF) & ~0xFFFull);
    c.x[0] = 0;
}

void LoadModule(CPU& c) {  // (Module* out, const void* nro, void* buffer, size_t size, int flag, bool)
    const uint64_t module = c.x[0], nro = c.x[1];
    {
        std::lock_guard lk(g_lock);
        for (auto& [m, info] : g_loaded)
            if (std::memcmp(info->build_id, reinterpret_cast<const void*>(nro + 0x40), 32) == 0) {
                log("nn::ro::LoadModule: %s is already loaded", info->name);
                c.x[0] = kRoAlreadyLoaded;
                return;
            }
    }
    const ModuleInfo* info = map_nro(nro);
    if (!info) {
        log("nn::ro::LoadModule: no recompiled module for the NRO at %llx", (unsigned long long)nro);
        c.x[0] = kRoInvalidNro;
        return;
    }
    {
        std::lock_guard lk(g_lock);
        g_loaded[module] = info;
    }
    nvn::uw_module(info->name, true);
    init_module(c, *info);
    c.x[0] = 0;
}

void UnloadModule(CPU& c) {  // (Module*)
    const ModuleInfo* info = nullptr;
    {
        std::lock_guard lk(g_lock);
        auto it = g_loaded.find(c.x[0]);
        if (it != g_loaded.end()) {
            info = it->second;
            g_loaded.erase(it);
        }
    }
    if (!info) {
        c.x[0] = kRoNotLoaded;
        return;
    }
    if (info->fini_func) call_preserving(c, info->base + info->fini_func);  // runs the module's destructors
    unmap_nro(*info);
    nvn::uw_module(info->name, false);
    log("%s unloaded", info->name);
    c.x[0] = 0;
}

}  // namespace

NX_HLE("_ZN2nn2ro10InitializeEv", ro_ok);
NX_HLE("_ZN2nn2ro8FinalizeEv", ro_ok);
NX_HLE("_ZN2nn2ro18RegisterModuleInfoEPNS0_16RegistrationInfoEPKv", ro_ok);
NX_HLE("_ZN2nn2ro20UnregisterModuleInfoEPNS0_16RegistrationInfoE", ro_ok);
NX_HLE("_ZN2nn2ro12ProtectRelroEPKvS2_S2_S2_S2_", ro_ok);
NX_HLE("_ZN2nn2ro13GetBufferSizeEPmPKv", GetBufferSize);
NX_HLE("_ZN2nn2ro10LoadModuleEPNS0_6ModuleEPKvPvmib", LoadModule);
NX_HLE("_ZN2nn2ro12UnloadModuleEPNS0_6ModuleE", UnloadModule);

}  // namespace nx
