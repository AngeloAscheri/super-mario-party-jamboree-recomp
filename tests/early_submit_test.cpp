#ifdef NDEBUG
#undef NDEBUG
#endif
#include "nvn/early_submit.h"
#include "overlay/settings.h"
#include <cassert>
#include <filesystem>
#include <fstream>
#include <random>
#include <cstdio>

int main() {
    using nx::nvn::EarlySubmitPolicy;
    using namespace nx::overlay;
    auto path = std::filesystem::temp_directory_path() / ("early-" + std::to_string(std::random_device{}()) + ".ini");
    for (int mode : {0, 1, 2, -1, 99}) {
        Settings s, t;
        s.early_submit = mode;
        save_settings(path.string(), s);
        assert(load_settings(path.string(), t));
        assert(t.early_submit == (mode >= 0 && mode <= 2 ? mode : 0));
    }
    std::ofstream(path) << "frame_cap=144\n";
    Settings legacy;
    assert(load_settings(path.string(), legacy) && !legacy.early_submit);
    std::filesystem::remove(path);

    for (int test = 0; test < 8; ++test) {
        EarlySubmitPolicy p;
        p.preferred = test == 1;
        int decisions = 0;
        for (int i = 0; i < 500; ++i) {
            double ms = p.active() ? 5.5 : 6.3;
            if (test == 1) ms = p.active() ? 7 : 6;
            if (test == 2) ms = p.active() ? 19.75 : 19.74;
            if (test == 3 && p.active() && i % 20 == 0) ms = 14;
            if (test == 4) ms = 16.67;
            if (test == 5 && p.phase == 2) ms = 8;
            decisions += p.update(uint64_t(i) * 6000000, ms, 1, test == 6 && p.active() ? 600 : 400,
                                  test == 4 ? 60 : 240, test != 7 || !p.active());
        }
        assert(p.preferred == (test == 0));
        assert(decisions == (test < 4 ? 1 : 0));
        assert(!p.phase);
    }
    puts("settings and policy tests passed");
}
