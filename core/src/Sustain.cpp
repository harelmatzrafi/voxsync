// SPDX-License-Identifier: GPL-3.0-or-later
// Held vowels: find them, and keep their body from wobbling (see Align.h).
#include "align/Align.h"

#include <algorithm>
#include <cmath>

namespace align
{
std::vector<Segment> findSustains (const Features& f, const SustainSettings& s)
{
    std::vector<Segment> out;
    const int N = f.frames;
    if (N < 8 || f.dim < 2) return out;
    const double hop = f.hopSeconds;

    // Spectral change over 10 ms, ignoring c0 (overall level): a held vowel keeps its shape even when it swells or fades.
    std::vector<double> flux ((size_t) N, 0.0);
    for (int i = 2; i < N; ++i)
    {
        double d = 0;
        const float* a = f.row (i);
        const float* b = f.row (i - 2);
        for (int k = 1; k < f.dim; ++k) { const double t = (double) a[k] - b[k]; d += t * t; }
        flux[(size_t) i] = std::sqrt (d);
    }
    flux[0] = flux[1] = flux[2];
    // Moving average over ~35 ms: vibrato and breath noise are smoothed out, transitions are not.
    const int R = 3;
    std::vector<double> sm ((size_t) N, 0.0);
    for (int i = 0; i < N; ++i)
    {
        double a = 0;
        int c = 0;
        for (int k = std::max (0, i - R); k <= std::min (N - 1, i + R); ++k) { a += flux[(size_t) k]; ++c; }
        sm[(size_t) i] = a / c;
    }
    std::vector<double> voiced;
    for (int i = 0; i < N; ++i)
        if (f.level[(size_t) i] > (float) s.minLevelDb) voiced.push_back (sm[(size_t) i]);
    if (voiced.size() < 8) return out;
    std::nth_element (voiced.begin(), voiced.begin() + (long) voiced.size() / 2, voiced.end());
    const double thr = s.fluxFactor * voiced[voiced.size() / 2];

    std::vector<char> steady ((size_t) N, 0);
    for (int i = 0; i < N; ++i) steady[(size_t) i] = f.level[(size_t) i] > (float) s.minLevelDb && sm[(size_t) i] < thr;
    // Bridge short gaps (a vibrato peak, a breath).
    const int bridge = (int) std::lround (s.bridgeSeconds / hop);
    for (int i = 0; i < N;)
    {
        if (steady[(size_t) i]) { ++i; continue; }
        int j = i;
        while (j < N && ! steady[(size_t) j]) ++j;
        if (i > 0 && j < N && j - i <= bridge) std::fill (steady.begin() + i, steady.begin() + j, 1);
        i = j;
    }
    const int minFrames = (int) std::lround (s.minSeconds / hop);
    for (int i = 0; i < N;)
    {
        if (! steady[(size_t) i]) { ++i; continue; }
        int j = i;
        while (j < N && steady[(size_t) j]) ++j;
        if (j - i >= minFrames) out.push_back ({ i * hop, (j - 1) * hop });
        i = j;
    }
    return out;
}

namespace
{
// Share of [a, b] covered by the segments.
double covered (const std::vector<Segment>& segs, double a, double b)
{
    if (b <= a) return 0.0;
    double c = 0;
    for (const auto& s : segs) c += std::max (0.0, std::min (b, s.end) - std::max (a, s.start));
    return c / (b - a);
}
} // namespace

std::vector<double> smoothSustains (const std::vector<double>& p, double hop, const std::vector<Segment>& gS, const std::vector<Segment>& dS, double amount,
                                    double edgeSeconds)
{
    amount = std::clamp (amount, 0.0, 1.0);
    std::vector<double> out = p;
    const int N = (int) p.size();
    if (amount <= 0.0 || N < 4) return out;
    const int edge = std::max (1, (int) std::lround (edgeSeconds / hop));
    for (const auto& g : gS)
    {
        const int ia = std::clamp ((int) std::ceil (g.start / hop), 0, N - 1), ib = std::clamp ((int) std::floor (g.end / hop), 0, N - 1);
        const int ea = ia + edge, eb = ib - edge;
        if (eb - ea < 6) continue;
        // The double must hold its vowel over the same stretch, or this is not the same held note (or the words are not matched yet).
        if (! dS.empty() && covered (dS, p[(size_t) ea], p[(size_t) eb]) < 0.7) continue;
        if (dS.empty()) continue;
        const double pa = p[(size_t) ea], pb = p[(size_t) eb];
        for (int k = ea + 1; k < eb; ++k)
        {
            const double lin = pa + (pb - pa) * (double) (k - ea) / (double) (eb - ea);
            out[(size_t) k] = p[(size_t) k] + amount * (lin - p[(size_t) k]);
        }
    }
    for (int i = 1; i < N; ++i) out[(size_t) i] = std::max (out[(size_t) i], out[(size_t) i - 1]);
    return out;
}
} // namespace align
