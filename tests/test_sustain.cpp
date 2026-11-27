// SPDX-License-Identifier: GPL-3.0-or-later
// Held vowels: found in both takes, body smoothed to one constant stretch, note starts still aligned.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "SynthVoice.h"
#include "align/Pipeline.h"

namespace
{
struct LongPair { synth::Take guide, dub; synth::Truth truth; std::vector<synth::Note> g, d; };

LongPair makeLongPair (uint32_t seed)
{
    std::mt19937 rng (seed);
    std::uniform_real_distribution<double> u (-1, 1), u01 (0, 1);
    static const double scale[] = { 220.0, 246.9, 277.2, 293.7, 329.6, 370.0 };
    LongPair p;
    double t = 0.4, carry = 0;
    for (int i = 0; i < 8; ++i)
    {
        synth::Note n { t, 0.6 + 0.8 * u01 (rng), (int) (rng() % 5), scale[rng() % 6], true };
        synth::Note m = n;
        m.start = n.start + carry + 0.06 * u (rng);
        m.length = n.length * (1.0 + 0.2 * u (rng));
        if (i > 0) m.start = std::max (m.start, p.d.back().start + p.d.back().length + 0.06);
        carry = 0.5 * (m.start - n.start);
        p.g.push_back (n);
        p.d.push_back (m);
        p.truth.points.push_back ({ n.start, m.start });
        p.truth.points.push_back ({ n.start + n.length, m.start + m.length });
        t += n.length + 0.15 + 0.2 * u01 (rng);
    }
    const double total = std::max (p.g.back().start + p.g.back().length, p.d.back().start + p.d.back().length) + 0.6;
    p.guide = synth::render (p.g, 44100.0, total, seed * 7 + 1);
    p.dub = synth::render (p.d, 44100.0, total, seed * 13 + 5, 18.0);
    return p;
}

// Roughness of the applied shift inside note bodies: sum of |second difference| (ms), per second of body.
double bodyRoughness (const std::vector<double>& path, double hop, const std::vector<synth::Note>& notes)
{
    double r = 0, secs = 0;
    for (const auto& n : notes)
    {
        const int a = (int) ((n.start + 0.12) / hop), b = (int) ((n.start + n.length - 0.12) / hop);
        for (int i = std::max (a, 1); i < b && i + 1 < (int) path.size(); ++i)
        {
            const double s0 = path[(size_t) i - 1] - (i - 1) * hop, s1 = path[(size_t) i] - i * hop, s2 = path[(size_t) i + 1] - (i + 1) * hop;
            r += std::fabs (s2 - 2 * s1 + s0) * 1000.0;
        }
        secs += std::max (0.0, (b - a) * hop);
    }
    return secs > 0 ? r / secs : 0.0;
}

double meanError (const std::vector<double>& path, double hop, const synth::Truth& truth, const std::vector<synth::Note>& notes, bool onsetsOnly)
{
    double e = 0;
    int c = 0;
    for (const auto& n : notes)
    {
        const double from = onsetsOnly ? n.start : n.start + 0.1, to = onsetsOnly ? n.start + 0.001 : n.start + n.length - 0.1;
        for (double t = from; t <= to; t += hop)
        {
            const auto i = std::min ((size_t) (t / hop), path.size() - 1);
            e += std::fabs (path[i] - truth.at (t)) * 1000.0;
            ++c;
        }
    }
    return c ? e / c : 0.0;
}
} // namespace

TEST_CASE ("held vowels: found in both takes, never across two notes")
{
    for (uint32_t seed : { 1u, 2u, 3u, 4u })
    {
        const auto p = makeLongPair (seed);
        const auto a = align::analysePair (p.guide.audio.data(), p.guide.audio.size(), p.dub.audio.data(), p.dub.audio.size(), 44100.0);
        int foundG = 0, foundD = 0, crossing = 0;
        auto check = [&] (const std::vector<align::Segment>& segs, const std::vector<synth::Note>& notes, int& found) {
            for (const auto& n : notes)
                for (const auto& s : segs)
                    if (s.start >= n.start - 0.02 && s.end <= n.start + n.length + 0.02 && s.end - s.start > 0.5 * n.length) { ++found; break; }
            for (const auto& s : segs)
            {
                bool inside = false;
                for (const auto& n : notes) inside = inside || (s.start >= n.start - 0.03 && s.end <= n.start + n.length + 0.03);
                crossing += inside ? 0 : 1;
            }
        };
        check (a.guideSustains, p.g, foundG);
        check (a.dubSustains, p.d, foundD);
        std::printf ("seed %u: held vowels found guide %d/8, dub %d/8, outside a note %d\n", seed, foundG, foundD, crossing);
        CHECK (foundG >= 7);
        CHECK (foundD >= 7);
        CHECK (crossing == 0);
    }
}

TEST_CASE ("held vowels: body smoothed, starts still aligned")
{
    for (uint32_t seed : { 1u, 2u, 3u, 4u })
    {
        const auto p = makeLongPair (seed);
        const auto a = align::analysePair (p.guide.audio.data(), p.guide.audio.size(), p.dub.audio.data(), p.dub.audio.size(), 44100.0);
        const auto smooth = align::smoothSustains (a.path, a.hopSeconds, a.guideSustains, a.dubSustains, 1.0);
        const double r0 = bodyRoughness (a.path, a.hopSeconds, p.g), r1 = bodyRoughness (smooth, a.hopSeconds, p.g);
        const double on0 = meanError (a.path, a.hopSeconds, p.truth, p.g, true), on1 = meanError (smooth, a.hopSeconds, p.truth, p.g, true);
        const double b0 = meanError (a.path, a.hopSeconds, p.truth, p.g, false), b1 = meanError (smooth, a.hopSeconds, p.truth, p.g, false);
        std::printf ("seed %u: body wobble %.1f -> %.1f ms/s, body error %.1f -> %.1f ms, start error %.1f -> %.1f ms\n", seed, r0, r1, b0, b1, on0, on1);
        CHECK (r1 < 0.5 * r0);
        CHECK (b1 < b0 + 2.0);
        CHECK (on1 < on0 + 1.0);
    }
}

TEST_CASE ("held vowels: tuning (debug)", "[.tune]")
{
    for (double factor : { 0.8, 1.0, 1.3, 1.6, 2.0, 2.5 })
        for (double lvl : { -38.0, -30.0 })
        {
            int found = 0, crossing = 0;
            for (uint32_t seed : { 1u, 2u, 3u, 4u })
            {
                const auto p = makeLongPair (seed);
                const auto f = align::analyse (p.guide.audio.data(), p.guide.audio.size(), 44100.0);
                align::SustainSettings s;
                s.fluxFactor = factor;
                s.minLevelDb = lvl;
                const auto segs = align::findSustains (f, s);
                for (const auto& n : p.g)
                    for (const auto& sg : segs)
                        if (sg.start >= n.start - 0.02 && sg.end <= n.start + n.length + 0.02 && sg.end - sg.start > 0.5 * n.length) { ++found; break; }
                for (const auto& sg : segs)
                {
                    bool inside = false;
                    for (const auto& n : p.g) inside = inside || (sg.start >= n.start - 0.03 && sg.end <= n.start + n.length + 0.03);
                    crossing += inside ? 0 : 1;
                }
            }
            std::printf ("factor %.1f level %.0f: found %d/32, crossing %d\n", factor, lvl, found, crossing);
        }
}
