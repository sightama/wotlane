// ABOUTME: A child process the server starts and stops (its own headless copy of a world fight): program, arguments, environment,
// ABOUTME: folder and log file; whether it still runs and how it ended. POSIX only: on Windows and in the browser start() refuses.
#pragma once

#include <string>
#include <vector>

namespace wotm_net
{
    // a process the server watches and stops: its own child (ChildProcess), or a copy a copy host runs on another machine
    // (wotm_copy_host.hpp, RemoteCopy)
    class Process
    {
    public:
        virtual ~Process() = default;
        // false once it ended
        virtual bool running() = 0;
        // how it ended: its exit code, or 128 + the signal that ended it; -1 while it runs or if it never started
        virtual int exitStatus() const = 0;
        virtual long pid() const = 0;
        // asks it to end (SIGTERM) and returns at once; running() tells when it has
        virtual void terminate() = 0;
        // SIGTERM, then SIGKILL if it has not ended after graceMs
        virtual void stop(int graceMs = 2000) = 0;
    };

    class ChildProcess : public Process
    {
    public:
        struct Spec
        {
            std::string program;             // the executable's path
            std::vector<std::string> args;   // after the program's own name
            std::vector<std::string> env;    // its whole environment, "NAME=value" (nothing of the server's is passed on)
            std::string dir;                 // the folder it runs in ("": the server's)
            std::string log;                 // its standard output and error go to this file, truncated ("": nowhere)
            bool captureOutput = false;      // when true and log is empty, stdout+stderr are captured non-blockingly into output() (capped at 4 KB)
        };

        ChildProcess() = default;
        ~ChildProcess() override;
        ChildProcess(const ChildProcess &) = delete;
        ChildProcess &operator=(const ChildProcess &) = delete;

        // false with `err` when the program is not an executable file or the process could not be made
        bool start(const Spec &s, std::string &err);
        // false once it ended; reaps it without waiting (call it now and then, so no zombie stays)
        bool running() override;
        // how it ended: its exit code, or 128 + the signal that ended it; -1 while it runs or if it never started
        int exitStatus() const override { return status_; }
        long pid() const override { return pid_; }
        const std::string &output() const { return output_; }
        // SIGTERM, then SIGKILL if it has not ended after graceMs; returns once it has ended
        void stop(int graceMs = 2000) override;
        // asks it to end (SIGTERM) and returns at once; running() tells when it has
        void terminate() override;
        // sends SIGKILL and returns at once; running() reaps it without blocking
        void killNow();

    private:
        void drainOutput();
        void closeOutput();
        long pid_ = -1;
        int status_ = -1;
        int outFd_ = -1;
        std::string output_;
    };
}
