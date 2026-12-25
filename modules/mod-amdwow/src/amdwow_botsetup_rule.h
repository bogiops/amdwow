#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <map>
#include <vector>

namespace Amdwow::BotSetup
{
    constexpr uint32_t GEM_HASTE = 42150, GEM_EXPERTISE = 42154, GEM_PENETRATION = 42155, GEM_DEFENSE = 42157, GEM_RESILIENCE = 42158;
    constexpr int32_t GEM_POINTS = 34;

    struct GemRule   // a row of world.amdwow_bot_setup_gem
    {
        uint32_t fill = 0;            // the gem of every socket that nothing below takes
        uint32_t penetration = 0;     // number of penetration gems
        int32_t expertise = 0;        // rating of gear + gems to reach, 0 = no expertise gems (unless they are the fill)
        int32_t resilience = 0;       // the same
        int32_t hasteLimit = 0;       // haste of gear + gems worth having, 0 = no limit; the sockets left then take `over`
        uint32_t over = 0;
        uint32_t meta = 0;
        std::vector<uint32_t> helpers;       // worn whenever the meta gem is
        std::vector<uint32_t> moreHelpers;   // added one by one while the meta gem's condition isn't met
    };

    struct Worn { uint8_t slot; std::array<uint8_t, 3> colors; };   // socket colours as in item_template: 0 none, 1 meta, 2 red, 4 yellow, 8 blue
    struct Ratings { int32_t haste = 0, expertise = 0, resilience = 0; };   // of the worn pieces, without gems and enchants
    using Counts = std::vector<std::pair<uint32_t, uint32_t>>;      // gem -> how many, in order of rank
    using Placed = std::map<std::pair<uint8_t, uint8_t>, uint32_t>; // (slot, socket 0-2) -> gem

    inline uint32_t Needed(int32_t target, int32_t have) { return target > have ? uint32_t(target - have + GEM_POINTS / 2) / GEM_POINTS : 0; }

    // ok(counts): does the meta gem work with these gems?
    template<class Ok> Counts Count(GemRule const& r, Ratings const& g, uint32_t sockets, bool metaSocket, Ok&& ok)
    {
        std::vector<uint32_t> helpers = metaSocket ? r.helpers : std::vector<uint32_t>();
        for (size_t more = 0;; ++more)
        {
            Counts c;
            auto add = [&c](uint32_t gem, uint32_t n)
            {
                if (!gem || !n) return;
                for (auto& [have, count] : c)
                    if (have == gem) { count += n; return; }
                c.emplace_back(gem, n);
            };
            uint32_t left = sockets;
            auto take = [&](uint32_t gem, uint32_t n) { n = std::min(n, left); left -= n; add(gem, n); };
            if (metaSocket) add(r.meta, 1);
            for (uint32_t h : helpers) take(h, 1);
            take(GEM_PENETRATION, r.penetration);
            if (r.fill != GEM_EXPERTISE) take(GEM_EXPERTISE, Needed(r.expertise, g.expertise));
            if (r.fill != GEM_RESILIENCE) take(GEM_RESILIENCE, Needed(r.resilience, g.resilience));
            take(r.fill, r.hasteLimit ? Needed(r.hasteLimit, g.haste) : left);
            take(r.over ? r.over : r.fill, left);
            if (!metaSocket || more >= r.moreHelpers.size() || ok(c))
                return c;
            helpers.push_back(r.moreHelpers[more]);
        }
    }

    template<class Bits> Placed Place(Counts left, std::vector<Worn> const& worn, Bits&& bits)
    {
        Placed at;
        struct Socket { uint8_t slot, index, color; };
        auto fits = [&](uint8_t color) { uint32_t n = 0; for (auto const& [gem, count] : left) if (bits(gem) & color) n += count; return n; };
        std::vector<std::vector<Socket>> items;
        for (Worn const& w : worn)
        {
            std::vector<Socket> s;
            for (uint8_t i = 0; i < 3; ++i)
            {
                if (w.colors[i] == 1)
                {
                    for (auto& [gem, count] : left)
                        if (count && bits(gem) == 1) { --count; at[{ w.slot, i }] = gem; break; }
                }
                else if (w.colors[i])
                    s.push_back({ w.slot, i, w.colors[i] });
            }
            if (!s.empty())
                items.push_back(s);
        }
        std::vector<std::vector<Socket>> order = items;
        auto scarce = [&](std::vector<Socket> const& s) { uint32_t n = UINT32_MAX; for (Socket const& k : s) n = std::min(n, fits(k.color)); return n; };
        std::stable_sort(order.begin(), order.end(), [&](auto const& a, auto const& b)
            { return a.size() != b.size() ? a.size() < b.size() : scarce(a) > scarce(b); });
        for (std::vector<Socket> s : order)
        {
            std::stable_sort(s.begin(), s.end(), [&](Socket const& a, Socket const& b) { return fits(a.color) < fits(b.color); });
            std::vector<std::pair<Socket, uint32_t>> got;
            for (Socket const& k : s)
            {
                std::pair<uint32_t, uint32_t>* best = nullptr;
                for (auto& g : left)
                    if (g.second && (bits(g.first) & k.color) && (!best || std::pair(std::popcount(bits(g.first)), -int64_t(g.second))
                                                                         < std::pair(std::popcount(bits(best->first)), -int64_t(best->second))))
                        best = &g;
                if (!best)
                    break;
                --best->second;
                got.emplace_back(k, best->first);
            }
            if (got.size() == s.size())
                for (auto const& [k, gem] : got) at[{ k.slot, k.index }] = gem;
            else
                for (auto const& [k, gem] : got)
                    for (auto& g : left)
                        if (g.first == gem) ++g.second;
        }
        for (auto const& s : items)
            for (Socket const& k : s)
                if (!at.count({ k.slot, k.index }))
                    for (auto& [gem, count] : left)
                        if (count && bits(gem) != 1) { --count; at[{ k.slot, k.index }] = gem; break; }
        return at;
    }
}
