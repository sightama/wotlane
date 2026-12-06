// ABOUTME: A child process the server starts and stops (its own headless copy of a world fight): program, arguments, environment,
// ABOUTME: folder and log file; whether it still runs and how it ended. POSIX only: on Windows and in the browser start() refuses.
#pragma once

#include <string>
#include <vector>

namespace wotm_net
{
    class ChildProcess
    {
    public:
        struct Spec
        {
            std::string program;             // the executable's path
            std::vector<std::string> args;   // after the program's own name
            std::vector<std::string> env;    // its whole environment, "NAME=value" (nothing of the server's is passed on)
            std::string dir;                 // the folder it runs in ("": the server's)
            std::string log;                 // its standard output and error go to this file, truncated ("": nowhere)
        };

        ChildProcess() = default;
        ~ChildProcess() { stop(); }
        ChildProcess(const ChildProcess &) = delete;
        ChildProcess &operator=(const ChildProcess &) = delete;

        // false with `err` when the program is not an executable file or the process could not be made
        bool start(const Spec &s, std::string &err);
        // false once it ended; reaps it without waiting (call it now and then, so no zombie stays)
        bool running();
        // how it ended: its exit code, or 128 + the signal that ended it; -1 while it runs or if it never started
        int exitStatus() const { return status_; }
        long pid() const { return pid_; }
        // SIGTERM, then SIGKILL if it has not ended after graceMs; returns once it has ended
        void stop(int graceMs = 2000);
        // asks it to end (SIGTERM) and returns at once; running() tells when it has
        void terminate();

    private:
        long pid_ = -1;
        int status_ = -1;
    };
}
