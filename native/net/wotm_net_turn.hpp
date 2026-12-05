// ABOUTME: Voice chat's relay credentials from Cloudflare's TURN API, for wotm_server: one credential for every page, fetched with curl
// ABOUTME: (the key's secret goes to curl on stdin, never on a command line) on a thread of its own and renewed at half its life.
#pragma once

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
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
    constexpr int kRetryS = 15;          // a failed fetch is tried again this much later
    constexpr int kCurlTimeoutS = 15;    // the most one request may take

    struct Credential
    {
        std::string user, password;
        std::vector<std::string> urls;   // turn: and turns: only (relay only)
    };

    struct Handout
    {
        std::string user, password;
        std::vector<std::string> urls;
        int ttlLeftS = 0;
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

    // curl's config (read from stdin) for one request: POST <api>/v1/turn/keys/<key id>/credentials/generate-ice-servers with the key's
    // secret as the bearer token and {"ttl": <ttlS>}. Empty when the key id or the secret is not a plain word (a quote in it could end a
    // value early) or the API address has a quote or a space
    inline std::string curlConfig(const std::string &api, const std::string &keyId, const std::string &token, int ttlS)
    {
        if (!configWord(keyId) || !configWord(token) || api.empty() || api.find_first_of("\" \\\n") != std::string::npos)
            return {};
        return "url = \"" + api + "/v1/turn/keys/" + keyId + "/credentials/generate-ice-servers\"\n"
               "header = \"Authorization: Bearer " + token + "\"\n"
               "header = \"Content-Type: application/json\"\n"
               "data = \"{\\\"ttl\\\": " + std::to_string(ttlS) + "}\"\n"
               "silent\n"
               "max-time = " + std::to_string(kCurlTimeoutS) + "\n"
               "write-out = \"\\n%{http_code}\"\n";
    }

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
            char a0[] = "curl", a1[] = "--config", a2[] = "-";
            char *argv[] = {a0, a1, a2, nullptr};
            pid_t pid = 0;
            const int spawned = posix_spawnp(&pid, "curl", &fa, nullptr, argv, environ);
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

    // One credential from Cloudflare (`api`: https://rtc.live.cloudflare.com), good for `ttlS`; nothing (and why in `err`, which never
    // holds the secret) on failure
    inline std::optional<Credential> fetch(const std::string &api, const std::string &keyId, const std::string &token, int ttlS, std::string &err)
    {
        const std::string config = curlConfig(api, keyId, token, ttlS);
        if (config.empty())
        {
            err = "the Cloudflare TURN key id or secret is not a plain word";
            return std::nullopt;
        }
        std::string out;
        if (!runCurl(config, out, err))
            return std::nullopt;
        const size_t nl = out.rfind('\n');
        const std::string code = nl == std::string::npos ? out : out.substr(nl + 1), body = nl == std::string::npos ? "" : out.substr(0, nl);
        if (code != "201" && code != "200")
        {
            std::string shown = body.substr(0, 200);
            std::replace(shown.begin(), shown.end(), '\n', ' ');
            err = "Cloudflare answered HTTP " + code + ": " + shown;
            return std::nullopt;
        }
        auto c = parseIceServers(body);
        if (!c)
            err = "Cloudflare's answer has no TURN credential";
        return c;
    }

    // the credential in use and when to fetch the next: at half its life, or kRetryS after a failure
    class Cache
    {
    public:
        using Clock = std::chrono::steady_clock;
        explicit Cache(int ttlS) : ttlS_(ttlS) {}

        bool due(Clock::time_point now) const
        {
            if (now < retryAt_)
                return false;
            return !has_ || now >= at_ + std::chrono::seconds(ttlS_ / 2);
        }

        void store(Credential c, Clock::time_point now)
        {
            cred_ = std::move(c);
            at_ = now;
            has_ = true;
            retryAt_ = {};
        }

        void failed(Clock::time_point now) { retryAt_ = now + std::chrono::seconds(kRetryS); }

        // the credential with the seconds it has left; nothing when there is none or it ran out
        std::optional<Handout> current(Clock::time_point now) const
        {
            if (!has_)
                return std::nullopt;
            const auto left = std::chrono::duration_cast<std::chrono::seconds>(at_ + std::chrono::seconds(ttlS_) - now).count();
            if (left <= 0)
                return std::nullopt;
            return Handout{cred_.user, cred_.password, cred_.urls, static_cast<int>(left)};
        }

    private:
        int ttlS_;
        Credential cred_;
        Clock::time_point at_{}, retryAt_{};
        bool has_ = false;
    };

    // Fetches and renews the credential on a thread of its own, so the server's thread never waits on Cloudflare
    class CloudflareTurn
    {
    public:
        // `log` gets a line on each fetch and failure (never the secret or the credential)
        CloudflareTurn(std::string api, std::string keyId, std::string token, int ttlS, std::function<void(const std::string &)> log)
            : api_(std::move(api)), keyId_(std::move(keyId)), token_(std::move(token)), ttlS_(ttlS), log_(std::move(log)), cache_(ttlS)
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
        std::optional<Handout> current()
        {
            std::lock_guard<std::mutex> lk(mu_);
            return cache_.current(Cache::Clock::now());
        }

    private:
        void loop()
        {
            std::unique_lock<std::mutex> lk(mu_);
            while (!stop_)
            {
                if (cache_.due(Cache::Clock::now()))
                {
                    lk.unlock();
                    std::string err;
                    auto c = fetch(api_, keyId_, token_, ttlS_, err);
                    lk.lock();
                    if (c)
                        cache_.store(std::move(*c), Cache::Clock::now());
                    else
                        cache_.failed(Cache::Clock::now());
                    if (log_)
                        log_(c ? "voice: a Cloudflare TURN credential, good for " + std::to_string(ttlS_) + " s" : "voice: Cloudflare TURN credential failed: " + err);
                }
                cv_.wait_for(lk, std::chrono::seconds(1), [this] { return stop_; });
            }
        }

        std::string api_, keyId_, token_;
        int ttlS_;
        std::function<void(const std::string &)> log_;
        Cache cache_;
        std::mutex mu_;
        std::condition_variable cv_;
        bool stop_ = false;
        std::thread thread_;
    };
}
