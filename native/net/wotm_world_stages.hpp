// ABOUTME: The global world's stage rotation and vote: the list of city stages, which one follows the current one, and a tally of the members'
// ABOUTME: votes for the next city (most votes; a tie or no votes goes by the rotation's order). Pure data, shared by wotm_server and its tests.
#pragma once

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace wotm::worldstages
{
// the stock city stages (Midtown Park, Gamblers Gulch, Metro City, Baytown, Tsunopolis, Capitol), in rotation order
inline constexpr const char *kDefaultCities = "1,2,4,7,9,11";

// "1,4,9": at least `least` stock stage numbers, none twice (a saved map's files are not on every PC, so no map ids); false leaves `out` alone
inline bool parseStages(const std::string &text, size_t least, std::vector<std::string> &out)
{
    std::vector<std::string> list;
    size_t at = 0;
    while (at <= text.size())
    {
        size_t end = text.find(',', at);
        if (end == std::string::npos)
            end = text.size();
        const std::string item = text.substr(at, end - at);
        if (item.empty() || item.size() > 2 || !std::all_of(item.begin(), item.end(), [](char c) { return c >= '0' && c <= '9'; }) || item[0] == '0')
            return false;
        if (std::find(list.begin(), list.end(), item) != list.end())
            return false;
        list.push_back(item);
        at = end + 1;
    }
    if (list.size() < least)
        return false;
    out = std::move(list);
    return true;
}
// the world's rotation: at least two cities (one is no rotation)
inline bool parseList(const std::string &text, std::vector<std::string> &out) { return parseStages(text, 2, out); }

inline int indexOf(const std::vector<std::string> &list, const std::string &stage)
{
    const auto it = std::find(list.begin(), list.end(), stage);
    return it == list.end() ? -1 : static_cast<int>(it - list.begin());
}

// the stage after `current` in the list, wrapping; a stage not on the list: the list's first
inline std::string nextInRotation(const std::vector<std::string> &list, const std::string &current)
{
    const int at = indexOf(list, current);
    return list[static_cast<size_t>(at < 0 ? 0 : (at + 1) % static_cast<int>(list.size()))];
}

// Each member's vote for the next stage (members are identified by any int the caller keeps stable, e.g. a connection index)
class Vote
{
public:
    // false when `stage` is not a choice: not on the list, or the stage already running; a member who votes again moves their vote
    bool cast(const std::vector<std::string> &list, const std::string &current, int member, const std::string &stage)
    {
        if (stage == current || indexOf(list, stage) < 0)
            return false;
        drop(member);
        votes_.emplace_back(member, stage);
        return true;
    }
    void drop(int member)
    {
        votes_.erase(std::remove_if(votes_.begin(), votes_.end(), [member](const auto &v) { return v.first == member; }), votes_.end());
    }
    std::string choiceOf(int member) const
    {
        for (const auto &v : votes_)
            if (v.first == member)
                return v.second;
        return {};
    }
    void clear() { votes_.clear(); }
    // keeps the votes of the members `keep(member)` accepts: a member who left the world takes theirs back
    template <class Keep> void retain(Keep keep)
    {
        votes_.erase(std::remove_if(votes_.begin(), votes_.end(), [&](const auto &v) { return !keep(v.first); }), votes_.end());
    }

    // every stage of the list with its votes, in list order
    std::vector<std::pair<std::string, int>> tally(const std::vector<std::string> &list, const std::string &) const
    {
        std::vector<std::pair<std::string, int>> out;
        for (const std::string &s : list)
            out.emplace_back(s, static_cast<int>(std::count_if(votes_.begin(), votes_.end(), [&](const auto &v) { return v.second == s; })));
        return out;
    }

    // the stage with the most votes; among stages with the same count (none voted: all of them) the first one after `current` in the list's order
    std::string winner(const std::vector<std::string> &list, const std::string &current) const
    {
        const auto counts = tally(list, current);
        int best = 0;
        for (const auto &[s, n] : counts)
            if (s != current)
                best = std::max(best, n);
        const int from = indexOf(list, current);
        const int size = static_cast<int>(list.size());
        for (int step = 1; step <= size; ++step)
        {
            const auto &[s, n] = counts[static_cast<size_t>((from < 0 ? -1 + step : from + step) % size)];
            if (s != current && n == best)
                return s;
        }
        return nextInRotation(list, current);
    }

private:
    std::vector<std::pair<int, std::string>> votes_;
};

// ---- big-map stages (docs/investigacoes/2026-12-16/supermap-phase2-arena): a stage whose level patch asks for the big map loads only in
// a game with 128 MB of RAM (the server's copy; no player's game has it yet). The server is told which stages these are
// (--bigmap-stages, tools/bigmap_stages.py reads them from a mods folder) and each client's RAM (HELLO ram=<MB>)
inline constexpr int kDefaultRamMb = 64, kBigMapRamMb = 128;

// "4,9": stock stage numbers, none twice; "" (none) is fine. False leaves `out` alone
inline bool parseBigMapList(const std::string &text, std::vector<std::string> &out)
{
    if (text.empty())
        return out.clear(), true;
    return parseStages(text, 1, out);
}

inline bool isBigMap(const std::vector<std::string> &big, const std::string &stage) { return indexOf(big, stage) >= 0; }

// a HELLO's ram=<MB>, the guest RAM of the client's game; anything else (none: every build before it) is the 64 MB they all had
inline int ramOf(const std::string &v)
{
    if (v.empty() || v.size() > 4 || !std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return kDefaultRamMb;
    const int mb = std::stoi(v);
    return mb >= 16 && mb <= 4096 ? mb : kDefaultRamMb;
}
inline bool playsBigMaps(int ramMb) { return ramMb >= kBigMapRamMb; }

// Whether a client plays a big map where it is, or asks to be: a game that loads one (playsBigMaps), and for a 30 Hz device (a phone, or
// a computer measured slow) only where the server's copy draws it on its stream, since its own game can't keep a big map's pace. The
// server asks it as one of three questions (Server::bigMapNextFight, bigMapJoinFight, bigMapHeldSeat), each gathering these facts
enum class BigMapPlay { plays, noRam, noStream };
enum class BigMapFight { none, making, running };   // the lobby's fight: none yet, being made (its seats set, its copy to start), running
struct BigMapFacts
{
    int ramMb = 0;
    bool halfRate = false;
    BigMapFight fight = BigMapFight::none;
    // before a fight: it asks for the stream (thin=1, or promote=1 for a seat) at a wire level that has it, the world streams (a world
    // with --thin-stream and no spectate delay, on the server clock for a seat) and a copy can start
    bool asksStream = false, worldStreams = false, copyCanStart = false;
    // in a fight: the fight draws it thin (its seat or its watcher place, or what one that comes now would get: Server::thinPlayerFor,
    // Server::thinFor), and a copy draws the fight (one that can start, for a fight being made; live, or restarting: its thin seats wait)
    bool thin = false, copyDraws = false;
};
inline BigMapPlay bigMapPlay(const BigMapFacts &f)
{
    if (!playsBigMaps(f.ramMb))
        return BigMapPlay::noRam;
    if (!f.halfRate)
        return BigMapPlay::plays;
    const bool drawn = f.fight == BigMapFight::none ? f.asksStream && f.worldStreams && f.copyCanStart : f.thin && f.copyDraws;
    return drawn ? BigMapPlay::plays : BigMapPlay::noStream;
}

// The city a world plays instead of `stage`: `stage` when it is no big map or someone there can play one (`bigOk`), else the first after it
// in the rotation that is no big map and not `leaving` (the city a rotation moves off); `stage` itself when there is none
inline std::string playable(const std::vector<std::string> &list, const std::vector<std::string> &big, const std::string &stage, bool bigOk,
                            const std::string &leaving = "")
{
    if (bigOk || !isBigMap(big, stage))
        return stage;
    std::string s = stage;
    for (size_t step = 0; step < list.size(); ++step)
        if (s = nextInRotation(list, s); !isBigMap(big, s) && s != leaving)
            return s;
    return stage;
}

// The refusal a game with `ramMb` gets for a big-map stage, after "ERROR " (the page tells "bigmap-ram" apart): in the world, or a lobby
inline std::string bigMapRefusal(const std::string &stage, bool world, int ramMb = kDefaultRamMb, BigMapPlay why = BigMapPlay::noRam)
{
    const std::string what = why == BigMapPlay::noStream
                                 ? "a 30 Hz device plays only on the server's stream, which can't carry this one there now"
                                 : "only a game with " + std::to_string(kBigMapRamMb) + " MB of RAM can load (this one has " + std::to_string(ramMb) + ")";
    return "bigmap-ram " + std::string(world ? "this world's city, stage " + stage + ", is" : "stage " + stage + " is") + " a big map, which " +
           what + "; " + (world ? "the world moves to another city when nobody can play it: try again later" : "pick another stage");
}
}
