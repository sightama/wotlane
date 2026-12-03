// ABOUTME: Daily count of browser lobby connections and distinct clients by country, for the server's journal. Clients are told apart
// ABOUTME: by a hash whose salt is dropped at the end of the UTC day, so no address is kept, logged or persisted.
#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <string>
#include <unordered_set>

namespace wotm_net
{
    class VisitorCounter
    {
    public:
        // `maxTracked`: how many distinct clients one day remembers (about 40 bytes each); past it a connection is only counted
        explicit VisitorCounter(std::function<uint64_t()> newSalt, size_t maxTracked = 100000)
            : newSalt_(std::move(newSalt)), maxTracked_(maxTracked), salt_(newSalt_())
        {
        }

        // moves to the UTC day (days since 1970-01-01); returns the summary of the day that just ended, "" for the first day or when
        // the clock did not move forward to a later day (a clock stepped back is not a new day)
        std::string rollTo(int64_t day)
        {
            if (started_ && day <= day_)
                return {};
            const std::string finished = started_ ? summary() : std::string();
            if (started_)
                salt_ = newSalt_();
            started_ = true;
            day_ = day;
            connections_ = untracked_ = 0;
            std::unordered_set<uint64_t>().swap(seen_);   // gives the memory back, which clear() does not
            countries_.clear();
            return finished;
        }

        // an empty address counts as a connection only: there is nobody to tell apart. A country that is not a two-character upper
        // case code (as Cloudflare sends, T1 for Tor) is counted as "-"
        void record(const std::string &address, const std::string &country)
        {
            ++connections_;
            if (address.empty())
                return;
            const uint64_t h = hash(address);
            if (seen_.count(h) != 0)
                return;
            if (seen_.size() >= maxTracked_)
            {
                ++untracked_;
                return;
            }
            seen_.insert(h);
            ++countries_[isCountryCode(country) ? country : "-"];
        }

        std::string summary() const
        {
            std::string countries;
            for (const auto &c : countries_)
                countries += (countries.empty() ? "" : ",") + c.first + ":" + std::to_string(c.second);
            return "day=" + dayName() + " connections=" + std::to_string(connections_) + " visitors=" + std::to_string(seen_.size()) +
                   " countries=" + (countries.empty() ? "-" : countries) + (untracked_ ? " untracked=" + std::to_string(untracked_) : "");
        }

    private:
        static bool isCountryCode(const std::string &s)
        {
            const auto ok = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
            return s.size() == 2 && ok(s[0]) && ok(s[1]);
        }

        // FNV-1a over the salt then the address
        uint64_t hash(const std::string &address) const
        {
            uint64_t h = 14695981039346656037ull;
            const auto mix = [&h](uint8_t b) { h = (h ^ b) * 1099511628211ull; };
            for (int i = 0; i < 8; ++i)
                mix(static_cast<uint8_t>(salt_ >> (8 * i)));
            for (const char c : address)
                mix(static_cast<uint8_t>(c));
            return h;
        }

        std::string dayName() const
        {
            if (!started_)
                return "unknown";
            const std::time_t t = static_cast<std::time_t>(day_ * 86400);
            std::tm tm{};
#ifdef _WIN32
            if (gmtime_s(&tm, &t) != 0)
                return "unknown";
#else
            if (!gmtime_r(&t, &tm))
                return "unknown";
#endif
            char buf[32] = {};
            return std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm) > 0 ? std::string(buf) : std::string("unknown");
        }

        std::function<uint64_t()> newSalt_;
        size_t maxTracked_;
        uint64_t salt_;
        bool started_ = false;
        int64_t day_ = -1;
        uint64_t connections_ = 0, untracked_ = 0;
        std::unordered_set<uint64_t> seen_;
        std::map<std::string, uint64_t> countries_;
    };
}
