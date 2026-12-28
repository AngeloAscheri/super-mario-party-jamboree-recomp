// For development: runs a list of the game's scenes one after another, to try the minigames without playing whole parties.
//
//     NX_TEST_SCENES=mg0101,board3       minigames by module name (romfs/nro), and new parties by the board's number
//                                        (0 to 6); any other scene starts with whatever the game had set up
//     NX_TEST_SCENES=mgmet,kbet,caet     the entrances of the Minigame Bay, Kaboom Squad and Koopathlon, set up as the
//                                        balloon map does. Their inner scenes (mgm01, kb01, ca01) abort without it
//     NX_TEST_SCENES_AT=bd01             the scene whose request starts the list (default: the first board)
//     NX_TEST_SCENES_SPEED=1             NX_FAST_FORWARD ends where the list starts
//     NX_TEST_SCENE_SECONDS=40           goes on to the next one after this long, if the game did not (default: never)
//
// The players are the ones the game had set up; each minigame gets its teams as in the Minigame mode
// (bq::MinigameModeWork::Mgm01SetupMinigamePlayInfo). The rules page is left out.
#include <nx/hook.h>
#include <nx/runtime.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "nvn/nvn.h"
#include "platform.h"

namespace nx {

namespace {

constexpr uint64_t kMain = 0x4000000000;
constexpr uint64_t kWorkModule = kMain + 0x1c11338;  // bq::WorkModule and bq::MGList: pointers to the only one of each
constexpr uint64_t kMinigameList = kMain + 0x1c13290;
constexpr uint64_t kInput = kMain + 0x1c0cbf0;  // bex::InputModule::g_Module
constexpr uint64_t kPlayers = 0x12d0, kGame = 0xfc, kBoard = 0x3c, kMinigameMode = 0x12e8;  // in the WorkModule
constexpr uint64_t kFlagOff = 0x1d8be0;  // bq::flag::Off
constexpr uint32_t kFlagResume = 9;      // bq::flag::FLAG: the board takes up a saved party
constexpr uint32_t kMinigames = 0x98;
constexpr uint32_t kDuel = 8;  // bq::GameRule: with items at stake

using Clock = std::chrono::steady_clock;

uint64_t u64(uint64_t p) { return *reinterpret_cast<uint64_t*>(p); }

struct List {
    std::vector<std::string> scenes;
    std::string start = "bd01";
    double seconds = 0;
    size_t next = 0;
    Clock::time_point since;

    List() {
        const char* s = std::getenv("NX_TEST_SCENES");
        for (std::string all = s ? s : ""; !all.empty();) {
            size_t n = all.find(',');
            scenes.push_back(all.substr(0, n));
            all = n == std::string::npos ? "" : all.substr(n + 1);
        }
        if (const char* e = std::getenv("NX_TEST_SCENES_AT")) start = e;
        if (const char* e = std::getenv("NX_TEST_SCENE_SECONDS")) seconds = std::atof(e);
    }
    bool active() const { return !scenes.empty(); }
    bool running() const { return next > 0 && next <= scenes.size(); }
    bool board() const { return running() && scenes[next - 1].compare(0, 5, "board") == 0; }
};

List& list() {
    static List l;
    return l;
}

// The minigame's number, or kMinigames for another scene.
uint32_t minigame(CPU& c, const std::string& scene) {
    for (uint32_t id = 0; id < kMinigames; id++) {
        uint64_t name = nvn::guest_call(c, kMain + 0x1e171c, {u64(kMinigameList), id});  // MGList::GetName
        if (name && scene == reinterpret_cast<const char*>(name)) return id;
    }
    return kMinigames;
}

void set_up(CPU& c, uint32_t id) {
    uint64_t work = u64(kWorkModule), game = work + kGame;
    uint32_t rule = uint32_t(nvn::guest_call(c, kMain + 0x1e1744, {u64(kMinigameList), id}));  // MGList::GetGameRule
    log("test scenes: minigame %u, rule %u", id, rule);
    nvn::guest_call(c, kMain + 0x1e90f0, {game, id});                        // GameWork::SetMinigameID
    nvn::guest_call(c, kMain + 0x1e90c0, {game, rule});                      // SetGameRule
    nvn::guest_call(c, kMain + 0x1e9154, {game, 0xffffffff});                // SetMinigameGetItem
    nvn::guest_call(c, kMain + 0x1e90d0, {game, uint64_t(rule != 0 && rule != 7)});  // SetGameJudgeType
    if (rule == kDuel) {
        const uint64_t items[] = {7, 0, 2, 10, 13};
        for (uint64_t i = 0; i < 5; i++) nvn::guest_call(c, kMain + 0x1e9100, {game, i, items[i]});  // SetMinigameEntryItem
    }
    nvn::guest_call(c, kMain + 0x21f1e4, {work + kPlayers, rule});  // PlayerWorkHolder::Normalize
    nvn::guest_call(c, kMain + 0x29f434, {work, id, 1});            // WorkModule::DecidePlayersOrder
    nvn::guest_call(c, kMain + 0x29f4a0, {work, id});               // WorkModule::DecideGameStageForRandom
}

// A new party of ten turns, as menu01's SequenceStartBd::CallSceneImpl starts it.
void set_up_board(CPU& c, uint32_t board) {
    uint64_t work = u64(kWorkModule);
    nvn::guest_call(c, kMain + 0x1e646c, {work + kBoard, board});  // BoardWork::SetBoardID
    nvn::guest_call(c, kMain + 0x1e64ac, {work + kBoard, 0, 0});   // SetBoardModeNormal(turns, bonus stars)
    nvn::guest_call(c, kMain + kFlagOff, {kFlagResume});
}

// The modes that menu01 starts through an entrance (its SequenceStart{Mg,Kb,Ca}Mode::CallSceneImpl). False: not one.
bool set_up_mode(CPU& c, const std::string& scene) {
    struct Mode { const char* scene; uint32_t players, menu_mode; };  // players 0: as they are
    const uint64_t work = u64(kWorkModule);
    constexpr Mode kModes[] = {{"mgmet", 0, 1}, {"caet", 20, 3}, {"kbet", 8, 4}};
    if (scene == "mgm02") {  // Showdown Minigame Battle without its menu: the rules of the shortest one
        nvn::guest_call(c, kMain + 0x1f3960, {work + kMinigameMode, 0});  // MinigameModeWork::Mgm02SetMgTableKind
        return true;
    }
    const Mode* mode = nullptr;
    for (const Mode& m : kModes)
        if (scene == m.scene) mode = &m;
    if (!mode) return false;
    constexpr uint32_t kFlagKaboom = 4, kCharacters = 0x16, kNoCharacter = 0xd;  // the menu's draw leaves 0xd out
    const uint64_t players = work + kPlayers;
    const uint64_t before = (u64(players + 8) - u64(players)) / 16;  // a vector of {PlayerWork*, count}
    if (mode->players) nvn::guest_call(c, kMain + 0x21f280, {players, mode->players});  // Normalize(int)
    const uint64_t first = u64(players), count = (u64(players + 8) - first) / 16;
    uint32_t used = 1u << kNoCharacter, next = 0;
    for (uint64_t i = 0; i < std::min(before, count); i++)
        used |= 1u << (*reinterpret_cast<uint32_t*>(u64(first + 16 * i) + 0x48) & 31);
    for (uint64_t i = 0; i < count; i++) {
        const uint64_t player = u64(first + 16 * i);
        nvn::guest_call(c, kMain + 0x21dfc8, {player, 1});  // SetComLevel
        if (i < before) continue;
        while (next < kCharacters && used >> next & 1) next++;
        nvn::guest_call(c, kMain + 0x21df24, {player, 1});                          // SetPlayerType: the computer
        nvn::guest_call(c, kMain + 0x21df04, {player, next < kCharacters ? next++ : 0});  // SetCharacterID
    }
    if (scene == "kbet") nvn::guest_call(c, kMain + 0x1d8c50, {kFlagKaboom, 1});  // bq::flag::Set
    if (mode->players) nvn::guest_call(c, kMain + 0x1912a8, {u64(kInput), 1, 1});  // InputModule::SetControllerPlayers
    *reinterpret_cast<uint32_t*>(nvn::guest_call(c, kMain + 0x29f380, {work}) + 4) = mode->menu_mode;  // GetMenu
    log("test scenes: %s, %llu players (%llu before)", scene.c_str(), (unsigned long long)count,
        (unsigned long long)before);
    return true;
}

// The next scene of the list, set up; 0 at the end.
uint64_t advance(CPU& c) {
    List& l = list();
    if (l.next < l.scenes.size()) {
        const std::string& scene = l.scenes[l.next++];
        log("test scenes: %s starts at frame %llu", scene.c_str(), (unsigned long long)g_frame.load());
        l.since = Clock::now();
        if (std::getenv("NX_TEST_SCENES_SPEED")) plat::g_unattended_fast_forward = false;
        if (l.board()) {
            set_up_board(c, uint32_t(std::atoi(scene.c_str() + 5)));
            return reinterpret_cast<uint64_t>("bd01");
        }
        if (uint32_t id = minigame(c, scene); id < kMinigames) set_up(c, id);
        else set_up_mode(c, scene);
        return reinterpret_cast<uint64_t>(scene.c_str());
    }
    log("test scenes: end of the list at frame %llu", (unsigned long long)g_frame.load());
    l.next = l.scenes.size() + 1;
    return 0;
}

void request_scene(CPU& c, Fn original) {  // (SceneBase*, const char* name): call or exchange
    List& l = list();
    if (l.active() && l.next == 0 && l.start == reinterpret_cast<const char*>(c.x[1]))
        if (uint64_t name = advance(c)) c.x[1] = name;
    original(c);
}

void request_return(CPU& c, Fn original) {  // (SceneBase*)
    if (list().running() && !list().board()) {  // a board's own minigames return to it
        log("test scenes: the scene ended by itself after %.1f s",
            std::chrono::duration<double>(Clock::now() - list().since).count());
        if (uint64_t name = advance(c)) {
            c.x[1] = name;
            call(c, kMain + 0x2cb920);  // RequestExchangeScene
            return;
        }
    }
    original(c);
}

void scene_update(CPU& c, Fn original) {  // SceneBase::UpdateMain
    List& l = list();
    uint32_t request = *reinterpret_cast<uint32_t*>(c.x[0] + 0xc0), state = *reinterpret_cast<uint32_t*>(c.x[0] + 0x38);
    if (l.seconds > 0 && l.running() && request == 0xffffffff && state == 3 &&
        std::chrono::duration<double>(Clock::now() - l.since).count() > l.seconds) {
        log("test scenes: out of time");
        if (uint64_t name = advance(c)) nvn::guest_call(c, kMain + 0x2cb920, {c.x[0], name});
        else nvn::guest_call(c, kMain + 0x2cb964, {c.x[0]});  // RequestReturnScene
    }
    original(c);
}

}  // namespace

NX_GAME_HOOK("scene_request_call", request_scene);
NX_GAME_HOOK("scene_request_exchange", request_scene);
NX_GAME_HOOK("scene_request_return", request_return);
NX_GAME_HOOK("scene_update", scene_update);

}  // namespace nx
