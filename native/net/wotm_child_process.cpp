// ABOUTME: A child process the server starts and stops (wotm_child_process.hpp): fork and execve with the environment, folder and log
// ABOUTME: given; waitpid without waiting to see whether it still runs; SIGTERM then SIGKILL to stop it.
#include "wotm_child_process.hpp"

#if defined(_WIN32) || defined(__EMSCRIPTEN__)

namespace wotm_net
{
    bool ChildProcess::start(const Spec &, std::string &err)
    {
        err = "starting a child process is not supported on this platform";
        return false;
    }
    bool ChildProcess::running() { return false; }
    void ChildProcess::stop(int) {}
    void ChildProcess::terminate() {}
}

#else

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace wotm_net
{
    namespace
    {
        int statusOf(int raw) { return WIFEXITED(raw) ? WEXITSTATUS(raw) : WIFSIGNALED(raw) ? 128 + WTERMSIG(raw) : -1; }
    }

    bool ChildProcess::start(const Spec &s, std::string &err)
    {
        if (running())
        {
            err = "it is already running";
            return false;
        }
        struct stat st{};
        if (::stat(s.program.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || ::access(s.program.c_str(), X_OK) != 0)
        {
            err = "no executable at " + s.program;
            return false;
        }
        // everything the child uses is built before fork: between fork and execve it may only make system calls. The program is named
        // from this process's folder, the child runs in s.dir
        const std::string program = std::filesystem::absolute(s.program).string();
        const long openMax = std::min(::sysconf(_SC_OPEN_MAX) > 0 ? ::sysconf(_SC_OPEN_MAX) : 1024L, 65536L);
        std::vector<char *> argv{const_cast<char *>(program.c_str())}, envp;
        for (const std::string &a : s.args)
            argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        for (const std::string &e : s.env)
            envp.push_back(const_cast<char *>(e.c_str()));
        envp.push_back(nullptr);
        const char *log = s.log.empty() ? "/dev/null" : s.log.c_str();
        const pid_t pid = ::fork();
        if (pid < 0)
        {
            err = std::string("fork failed: ") + std::strerror(errno);
            return false;
        }
        if (pid == 0)
        {
            const int out = ::open(log, O_WRONLY | O_CREAT | O_TRUNC, 0644), in = ::open("/dev/null", O_RDONLY);
            if (out >= 0)
                ::dup2(out, 1), ::dup2(out, 2);
            if (in >= 0)
                ::dup2(in, 0);
            // none of the server's descriptors (its listening sockets, its players' connections) stays open in the child
            for (long fd = 3; fd < openMax; ++fd)
                ::close(static_cast<int>(fd));
            if (!s.dir.empty() && ::chdir(s.dir.c_str()) != 0)
                ::_exit(126);
            ::execve(program.c_str(), argv.data(), envp.data());
            ::_exit(127);
        }
        pid_ = pid;
        status_ = -1;
        return true;
    }

    bool ChildProcess::running()
    {
        if (pid_ <= 0)
            return false;
        int raw = 0;
        const pid_t r = ::waitpid(static_cast<pid_t>(pid_), &raw, WNOHANG);
        if (r == 0)
            return true;
        status_ = r == static_cast<pid_t>(pid_) ? statusOf(raw) : -1;
        pid_ = -1;
        return false;
    }

    void ChildProcess::terminate()
    {
        if (running())
            ::kill(static_cast<pid_t>(pid_), SIGTERM);
    }

    void ChildProcess::stop(int graceMs)
    {
        if (!running())
            return;
        ::kill(static_cast<pid_t>(pid_), SIGTERM);
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(graceMs);
        while (running() && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!running())
            return;
        ::kill(static_cast<pid_t>(pid_), SIGKILL);
        int raw = 0;
        if (::waitpid(static_cast<pid_t>(pid_), &raw, 0) == static_cast<pid_t>(pid_))
            status_ = statusOf(raw);
        pid_ = -1;
    }
}

#endif
