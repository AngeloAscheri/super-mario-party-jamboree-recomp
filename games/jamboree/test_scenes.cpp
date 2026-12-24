// For development: runs a list of the game's scenes one after another, to try the minigames without playing whole parties.
//
//     NX_TEST_SCENES=mg0101,board3       minigames by module name (romfs/nro), and new parties by the board's number
//                                        (0 to 6); any other scene starts with whatever the game had set up
//     NX_TEST_SCENES_AT=bd01             the scene whose request starts the list (default: the first board)
//     NX_TEST_SCENES_SPEED=1             NX_FAST_FORWARD ends where the list starts
//     NX_TEST_SCENE_SECONDS=40           goes on to the next one after this long, if the game did not (default: never)
//
// The players are the ones the game had set up; each minigame gets its teams as in the Minigame mode
// (bq::MinigameModeWork::Mgm01SetupMinigamePlayInfo). The rules page is left out.
#include <nx/hook.h>
#include <nx/runtime.h>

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
constexpr uint64_t kPlayers = 0x12d0, kGame = 0xfc, kBoard = 0x3c;  // in the WorkModule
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
