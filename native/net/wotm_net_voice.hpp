// ABOUTME: Voice chat signaling pieces for wotm_server: the TURN relay's short-lived credentials (coturn's shared-secret scheme), the
// ABOUTME: signal kinds and payloads a page may relay, and the per-member rate limit. The audio itself never passes through the server.
#pragma once

#include "wotm_net_ws.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace wotm_net::voice
{
    constexpr size_t kMaxPayload = 8192;        // one signal's base64 payload: a session description with its candidates fits
    constexpr int kBurst = 40, kPerSecond = 5;  // signals a member may send at once (a join's offers and candidates), then per second
    constexpr int kDefaultTtlS = 600;           // how long a relay credential is good for; the page asks for a fresh one before it ends

    // HMAC-SHA1 (RFC 2104) of `msg` under `key`
    inline std::array<uint8_t, 20> hmacSha1(std::string_view key, std::string_view msg)
    {
        std::string k(key);
        if (k.size() > 64)
        {
            const auto d = ws::sha1(k);
            k.assign(d.begin(), d.end());
        }
        k.resize(64, '\0');
        std::string inner(64, '\0'), outer(64, '\0');
        for (size_t i = 0; i < 64; ++i)
        {
            inner[i] = static_cast<char>(k[i] ^ 0x36);
            outer[i] = static_cast<char>(k[i] ^ 0x5c);
        }
        const auto in = ws::sha1(inner + std::string(msg));
        return ws::sha1(outer + std::string(in.begin(), in.end()));
    }

    struct TurnCredential
    {
        std::string user, password;
    };

    // coturn's shared-secret scheme (use-auth-secret): user "<expiry unix time>:<id>", password base64(HMAC-SHA1(secret, user)); coturn
    // checks it with the secret alone, so no password is stored anywhere; past the expiry it opens no new allocation (coturn keeps an
    // open one refreshing with the key it took)
    inline TurnCredential turnCredential(const std::string &secret, int64_t expiresUnix, const std::string &id)
    {
        TurnCredential c;
        c.user = std::to_string(expiresUnix) + ":" + id;
        const auto mac = hmacSha1(secret, c.user);
        c.password = ws::base64(mac.data(), mac.size());
        return c;
    }

    // what a page may send another (VOICE to <name> <kind> <payload>): a session description (offer, answer), a candidate (ice), the end
    // of the link (bye), or whether it wants the other's audio at all (hear: range gating)
    inline bool validKind(const std::string &kind)
    {
        return kind == "offer" || kind == "answer" || kind == "ice" || kind == "bye" || kind == "hear";
    }

    // one word of base64, so the server never has to look inside (the lobby protocol is words separated by spaces)
    inline bool validPayload(const std::string &payload)
    {
        if (payload.empty() || payload.size() > kMaxPayload)
            return false;
        return std::all_of(payload.begin(), payload.end(), [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
        });
    }

    // the key a client address's voice caps count under: an IPv4 address as it is, an IPv6 one by its /64 (one home network has many
    // addresses in it)
    inline std::string addressKey(const std::string &address)
    {
        if (address.find(':') == std::string::npos)
            return address;
        const auto split = [](const std::string &s) {
            std::vector<std::string> out;
            for (size_t at = 0; at <= s.size() && !s.empty();)
            {
                const size_t c = std::min(s.find(':', at), s.size());
                out.push_back(s.substr(at, c - at));
                at = c + 1;
            }
            return out;
        };
        const size_t gap = address.find("::");
        std::vector<std::string> groups = split(address.substr(0, gap));
        if (gap != std::string::npos)
        {
            const std::vector<std::string> tail = split(address.substr(gap + 2));
            while (groups.size() + tail.size() < 8)
                groups.push_back("0");
            groups.insert(groups.end(), tail.begin(), tail.end());
        }
        groups.resize(4, "0");
        return groups[0] + ":" + groups[1] + ":" + groups[2] + ":" + groups[3] + "::/64";
    }

    // a member's signals: kBurst at once, then kPerSecond (a token bucket)
    struct Bucket
    {
        double tokens = kBurst;
        std::chrono::steady_clock::time_point last{};
        bool started = false;

        bool take(std::chrono::steady_clock::time_point now)
        {
            if (started && now > last)
                tokens = std::min<double>(kBurst, tokens + std::chrono::duration<double>(now - last).count() * kPerSecond);
            if (!started || now > last)
                last = now;
            started = true;
            if (tokens < 1)
                return false;
            tokens -= 1;
            return true;
        }
    };
}
