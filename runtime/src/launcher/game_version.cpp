// Game version and compatibility detection for Super Mario Party Jamboree ExeFS, RomFS, and output folders.
#include "launcher/game_version.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace nx::launcher {
namespace {

constexpr uint64_t kProgramId = 0x0100965017338000ull;
constexpr const char* kSupported = "2.3.0";  // (the update v458752)

struct KnownExefsBuild {
    const char* id;  // main's build id
    const char* version;
    bool compatible;
};

constexpr KnownExefsBuild kKnownBuilds[] = {
    {"D70CE1726C979E45ED4200E9C2B23B2A258FDC18", kSupported, true},
    {"0451231F26F181157CEC81B4385B5ED1B1B259FF", "1.0.0", false},
};

// A module of the RomFS (nro/NX_Release/mgInst.nro), by its build id: the RomFS carries code, so one from another
// version doesn't work with this main.
constexpr const char* kRomfsModule = "mgInst.nro";
constexpr const char* kRomfsModuleId = "A4CC4D6F7DEE6F839B3FBE2BE1E430959A914239";

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}

bool is_dir(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

std::string to_hex_upper(const uint8_t* data, size_t n) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out(n * 2, '\0');
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = kHex[(data[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[data[i] & 0xF];
    }
    return out;
}

std::string hex_u64_upper(uint64_t v) {
    char buf[17];
    std::snprintf(buf, sizeof buf, "%016llX", static_cast<unsigned long long>(v));
    return std::string(buf);
}

// The first bytes of an NSO (magic at 0) or an NRO (magic at 0x10); both keep the build id at 0x40.
bool read_header(const fs::path& p, const char* magic, size_t at, std::array<uint8_t, 0x60>& hdr) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.read(reinterpret_cast<char*>(hdr.data()), std::streamsize(hdr.size()));
    return f.gcount() == std::streamsize(hdr.size()) && std::memcmp(hdr.data() + at, magic, 4) == 0;
}

bool read_npdm_program_id(const fs::path& npdm, uint64_t& out_pid) {
    std::ifstream f(npdm, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const auto sz = f.tellg();
    if (sz <= 0 || sz > (1 << 20)) return false;
    std::vector<uint8_t> raw(static_cast<size_t>(sz), 0);
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(raw.data()), sz)) return false;
    for (size_t i = 0; i + 0x18 <= raw.size(); ++i) {
        if (std::memcmp(raw.data() + i, "ACI0", 4) == 0) {
            uint64_t pid = 0;
            std::memcpy(&pid, raw.data() + i + 0x10, sizeof pid);
            out_pid = pid;
            return true;
        }
    }
    return false;
}

std::string read_key(const fs::path& p, const char* key) {
    std::ifstream f(p);
    std::string line;
    const std::string prefix = std::string(key) + " ";
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(prefix, 0) == 0) return line.substr(prefix.size());
    }
    return {};
}

std::string str_u8(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

fs::path path_u8(const std::string& s) {
    return fs::path(reinterpret_cast<const char8_t*>(s.c_str()));
}

}  // namespace

ExefsInfo inspect_exefs(const fs::path& dir) {
    ExefsInfo info;
    if (dir.empty()) {
        info.summary = "Not selected";
        return info;
    }
    info.present = true;
    if (!is_dir(dir)) {
        info.summary = "Folder not found";
        return info;
    }
    const fs::path main_path = dir / "main";
    const fs::path sdk_path = dir / "sdk";
    if (!is_file(main_path) || !is_file(sdk_path)) {
        info.summary = "Missing main or sdk";
        return info;
    }
    std::array<uint8_t, 0x60> main_hdr{}, sdk_hdr{};
    if (!read_header(main_path, "NSO0", 0, main_hdr) || !read_header(sdk_path, "NSO0", 0, sdk_hdr)) {
        info.summary = "Invalid NSO header (expected NSO0)";
        return info;
    }
    info.valid_nso = true;
    info.build_id = to_hex_upper(main_hdr.data() + 0x40, 20);

    uint64_t pid = 0;
    if (read_npdm_program_id(dir / "main.npdm", pid)) {
        info.program_id = hex_u64_upper(pid);
        if (pid != kProgramId) {
            info.wrong_game = true;
            info.summary = "Wrong game (Title ID " + info.program_id + ", expected " + hex_u64_upper(kProgramId) + ")";
            return info;
        }
    }

    for (const KnownExefsBuild& b : kKnownBuilds) {
        if (info.build_id != b.id) continue;
        info.version = b.version;
        info.compatible = b.compatible;
        info.summary = b.compatible ? info.version + " (Compatible)"
                                    : info.version + " (Not compatible - supported: " + kSupported + ")";
        return info;
    }

    info.summary = "Unknown version (Build ID " + info.build_id.substr(0, 16) + " - supported: " + kSupported + ")";
    return info;
}

RomfsInfo inspect_romfs(const fs::path& dir) {
    RomfsInfo info;
    if (dir.empty()) {
        info.summary = "Not selected";
        return info;
    }
    info.present = true;
    if (!is_dir(dir)) {
        info.summary = "Folder not found";
        return info;
    }
    if (!is_dir(dir / "Archive") || !is_file(dir / "ac.nx.archiveconfig")) {
        info.summary = "Not this game's RomFS (no Archive folder)";
        return info;
    }
    std::array<uint8_t, 0x60> hdr{};
    if (!read_header(dir / "nro" / "NX_Release" / kRomfsModule, "NRO0", 0x10, hdr)) {
        info.summary = std::string("Incomplete RomFS (no nro/NX_Release/") + kRomfsModule + ")";
        return info;
    }
    info.valid = true;
    info.compatible = to_hex_upper(hdr.data() + 0x40, 20) == kRomfsModuleId;
    info.version_label = info.compatible ? kSupported : "another version";
    info.summary = info.compatible ? info.version_label + " (Compatible)"
                                   : std::string("From another version of the game (supported: ") + kSupported +
                                         ", the base game's RomFS with the update applied)";
    return info;
}

PairInfo evaluate_pair(const ExefsInfo& ex, const RomfsInfo& rom) {
    PairInfo out;
    if (!ex.present || !rom.present) {
        out.state = PairState::Incomplete;
        if (!ex.present && !rom.present) {
            out.badge = "Not selected";
            out.detail = "Pick your ExeFS and RomFS folders to check game version and compatibility (the game with update 2.3.0).";
        } else if (ex.present) {
            out.badge = ex.valid_nso ? ((ex.version.empty() ? "ExeFS" : ex.version) + " - pick RomFS")
                                     : ("ExeFS: " + ex.summary);
            out.detail = "ExeFS: " + ex.summary + "\nRomFS: Not selected";
        } else {
            out.badge = rom.valid ? (rom.version_label + " - pick ExeFS") : ("RomFS: " + rom.summary);
            out.detail = "ExeFS: Not selected\nRomFS: " + rom.summary;
        }
        return out;
    }
    if (ex.wrong_game) {
        out.state = PairState::WrongGame;
        out.badge = "Wrong game";
        out.detail = ex.summary;
        return out;
    }
    if (!ex.valid_nso || !rom.valid) {
        out.state = PairState::Invalid;
        out.badge = "Invalid files";
        out.detail = "ExeFS: " + ex.summary + "\nRomFS: " + rom.summary;
        return out;
    }
    if (!ex.compatible) {
        out.state = PairState::Unsupported;
        out.badge = (ex.version.empty() ? std::string("Unknown") : ex.version) + " (Not compatible)";
        out.detail = ex.summary;
        return out;
    }
    if (!rom.compatible) {
        out.state = PairState::Mismatch;
        out.badge = ex.version + " + RomFS of another version (Mismatch)";
        out.detail = "RomFS: " + rom.summary;
        return out;
    }
    out.state = PairState::Compatible;
    out.badge = ex.version + " (Compatible)";
    out.detail = "Detected Super Mario Party Jamboree " + ex.version +
                 " (Build ID " + ex.build_id.substr(0, 16) + "). Compatible and ready to set up.";
    return out;
}

OutputInfo inspect_output_dir(const fs::path& dir, const std::string& gamelib_filename,
                              const std::string& fallback_gamelib_path) {
    OutputInfo out;
    if (dir.empty() || !is_dir(dir)) {
        out.missing_reason = "The game files aren't set up yet.";
        return out;
    }

    const fs::path local_lib = dir / "game" / path_u8(gamelib_filename);
    out.has_gamelib = is_file(local_lib) || (!fallback_gamelib_path.empty() && is_file(path_u8(fallback_gamelib_path)));
    out.has_analysis = is_file(dir / "analysis" / "main.bin") && is_file(dir / "analysis" / "sdk.bin");
    out.has_shaders = is_file(dir / "shader_programs.bin") && is_file(dir / "spirv" / "results.tsv");
    out.has_romfs = is_dir(dir / "extract" / "romfs" / "Archive");

    out.installed_version = read_key(dir / "game" / "build-id.txt", "version");
    if (out.installed_version.empty() && out.has_romfs) {
        const RomfsInfo r = inspect_romfs(dir / "extract" / "romfs");
        if (r.compatible) out.installed_version = r.version_label;
    }

    if (!out.has_gamelib) out.missing_reason = "The game code isn't built yet.";
    else if (!out.has_analysis) out.missing_reason = "The game's executable isn't read yet.";
    else if (!out.has_shaders) out.missing_reason = "The shaders aren't translated yet.";
    else if (!out.has_romfs) out.missing_reason = "The game's files aren't set up yet.";
    else out.ready = true;
    return out;
}

}  // namespace nx::launcher
