// friend:u / friend:a IPC services: no friends, the console is offline.
#include "ipc.h"
#include "kernel.h"

#include <nx/runtime.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <memory>
#include <random>

namespace nx {

namespace {

std::shared_ptr<Service> make_friend_service() {
    auto s = std::make_shared<Service>("IFriendService");
    auto ev = std::make_shared<KEvent>();
    ev->state = std::make_shared<EventState>();
    ev->state->signaled = true;
    // GetCompletionEvent -> signaled KEvent handle
    s->cmds[0] = [ev](IpcCtx& c) { c.out_copy.push_back(handle_add(ev)); return 0u; };
    // Cancel
    s->cmds[1] = [](IpcCtx&) { return 0u; };
    // GetFriendListIds, GetFriendList -> u32 count: nobody
    s->cmds[10100] = s->cmds[10101] = [](IpcCtx& c) { c.push<uint32_t>(0); return 0u; };
    // CheckFriendListAvailability(uid) -> bool
    s->cmds[10120] = [](IpcCtx& c) { c.push<uint8_t>(0); return 0u; };
    // EnsureFriendListAvailable(uid)
    s->cmds[10121] = [](IpcCtx&) { log("friend: EnsureFriendListAvailable"); return 0u; };
    // UpdateUserPresence
    s->cmds[10400] = [](IpcCtx&) { log("friend: UpdateUserPresence"); return 0u; };
    // GetPlayHistoryRegistrationKey
    s->cmds[10600] = [](IpcCtx& c) {
        Buffer out = c.out_buf(0);
        if (out.addr && out.size) std::memset(reinterpret_cast<void*>(out.addr), 0, out.size);
        return 0u;
    };
    // AddPlayHistory
    s->cmds[10601] = [](IpcCtx&) { return 0u; };
    return s;
}

void register_friend_creator(Service& s) {
    s.cmds[0] = [](IpcCtx& c) {  // CreateFriendService
        c.push_object(make_friend_service());
        return 0u;
    };
}

ServiceRegistrar r_friend_u("friend:u", [] {
    auto s = std::make_shared<Service>("friend:u");
    register_friend_creator(*s);
    return s;
});

ServiceRegistrar r_friend_a("friend:a", [] {
    auto s = std::make_shared<Service>("friend:a");
    register_friend_creator(*s);
    return s;
});

std::shared_ptr<Service> make_ntc_task() {
    auto s = std::make_shared<Service>("IEnsureNetworkClockAvailabilityService");
    auto ev = std::make_shared<KEvent>();
    ev->state = std::make_shared<EventState>();
    ev->state->signaled = true;
    // StartTask
    s->cmds[0] = [](IpcCtx&) { return 0u; };
    // GetFinishNotificationEvent
    s->cmds[1] = [ev](IpcCtx& c) {
        c.out_copy.push_back(handle_add(ev));
        return 0u;
    };
    // GetResult
    s->cmds[2] = [](IpcCtx&) { return 0u; };
    // Cancel
    s->cmds[3] = [](IpcCtx&) { return 0u; };
    // IsProcessing -> false
    s->cmds[4] = [](IpcCtx& c) {
        c.push<uint8_t>(0);
        return 0u;
    };
    // GetServerTime -> current Unix time
    s->cmds[5] = [](IpcCtx& c) {
        c.push<int64_t>(int64_t(std::time(nullptr)));
        return 0u;
    };
    return s;
}

ServiceRegistrar r_ntc("ntc", [] {
    auto s = std::make_shared<Service>("ntc");
    // OpenEnsureNetworkClockAvailabilityService
    s->cmds[0] = [](IpcCtx& c) {
        c.push_object(make_ntc_task());
        return 0u;
    };
    // SuspendAutonomicTimeCorrection / ResumeAutonomicTimeCorrection
    s->cmds[100] = [](IpcCtx&) { return 0u; };
    s->cmds[101] = [](IpcCtx&) { return 0u; };
    return s;
});

ServiceRegistrar r_ectx_aw("ectx:aw", [] {
    auto s = std::make_shared<Service>("ectx:aw");
    // CreateContextRegistrar -> IContextRegistrar
    s->cmds[0] = [](IpcCtx& c) {
        auto reg = std::make_shared<Service>("IContextRegistrar");
        // Complete(InBuffer, ResultHolder) -> ContextDescriptor (u32)
        reg->cmds[0] = [](IpcCtx& rc) {
            const Buffer in = rc.in_buf(0);
            std::string ascii;
            if (in.addr && in.size) {
                const auto* p = reinterpret_cast<const uint8_t*>(in.addr);
                const size_t n = std::min<size_t>(in.size, 256);
                for (size_t i = 0; i < n; ++i) {
                    ascii.push_back((p[i] >= 32 && p[i] < 127) ? char(p[i]) : '.');
                }
            }
            log("ectx: Complete res=%#x in_size=%zu ascii=\"%s\"", rc.arg<uint32_t>(0), in.size, ascii.c_str());
            rc.push<uint32_t>(1);
            return 0u;
        };
        c.push_object(reg);
        return 0u;
    };
    // CommitContext
    s->cmds[1] = [](IpcCtx&) { return 0u; };
    return s;
});

ServiceRegistrar r_csrng("csrng", [] {
    auto s = std::make_shared<Service>("csrng");
    // GetRandomBytes(OutBuffer<u8>)
    s->cmds[0] = [](IpcCtx& c) {
        const Buffer out = c.out_buf(0);
        if (out.addr && out.size) {
            std::random_device rd;
            uint8_t* p = reinterpret_cast<uint8_t*>(out.addr);
            size_t i = 0;
            while (i < out.size) {
                const uint32_t v = rd();
                const size_t n = std::min<size_t>(4, out.size - i);
                std::memcpy(p + i, &v, n);
                i += n;
            }
        }
        static bool logged = false;
        if (!logged) {
            logged = true;
            log("csrng: GetRandomBytes(%zu)", out.size);
        }
        return 0u;
    };
    return s;
});

}  // namespace

}  // namespace nx
