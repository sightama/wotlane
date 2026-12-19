// ABOUTME: The game thread's scheduling class on the host (WOTM_GAME_THREAD=interactive: the server copy's game thread asks for the
// ABOUTME: interactive class, so a loaded machine keeps running it at full speed) and the calling thread's own CPU time.
#pragma once

#include <cstring>
#include <ctime>

#if defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace wotm::threadclass
{
enum class Want
{
    Default,
    Interactive
};
// WOTM_GAME_THREAD: "interactive" asks for the interactive class; anything else (or unset) leaves the thread as the host made it
inline Want wantFrom(const char *e) { return e && std::strcmp(e, "interactive") == 0 ? Want::Interactive : Want::Default; }

// Asks the host for `w` on the calling thread. Returns what happened, for the log line, or nullptr when nothing was asked. macOS: the
// user-interactive QoS class (the scheduler keeps such a thread on a performance core and ahead of default work); Linux: nice -10 for
// the thread, which needs CAP_SYS_NICE (else refused, and the thread keeps its class)
inline const char *apply(Want w)
{
    if (w != Want::Interactive)
        return nullptr;
#if defined(__APPLE__)
    return pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) == 0 ? "the user-interactive QoS class" : "refused";
#elif defined(__linux__)
    return setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), -10) == 0 ? "nice -10" : "refused (no CAP_SYS_NICE)";
#else
    return "not supported on this host";
#endif
}

// The calling thread's CPU time (user and system), in ms; 0 where the host cannot tell
inline double threadCpuMs()
{
#if defined(CLOCK_THREAD_CPUTIME_ID) && !defined(__EMSCRIPTEN__)
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<double>(t.tv_sec) * 1000.0 + static_cast<double>(t.tv_nsec) / 1e6;
#else
    return 0.0;
#endif
}
}
