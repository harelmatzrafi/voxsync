// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Voice tools around the alignment: pitch tracking and pitch matching, breaths, note ends, level matching, locked clip edges.
#include <cstddef>
#include <vector>

#include "align/Align.h"

namespace align
{
// Fundamental frequency every `hop` seconds (YIN on a decimated signal). hz = 0 where unvoiced (breath, consonant, silence).
struct PitchTrack
{
    double hop = 0.01;
    std::vector<float> hz, confidence; // confidence 0..1
    float at (double seconds) const;   // nearest frame, 0 outside
};
PitchTrack trackPitch (const float* x, std::size_t n, double sampleRate, double hop = 0.01);

// Pitch matching: semitones to shift the double, one value every `guide.hop` seconds of OUTPUT (guide) time. Only where both takes sing a clear
// note within 1.5 semitones of each other (no octave or wrong-note "corrections"). Smoothed over `smoothSeconds`, so the double keeps its own
// vibrato and only its intonation follows the guide. `amount` 0..1.
std::vector<float> pitchMatchCurve (const PitchTrack& guide, const PitchTrack& dub, const std::vector<double>& pathSeconds, double pathHop,
                                    double amount, double smoothSeconds = 0.12);

// Breaths and other unvoiced noise between phrases (dub time, seconds): quiet, unpitched stretches. Played at their own speed, like consonants.
std::vector<Segment> findBreaths (const PitchTrack& dubPitch, const Features& dubFeatures, double minSeconds = 0.08);

// Note ends: where a held note stops in the guide, move the path so the double's own note end lands there too (the frame-by-frame match is
// weakest on the fade at the end of a note). Changes the path only near note ends.
std::vector<double> snapNoteEnds (const std::vector<double>& pathSeconds, const Features& guide, const Features& dub);

// Locked clip edges: the shift fades to zero over `edgeSeconds` at both ends, so the clip starts and ends exactly where it was.
std::vector<double> lockEdges (const std::vector<double>& pathSeconds, double hopSeconds, double edgeSeconds = 0.08);

// Level matching: the double follows the guide's phrasing dynamics (swells, fades) while keeping its own overall level. In place, at most ±maxDb.
void matchLevels (std::vector<std::vector<float>>& aligned, const float* guideMono, std::size_t n, double sampleRate, double maxDb = 9.0);
} // namespace align
