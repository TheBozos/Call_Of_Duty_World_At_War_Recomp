// Call of Duty: World at War's EE RPC servers, called by the IOP modules (from JC2_Recomp's runtime/jc2_port.cpp).
//
// Rebellion's STREAM.IRX ("multi_streamer") calls back to the EE: it binds service 0x12344321 and waits until it is
// bound (IOP 0x62640..). The game registers that server from a thread of its own (0x277b20: sceSifSetRpcQueue,
// sceSifRegisterRpc(0x12344321, handler 0x277c58, buffer 0x4ed500), then sceSifRpcLoop, which waits for SIF commands
// that do not exist here). So each registration also becomes a native EE service (Libraries::sif.eeServers) the
// compiled modules call: the request goes into the server's buffer and the game's own handler runs at once, as
// sceSifRpcLoop would have run it, handler(command, buffer, size), its result the reply's address. It runs to its end on
// a context of its own: the registering thread's gp, and a stack at the bottom of that thread's stack (its top is in
// sceSifRpcLoop, which never returns).
#include "cod5_port.h"
#include "cod5_functions.h"
#include "bozo/ee/dispatcher.h"
#include "bozo/ee/kernel.h"
#include "bozo/libs/libraries.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <span>
#include <stdexcept>
#include <string>

namespace cod5
{
    namespace
    {
        constexpr uint32_t kSifRegisterRpc = 0x43a418u;
        constexpr uint32_t kStreamService = 0x12344321u; // STREAM.IRX's calls to the game
        constexpr uint32_t kStreamHandler = 0x277c58u, kStreamBuffer = 0x4ed500u; // as 0x277b20 registers them

        bool trace()
        {
            static const bool on = std::getenv("COD5_TRACE_SIF") != nullptr;
            return on;
        }

        struct EeServer
        {
            uint32_t service = 0, function = 0, buffer = 0, gp = 0, stack = 0;
        };
        std::map<uint32_t, EeServer> g_servers;

        // The game's handler run at once, as sceSifRpcLoop would: handler(command, buffer, size) -> the reply's address.
        void runHandler(Runtime *rt, const EeServer &s, uint32_t command, std::span<const uint8_t> in, std::span<uint8_t> out)
        {
            uint8_t *ram = rt->memory.ram();
            {
                static int depth = 0;
                static unsigned calls = 0;
                if (trace() && (calls++ < 64 || calls % 2000 == 0))
                    std::printf("[cod5:sif] EE 0x%x command 0x%x, %zu bytes in, %zu out (depth %d, vblank %llu)\n", s.service,
                                command, in.size(), out.size(), depth, (unsigned long long)bozo::port::vblankCount(rt));
                if (depth > 4)
                    throw std::runtime_error("EE RPC handlers nested too deep");
                struct Depth
                {
                    Depth() { ++depth; }
                    ~Depth() { --depth; }
                } guard;
                std::memcpy(ram + (s.buffer & 0x1FFFFFFu), in.data(), in.size());
                R5900Context handler{};
                handler.r[4].ud[0] = command;
                handler.r[5].ud[0] = s.buffer;
                handler.r[6].ud[0] = in.size();
                handler.r[28].ud[0] = s.gp;
                handler.r[29].ud[0] = s.stack + 0x800u;
                handler.r[31].ud[0] = 0u;
                handler.cycles = bozo::port::now(rt);
                // A native out-call on a context of its own: nothing stops it; it runs to its end.
                auto &dispatcher = dynamic_cast<bozo::ee::Dispatcher &>(*rt->services);
                dispatcher.beginOutcall(&handler);
                struct End
                {
                    bozo::ee::Dispatcher &d;
                    R5900Context *c;
                    ~End() { d.endOutcall(c); }
                } end{dispatcher, &handler};
                if (!dispatcher.ownContext(&handler))
                    throw std::runtime_error("EE RPC handler called outside guest code");
                handler.cycleLimit = ~0ull;
                rt->functions.generated(s.function)(ram, &handler, rt);
                const uint32_t reply = handler.r[2].uw[0];
                if (!out.empty())
                {
                    if (!reply)
                        throw std::runtime_error("EE RPC handler gave no reply for service " + std::to_string(s.service));
                    std::memcpy(out.data(), ram + (reply & 0x1FFFFFFu), out.size());
                }
            }
        }

        void registerEeServer(Runtime *rt, const EeServer &server)
        {
            g_servers[server.service] = server;
            const EeServer s = server;
            bozo::port::libraries(rt).sif.eeServers[s.service] =
                [rt, s](uint32_t command, std::span<const uint8_t> in, std::span<uint8_t> out) { runHandler(rt, s, command, in, out); };
        }

        // sceSifRegisterRpc(server data, service, function, buffer, cfunc, cbuffer, queue): the game's own libsif runs,
        // then the server is also a native EE service.
        void sifRegisterRpc(uint8_t *ram, R5900Context *ctx, Runtime *rt)
        {
            const uint32_t service = ctx->r[5].uw[0], function = ctx->r[6].uw[0], buffer = ctx->r[7].uw[0];
            const uint32_t gp = ctx->r[28].uw[0];
            uint32_t stack = 0;
            if (const auto *thread = bozo::port::kernel(rt).thread(bozo::port::currentThread(rt)))
                stack = thread->stack;
            std::printf("[cod5:sif] EE server 0x%x: handler 0x%x buffer 0x%x, stack bottom 0x%x (ra 0x%x)\n", service,
                        function, buffer, stack, ctx->r[31].uw[0]);
            if (!stack || !rt->functions.generated(function))
                throw std::runtime_error("EE RPC server without a thread stack or a recompiled handler");
            sceSifRegisterRpc_0x43a418(ram, ctx, rt); // the game's own libsif (the generated function, not this override)
            registerEeServer(rt, {service, function, buffer, gp, stack});
        }
    } // namespace

    void installSif(bozo::port::Registry &r, bozo::libs::Libraries &libraries, Runtime &runtime)
    {
        r.registerFunction(0x43a418, sifRegisterRpc); // sceSifRegisterRpc (a literal: tools/cod5_overrides_list.py reads it)
        // STREAM.IRX's start-up thread binds 0x12344321 in a loop that never blocks (IOP 0x62640..), as soon as the module
        // starts, long before the game's thread registers the server: on the console the EE runs meanwhile, here a
        // native task that never blocks stops the run. So the service is bindable from the start; a call before the
        // game registered its handler (none seen) fails explicitly.
        // Its first call (command 0: the driver's status) comes at once too: on the console it would wait until the
        // game's thread serves it. The handler (0x277c58: the status words copied into the game's stream state) runs
        // then on the main thread's gp and the bottom of its stack, as it will once registered.
        Runtime *rt = &runtime;
        libraries.sif.eeServers[kStreamService] = [rt](uint32_t command, std::span<const uint8_t> in, std::span<uint8_t> out)
        {
            const auto *main = bozo::port::kernel(rt).thread(1);
            if (!main || !main->stack)
                throw std::runtime_error("STREAM.IRX called EE service 0x12344321 before the main thread exists");
            runHandler(rt, {kStreamService, kStreamHandler, kStreamBuffer, main->gp, main->stack}, command, in, out);
        };
    }
} // namespace cod5
