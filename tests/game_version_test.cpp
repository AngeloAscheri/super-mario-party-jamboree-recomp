// Standalone tests for ExeFS, RomFS, pair compatibility, and compiled output directory checks.
#include "launcher/game_version.h"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::vector<uint8_t> hex_bytes(const char* hex) {
    std::vector<uint8_t> out;
    const size_t n = std::strlen(hex);
    assert(n % 2 == 0);
    for (size_t i = 0; i < n; i += 2) {
        unsigned b = 0;
        for (int k = 0; k < 2; ++k) {
            char c = hex[i + k];
            b <<= 4;
            if (c >= '0' && c <= '9') b |= unsigned(c - '0');
            else if (c >= 'A' && c <= 'F') b |= unsigned(c - 'A' + 10);
            else if (c >= 'a' && c <= 'f') b |= unsigned(c - 'a' + 10);
            else assert(false);
        }
        out.push_back(uint8_t(b));
    }
    return out;
}

void write_bytes(const fs::path& p, const std::vector<uint8_t>& data) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    assert(f.good());
    f.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
    assert(f.good());
}

void write_text(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::trunc);
    assert(f.good());
    f << text;
    assert(f.good());
}

std::vector<uint8_t> make_nso(const char* build_id_hex = nullptr) {
    std::vector<uint8_t> hdr(0x80, 0);
    std::memcpy(hdr.data(), "NSO0", 4);
    if (build_id_hex) {
        const auto bid = hex_bytes(build_id_hex);
        assert(bid.size() <= 32);
        std::memcpy(hdr.data() + 0x40, bid.data(), bid.size());
    }
    return hdr;
}

std::vector<uint8_t> make_npdm(uint64_t title_id) {
    std::vector<uint8_t> buf(0x40, 0);
    std::memcpy(buf.data(), "META", 4);
    std::memcpy(buf.data() + 0x20, "ACI0", 4);
    std::memcpy(buf.data() + 0x30, &title_id, sizeof title_id);
    return buf;
}

void make_exefs(const fs::path& dir, const char* build_id_hex, uint64_t title_id = 0x0100965017338000ull) {
    write_bytes(dir / "main", make_nso(build_id_hex));
    write_bytes(dir / "sdk", make_nso("3053B22935E32DDF15EF81997603E5C267534A90"));
    write_bytes(dir / "main.npdm", make_npdm(title_id));
}

constexpr const char* kUpdateMain = "D70CE1726C979E45ED4200E9C2B23B2A258FDC18";
constexpr const char* kUpdateModule = "A4CC4D6F7DEE6F839B3FBE2BE1E430959A914239";
constexpr const char* kOtherId = "0123456789ABCDEF0123456789ABCDEF01234567";

void make_romfs(const fs::path& dir, const char* module_id) {
    write_text(dir / "ac.nx.archiveconfig", "stub");
    write_text(dir / "Archive" / "audio.nx.bea", "stub");
    auto nro = make_nso(module_id);
    std::memset(nro.data(), 0, 4);
    std::memcpy(nro.data() + 0x10, "NRO0", 4);
    write_bytes(dir / "nro" / "NX_Release" / "mgInst.nro", nro);
}

void make_output(const fs::path& dir, const char* version = nullptr) {
    write_text(dir / "game" / "jamboree_game.dll", "stub");
    write_text(dir / "game" / "build-id.txt",
               std::string("kit kit1\ninput inp1\n") + (version ? std::string("version ") + version + "\n" : ""));
    write_text(dir / "analysis" / "main.bin", "main");
    write_text(dir / "analysis" / "sdk.bin", "sdk");
    write_text(dir / "shader_programs.bin", "cat");
    write_text(dir / "spirv" / "results.tsv", "ok\n");
    make_romfs(dir / "extract" / "romfs", kUpdateModule);
}

}  // namespace

int main() {
    using namespace nx::launcher;
    const fs::path tmp = fs::temp_directory_path() /
                         ("smp_recomp_ver_test_" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(tmp);

    // 1. The supported version: ExeFS and RomFS of the game with its update
    make_exefs(tmp / "ex", kUpdateMain);
    make_romfs(tmp / "rom", kUpdateModule);
    const ExefsInfo ex = inspect_exefs(tmp / "ex");
    const RomfsInfo rom = inspect_romfs(tmp / "rom");
    assert(ex.valid_nso && ex.compatible && ex.version == "2.3.0");
    assert(rom.valid && rom.compatible && rom.version_label == "2.3.0");
    assert(evaluate_pair(ex, rom).state == PairState::Compatible);

    // 2. The base game without its update, an unknown build, and a RomFS from another version
    make_exefs(tmp / "ex_base", "0451231F26F181157CEC81B4385B5ED1B1B259FF");
    const ExefsInfo base = inspect_exefs(tmp / "ex_base");
    assert(base.valid_nso && !base.compatible && base.version == "1.0.0");
    assert(evaluate_pair(base, rom).state == PairState::Unsupported);
    make_exefs(tmp / "ex_unknown", kOtherId);
    const ExefsInfo unknown = inspect_exefs(tmp / "ex_unknown");
    assert(unknown.valid_nso && !unknown.compatible && unknown.version.empty());
    assert(evaluate_pair(unknown, rom).state == PairState::Unsupported);
    make_romfs(tmp / "rom_other", kOtherId);
    const RomfsInfo rom_other = inspect_romfs(tmp / "rom_other");
    assert(rom_other.valid && !rom_other.compatible);
    assert(evaluate_pair(ex, rom_other).state == PairState::Mismatch);

    // 3. Wrong game and invalid files
    make_exefs(tmp / "wrong", kUpdateMain, 0x0100000000010000ull);
    const ExefsInfo wrong = inspect_exefs(tmp / "wrong");
    assert(wrong.wrong_game && !wrong.compatible);
    assert(evaluate_pair(wrong, rom).state == PairState::WrongGame);
    write_text(tmp / "bad" / "main", "not nso");
    write_text(tmp / "bad" / "sdk", "not nso");
    assert(evaluate_pair(inspect_exefs(tmp / "bad"), rom).state == PairState::Invalid);
    assert(evaluate_pair(ex, inspect_romfs(tmp / "missing")).state == PairState::Invalid);
    fs::remove(tmp / "rom_other" / "nro" / "NX_Release" / "mgInst.nro");
    assert(!inspect_romfs(tmp / "rom_other").valid);
    assert(evaluate_pair(ExefsInfo{}, rom).state == PairState::Incomplete);

    // 4. The output folder
    const char* lib = "jamboree_game.dll";
    fs::create_directories(tmp / "out_empty");
    assert(!inspect_output_dir(tmp / "out_empty", lib).ready);
    make_output(tmp / "out", "2.3.0");
    const OutputInfo out = inspect_output_dir(tmp / "out", lib);
    assert(out.ready && out.installed_version == "2.3.0");
    make_output(tmp / "out_unnamed");  // no version line: the RomFS tells it
    const OutputInfo unnamed = inspect_output_dir(tmp / "out_unnamed", lib);
    assert(unnamed.ready && unnamed.installed_version == "2.3.0");
    fs::remove(tmp / "out" / "shader_programs.bin");
    assert(!inspect_output_dir(tmp / "out", lib).ready);

    fs::remove_all(tmp);
    return 0;
}
