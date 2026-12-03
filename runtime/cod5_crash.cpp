// COD5_CRASH_TRACE=1 (debugging): a crash nothing handled prints where it happened (the executable's offsets, for nm) and
// the calls under it, unwound from the faulting thread's registers, to stderr, then ends the process: no report window,
// so headless runs end and say where. (BozoEngine's crash handler writes a report and shows a message instead.)
#include "cod5_crash.h"

#include <cstdio>
#include <cstdlib>

#if defined(_WIN32)
#include <windows.h>

namespace
{
    LONG WINAPI crashTrace(EXCEPTION_POINTERS *p)
    {
        const auto exe = reinterpret_cast<DWORD64>(GetModuleHandleW(nullptr));
        auto where = [exe](DWORD64 a)
        {
            MEMORY_BASIC_INFORMATION m;
            const bool inExe = VirtualQuery(reinterpret_cast<void *>(a), &m, sizeof m) &&
                               reinterpret_cast<DWORD64>(m.AllocationBase) == exe;
            if (inExe)
                std::fprintf(stderr, "  exe+%llx (nm address %llx)\n", (unsigned long long)(a - exe),
                             (unsigned long long)(a - exe + 0x140000000ull));
            else
                std::fprintf(stderr, "  %llx\n", (unsigned long long)a);
        };
        const EXCEPTION_RECORD &r = *p->ExceptionRecord;
        std::fprintf(stderr, "[cod5] crash %08lx on thread %lu, data address %llx, at:\n", r.ExceptionCode,
                     GetCurrentThreadId(), r.NumberParameters > 1 ? (unsigned long long)r.ExceptionInformation[1] : 0ull);
        CONTEXT c = *p->ContextRecord;
        for (int k = 0; k < 32 && c.Rip; ++k)
        {
            where(c.Rip);
            DWORD64 base = 0;
            if (PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &base, nullptr))
            {
                void *handlerData = nullptr;
                DWORD64 frame = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &handlerData, &frame, nullptr);
            }
            else
            {
                c.Rip = *reinterpret_cast<DWORD64 *>(c.Rsp);
                c.Rsp += 8;
            }
        }
        std::fflush(stderr);
        TerminateProcess(GetCurrentProcess(), 3);
        return EXCEPTION_EXECUTE_HANDLER;
    }
} // namespace

namespace cod5
{
    void installCrashTrace()
    {
        if (const char *e = std::getenv("COD5_CRASH_TRACE"); e && *e == '1')
            SetUnhandledExceptionFilter(crashTrace);
    }
} // namespace cod5
#else
namespace cod5
{
    void installCrashTrace() {}
} // namespace cod5
#endif
