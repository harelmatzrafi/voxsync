// SPDX-License-Identifier: GPL-3.0-or-later
// Note ends, pitch tracking and matching, breaths, level matching, locked edges.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "SynthVoice.h"
#include "align/Pipeline.h"

namespace
{
double endError (const synth::Pair& p, const std::vector<double>& path, double hop, bool ends)
{
    double e = 0;
    int c = 0;
    for (std::size_t k = ends ? 1 : 0; k < p.truth.points.size(); k += 2)
    {
        const auto& pt = p.truth.points[k];
        const auto i = std::min ((std::size_t) (pt.first / hop), path.size() - 1);
        e += std::fabs (path[i] - pt.second) * 1000.0;
        ++c;
    }
    return e / c;
}

double medianPitchInNotes (const align::PitchTrack& t, const std::vector<synth::Note>& notes)
{
    std::vector<double> ratios;
    for (const auto& n : notes)
        for (double s = n.start + 0.08; s < n.start + n.length - 0.08; s += t.hop)
            if (const float h = t.at (s); h > 0) ratios.push_back (12.0 * std::log2 (h / n.f0));
    if (ratios.empty()) return 99;
    std::nth_element (ratios.begin(), ratios.begin() + (long) ratios.size() / 2, ratios.end());
    return ratios[ratios.size() / 2];
}
} // namespace

TEST_CASE ("note ends: snapping brings the double's note ends onto the guide's")
{
    double before = 0, after = 0, onB = 0, onA = 0;
    for (uint32_t seed : { 1u, 2u, 3u, 4u, 5u, 6u })
    {
        const auto p = synth::makePair (seed, 0.10);
        const auto raw = align::alignSignals (p.guide.audio.data(), p.guide.audio.size(), p.dub.audio.data(), p.dub.audio.size(), 44100.0);
        const auto a = align::analysePair (p.guide.audio.data(), p.guide.audio.size(), p.dub.audio.data(), p.dub.audio.size(), 44100.0);
        before += endError (p, raw, 0.005, true); after += endError (p, a.path, 0.005, true);
        onB += endError (p, raw, 0.005, false); onA += endError (p, a.path, 0.005, false);
    }
    std::printf ("note ends %.1f -> %.1f ms, note starts %.1f -> %.1f ms (mean of 6 takes)\n", before / 6, after / 6, onB / 6, onA / 6);
    CHECK (after < before);
    CHECK (onA < onB + 1.0);
}

TEST_CASE ("pitch: tracked within a few cents on sung notes")
{
    const auto p = synth::makePair (3, 0.0);
    const auto t = align::trackPitch (p.guide.audio.data(), p.guide.audio.size(), 44100.0);
    const double st = medianPitchInNotes (t, p.guide.notes);
    std::printf ("pitch tracking: median error %.3f semitones\n", st);
    CHECK (std::fabs (st) < 0.15);
}

TEST_CASE ("pitch matching: a flat double is brought up to the guide, a wrong note is left alone")
{
    const double flat = std::pow (2.0, -0.4 / 12.0); // 40 cents flat
    const auto p = synth::makePair (4, 0.08, 0, 18, flat);
    auto a = align::analysePair (p.guide.audio.data(), p.guide.audio.size(), p.dub.audio.data(), p.dub.audio.size(), 44100.0);
    align::RenderSettings r;
    r.protect = 1.0;
    const auto plain = align::renderAnalysis ({ p.dub.audio }, a, r);
    r.pitchMatch = 1.0;
    const auto matched = align::renderAnalysis ({ p.dub.audio }, a, r);
    const auto tp = align::trackPitch (plain.channels[0].data(), plain.channels[0].size(), 44100.0);
    const auto tm = align::trackPitch (matched.channels[0].data(), matched.channels[0].size(), 44100.0);
    const double ep = medianPitchInNotes (tp, p.guide.notes), em = medianPitchInNotes (tm, p.guide.notes);
    std::printf ("pitch matching: double %.2f st from guide -> %.2f st\n", ep, em);
    CHECK (std::fabs (em) < std::fabs (ep) * 0.5);
    // a fifth apart (harmony): nothing to "correct"
    const auto h = synth::makePair (4, 0.08, 0, 18, 1.5);
    auto ah = align::analysePair (h.guide.audio.data(), h.guide.audio.size(), h.dub.audio.data(), h.dub.audio.size(), 44100.0, {}, align::harmonyAnalysis());
    const auto curve = align::pitchMatchCurve (ah.guidePitch, ah.dubPitch, ah.path, ah.hopSeconds, 1.0);
    float worst = 0;
    for (float v : curve) worst = std::max (worst, std::fabs (v));
    CHECK (worst < 0.05f);
}

TEST_CASE ("breaths: found between phrases, never inside a sung note")
{
    // two phrases with a 0.7 s gap; the double breathes in the gap (250 ms of soft noise)
    std::vector<synth::Note> g { { 0.4, 0.8, 0, 220.0, true }, { 1.9, 0.9, 3, 246.9, true }, { 3.0, 0.6, 1, 261.6, false } };
    auto d = g;
    for (auto& n : d) n.start += 0.03;
    auto guide = synth::render (g, 44100.0, 4.2, 11), dub = synth::render (d, 44100.0, 4.2, 23, 18.0);
    std::mt19937 rng (9);
    std::normal_distribution<double> gn (0, 1);
    const auto b0 = (std::size_t) (1.45 * 44100.0);
    double lp = 0;
    for (std::size_t i = 0; i < (std::size_t) (0.25 * 44100); ++i) { lp = 0.7 * lp + 0.3 * gn (rng); dub.audio[b0 + i] += (float) (0.02 * lp * std::sin (3.14159 * i / (0.25 * 44100))); }
    const auto a = align::analysePair (guide.audio.data(), guide.audio.size(), dub.audio.data(), dub.audio.size(), 44100.0);
    int inside = 0;
    bool found = false;
    for (const auto& br : a.breaths)
    {
        for (const auto& n : d) if (br.start < n.start + n.length - 0.06 && br.end > n.start + 0.06) ++inside;
        if (br.start < 1.6 && br.end > 1.55) found = true;
    }
    std::printf ("breaths: %d found, inside a note: %d, the added breath found: %d\n", (int) a.breaths.size(), inside, (int) found);
    CHECK (inside == 0);
    CHECK (found);
}

TEST_CASE ("level matching follows the guide's swell, keeps the double's own level")
{
    const double sr = 44100.0;
    const std::size_t n = (std::size_t) (2.0 * sr);
    std::vector<float> g (n), d (n);
    for (std::size_t i = 0; i < n; ++i)
    {
        const double t = i / sr, env = 0.1 + 0.9 * t / 2.0; // guide swells
        g[i] = (float) (0.3 * env * std::sin (6.283 * 220 * t));
        d[i] = (float) (0.05 * std::sin (6.283 * 221 * t));  // double flat level, much quieter
    }
    std::vector<std::vector<float>> a { d };
    align::matchLevels (a, g.data(), n, sr);
    auto rmsAt = [&] (const std::vector<float>& x, double t) { double e = 0; const auto s = (std::size_t) (t * sr); for (std::size_t i = s; i < s + 2205; ++i) e += x[i] * x[i]; return std::sqrt (e / 2205); };
    const double early = rmsAt (a[0], 0.3), late = rmsAt (a[0], 1.6);
    std::printf ("level matching: double late/early %.2f (guide %.2f)\n", late / early, rmsAt (g, 1.6) / rmsAt (g, 0.3));
    CHECK (late / early > 2.0);
    CHECK (rmsAt (a[0], 1.0) < 0.12); // own overall level kept (not raised to the guide's)
}

TEST_CASE ("locked edges: no shift at the clip's start and end")
{
    std::vector<double> p (400);
    for (std::size_t i = 0; i < p.size(); ++i) p[i] = i * 0.005 + 0.05;
    const auto l = align::lockEdges (p, 0.005);
    CHECK (std::fabs (l.front() - 0.0) < 1e-9);
    CHECK (std::fabs (l.back() - 399 * 0.005) < 1e-9);
    CHECK (std::fabs (l[200] - p[200]) < 1e-9);
}

TEST_CASE ("breaths debug", "[.dbg]")
{
    std::vector<synth::Note> g { { 0.4, 0.8, 0, 220.0, true }, { 1.9, 0.9, 3, 246.9, true }, { 3.0, 0.6, 1, 261.6, false } };
    auto d = g;
    for (auto& n : d) n.start += 0.03;
    auto dub = synth::render (d, 44100.0, 4.2, 23, 18.0);
    std::mt19937 rng (9);
    std::normal_distribution<double> gn (0, 1);
    const auto b0 = (std::size_t) (1.45 * 44100.0);
    double lp = 0;
    for (std::size_t i = 0; i < (std::size_t) (0.25 * 44100); ++i) { lp = 0.7 * lp + 0.3 * gn (rng); dub.audio[b0 + i] += (float) (0.02 * lp * std::sin (3.14159 * i / (0.25 * 44100))); }
    const auto f = align::analyse (dub.audio.data(), dub.audio.size(), 44100.0);
    const auto pt = align::trackPitch (dub.audio.data(), dub.audio.size(), 44100.0);
    for (double t = 1.40; t < 1.75; t += 0.02) std::printf ("t %.3f level %.1f hz %.1f\n", t, f.level[(std::size_t) (t / 0.005)], pt.at (t));
}
