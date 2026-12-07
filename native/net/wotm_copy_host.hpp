// ABOUTME: The copy host: runs the server's copy of every world fight on another machine than wotm_server (wotm_server --copy-host). It
// ABOUTME: dials the server, proves a shared secret, starts and stops the copies it is told to and reports how they end. Header only.
#pragma once

#include "wotm_child_process.hpp"
#include "wotm_net_proto.hpp"
#include "wotm_net_socket.hpp"
#include "wotm_net_voice.hpp"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace wotm_net
{
    namespace copyhost
    {
        // the lines, on the server's TCP lobby port (never a browser's WebSocket); the host speaks first:
        //   host:   COPYHOST <kVersion>                        server: COPYCHALLENGE <nonce> (ERROR copy-host-off: it takes none)
        //   host:   COPYPROOF <proof(secret, nonce)>           server: COPYHOST ok (ERROR copy-host-refused, and it closes)
        //   server: COPY START <id> <lobby> <NAME=value>...    the copy's environment, as the server gives its own child
        //   server: COPY STOP <id>                             SIGTERM, then SIGKILL kStopGraceMs later if it is still there
        //   server: COPY KILL <id>                             SIGKILL
        //   host:   COPY STARTED <id> <pid> | COPY FAILED <id> <why> | COPY EXIT <id> <status>
        constexpr int kVersion = 1;
        constexpr int kStopGraceMs = 2000;
        // the exit status of a copy the host could not start (as a program execve could not run), and of one whose host went away
        constexpr int kStartFailed = 127, kHostGone = -2;

        // hex HMAC-SHA1(secret, "wotm copy host " + nonce)
        inline std::string proof(const std::string &secret, const std::string &nonce);
        // compares two proofs in a time that does not depend on where they differ
        inline bool sameProof(const std::string &a, const std::string &b);
        // a fresh unguessable nonce (32 hex digits)
        inline std::string nonce();
        // the copy's process: the game `exe` on the ELF `elf`, run in the ELF's folder (mods/, saves) with `env`, its output to
        // <logDir>/copy-<lobby>.log, the fight before's kept as copy-<lobby>.prev.log (logDir "": nowhere)
        inline ChildProcess::Spec processSpec(const std::string &exe, const std::string &elf, const std::string &logDir, const std::string &lobby,
                                       std::vector<std::string> env);
    }

    // the server's view of a copy a copy host runs: its state comes from the host's lines (Server), its stops go to the host as lines
    class RemoteCopy : public Process
    {
    public:
        struct State
        {
            bool running = true;
            int status = -1;
            long pid = -1;
        };
        using Send = std::function<void(const std::string &line)>;
        RemoteCopy(std::string id, std::shared_ptr<State> state, Send send) : id_(std::move(id)), state_(std::move(state)), send_(std::move(send)) {}

        bool running() override { return state_->running; }
        int exitStatus() const override { return state_->running ? -1 : state_->status; }
        long pid() const override { return state_->pid; }
        void terminate() override
        {
            if (state_->running)
                send_("COPY STOP " + id_);
        }
        // the host waits copyhost::kStopGraceMs itself before its SIGKILL; graceMs 0 kills at once
        void stop(int graceMs = 2000) override
        {
            if (state_->running)
                send_((graceMs > 0 ? "COPY STOP " : "COPY KILL ") + id_);
        }

    private:
        std::string id_;
        std::shared_ptr<State> state_;
        Send send_;
    };

    struct CopyHostConfig
    {
        std::string server;          // wotm_server's address (its internal one); the copies' WOTM_NET is pointed there too
        uint16_t port = 0;           // its lobby (TCP) and match (UDP) port
        std::string secret;          // the same as wotm_server's --copy-secret-file
        std::string exe, elf, iso;   // the game, its ELF and the disc image on this machine
        std::string logDir;          // each copy's output, as wotm_server --sim-log
        int retryMs = 2000;          // a lost or refused connection is tried again this often
        bool log = true;
    };

    class CopyHost
    {
    public:
        explicit CopyHost(CopyHostConfig c);
        ~CopyHost();   // every copy still running is stopped
        CopyHost(const CopyHost &) = delete;
        CopyHost &operator=(const CopyHost &) = delete;

        // connects (again) when it is not, reads the server's lines, starts and stops copies and reports the ones that ended; waits up
        // to `ms` for the server
        void poll(int ms);
        // the server took its proof
        bool connected() const { return proven_; }
        size_t running() const { return copies_.size(); }

    private:
        using Clock = std::chrono::steady_clock;
        struct Copy
        {
            std::string id;
            std::unique_ptr<ChildProcess> process;
            bool asked = false;      // sent SIGTERM; killed at killAt if it is still there
            Clock::time_point killAt{};
        };
        void log(const char *fmt, ...);
        void connect();
        void lost(const std::string &why);
        void handleLine(const std::string &line);
        void start(const std::vector<std::string> &w);
        Copy *find(const std::string &id);

        CopyHostConfig cfg_;
        LineSocket link_;
        bool proven_ = false;
        std::string lastWhy_;   // why the last connection was lost or refused
        Clock::time_point nextTry_{};
        std::vector<Copy> copies_;
    };

    namespace copyhost
    {
        inline std::string proof(const std::string &secret, const std::string &nonce)
        {
            static const char *const hex = "0123456789abcdef";
            std::string out;
            for (const uint8_t b : voice::hmacSha1(secret, "wotm copy host " + nonce))
                out += hex[b >> 4], out += hex[b & 15u];
            return out;
        }

        inline bool sameProof(const std::string &a, const std::string &b)
        {
            if (a.size() != b.size())
                return false;
            unsigned diff = 0;
            for (size_t i = 0; i < a.size(); ++i)
                diff |= static_cast<unsigned>(static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]));
            return diff == 0;
        }

        inline std::string nonce()
        {
            static std::random_device rd;   // unguessable: a proof for one nonce must not serve another connection
            static const char *const hex = "0123456789abcdef";
            std::string t;
            for (int i = 0; i < 4; ++i)
                for (uint32_t v = rd(), k = 0; k < 8; ++k, v >>= 4)
                    t += hex[v & 15u];
            return t;
        }

        inline ChildProcess::Spec processSpec(const std::string &exe, const std::string &elf, const std::string &logDir, const std::string &lobby,
                                       std::vector<std::string> env)
        {
            ChildProcess::Spec spec;
            spec.program = exe;
            spec.args = {elf};
            spec.env = std::move(env);
            spec.dir = std::filesystem::path(elf).parent_path().string();   // the game runs in its discroot (mods/, saves)
            if (!logDir.empty())
            {
                std::error_code ec;
                const std::filesystem::path log = std::filesystem::path(logDir) / ("copy-" + lobby + ".log");
                std::filesystem::create_directories(log.parent_path(), ec);
                std::filesystem::rename(log, std::filesystem::path(logDir) / ("copy-" + lobby + ".prev.log"), ec);   // the fight before stays
                spec.log = log.string();
            }
            return spec;
        }
    }

    inline CopyHost::CopyHost(CopyHostConfig c) : cfg_(std::move(c))
    {
        // the copies run in the ELF's folder: the files they are given are named from the host's folder
        for (std::string *path : {&cfg_.elf, &cfg_.iso, &cfg_.logDir})
            if (!path->empty())
                *path = std::filesystem::absolute(*path).string();
    }

    inline CopyHost::~CopyHost()
    {
        for (Copy &c : copies_)
            c.process->stop(copyhost::kStopGraceMs);
    }

    inline void CopyHost::log(const char *fmt, ...)
    {
        if (!cfg_.log)
            return;
        va_list ap;
        va_start(ap, fmt);
        std::printf("[copy host] ");
        std::vprintf(fmt, ap);
        std::printf("\n");
        std::fflush(stdout);
        va_end(ap);
    }

    inline void CopyHost::connect()
    {
        nextTry_ = Clock::now() + std::chrono::milliseconds(cfg_.retryMs);
        std::string line;
        if (!link_.connect(cfg_.server, cfg_.port, 2000))
            return;
        link_.sendLine("COPYHOST " + std::to_string(copyhost::kVersion));
        if (!link_.readLine(line, 2000) || line.rfind("COPYCHALLENGE ", 0) != 0)
            return lost(line.empty() ? "no challenge" : line);
        link_.sendLine("COPYPROOF " + copyhost::proof(cfg_.secret, line.substr(std::string("COPYCHALLENGE ").size())));
        if (!link_.readLine(line, 2000) || line != "COPYHOST ok")
            return lost(line.empty() ? "no answer to the proof" : line);
        proven_ = true;
        log("connected to %s:%u", cfg_.server.c_str(), cfg_.port);
    }

    inline void CopyHost::lost(const std::string &why)
    {
        if (why != lastWhy_)   // a server that keeps refusing is logged once, not every retry
            log("no connection to %s:%u: %s", cfg_.server.c_str(), cfg_.port, why.c_str());
        lastWhy_ = why;
        link_.close();
        proven_ = false;
        // a copy whose server went away has no fight left to follow
        for (Copy &c : copies_)
            c.process->stop(copyhost::kStopGraceMs);
        copies_.clear();
    }

    inline CopyHost::Copy *CopyHost::find(const std::string &id)
    {
        const auto it = std::find_if(copies_.begin(), copies_.end(), [&](const Copy &c) { return c.id == id; });
        return it == copies_.end() ? nullptr : &*it;
    }

    inline void CopyHost::start(const std::vector<std::string> &w)
    {
        // COPY START <id> <lobby> <NAME=value>...
        const std::string &id = w[2], &lobby = w[3];
        std::vector<std::string> env;
        for (size_t i = 4; i < w.size(); ++i)
        {
            const std::string &e = w[i];
            if (e.rfind("WOTM_NET=", 0) == 0)   // the server says where it is from its own machine; from here it is cfg_.server
                env.push_back("WOTM_NET=" + cfg_.server + e.substr(e.rfind(':')));
            else if (e.rfind("PS2X_CD_IMAGE=", 0) != 0)   // the disc is this machine's
                env.push_back(e);
        }
        if (!cfg_.iso.empty())
            env.push_back("PS2X_CD_IMAGE=" + cfg_.iso);
        Copy c;
        c.id = id;
        c.process = std::make_unique<ChildProcess>();
        std::string err;
        // the lobby names the log file: a lobby code only
        if (find(id) || lobby.size() != 4u || lobby.find_first_not_of(proto::kCodeLetters) != std::string::npos)
            err = "bad start line";
        else if (!c.process->start(copyhost::processSpec(cfg_.exe, cfg_.elf, cfg_.logDir, lobby, env), err))
            err = err.empty() ? "it did not start" : err;
        if (!err.empty())
        {
            log("copy %s of lobby %s did not start: %s", id.c_str(), lobby.c_str(), err.c_str());
            link_.sendLine("COPY FAILED " + id + " " + err);
            return;
        }
        log("copy %s of lobby %s starts (pid %ld)", id.c_str(), lobby.c_str(), c.process->pid());
        link_.sendLine("COPY STARTED " + id + " " + std::to_string(c.process->pid()));
        copies_.push_back(std::move(c));
    }

    inline void CopyHost::handleLine(const std::string &line)
    {
        const std::vector<std::string> w = proto::words(line);
        if (w.size() >= 4 && w[0] == "COPY" && w[1] == "START")
            start(w);
        else if (w.size() >= 3 && w[0] == "COPY" && (w[1] == "STOP" || w[1] == "KILL"))
        {
            if (Copy *c = find(w[2]); c && w[1] == "KILL")
                c->process->stop(0);
            else if (c && !c->asked)
            {
                c->process->terminate();
                c->asked = true;
                c->killAt = Clock::now() + std::chrono::milliseconds(copyhost::kStopGraceMs);
            }
        }
        else if (w.size() >= 1 && w[0] == "ERROR")
            lost(line);
    }

    inline void CopyHost::poll(int ms)
    {
        if (!link_.open())
        {
            if (proven_ || !copies_.empty())
                lost("the connection closed");
            if (Clock::now() >= nextTry_)
                connect();
            if (!link_.open())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(std::max(1, ms)));
                return;
            }
        }
        link_.waitReadable(ms);
        const bool alive = link_.pump();
        std::string line;
        while (link_.open() && link_.nextLine(line))
            handleLine(line);
        if (!alive || !link_.open())
            return lost("the connection closed");
        const Clock::time_point now = Clock::now();
        for (auto it = copies_.begin(); it != copies_.end();)
        {
            if (it->asked && now >= it->killAt && it->process->running())
                it->process->stop(0);
            if (it->process->running())
            {
                ++it;
                continue;
            }
            log("copy %s ended (exit status %d)", it->id.c_str(), it->process->exitStatus());
            link_.sendLine("COPY EXIT " + it->id + " " + std::to_string(it->process->exitStatus()));
            it = copies_.erase(it);
        }
    }
}
