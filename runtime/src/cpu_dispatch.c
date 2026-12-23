// Baseline bootstrap. Never link the game runtime or SDL here: their constructors
// can run before main, even when the user only wants the settings window.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#else
#include <unistd.h>
#include <dlfcn.h>
#endif
#ifdef _MSC_VER
#include <intrin.h>
static void query(int leaf, unsigned *r) { __cpuidex((int*)r, leaf, 0); }
#else
#include <cpuid.h>
static void query(unsigned leaf, unsigned *r) { __cpuid_count(leaf, 0, r[0], r[1], r[2], r[3]); }
#endif

static int cpu_tier(void) {
    unsigned r[4];
    query(0, r);
    unsigned max = r[0];
    query(0x80000000u, r);
    if (!max || r[0] < 0x80000001u) return 0;
    query(0x80000001u, r);
    unsigned ext = r[2];
    query(1, r);
    unsigned c = r[2];
    // LAHF, SSE3, SSSE3, CX16, SSE4.1/2, POPCNT.
    unsigned v2 = 1u | (1u<<9) | (1u<<13) | (1u<<19) | (1u<<20) | (1u<<23);
    if (!(ext & 1) || (c & v2) != v2) return 0;
    // LZCNT, FMA, MOVBE, OSXSAVE, AVX, F16C, BMI1/2 and AVX2.
    unsigned avx = (1u<<12) | (1u<<22) | (1u<<27) | (1u<<28) | (1u<<29);
    if (max < 7 || !(ext & (1u<<5)) || (c & avx) != avx) return 2;
    query(7, r);
    if ((r[1] & 0x128u) != 0x128u) return 2;
#ifdef _MSC_VER
    unsigned xcr = (unsigned)_xgetbv(0);
#else
    unsigned xcr, hi;
    __asm__ volatile("xgetbv" : "=a"(xcr), "=d"(hi) : "c"(0));
#endif
    return (xcr & 6) == 6 ? 3 : 2;
}

#ifdef NX_PROBE_CPU
int main(void) { return cpu_tier(); }
#else
static int error_message(const char *msg) {
#ifdef _WIN32
    MessageBoxA(NULL, msg, NX_GAME_NAME " - Startup", MB_OK | MB_ICONERROR);
#else
    fprintf(stderr, "%s\n", msg);
#endif
    return 1;
}

int main(int argc, char **argv) {
    int tier = cpu_tier();
    const char *compat = getenv("NX_FORCE_V2");
    if (tier == 3 && compat && !strcmp(compat, "1")) tier = 2;
    // Used by the bundled Python setup, including headless RecompLauncher.
    if (argc == 2 && !strcmp(argv[1], "--nx-cpu-tier")) return 100 + tier;
    if (!tier) return error_message("This CPU lacks required x86-64-v2 features (including SSE4.2 and POPCNT).");
    typedef int (*Entry)(void);
#ifdef _WIN32
    wchar_t path[32768];
    DWORD n = GetModuleFileNameW(NULL, path, 32768);
    if (!n || n >= 32768 || !wcsrchr(path, L'\\')) return error_message("Cannot locate executable.");
    wchar_t *base = wcsrchr(path, L'\\') + 1;
    const wchar_t *name = tier == 3 ? NX_V3_FILE : NX_V2_FILE;
    if (base - path + wcslen(name) >= 32768) return error_message("Installation path too long.");
    wcscpy(base, name);
    HMODULE mod = LoadLibraryW(path);
    Entry entry = mod ? (Entry)GetProcAddress(mod, "nx_runtime_main") : NULL;
    if (!entry) {
        char msg[256];
        snprintf(msg, sizeof msg, "Cannot load the x86-64-v%d runtime (Windows error %lu). Extract the complete release, including its DLLs.", tier, (unsigned long)GetLastError());
        return error_message(msg);
    }
#else
    char path[4096];
    ssize_t n = readlink("/proc/self/exe", path, sizeof path);
    if (n <= 0 || n >= sizeof path) return error_message("Cannot locate executable.");
    path[n] = 0;
    char *base = strrchr(path, '/') + 1;
    const char *name = tier == 3 ? NX_V3_FILE : NX_V2_FILE;
    if (base - path + strlen(name) >= sizeof path) return error_message("Installation path too long.");
    strcpy(base, name);
    void *mod = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    Entry entry = mod ? (Entry)dlsym(mod, "nx_runtime_main") : NULL;
    if (!entry) return error_message(dlerror());
#endif
    if (argc == 2 && !strcmp(argv[1], "--nx-runtime-check")) return 110 + tier;
    return entry();
}
#endif
