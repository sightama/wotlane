// ABOUTME: Diagnostics reports (the DIAG lines a page sends) and their per-match log files: a strict parser that keeps only short,
// ABOUTME: machine-readable fields and a note, and an archive that rotates by age and size. No game code, no sockets.
#pragma once

#include "wotm_net_proto.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace wotm_net::diag
{
    constexpr size_t kMaxFields = 80;      // fields kept from one report
    constexpr size_t kMaxKeyBytes = 16;    // a key: a lower-case letter, then a-z, 0-9 and _
    constexpr size_t kMaxValueBytes = 48;  // a value: A-Z, a-z, 0-9 and . _ : , / + -
    constexpr size_t kMaxNoteBytes = 200;  // the player's own words of a "Send report": the one free text (percent-encoded on the wire)

    // DIAG <key=value>... [note=<percent-encoded text>]: numbers and short tokens only (nothing that could hold a name, address or chat), so
    // a line can be logged as it is. Anything that doesn't fit is dropped, the rest of the report stays.
    struct Report
    {
        std::vector<std::pair<std::string, std::string>> fields;   // in the order sent
        std::string note;                                          // decoded, printable, valid UTF-8, at most kMaxNoteBytes
        std::string get(const std::string &key) const
        {
            for (const auto &f : fields)
                if (f.first == key)
                    return f.second;
            return {};
        }
    };

    namespace detail
    {
        inline bool validKey(const std::string &k)
        {
            if (k.empty() || k.size() > kMaxKeyBytes || !(k[0] >= 'a' && k[0] <= 'z'))
                return false;
            return k.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
        }

        inline bool validValue(const std::string &v)
        {
            return !v.empty() && v.size() <= kMaxValueBytes &&
                   v.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._:,/+-") == std::string::npos;
        }

        inline int hexDigit(char c)
        {
            return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        }

        // percent-decoded, control characters removed, valid UTF-8 or nothing, cut to kMaxNoteBytes on a character boundary
        inline std::string cleanNote(const std::string &encoded)
        {
            std::string text;
            for (size_t i = 0; i < encoded.size(); ++i)
            {
                char c = encoded[i];
                if (c == '%' && i + 2 < encoded.size() && hexDigit(encoded[i + 1]) >= 0 && hexDigit(encoded[i + 2]) >= 0)
                {
                    c = static_cast<char>(hexDigit(encoded[i + 1]) * 16 + hexDigit(encoded[i + 2]));
                    i += 2;
                }
                if (static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) != 0x7f)
                    text += c;
            }
            if (!proto::validUtf8(text))
                return {};
            if (text.size() > kMaxNoteBytes)
            {
                size_t cut = kMaxNoteBytes;
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
                    --cut;
                text.resize(cut);
            }
            const size_t first = text.find_first_not_of(' '), last = text.find_last_not_of(' ');
            return first == std::string::npos ? std::string{} : text.substr(first, last - first + 1);
        }
    }

    // `words`: the line's words, "DIAG" first. False when nothing usable is in it
    inline bool parse(const std::vector<std::string> &words, Report &out)
    {
        out = Report{};
        for (size_t i = 1; i < words.size(); ++i)
        {
            const std::string &w = words[i];
            const size_t eq = w.find('=');
            if (eq == std::string::npos)
                continue;
            const std::string key = w.substr(0, eq), value = w.substr(eq + 1);
            if (key == "note")
            {
                if (out.note.empty())
                    out.note = detail::cleanNote(value);
                continue;
            }
            if (!detail::validKey(key) || !detail::validValue(value) || out.fields.size() >= kMaxFields || !out.get(key).empty())
                continue;
            out.fields.emplace_back(key, value);
        }
        return !out.fields.empty() || !out.note.empty();
    }

    // the report as the log line's tail: key=value ... note="text" (quotes and backslashes in the note escaped)
    inline std::string format(const Report &r)
    {
        std::string out;
        for (const auto &f : r.fields)
            out += (out.empty() ? "" : " ") + f.first + "=" + f.second;
        if (!r.note.empty())
        {
            std::string quoted;
            for (char c : r.note)
            {
                if (c == '"' || c == '\\')
                    quoted += '\\';
                quoted += c;
            }
            out += (out.empty() ? "" : " ") + std::string("note=\"") + quoted + "\"";
        }
        return out;
    }

    // UTC time as YYYY-MM-DDTHH:MM:SSZ (`compact`: YYYYMMDD-HHMMSS, for file names)
    inline std::string utcNow(bool compact = false)
    {
        const std::time_t t = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        gmtime_s(&tm, &t);
#else
        gmtime_r(&t, &tm);
#endif
        char b[32];
        std::strftime(b, sizeof b, compact ? "%Y%m%d-%H%M%S" : "%Y-%m-%dT%H:%M:%SZ", &tm);
        return b;
    }

    // One player's match in numbers: the server's own round trips and delays, and what the page's periodic reports said about its main
    // thread (lag_ms) and its waits for the other players. Only numbers and the browser's name: nothing that identifies the player.
    class PlayerSummary
    {
    public:
        void addRtt(uint32_t ms)
        {
            if (rtt_.size() < kMaxSamples)
                rtt_.push_back(static_cast<double>(ms));
        }
        void addDelay(uint32_t frames)
        {
            delayMin_ = delaySeen_ ? std::min(delayMin_, frames) : frames;
            delayMax_ = std::max(delayMax_, frames);
            delaySeen_ = true;
        }
        void addReport(const Report &r)
        {
            ++reports_;
            double v = 0;
            if (number(r.get("lag_ms"), kMaxLagMs, v) && lag_.size() < kMaxSamples)
            {
                lag_.push_back(v);
                lagMax_ = std::max(lagMax_, v);   // the typical lag never reads above the largest
            }
            if (number(r.get("lag_max_ms"), kMaxLagMs, v))
                lagMax_ = std::max(lagMax_, v);
            if (number(r.get("waits_tot"), kMaxWaits, v))   // totals since the start: an older or smaller one never lowers what was seen
                waits_ = std::max(waits_, v);
            if (number(r.get("wait_tot_ms"), kMaxWaitMs, v))
                waitMs_ = std::max(waitMs_, v);
            if (browserToken(r.get("ua")))
                ua_ = r.get("ua");
        }
        // key=value words, in a fixed order; the lag and wait fields appear once a report brought them
        std::string format() const
        {
            char b[200];
            std::string out;
            if (!rtt_.empty())   // no sample, no ping claimed (a match that ended before the first pace check)
            {
                std::snprintf(b, sizeof b, "rtt_med_ms=%.0f rtt_p95_ms=%.0f rtt_max_ms=%.0f ", at(rtt_, 50), at(rtt_, 95), at(rtt_, 100));
                out = b;
            }
            std::snprintf(b, sizeof b, "delay_min=%u delay_max=%u reports=%u", delayMin_, delayMax_, reports_);
            out += b;
            if (!lag_.empty())
            {
                std::snprintf(b, sizeof b, " lag_med_ms=%.1f lag_max_ms=%.0f", at(lag_, 50), lagMax_);
                out += b;
            }
            if (waits_ >= 0)
            {
                std::snprintf(b, sizeof b, " waits=%.0f wait_ms=%.0f", waits_, std::max(waitMs_, 0.0));
                out += b;
            }
            return ua_.empty() ? out : out + " ua=" + ua_;
        }

    private:
        static constexpr size_t kMaxSamples = 4096;   // about 34 minutes of round trips; later ones are not kept
        // the bounds of what a page may claim; a value outside them, or not a plain non-negative decimal, is left out
        static constexpr double kMaxLagMs = 600000, kMaxWaits = 1e7, kMaxWaitMs = 8.64e7;
        // a plain decimal (digits and at most one point) no larger than `max`: no sign, exponent, hex, NaN or infinity
        static bool number(const std::string &s, double max, double &out)
        {
            if (s.empty() || s.find_first_not_of("0123456789.") != std::string::npos || std::count(s.begin(), s.end(), '.') > 1 ||
                s.find_first_of("0123456789") == std::string::npos)
                return false;
            out = std::strtod(s.c_str(), nullptr);
            return out <= max;
        }
        // a browser name as the page sends it (Chrome-131): letters, digits and hyphens, up to 24 characters
        static bool browserToken(const std::string &s)
        {
            return !s.empty() && s.size() <= 24 && s.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") == std::string::npos;
        }
        // the sample at percentile `pct` (0 with none)
        static double at(std::vector<double> v, int pct)
        {
            if (v.empty())
                return 0;
            std::sort(v.begin(), v.end());
            return v[std::min(v.size() - 1, v.size() * static_cast<size_t>(pct) / 100)];
        }
        std::vector<double> rtt_, lag_;
        uint32_t delayMin_ = 0, delayMax_ = 0, reports_ = 0;
        bool delaySeen_ = false;
        double lagMax_ = 0, waits_ = -1, waitMs_ = -1;
        std::string ua_;
    };

    struct Limits
    {
        int keepDays = 7;                           // files untouched for longer than this are deleted
        int summaryKeepDays = 60;                   // the same for the per-day summary files, which maxTotalBytes does not count
        uint64_t maxTotalBytes = 64ull << 20;       // above this the oldest files are deleted (the newest stays)
        uint64_t maxFileBytes = 2ull << 20;         // a file stops growing here (one "truncated" line says so)
        uint64_t maxSummaryBytes = 32ull << 20;     // above this the oldest summary files are deleted (the newest stays), apart from maxTotalBytes
    };

    // Times one pass of the server loop part by part, for the one line that names a slow pass. The diag file writes are timed on their
    // own (Archive::busy, passed to each call as its running total) and taken out of the part that made them, so a disk that blocks
    // shows as "diag file writes" and not as the tick that wrote the line.
    class PassTimer
    {
    public:
        using Clock = std::chrono::steady_clock;
        static constexpr Clock::duration kSlow = std::chrono::milliseconds(250);   // a pass longer than this gets a line
        static constexpr Clock::duration kEvery = std::chrono::seconds(5);         // at most one line this often; the rest are counted
        static constexpr size_t kPartsNamed = 3;                                   // the slowest parts the line names

        // the pass starts now (after the loop's wait for a socket, which is not timed)
        void start(Clock::time_point now, Clock::duration diagBusy)
        {
            parts_.clear();
            diag_ = {};
            begun_ = lapAt_ = now;
            diagAt_ = diagBusy;
        }

        // `part` ran from the previous lap (or the start) until now
        void lap(const char *part, Clock::time_point now, Clock::duration diagBusy)
        {
            const Clock::duration wrote = diagBusy - diagAt_;
            parts_.emplace_back(part, now - lapAt_ - wrote);
            diag_ += wrote;
            lapAt_ = now;
            diagAt_ = diagBusy;
        }

        // The pass ends now. Returns its line, or "" for a pass under kSlow or one within kEvery of the last line.
        std::string finish(Clock::time_point now)
        {
            const Clock::duration took = now - begun_;
            if (took <= kSlow)
                return {};
            if (logged_ && now - lastLine_ < kEvery)
            {
                ++skipped_;
                return {};
            }
            std::vector<std::pair<std::string, Clock::duration>> parts = parts_;
            if (diag_ > Clock::duration::zero())
                parts.insert(parts.begin(), {"diag file writes", diag_});
            std::stable_sort(parts.begin(), parts.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
            std::string line = "slow loop pass: " + std::to_string(ms(took)) + " ms;";
            for (size_t i = 0; i < parts.size() && i < kPartsNamed; ++i)
                line += (i ? ", " : " ") + parts[i].first + " " + std::to_string(ms(parts[i].second)) + " ms";
            if (skipped_ > 0)
                line += " (" + std::to_string(skipped_) + (skipped_ == 1 ? " slow pass" : " slow passes") + " not logged since the last line)";
            logged_ = true;
            lastLine_ = now;
            skipped_ = 0;
            return line;
        }

    private:
        static long long ms(Clock::duration d) { return std::chrono::duration_cast<std::chrono::milliseconds>(d).count(); }

        std::vector<std::pair<std::string, Clock::duration>> parts_;   // in the order they ran
        Clock::duration diag_{}, diagAt_{};
        Clock::time_point begun_{}, lapAt_{}, lastLine_{};
        bool logged_ = false;
        int skipped_ = 0;
    };

    // The files of one folder: one per match (and one per lobby before its match), named <UTC time>-<code>-<kind>.log, plus a loose
    // reports file per day. With no folder it does nothing (a server run on a PC to play with friends writes no files).
    class Archive
    {
    public:
        Archive(std::string dir, Limits limits) : dir_(std::move(dir)), limits_(limits)
        {
            if (!dir_.empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(dir_, ec);
            }
        }

        bool enabled() const { return !dir_.empty(); }

        // the time spent in begin, append and prune so far (file system calls on the caller's thread: the server's loop)
        PassTimer::Clock::duration busy() const { return busy_; }

        // tests: runs inside each append, before the line is written, and counts in busy() (a slow disk is injected here)
        void onWrite(std::function<void()> f) { onWrite_ = std::move(f); }

        // a new file for `code` (kind: "lobby" or "match"); it becomes the code's latest. Returns the file's name ("" when off)
        std::string begin(const std::string &code, const std::string &kind)
        {
            if (!enabled())
                return {};
            const Timed timed{*this};
            const std::string stem = utcNow(true) + "-" + code + "-" + kind;
            std::string name = stem + ".log";
            for (int n = 2; std::filesystem::exists(std::filesystem::path(dir_) / name); ++n)
                name = stem + "-" + std::to_string(n) + ".log";
            if (latest_.size() > kMaxCodes)   // a server up for months sees many codes; a reply to a report on a lobby this old isn't worth the memory
                latest_.clear();
            latest_[code] = name;
            return name;
        }

        // the code's newest file this process began ("" when it began none)
        std::string latest(const std::string &code) const
        {
            const auto it = latest_.find(code);
            return it == latest_.end() ? std::string{} : it->second;
        }

        // the loose file for reports that name a lobby but can't be tied to one: one per UTC day
        std::string reportsFile() const { return "reports-" + utcNow(true).substr(0, 8) + ".log"; }

        // the day's file of per-player match summaries (no names), kept for limits_.summaryKeepDays: one UTC day each
        std::string summaryFile() const { return "summary-" + utcNow(true).substr(0, 8) + ".log"; }

        // One line (a newline is added) to `file`, created when missing. Past the file's cap lines are dropped after one "truncated"
        // line. Lines that come from players (`fromServer` false) only get three quarters of the cap, so a player's reports can't
        // crowd out the server's own lines.
        void append(const std::string &file, const std::string &line, bool fromServer = true)
        {
            if (!enabled() || file.empty())
                return;
            const Timed timed{*this};
            if (onWrite_)
                onWrite_();
            const std::filesystem::path path = std::filesystem::path(dir_) / file;
            auto it = files_.find(file);
            if (it == files_.end())
            {
                std::error_code ec;
                const auto size = std::filesystem::exists(path, ec) ? std::filesystem::file_size(path, ec) : 0u;
                it = files_.emplace(file, FileState{ec ? 0u : static_cast<uint64_t>(size), false, false}).first;
            }
            FileState &st = it->second;
            bool &closed = fromServer ? st.serverClosed : st.clientClosed;
            const uint64_t cap = fromServer ? limits_.maxFileBytes : limits_.maxFileBytes - limits_.maxFileBytes / 4;
            if (closed)
                return;
            std::string text = line + "\n";
            if (st.size + text.size() > cap)
            {
                text = "(truncated: this file reached its size cap)\n";
                closed = true;
            }
            std::ofstream out(path, std::ios::binary | std::ios::app);
            if (!out)
                return;
            out << text;
            st.size += text.size();
        }

        // deletes the files older than keepDays, then the oldest while the folder is over maxTotalBytes (the newest file stays)
        void prune()
        {
            if (!enabled())
                return;
            const Timed timed{*this};
            namespace fs = std::filesystem;
            struct Entry
            {
                fs::path path;
                fs::file_time_type time;
                uint64_t size;
            };
            std::vector<Entry> files;
            std::error_code ec;
            for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec))
            {
                std::error_code e;
                if (!it->is_regular_file(e) || it->path().extension() != ".log")
                    continue;
                const auto time = fs::last_write_time(it->path(), e);
                const auto size = fs::file_size(it->path(), e);
                if (!e)
                    files.push_back({it->path(), time, static_cast<uint64_t>(size)});
            }
            std::sort(files.begin(), files.end(), [](const Entry &a, const Entry &b) { return a.time != b.time ? a.time < b.time : a.path < b.path; });
            const auto oldest = fs::file_time_type::clock::now() - std::chrono::hours(24 * limits_.keepDays);
            const auto oldestSummary = fs::file_time_type::clock::now() - std::chrono::hours(24 * limits_.summaryKeepDays);
            const auto isSummary = [](const Entry &f) { return f.path.filename().string().rfind("summary-", 0) == 0; };
            // match files and summary files each have a total; the newest file of each kind stays whatever the total
            uint64_t total = 0, summaryTotal = 0;
            size_t newest = 0, newestSummary = 0;
            for (size_t i = 0; i < files.size(); ++i)
            {
                (isSummary(files[i]) ? summaryTotal : total) += files[i].size;
                (isSummary(files[i]) ? newestSummary : newest) = i;
            }
            for (size_t i = 0; i < files.size(); ++i)
            {
                const bool summary = isSummary(files[i]);
                const bool stale = files[i].time < (summary ? oldestSummary : oldest);
                const bool over = summary ? summaryTotal > limits_.maxSummaryBytes && i != newestSummary : total > limits_.maxTotalBytes && i != newest;
                if (!stale && !over)
                    continue;
                std::error_code e;
                fs::remove(files[i].path, e);
                if (!e)
                {
                    (summary ? summaryTotal : total) -= files[i].size;
                    files_.erase(files[i].path.filename().string());
                }
            }
        }

    private:
        static constexpr size_t kMaxCodes = 1024;
        std::string dir_;
        Limits limits_;
        std::map<std::string, std::string> latest_;   // lobby code -> its newest file
        struct FileState
        {
            uint64_t size = 0;
            bool serverClosed = false, clientClosed = false;   // the "truncated" line was written for that kind of line
        };
        std::map<std::string, FileState> files_;      // every file this process has appended to
        PassTimer::Clock::duration busy_{};
        std::function<void()> onWrite_;

        // adds the time from its construction to its end to busy_
        struct Timed
        {
            Archive &a;
            PassTimer::Clock::time_point t0 = PassTimer::Clock::now();
            ~Timed() { a.busy_ += PassTimer::Clock::now() - t0; }
        };
    };
}
