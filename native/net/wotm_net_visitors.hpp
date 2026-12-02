// ABOUTME: Daily count of browser lobby connections and distinct clients by country, for the server's journal. Clients are told apart
// ABOUTME: by a hash whose salt is dropped at the end of the UTC day, so no address is kept, logged or recoverable.
#pragma once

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
        explicit VisitorCounter(std::function<uint64_t()> newSalt) : newSalt_(std::move(newSalt)) {}

        // moves to the UTC day (days since 1970-01-01); returns the summary of the day that just ended, "" when this is the first day or the
        // same day
        std::string rollTo(int64_t day)
        {
            if (day == day_)
                return {};
            const std::string finished = started_ ? summary() : std::string();
            started_ = true;
            day_ = day;
            salt_ = newSalt_();
            connections_ = 0;
            seen_.clear();
            countries_.clear();
            return finished;
        }

        // an empty address counts as a connection only: there is nobody to tell apart. An empty country is counted as "-"
        void record(const std::string &address, const std::string &country)
        {
            ++connections_;
            if (address.empty() || !seen_.insert(hash(address)).second)
                return;
            ++countries_[country.empty() ? "-" : country];
        }

        std::string summary() const
        {
            std::string countries;
            for (const auto &c : countries_)
                countries += (countries.empty() ? "" : ",") + c.first + ":" + std::to_string(c.second);
            return "day=" + dayName() + " connections=" + std::to_string(connections_) + " visitors=" + std::to_string(seen_.size()) +
                   " countries=" + (countries.empty() ? "-" : countries);
        }

    private:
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
            const std::time_t t = static_cast<std::time_t>(day_ * 86400);
            std::tm tm{};
#ifdef _WIN32
            gmtime_s(&tm, &t);
#else
            gmtime_r(&t, &tm);
#endif
            char buf[16];
            std::strftime(buf, sizeof buf, "%Y-%m-%d", &tm);
            return buf;
        }

        std::function<uint64_t()> newSalt_;
        bool started_ = false;
        int64_t day_ = -1;
        uint64_t salt_ = 0;
        uint64_t connections_ = 0;
        std::unordered_set<uint64_t> seen_;
        std::map<std::string, uint64_t> countries_;
    };
}
