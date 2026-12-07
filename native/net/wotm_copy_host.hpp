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
        // the lines, on the server's copy port (ServerConfig::copyPort, on the internal address only); the host speaks first, each side
        // proves the secret for the other's nonce (the host runs what the server says: a stranger at the server's address must not be obeyed):
        //   host:   COPYHOST <kVersion> <host nonce>
        //   server: COPYCHALLENGE <nonce> <proof(secret, "server", host nonce)>   (ERROR copy-host-off: it takes none)
        //   host:   COPYPROOF <proof(secret, "host", nonce)>   server: COPYHOST ok (ERROR copy-host-refused, and it closes)
        // and from COPYHOST ok on, each line ends with its MAC (Session):
        //   server: COPY START <id> <lobby> <NAME=value>...    the copy's environment, as the server gives its own child
        //   server: COPY STOP <id>                             SIGTERM, then SIGKILL kStopGraceMs later if it is still there
        //   server: COPY KILL <id>                             SIGKILL
        //   host:   COPY STARTED <id> <pid> | COPY FAILED <id> <why> | COPY EXIT <id> <status>
        //   either: COPY PING                                  when it has said nothing for kPingMs
        constexpr int kVersion = 1;
        constexpr int kStopGraceMs = 2000;
        // either side sends a sealed COPY PING when it has said nothing for kPingMs, and takes the other for gone after kSilenceMs of
        // nothing (a frozen machine or a link dropped without a reset is noticed in seconds, not when TCP gives up)
        constexpr int kPingMs = 2000, kSilenceMs = 6000;
        // the exit status of a copy the host could not start (as a program execve could not run), and of one whose host went away
        constexpr int kStartFailed = 127, kHostGone = -2;

        // hex HMAC-SHA1(secret, "wotm copy <who> " + nonce): `who` is the side proving ("host" or "server"), so a proof is never
        // good reflected back
        inline std::string proof(const std::string &secret, const std::string &who, const std::string &nonce);
        // compares two proofs in a time that does not depend on where they differ
        inline bool sameProof(const std::string &a, const std::string &b);
        // the variables a copy may get from the server: the game's own (WOTM_*, PS2X_*), never a loader's or the shell's
        inline bool gameVariable(const std::string &nameValue);

        // every line after the proofs (COPYHOST ok on) ends with a MAC: HMAC-SHA1 under the session's key (proof(secret, "session",
        // host nonce + " " + server nonce)) of the side sending, its count of lines sent so far and the line. Something between the two
        // (a relay at the server's address) can pass lines on or drop them, never make or replay one
        class Session
        {
        public:
            Session() = default;
            Session(const std::string &secret, const std::string &hostNonce, const std::string &serverNonce)
                : key_(proof(secret, "session", hostNonce + " " + serverNonce))
            {
            }
            // `line` with its MAC as side `who` ("host" or "server") sends it
            std::string seal(const std::string &who, const std::string &line)
            {
                return line + " " + proof(key_, who, std::to_string(sent_++) + " " + line);
            }
            // takes the MAC off a line from side `who`; false when it is not that side's next line under this key
            bool open(const std::string &who, std::string &line)
            {
                const size_t sp = line.rfind(' ');
                if (key_.empty() || sp == std::string::npos)
                    return false;
                const std::string body = line.substr(0, sp);
                if (!sameProof(line.substr(sp + 1), proof(key_, who, std::to_string(got_) + " " + body)))
                    return false;
                ++got_;
                line = body;
                return true;
            }

        private:
            std::string key_;
            uint64_t sent_ = 0, got_ = 0;
        };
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
        int pingMs = copyhost::kPingMs, silenceMs = copyhost::kSilenceMs;
        size_t maxCopies = 2;        // copies at once (a fight's and the one before it, ending); a start past it is refused
        // the VM's own watchdog: no copy run and none asked for in this long (0: never) is idleTooLong(), so a stop that never came does
        // not leave the machine billing (wotm_server --copy-host-idle runs a command then, such as a poweroff)
        int idleStopMs = 0;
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
        bool idleTooLong() const
        {
            return cfg_.idleStopMs > 0 && copies_.empty() && Clock::now() - idleSince_ >= std::chrono::milliseconds(cfg_.idleStopMs);
        }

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
        void handleLine(std::string line);
        void start(const std::vector<std::string> &w);
        bool send(const std::string &line);   // sealed; false (and the connection is lost) when it failed
        Copy *find(const std::string &id);

        CopyHostConfig cfg_;
        LineSocket link_;
        bool proven_ = false;
        copyhost::Session session_;   // the MACs of the lines after the proofs
        std::string lastWhy_;   // why the last connection was lost or refused
        Clock::time_point nextTry_{};
        Clock::time_point heard_{}, sent_{};             // the last line each way on the proven link
        Clock::time_point idleSince_ = Clock::now();     // since when no copy runs or was asked for
        std::vector<Copy> copies_;
    };

    namespace copyhost
    {
        inline std::string proof(const std::string &secret, const std::string &who, const std::string &nonce)
        {
            static const char *const hex = "0123456789abcdef";
            std::string out;
            for (const uint8_t b : voice::hmacSha1(secret, "wotm copy " + who + " " + nonce))
                out += hex[b >> 4], out += hex[b & 15u];
            return out;
        }

        inline bool gameVariable(const std::string &nameValue)
        {
            const size_t eq = nameValue.find('=');
            const std::string name = nameValue.substr(0, eq);
            return eq != std::string::npos && (name.rfind("WOTM_", 0) == 0 || name.rfind("PS2X_", 0) == 0) &&
                   name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == std::string::npos;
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
            thread_local std::random_device rd;   // unguessable: a proof for one nonce must not serve another connection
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
        const std::string mine = copyhost::nonce();
        link_.sendLine("COPYHOST " + std::to_string(copyhost::kVersion) + " " + mine);
        if (!link_.readLine(line, 2000) || line.rfind("COPYCHALLENGE ", 0) != 0)
            return lost(line.empty() ? "no challenge" : line);
        const std::vector<std::string> w = proto::words(line);   // COPYCHALLENGE <nonce> <the server's proof for mine>
        if (w.size() != 3u || !copyhost::sameProof(w[2], copyhost::proof(cfg_.secret, "server", mine)))
            return lost("the server did not prove the secret");
        link_.sendLine("COPYPROOF " + copyhost::proof(cfg_.secret, "host", w[1]));
        session_ = copyhost::Session(cfg_.secret, mine, w[1]);
        if (!link_.readLine(line, 2000) || !session_.open("server", line) || line != "COPYHOST ok")
            return lost(line.empty() ? "no answer to the proof" : line);
        proven_ = true;
        heard_ = sent_ = Clock::now();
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
        if (!copies_.empty())
            idleSince_ = Clock::now();
        for (Copy &c : copies_)
            c.process->stop(copyhost::kStopGraceMs);
        copies_.clear();
    }

    inline bool CopyHost::send(const std::string &line)
    {
        if (!link_.sendLine(session_.seal("host", line)))
        {
            lost("a send failed");
            return false;
        }
        sent_ = Clock::now();
        return true;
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
        idleSince_ = Clock::now();
        std::vector<std::string> env;
        std::string err;
        for (size_t i = 4; i < w.size(); ++i)
        {
            const std::string &e = w[i];
            if (!copyhost::gameVariable(e))
                log("copy %s: %s is not the game's, left out", id.c_str(), e.substr(0, e.find('=')).c_str());
            else if (e.rfind("WOTM_NET=", 0) == 0)   // the server says where it is from its own machine; from here it is cfg_.server
            {
                const size_t colon = e.rfind(':');
                const std::string port = colon == std::string::npos ? std::string() : e.substr(colon + 1);
                if (port.empty() || port.size() > 5u || port.find_first_not_of("0123456789") != std::string::npos)
                    err = "no port in WOTM_NET";
                else
                    env.push_back("WOTM_NET=" + cfg_.server + ":" + port);
            }
            else if (e.rfind("PS2X_CD_IMAGE=", 0) != 0)   // the disc is this machine's
                env.push_back(e);
        }
        if (!cfg_.iso.empty())
            env.push_back("PS2X_CD_IMAGE=" + cfg_.iso);
        Copy c;
        c.id = id;
        c.process = std::make_unique<ChildProcess>();
        if (err.empty() && copies_.size() >= cfg_.maxCopies)
            err = "busy (" + std::to_string(copies_.size()) + " copies run)";
        // the lobby names the log file: a lobby code only
        if (err.empty() && (find(id) || lobby.size() != 4u || lobby.find_first_not_of(proto::kCodeLetters) != std::string::npos))
            err = "bad start line";
        if (err.empty() && !c.process->start(copyhost::processSpec(cfg_.exe, cfg_.elf, cfg_.logDir, lobby, env), err))
            err = err.empty() ? "it did not start" : err;
        if (!err.empty())
        {
            log("copy %s of lobby %s did not start: %s", id.c_str(), lobby.c_str(), err.c_str());
            send("COPY FAILED " + id + " " + err);
            return;
        }
        log("copy %s of lobby %s starts (pid %ld)", id.c_str(), lobby.c_str(), c.process->pid());
        copies_.push_back(std::move(c));
        send("COPY STARTED " + id + " " + std::to_string(copies_.back().process->pid()));
    }

    inline void CopyHost::handleLine(std::string line)
    {
        if (line.rfind("ERROR", 0) == 0)   // the server's refusals carry no MAC: the worst a stranger does with one is a reconnect
            return lost(line);
        if (!session_.open("server", line))
            return lost("a line without the session's MAC");
        heard_ = Clock::now();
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
        if (now - heard_ > std::chrono::milliseconds(cfg_.silenceMs))
            return lost("the server went silent");
        if (now - sent_ >= std::chrono::milliseconds(cfg_.pingMs) && !send("COPY PING"))
            return;
        if (!copies_.empty())
            idleSince_ = now;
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
            const std::string exit = "COPY EXIT " + it->id + " " + std::to_string(it->process->exitStatus());
            it = copies_.erase(it);
            if (!send(exit))
                return;
        }
    }
}
