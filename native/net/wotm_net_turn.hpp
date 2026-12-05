// ABOUTME: Voice chat's relay credentials from Cloudflare's TURN API, for wotm_server: minted for one member and revoked when it leaves,
// ABOUTME: with curl on a thread of its own (the key's secret goes to curl on stdin, never on a command line or in a log).
#pragma once

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <initializer_list>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <pthread.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace wotm_net::turn
{
    constexpr int kCurlTimeoutS = 15;    // the most one request may take

    struct Credential
    {
        std::string user, password;
        std::vector<std::string> urls;   // turn: and turns: only (relay only)
    };

    // the answer to one mint: its ticket, and the credential or why there is none
    struct Minted
    {
        uint64_t ticket = 0;
        std::optional<Credential> cred;
        std::string err;
    };

    namespace detail
    {
        // the JSON string starting at s[i] (a quote), its escapes undone for \" and \\; npos-safe; `i` ends after it
        inline std::optional<std::string> readString(const std::string &s, size_t &i)
        {
            if (i >= s.size() || s[i] != '"')
                return std::nullopt;
            std::string out;
            for (++i; i < s.size(); ++i)
            {
                if (s[i] == '\\' && i + 1 < s.size())
                    out += s[++i];
                else if (s[i] == '"')
                {
                    ++i;
                    return out;
                }
                else
                    out += s[i];
            }
            return std::nullopt;
        }

        inline void skipSpace(const std::string &s, size_t &i)
        {
            while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i])))
                ++i;
        }

        // the value of "key" in the object text `obj`: a string, or an array of strings (each one string); empty when absent
        inline std::vector<std::string> strings(const std::string &obj, const std::string &key)
        {
            const size_t k = obj.find("\"" + key + "\"");
            if (k == std::string::npos)
                return {};
            size_t i = k + key.size() + 2;
            skipSpace(obj, i);
            if (i >= obj.size() || obj[i] != ':')
                return {};
            ++i;
            skipSpace(obj, i);
            std::vector<std::string> out;
            if (i < obj.size() && obj[i] == '"')
            {
                if (auto v = readString(obj, i))
                    out.push_back(*v);
                return out;
            }
            if (i >= obj.size() || obj[i] != '[')
                return {};
            for (++i;;)
            {
                skipSpace(obj, i);
                if (i >= obj.size() || obj[i] == ']')
                    return out;
                auto v = readString(obj, i);
                if (!v)
                    return {};
                out.push_back(*v);
                skipSpace(obj, i);
                if (i < obj.size() && obj[i] == ',')
                    ++i;
            }
        }

        // one word of printable characters with no comma (the lobby line joins the URLs with commas)
        inline bool plainWord(const std::string &s)
        {
            return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c > ' ' && c < 0x7f && c != ','; });
        }
    }

    // Cloudflare's answer to generate-ice-servers: {"iceServers": [{"urls": [...]}, {"urls": [...], "username": ..., "credential": ...}]}.
    // The first entry with a user name, a credential and TURN URLs, its STUN URLs left out; nothing when there is none
    inline std::optional<Credential> parseIceServers(const std::string &json)
    {
        const size_t list = json.find("\"iceServers\"");
        if (list == std::string::npos)
            return std::nullopt;
        // each {...} inside the list (the entries hold no nested objects)
        for (size_t at = json.find('{', list); at != std::string::npos; at = json.find('{', at + 1))
        {
            const size_t end = json.find('}', at);
            if (end == std::string::npos)
                break;
            const std::string obj = json.substr(at, end - at + 1);
            const auto user = detail::strings(obj, "username"), pass = detail::strings(obj, "credential");
            if (user.size() != 1 || pass.size() != 1 || !detail::plainWord(user[0]) || !detail::plainWord(pass[0]))
                continue;
            Credential c{user[0], pass[0], {}};
            bool bad = false;
            for (const std::string &u : detail::strings(obj, "urls"))
            {
                if (u.rfind("turn:", 0) != 0 && u.rfind("turns:", 0) != 0)
                    continue;
                bad = bad || !detail::plainWord(u);
                c.urls.push_back(u);
            }
            if (!bad && !c.urls.empty())
                return c;
        }
        return std::nullopt;
    }

    inline bool configWord(const std::string &s)
    {
        return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.'; });
    }

    // the two URLs a page gets: TURN over UDP on 3478 and TURN over TLS on 443 (it gets through networks that let only HTTPS out); the
    // first two when those are not there. Each URL costs a page an allocation and a candidate per link
    inline std::vector<std::string> preferredUrls(const std::vector<std::string> &urls)
    {
        std::vector<std::string> out;
        for (const std::string &u : urls)
            if (u.rfind("turn:", 0) == 0 && u.find(":3478?transport=udp") != std::string::npos)
            {
                out.push_back(u);
                break;
            }
        for (const std::string &u : urls)
            if (u.rfind("turns:", 0) == 0 && u.find(":443?transport=tcp") != std::string::npos)
            {
                out.push_back(u);
                break;
            }
        if (out.size() == 2u)
            return out;
        return std::vector<std::string>(urls.begin(), urls.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(urls.size(), 2u)));
    }

    // curl's config (read from stdin) for one POST to <api>/v1/turn/keys/<key id>/credentials/<path> with the key's secret as the
    // bearer token and `json` as the body (none when empty). Empty when the key id, the secret or `path`'s words are not plain words
    // (a quote in one could end a value early) or the API address has a quote or a space
    inline std::string requestConfig(const std::string &api, const std::string &keyId, const std::string &token, const std::string &path,
                                     const std::string &json)
    {
        if (!configWord(keyId) || !configWord(token) || api.empty() || api.find_first_of("\" \\\n") != std::string::npos)
            return {};
        std::string out = "url = \"" + api + "/v1/turn/keys/" + keyId + "/credentials/" + path + "\"\n"
                          "request = \"POST\"\n"
                          "header = \"Authorization: Bearer " + token + "\"\n";
        if (!json.empty())
        {
            std::string quoted;
            for (char c : json)
                quoted += c == '"' ? std::string("\\\"") : std::string(1, c);
            out += "header = \"Content-Type: application/json\"\n"
                   "data = \"" + quoted + "\"\n";
        }
        return out + "silent\n"
                     "max-time = " + std::to_string(kCurlTimeoutS) + "\n"
                     "write-out = \"\\n%{http_code}\"\n";
    }

    // a fresh credential good for `ttlS`: generate-ice-servers with {"ttl": <ttlS>}
    inline std::string mintConfig(const std::string &api, const std::string &keyId, const std::string &token, int ttlS)
    {
        return requestConfig(api, keyId, token, "generate-ice-servers", "{\"ttl\": " + std::to_string(ttlS) + "}");
    }

    // the credential `user` stops working: <user>/revoke
    inline std::string revokeConfig(const std::string &api, const std::string &keyId, const std::string &token, const std::string &user)
    {
        if (!configWord(user))
            return {};
        return requestConfig(api, keyId, token, user + "/revoke", "");
    }

    // curl's arguments: -q first, so no .curlrc of the service's user (one with trace, say) adds to the request, then the config on stdin
    inline std::vector<std::string> curlArgs() { return {"curl", "-q", "--config", "-"}; }

    // Runs curl with `config` on its stdin; its stdout in `out`. False (and why in `err`) when it could not run or failed
    inline bool runCurl(const std::string &config, std::string &out, std::string &err)
    {
#ifdef _WIN32
        (void)config, (void)out;
        err = "Cloudflare TURN credentials need curl, which this Windows build does not run";
        return false;
#else
        // a write to curl's stdin after it died must not kill the server: SIGPIPE is held for this thread while curl runs
        sigset_t pipeSig, old;
        sigemptyset(&pipeSig);
        sigaddset(&pipeSig, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &pipeSig, &old);
        int in[2] = {-1, -1}, outp[2] = {-1, -1};
        bool ok = false;
        if (pipe(in) == 0 && pipe(outp) == 0)
        {
            posix_spawn_file_actions_t fa;
            posix_spawn_file_actions_init(&fa);
            posix_spawn_file_actions_adddup2(&fa, in[0], 0);
            posix_spawn_file_actions_adddup2(&fa, outp[1], 1);
            posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
            for (int fd : {in[0], in[1], outp[0], outp[1]})
                posix_spawn_file_actions_addclose(&fa, fd);
            std::vector<std::string> args = curlArgs();
            std::vector<char *> argv;
            for (std::string &a : args)
                argv.push_back(a.data());
            argv.push_back(nullptr);
            pid_t pid = 0;
            const int spawned = posix_spawnp(&pid, "curl", &fa, nullptr, argv.data(), environ);
            posix_spawn_file_actions_destroy(&fa);
            close(in[0]), close(outp[1]);
            in[0] = outp[1] = -1;
            if (spawned != 0)
                err = "could not run curl";
            else
            {
                size_t done = 0;
                while (done < config.size())
                {
                    const ssize_t n = write(in[1], config.data() + done, config.size() - done);
                    if (n <= 0)
                        break;
                    done += static_cast<size_t>(n);
                }
                close(in[1]);
                in[1] = -1;
                char buf[4096];
                for (ssize_t n; (n = read(outp[0], buf, sizeof buf)) > 0;)
                    out.append(buf, static_cast<size_t>(n));
                int status = 0;
                while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
                {
                }
                ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
                if (!ok)
                    err = "curl failed (exit " + std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1) + ")";
            }
        }
        else
            err = "could not make a pipe for curl";
        for (int fd : {in[0], in[1], outp[0], outp[1]})
            if (fd >= 0)
                close(fd);
        sigset_t pending;
        sigpending(&pending);
        if (sigismember(&pending, SIGPIPE))
        {
            int sig = 0;
            sigwait(&pipeSig, &sig);   // the held SIGPIPE is taken here, never delivered
        }
        pthread_sigmask(SIG_SETMASK, &old, nullptr);
        return ok;
#endif
    }

    // Runs one request with `config` (requestConfig); its HTTP code and body. False (and why in `err`, which never holds the secret) when
    // curl could not run or the code is none of `ok`
    inline bool request(const std::string &config, std::initializer_list<const char *> ok, std::string &body, std::string &err)
    {
        if (config.empty())
        {
            err = "the Cloudflare TURN key id, secret or user name is not a plain word";
            return false;
        }
        std::string out;
        if (!runCurl(config, out, err))
            return false;
        const size_t nl = out.rfind('\n');
        const std::string code = nl == std::string::npos ? out : out.substr(nl + 1);
        body = nl == std::string::npos ? "" : out.substr(0, nl);
        if (std::none_of(ok.begin(), ok.end(), [&](const char *c) { return code == c; }))
        {
            std::string shown = body.substr(0, 200);
            std::replace(shown.begin(), shown.end(), '\n', ' ');
            err = "Cloudflare answered HTTP " + code + ": " + shown;
            return false;
        }
        return true;
    }

    // One credential from Cloudflare (`api`: https://rtc.live.cloudflare.com), good for `ttlS`; nothing (and why in `err`) on failure
    inline std::optional<Credential> fetch(const std::string &api, const std::string &keyId, const std::string &token, int ttlS, std::string &err)
    {
        std::string body;
        if (!request(mintConfig(api, keyId, token, ttlS), {"201", "200"}, body, err))
            return std::nullopt;
        auto c = parseIceServers(body);
        if (!c)
            err = "Cloudflare's answer has no TURN credential";
        return c;
    }

    // The credential `user` stops working (Cloudflare: 204 No Content); false (and why in `err`) on failure
    inline bool revoke(const std::string &api, const std::string &keyId, const std::string &token, const std::string &user, std::string &err)
    {
        std::string body;
        return request(revokeConfig(api, keyId, token, user), {"204", "200"}, body, err);
    }

    // Mints and revokes credentials on a thread of its own, so the server's thread never waits on Cloudflare: mint() returns a ticket and
    // its answer comes back through takeMinted(); revoke() runs once its delay is over (a renewal's old credential keeps working while
    // the page's links move to the fresh one)
    class CloudflareTurn
    {
    public:
        using Clock = std::chrono::steady_clock;
        // `log` gets a line on each failure (never the secret or a credential)
        CloudflareTurn(std::string api, std::string keyId, std::string token, int ttlS, std::function<void(const std::string &)> log)
            : api_(std::move(api)), keyId_(std::move(keyId)), token_(std::move(token)), ttlS_(ttlS), log_(std::move(log))
        {
            thread_ = std::thread([this] { loop(); });
        }
        ~CloudflareTurn()
        {
            {
                std::lock_guard<std::mutex> lk(mu_);
                stop_ = true;
            }
            cv_.notify_all();
            thread_.join();
        }

        uint64_t mint()
        {
            std::lock_guard<std::mutex> lk(mu_);
            mints_.push_back(++nextTicket_);
            cv_.notify_all();
            return nextTicket_;
        }

        void revoke(const std::string &user, std::chrono::milliseconds delay)
        {
            std::lock_guard<std::mutex> lk(mu_);
            revokes_.push_back({Clock::now() + delay, user});
            cv_.notify_all();
        }

        // the mints answered since the last call, in the order they were asked for
        std::vector<Minted> takeMinted()
        {
            std::lock_guard<std::mutex> lk(mu_);
            std::vector<Minted> out;
            out.swap(minted_);
            return out;
        }

    private:
        struct Revoke
        {
            Clock::time_point at;
            std::string user;
        };

        void loop()
        {
            std::unique_lock<std::mutex> lk(mu_);
            while (!stop_)
            {
                if (!mints_.empty())
                {
                    const uint64_t ticket = mints_.front();
                    mints_.erase(mints_.begin());
                    lk.unlock();
                    Minted m{ticket, std::nullopt, {}};
                    m.cred = fetch(api_, keyId_, token_, ttlS_, m.err);
                    if (!m.cred && log_)
                        log_("voice: Cloudflare TURN credential failed: " + m.err);
                    lk.lock();
                    minted_.push_back(std::move(m));
                    continue;
                }
                const auto due = std::find_if(revokes_.begin(), revokes_.end(), [](const Revoke &r) { return r.at <= Clock::now(); });
                if (due != revokes_.end())
                {
                    const std::string user = due->user;
                    revokes_.erase(due);
                    lk.unlock();
                    std::string err;
                    if (!turn::revoke(api_, keyId_, token_, user, err) && log_)
                        log_("voice: Cloudflare TURN revoke failed: " + err);
                    lk.lock();
                    continue;
                }
                auto wake = Clock::now() + std::chrono::seconds(1);
                for (const Revoke &r : revokes_)
                    wake = std::min(wake, r.at);
                const size_t queued = revokes_.size();   // a revoke queued meanwhile may be due sooner than `wake`
                cv_.wait_until(lk, wake, [this, queued] { return stop_ || !mints_.empty() || revokes_.size() != queued; });
            }
        }

        std::string api_, keyId_, token_;
        int ttlS_;
        std::function<void(const std::string &)> log_;
        std::mutex mu_;
        std::condition_variable cv_;
        bool stop_ = false;
        uint64_t nextTicket_ = 0;
        std::vector<uint64_t> mints_;
        std::vector<Minted> minted_;
        std::vector<Revoke> revokes_;
        std::thread thread_;
    };
}
