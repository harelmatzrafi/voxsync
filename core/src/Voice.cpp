// SPDX-License-Identifier: GPL-3.0-or-later
#include "align/Voice.h"

#include <algorithm>
#include <cmath>

namespace align
{
namespace
{
double interpPath (const std::vector<double>& p, double hop, double t)
{
    if (p.empty()) return t;
    const double x = t / hop;
    if (x <= 0) return p.front() + t;
    const auto i = (std::size_t) x;
    if (i + 1 >= p.size()) return p.back() + (t - (double) (p.size() - 1) * hop);
    const double f = x - (double) i;
    return p[i] + f * (p[i + 1] - p[i]);
}

std::vector<double> movingAverage (const std::vector<double>& v, int R)
{
    const int n = (int) v.size();
    std::vector<double> out ((std::size_t) n, 0.0), pre ((std::size_t) n + 1, 0.0);
    for (int i = 0; i < n; ++i) pre[(std::size_t) i + 1] = pre[(std::size_t) i] + v[(std::size_t) i];
    for (int i = 0; i < n; ++i)
    {
        const int a = std::max (0, i - R), b = std::min (n, i + R + 1);
        out[(std::size_t) i] = (pre[(std::size_t) b] - pre[(std::size_t) a]) / (double) (b - a);
    }
    return out;
}
} // namespace

float PitchTrack::at (double seconds) const
{
    if (hz.empty() || seconds < 0) return 0.f;
    const auto i = (std::size_t) std::lround (seconds / hop);
    return i < hz.size() ? hz[i] : 0.f;
}

// --------------------------------------------------------------------------------------------------------------- pitch
PitchTrack trackPitch (const float* x, std::size_t n, double sr, double hop)
{
    PitchTrack out;
    out.hop = hop;
    if (x == nullptr || n == 0 || sr <= 0) return out;
    // Decimate to ~11 kHz (box filter): plenty for a singing voice's fundamental, and 16x less work.
    const int D = std::max (1, (int) std::floor (sr / 11025.0));
    const double srd = sr / D;
    const std::size_t nd = n / (std::size_t) D;
    std::vector<float> xd (nd);
    for (std::size_t i = 0; i < nd; ++i)
    {
        float s = 0.f;
        for (int k = 0; k < D; ++k) s += x[i * (std::size_t) D + (std::size_t) k];
        xd[i] = s / (float) D;
    }
    const int W = (int) std::lround (0.032 * srd), tauMin = std::max (2, (int) std::floor (srd / 1000.0)), tauMax = (int) std::ceil (srd / 65.0);
    const auto frames = (std::size_t) ((double) n / sr / hop) + 1;
    out.hz.assign (frames, 0.f);
    out.confidence.assign (frames, 0.f);

    std::vector<double> rms (frames, 0.0);
    double maxRms = 0;
    for (std::size_t f = 0; f < frames; ++f)
    {
        const long c = (long) std::lround ((double) f * hop * srd), a = c - W / 2;
        double e = 0;
        for (int j = 0; j < W; ++j) { const long p = a + j; const double v = (p >= 0 && (std::size_t) p < nd) ? xd[(std::size_t) p] : 0.0; e += v * v; }
        rms[f] = std::sqrt (e / W);
        maxRms = std::max (maxRms, rms[f]);
    }
    const double gate = maxRms * std::pow (10.0, -40.0 / 20.0);
    std::vector<double> d ((std::size_t) tauMax + 2, 0.0), cm ((std::size_t) tauMax + 2, 1.0);
    for (std::size_t f = 0; f < frames; ++f)
    {
        if (rms[f] < gate || rms[f] <= 0) continue;
        const long c = (long) std::lround ((double) f * hop * srd), a = c - W / 2;
        if (a < 0 || (std::size_t) (a + W + tauMax) >= nd) continue;
        const float* s = xd.data() + a;
        for (int tau = 1; tau <= tauMax; ++tau)
        {
            double acc = 0;
            for (int j = 0; j < W; ++j) { const double t = (double) s[j] - s[j + tau]; acc += t * t; }
            d[(std::size_t) tau] = acc;
        }
        double run = 0;
        cm[0] = 1.0;
        for (int tau = 1; tau <= tauMax; ++tau)
        {
            run += d[(std::size_t) tau];
            cm[(std::size_t) tau] = run > 0 ? d[(std::size_t) tau] * tau / run : 1.0;
        }
        int best = -1;
        for (int tau = tauMin; tau < tauMax; ++tau)
            if (cm[(std::size_t) tau] < 0.15)
            {
                while (tau + 1 < tauMax && cm[(std::size_t) tau + 1] < cm[(std::size_t) tau]) ++tau;
                best = tau;
                break;
            }
        if (best < 0)
        {
            best = tauMin;
            for (int tau = tauMin; tau < tauMax; ++tau) if (cm[(std::size_t) tau] < cm[(std::size_t) best]) best = tau;
            if (cm[(std::size_t) best] > 0.25) continue; // no clear period: unvoiced
        }
        double tauF = best;
        if (best > 1 && best + 1 <= tauMax)
        {
            const double y0 = cm[(std::size_t) best - 1], y1 = cm[(std::size_t) best], y2 = cm[(std::size_t) best + 1], den = y0 - 2 * y1 + y2;
            if (std::fabs (den) > 1e-12) tauF += std::clamp (0.5 * (y0 - y2) / den, -0.5, 0.5);
        }
        out.hz[f] = (float) (srd / tauF);
        out.confidence[f] = (float) std::clamp (1.0 - cm[(std::size_t) best], 0.0, 1.0);
    }
    return out;
}

std::vector<float> pitchMatchCurve (const PitchTrack& g, const PitchTrack& d, const std::vector<double>& path, double pathHop, double amount, double smoothSeconds)
{
    const std::size_t K = g.hz.size();
    std::vector<float> out (K, 0.f);
    amount = std::clamp (amount, 0.0, 1.0);
    if (K == 0 || amount <= 0.0 || d.hz.empty()) return out;
    std::vector<double> diff (K, 0.0), valid (K, 0.0);
    for (std::size_t k = 0; k < K; ++k)
    {
        const double t = (double) k * g.hop, ds = interpPath (path, pathHop, t);
        const auto j = (std::size_t) std::lround (ds / d.hop);
        if (j >= d.hz.size()) continue;
        const double gh = g.hz[k], dh = d.hz[j];
        if (gh <= 0 || dh <= 0 || g.confidence[k] < 0.6f || d.confidence[j] < 0.6f) continue;
        const double st = 12.0 * std::log2 (gh / dh);
        if (std::fabs (st) > 1.5) continue; // another note or an octave error: leave it alone
        diff[k] = st;
        valid[k] = 1.0;
    }
    const int R = std::max (1, (int) std::lround (0.5 * smoothSeconds / g.hop));
    const auto sd = movingAverage (diff, R), sv = movingAverage (valid, R);
    for (std::size_t k = 0; k < K; ++k)
    {
        // average over the valid frames, faded in and out by how much of the window is valid: no jumps at note edges
        const double v = sv[k] > 1e-6 ? sd[k] / sv[k] : 0.0;
        out[k] = (float) (amount * v * std::min (1.0, sv[k] * 1.5));
    }
    return out;
}

// ------------------------------------------------------------------------------------------------------------- breaths
std::vector<Segment> findBreaths (const PitchTrack& p, const Features& f, double minSeconds)
{
    std::vector<Segment> out;
    const int N = f.frames;
    const double hop = f.hopSeconds;
    int start = -1;
    auto close = [&] (int end) {
        if (start >= 0 && (end - start) * hop >= minSeconds) out.push_back ({ start * hop, end * hop });
        start = -1;
    };
    for (int i = 0; i < N; ++i)
    {
        const float lv = f.level[(std::size_t) i];
        const bool breath = lv > -55.f && lv < -20.f && p.at (i * hop) <= 0.f;
        if (breath && start < 0) start = i;
        if (! breath) close (i);
    }
    close (N);
    return out;
}

// ----------------------------------------------------------------------------------------------------------- note ends
namespace
{
std::vector<int> noteEnds (const Features& f)
{
    std::vector<int> ends;
    const int N = f.frames;
    std::vector<double> lv ((std::size_t) N);
    for (int i = 0; i < N; ++i) lv[(std::size_t) i] = f.level[(std::size_t) i];
    const auto sm = movingAverage (lv, 1);
    constexpr double cross = -36.0;
    const int before = (int) std::lround (0.10 / f.hopSeconds), after = (int) std::lround (0.04 / f.hopSeconds);
    for (int i = before; i + after < N; ++i)
    {
        if (! (sm[(std::size_t) i - 1] >= cross && sm[(std::size_t) i] < cross)) continue;
        double m = 0;
        for (int k = i - before; k < i; ++k) m += sm[(std::size_t) k];
        if (m / before < -30.0) continue; // was not a held note
        bool quiet = true;
        for (int k = i; k < i + after; ++k) quiet = quiet && sm[(std::size_t) k] < cross;
        if (quiet) ends.push_back (i);
    }
    return ends;
}
} // namespace

std::vector<double> snapNoteEnds (const std::vector<double>& path, const Features& g, const Features& d)
{
    std::vector<double> out = path;
    const int N = (int) path.size();
    if (N < 8 || g.frames == 0 || d.frames == 0) return out;
    const double hop = g.hopSeconds;
    const auto ge = noteEnds (g), de = noteEnds (d);
    if (ge.empty() || de.empty()) return out;
    const int W1 = (int) std::lround (0.15 / hop), W2 = (int) std::lround (0.06 / hop);
    for (int gi : ge)
    {
        if (gi >= N) continue;
        const double e = path[(std::size_t) gi];
        double best = 1e9;
        for (int dj : de)
        {
            const double c = dj * d.hopSeconds - e;
            if (std::fabs (c) <= 0.08 && std::fabs (c) < std::fabs (best)) best = c;
        }
        if (best > 1e8) continue;
        for (int k = std::max (0, gi - W1); k <= std::min (N - 1, gi + W2); ++k)
        {
            const double w = k <= gi ? (double) (k - (gi - W1)) / W1 : 1.0 - (double) (k - gi) / W2;
            out[(std::size_t) k] += best * std::clamp (w, 0.0, 1.0);
        }
    }
    for (int i = 1; i < N; ++i) out[(std::size_t) i] = std::max (out[(std::size_t) i], out[(std::size_t) i - 1]);
    return out;
}

// ---------------------------------------------------------------------------------------------------------- clip edges
std::vector<double> lockEdges (const std::vector<double>& p, double hop, double edgeSeconds)
{
    std::vector<double> out = p;
    const int N = (int) p.size();
    const int E = std::max (1, (int) std::lround (edgeSeconds / hop));
    for (int i = 0; i < N; ++i)
    {
        const double w = std::min ({ 1.0, (double) i / E, (double) (N - 1 - i) / E });
        const double t = i * hop;
        out[(std::size_t) i] = t + std::max (0.0, w) * (p[(std::size_t) i] - t);
    }
    for (int i = 1; i < N; ++i) out[(std::size_t) i] = std::max (out[(std::size_t) i], out[(std::size_t) i - 1]);
    return out;
}

// ----------------------------------------------------------------------------------------------------------- levels
void matchLevels (std::vector<std::vector<float>>& a, const float* g, std::size_t n, double sr, double maxDb)
{
    if (a.empty() || g == nullptr || n == 0) return;
    const auto hop = (std::size_t) std::max (1.0, 0.005 * sr), win = (std::size_t) std::max (1.0, 0.02 * sr);
    const std::size_t F = n / hop + 1;
    std::vector<double> gd (F), dd (F);
    for (std::size_t f = 0; f < F; ++f)
    {
        const std::size_t c = f * hop, s = c > win / 2 ? c - win / 2 : 0, e = std::min (n, s + win);
        double eg = 0, ed = 0;
        for (std::size_t i = s; i < e; ++i)
        {
            eg += (double) g[i] * g[i];
            double m = 0;
            for (const auto& ch : a) m += i < ch.size() ? ch[i] : 0.f;
            m /= (double) a.size();
            ed += m * m;
        }
        const double len = (double) std::max<std::size_t> (1, e - s);
        gd[f] = 10.0 * std::log10 (eg / len + 1e-12);
        dd[f] = 10.0 * std::log10 (ed / len + 1e-12);
    }
    const double gMax = *std::max_element (gd.begin(), gd.end()), dMax = *std::max_element (dd.begin(), dd.end());
    double gm = 0, dm = 0;
    int cnt = 0;
    std::vector<char> both (F, 0);
    for (std::size_t f = 0; f < F; ++f)
        if (gd[f] > gMax - 45.0 && dd[f] > dMax - 45.0) { both[f] = 1; gm += gd[f]; dm += dd[f]; ++cnt; }
    if (cnt < 10) return;
    gm /= cnt; dm /= cnt;
    std::vector<double> gain (F, 0.0);
    for (std::size_t f = 0; f < F; ++f)
        if (both[f]) gain[f] = std::clamp ((gd[f] - gm) - (dd[f] - dm), -maxDb, maxDb);
    gain = movingAverage (gain, 8); // ~40 ms
    for (std::size_t i = 0; i < n; ++i)
    {
        const double x = (double) i / (double) hop;
        const auto f = std::min (F - 1, (std::size_t) x);
        const double fr = x - (double) f, gdb = gain[f] + (f + 1 < F ? fr * (gain[f + 1] - gain[f]) : 0.0);
        const float k = (float) std::pow (10.0, gdb / 20.0);
        for (auto& ch : a) if (i < ch.size()) ch[i] *= k;
    }
}
} // namespace align
