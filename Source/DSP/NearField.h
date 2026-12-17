#pragma once

// What stands between the reeds and the microphones besides the open air: the
// air inside the bellows, and the player and the instrument's own halves.
//
// Why it is here. A recorded reed is not the model's reed (README, Known
// gaps): on La Melodiosa's single reeds (Petri Pohjanmies, CC BY; 24 held
// notes, D#4-C7) the 2nd to 12th harmonics scatter 3.5-8 dB about a straight
// fall (median 5.7), where the model's scattered 2-4.7 and its 2nd and 3rd
// sat at -5 dB on every key; over a held note each harmonic moves 1.9 dB
// against the fundamental (standard deviation, the median; 0.7-4.8 from the
// 10th to the 90th percentile) and the harmonics' levels correlate 0.2 with
// it, where the model's moved 0.35 dB (0.2-0.8) and correlated 0.99. The push and the pull reed of one key, two tongues
// behind one pallet, agree within 1-4 dB on most harmonics where neighbouring
// keys differ by 20: the scatter belongs to the path, not to the tongue. And
// of a tremolo pair each partial beats to its own depth (a Hohner's first
// four, Marek Kintosh's samples: 0.62, 0.28, 0.44, 0.43 on one key; La
// Melodiosa's 0.23, 0.17, 0.58, 0.52), where the model's pair, two like reeds
// through one path, beat to one depth on every partial (0.93, 0.91, 0.91,
// 0.91), which is what two detuned oscillators do (Tools/measure_partials.py).
//
// The bellows' air. A reed's pulses of air leave the bellows as they enter
// the chamber, so the same flow sounds into the bellows with the other sign.
// The bellows are a box of air 0.41 x 0.19 m and as deep as they stand open
// (RespiraEngine.cpp, kBellowsVolume), whose walls are card and cloth of about
// 1 kg/m2 (Mechanics.h): by the mass law those pass what is in the box almost
// whole at 220 Hz and 6 dB less each octave above. Its air rings along its
// length (418 Hz and its multiples), across it (903 Hz) and through its depth,
// which the hand moves: every note is played on bellows that open or close,
// so the box under a held note is never the same box twice. Three delay
// loops, one each way, exchange their sound at the walls (a Householder
// reflection) and lose a quarter of it on each pass, more of the treble; each
// rank's reeds stand at their own place in the box, on their own block, so
// each drives the three ways by its own shares. Below its first mode the box
// is the spring the reeds already blow against (the bellows pressure), so
// what leaves is taken from 350 Hz up. It leaves through the folds, between
// the two halves.
//
// The player and the instrument. The treble's sound also reaches the pair by
// way of the player's lap under the keyboard, the chest and arm behind it,
// and the bass half beyond the bellows, which moves with them. Each is one
// reflection, later and softer than the direct sound and duller off cloth,
// from its own direction; each rank's holes lie 15 mm from the next under the
// pallet, so each rank's reflections arrive a little apart.
//
// Lengths are a full-size instrument's on a seated player, estimated. Reflection
// amplitudes are bounded below ~0.42x the direct wave (with soft saturation at
// high Life, and the true geometric sin(14 deg) ~ 0.25 projection of bellows
// opening onto the microphone axis 1 m ahead) so moving delays never carve
// deep phaser-like comb notches. Life scales them as it scales every other
// departure from the ideal instrument: none at Life 0, where the reeds sound in
// free air as before, 1.0x at Life 0.5 and 1.2x at Life 1.0.

#include "DspMath.h"
#include "ProtocodusDSP/Filters/DelayLine.h"
#include "ProtocodusDSP/Math/FastMath.h"

#include <array>

namespace respira {

struct NearField {
    static constexpr int kRanks = 5;          // the treble ranks, kRankL .. kRankH
    static constexpr int kSize = 1024;        // samples: 2.7 ms at 384 kHz
    static constexpr int kPaths = 3, kWays = 3;
    static constexpr double kSoundSpeed = 343.0;

    // A reflection: its path over the direct one (m) with the bellows half
    // open, how much of the bellows' travel and of the player's sway (sideways
    // and towards the pair) lengthens it, its level against the direct sound,
    // where it comes from across the pair (-1 left .. 1 right, against the
    // treble's own place), how the ranks' row lies along it, and whether its
    // length is the instrument's size (Frame, reach): the lap and the bass
    // half are as far as the instrument is large, the chest as near behind
    // any keyboard.
    struct Path { double metres, travel, side, depth, level, pan, row; bool sized; };
    static constexpr std::array<Path, kPaths> kPath { {
        { 0.30, 0.0,  0.15,  0.30, 0.14,  0.00,  0.9, true },    // the lap under the keyboard
        { 0.14, 0.0,  0.40, -0.25, 0.11,  0.15, -0.7, false },   // the chest and right arm behind it
        { 0.42, 0.25, -0.30, 0.20, 0.10, -0.45,  0.5, true },    // the bass half, projected to mic 1 m ahead
    } };
    // The ranks' holes under one pallet, m from the 8' at pitch.
    static constexpr std::array<double, kRanks> kRow { { -0.040, 0.0, -0.025, 0.025, 0.045 } };
    static constexpr double kClothCorner = 2200.0;   // Hz: clothes and leather take the top off a reflection

    // The bellows' box: its length and width (kPleatLongWall, kPleatShortWall)
    // and its depth closed and open, the frames' own depth plus the travel.
    // These are the Default build's; a build of another size brings its own
    // (Frame, SetFrame).
    static constexpr double kBoxLength = 0.41, kBoxWidth = 0.19, kBoxClosed = 0.15, kBoxTravel = 0.077;
    static constexpr double kBoxVolume = 6.0e-3;
    static constexpr double kBoxKeeps = 0.65;         // of the sound, each pass
    static constexpr double kBoxCorner = 3000.0;      // Hz: the card and cloth absorb the treble first
    static constexpr double kWallCorner = 220.0;      // Hz: the mass law of 1 kg/m2
    static constexpr double kBoxFrom = 350.0;         // Hz: below its first mode the box is the bellows' spring
    // Each rank's share of the three ways (length, width, depth) by where its
    // block stands: the 16' and the 8' at pitch on the inner blocks, the
    // tremolo reeds and the 4' on the outer ones (ReedBank.h, Variation); the
    // bass side's blocks at the other end of the box.
    static constexpr std::array<std::array<double, kWays>, kRanks + 1> kShare { {
        { 0.9, 0.5, 0.7 }, { 0.6, -0.8, 0.9 }, { -0.7, 0.9, 0.5 }, { 0.8, 0.7, -0.6 }, { -0.5, -0.6, 0.8 },
        { 0.7, 0.6, -0.9 },
    } };
    // The instrument's own size, which the build brings (ReedBank.h, Build):
    // the bellows' section, depth closed and air capacity (m^3), and how far
    // the player's lap and the bass half lie from the treble against the
    // Default's, since a smaller instrument sits closer to both. `flat` marks
    // the ranks whose blocks lie flat in a tone chamber, turned a quarter
    // against the standing blocks: they drive the box's ways in another order.
    struct Frame {
        double length = kBoxLength, width = kBoxWidth, closed = kBoxClosed, reach = 1.0;
        double bellowsVolume = kBoxVolume;
        std::array<bool, kRanks> flat {};
    };
    // Levels at Life 0.5 (before soft saturation at high Life), bounded to avoid
    // comb-filter cancellation against the direct sound.
    static constexpr double kPathLevel = 1.0, kBoxLevel = 0.55;

    std::array<protocodus::dsp::filters::LazyRing<float, kSize>, kRanks> rank {};
    std::array<protocodus::dsp::filters::LazyRing<float, kSize>, kWays> way {};
    std::array<double, kWays> loss {};
    double rate = 48000.0, perMetre = 0.0;
    double travel = 0.5, side = 0.0, depth = 0.0, spread = -1.0;   // gliding
    double travelTarget = 0.5, sideTarget = 0.0, depthTarget = 0.0;
    double glide = 0.0, clothStep = 0.0, boxStep = 0.0, wallStep = 0.0, fromStep = 0.0;
    double clothL = 0.0, clothR = 0.0, clothLC = 0.0, clothRC = 0.0, wall = 0.0, from = 0.0;
    double pathScale = 1.0, boxScale = 1.0;   // other levels over these, for tests and listening sets
    // The build's frame, gliding where a length can: a new build under held
    // keys moves the box, it does not cut it.
    double length = kBoxLength, width = kBoxWidth, closed = kBoxClosed, boxTravel = kBoxTravel, reach = 1.0;
    double lengthTarget = kBoxLength, widthTarget = kBoxWidth, closedTarget = kBoxClosed, boxTravelTarget = kBoxTravel, reachTarget = 1.0;
    double boxGain = 1.0, fromHz = kBoxFrom;
    std::array<std::array<double, kWays>, kRanks + 1> share = kShare;

    // A smaller box rings higher and louder: the same reed's flow makes more
    // pressure in less air, through less wall, so what leaves goes as one
    // over the box's size, the cube root of its volume against the
    // Default's. Below its own first mode it is the bellows' spring, as the
    // Default's is below 350 Hz, 0.84 of its first mode.
    void SetFrame(const Frame& frame) {
        lengthTarget = frame.length;
        widthTarget = frame.width;
        closedTarget = frame.closed;
        boxTravelTarget = kBoxTravel * (frame.bellowsVolume / kBoxVolume)
                          * (kBoxLength * kBoxWidth) / (frame.length * frame.width);
        reachTarget = frame.reach;
        const double deep = closedTarget + 0.5 * boxTravelTarget, usual = kBoxClosed + 0.5 * kBoxTravel;
        boxGain = protocodus::dsp::math::Cbrt(kBoxLength * kBoxWidth * usual / (frame.length * frame.width * deep));
        fromHz = kBoxFrom * Max(kBoxLength, usual) / Max(Max(frame.length, frame.width), deep);
        fromStep = 1.0 - protocodus::dsp::math::Exp(-protocodus::dsp::math::kTwoPi * Min(fromHz, 0.45 * rate) / rate);
        for (int r = 0; r < kRanks; ++r)
            for (int w = 0; w < kWays; ++w)
                share[static_cast<std::size_t>(r)][static_cast<std::size_t>(w)] =
                    kShare[static_cast<std::size_t>(r)][static_cast<std::size_t>(frame.flat[static_cast<std::size_t>(r)] ? (w + 1) % kWays : w)];
    }
    void TakeFrame() {
        length = lengthTarget;
        width = widthTarget;
        closed = closedTarget;
        boxTravel = boxTravelTarget;
        reach = reachTarget;
    }
    bool quiet = true;

    void Prepare(double sampleRate) {
        rate = sampleRate;
        perMetre = rate / kSoundSpeed;
        const auto step = [&](double hz) {
            return 1.0 - protocodus::dsp::math::Exp(-protocodus::dsp::math::kTwoPi * Min(hz, 0.45 * rate) / rate);
        };
        glide = step(8.0);
        clothStep = step(kClothCorner);
        boxStep = step(kBoxCorner);
        wallStep = step(kWallCorner);
        fromStep = step(fromHz);
        Clear();
    }

    void Clear() {
        for (auto& r : rank) r.Reset();
        for (auto& w : way) w.Reset();
        loss.fill(0.0);
        clothL = clothR = clothLC = clothRC = wall = from = 0.0;
        travel = travelTarget;
        side = sideTarget;
        depth = depthTarget;
        spread = -1.0;
        TakeFrame();
        quiet = true;
    }

    // Where the bellows stand (0 closed .. 1 open) and where the player has
    // swayed to (m, to the right and towards the pair).
    void Move(double bellows, double sideways, double towards) {
        travelTarget = bellows;
        sideTarget = sideways;
        depthTarget = towards;
    }

    static double Read(const protocodus::dsp::filters::LazyRing<float, kSize>& line, double samples) {
        samples = protocodus::dsp::math::IsFinite(samples)
            ? Clamp(samples, 1.0, static_cast<double>(kSize - 3))
            : 1.0;
        const int whole = static_cast<int>(samples);
        const double part = samples - whole;
        const double ym1 = line.Tap(whole - 1);
        const double y0 = line.Tap(whole);
        const double y1 = line.Tap(whole + 1);
        const double y2 = line.Tap(whole + 2);
        // Cubic B-spline keeps delay-modulation zipper/interpolation noise low;
        // the reflection lines sit behind the 2.2 kHz kClothCorner filter, so
        // its top-octave roll-off shifts the full render by at most 0.04 dB.
        return protocodus::dsp::filters::InterpolateBSpline3(ym1, y0, y1, y2, part);
    }

    // One host sample. `in` holds each treble rank's sound at the pallet
    // holes and `inside` whether it sounds into a tone chamber; `bass` is the
    // bass side's. `amount` is Life's scale (0, 1 at Life 0.5, 2) and `apart`
    // how far the pair's axes stand apart against the usual 90 degrees (0 one
    // microphone, which hears every direction alike). Out come
    // the reflections to the left and the right of the treble's place, for
    // the open ranks and the tone chamber's, and what leaves the bellows' box.
    struct Out { double left = 0.0, right = 0.0, leftInside = 0.0, rightInside = 0.0, box = 0.0; };
    Out Process(const double* in, const bool* inside, double bass, double amount, double apart) {
        Out out;
        if (amount <= 0.0) {
            if (!quiet) Clear();
            return out;
        }
        if (quiet) {   // nothing in it and nothing coming: no work
            bool any = bass != 0.0;
            for (int r = 0; r < kRanks; ++r) any = any || in[r] != 0.0;
            if (!any) return out;
        }
        quiet = false;
        travel += glide * (travelTarget - travel);
        side += glide * (sideTarget - side);
        depth += glide * (depthTarget - depth);
        // Width glides as the pair's other gains do, so automating it never steps.
        spread = spread < 0.0 ? apart : spread + glide * (apart - spread);
        length += glide * (lengthTarget - length);
        width += glide * (widthTarget - width);
        closed += glide * (closedTarget - closed);
        boxTravel += glide * (boxTravelTarget - boxTravel);
        reach += glide * (reachTarget - reach);
        std::array<double, kWays> drive {};
        for (int r = 0; r < kRanks; ++r) {
            rank[static_cast<std::size_t>(r)].Write(static_cast<float>(in[r]));
            for (int w = 0; w < kWays; ++w) drive[static_cast<std::size_t>(w)] += share[static_cast<std::size_t>(r)][static_cast<std::size_t>(w)] * in[r];
        }
        for (int w = 0; w < kWays; ++w) drive[static_cast<std::size_t>(w)] += share[kRanks][static_cast<std::size_t>(w)] * bass;
        const double eff = 1.5 * amount / (0.5 + amount);
        const double level = eff * kPathLevel * pathScale;
        for (const Path& p : kPath) {
            const double metres = p.metres * (p.sized ? reach : 1.0) + p.travel * boxTravel * (travel - 0.5) + p.side * side + p.depth * depth;
            double open = 0.0, chamber = 0.0;
            for (int r = 0; r < kRanks; ++r) {
                const double v = Read(rank[static_cast<std::size_t>(r)], (metres + p.row * kRow[static_cast<std::size_t>(r)]) * perMetre);
                (inside[r] ? chamber : open) += v;
            }
            const double l = level * p.level * (1.0 - spread * p.pan), r = level * p.level * (1.0 + spread * p.pan);
            out.left += l * open;
            out.right += r * open;
            out.leftInside += l * chamber;
            out.rightInside += r * chamber;
        }
        clothL += clothStep * (out.left - clothL);
        clothR += clothStep * (out.right - clothR);
        clothLC += clothStep * (out.leftInside - clothLC);
        clothRC += clothStep * (out.rightInside - clothRC);
        out.left = clothL;
        out.right = clothR;
        out.leftInside = clothLC;
        out.rightInside = clothRC;
        // The box: there and back along each way.
        const std::array<double, kWays> there { { 2.0 * length, 2.0 * width, 2.0 * (closed + boxTravel * travel) } };
        std::array<double, kWays> back {};
        double sum = 0.0;
        for (int w = 0; w < kWays; ++w) {
            // Read before writing the current sample, so `there * perMetre` samples
            // behind the upcoming write equals `there * perMetre - 1` behind Tap(0).
            back[static_cast<std::size_t>(w)] = Read(way[static_cast<std::size_t>(w)], there[static_cast<std::size_t>(w)] * perMetre - 1.0);
            sum += back[static_cast<std::size_t>(w)];
        }
        for (int w = 0; w < kWays; ++w) {
            const auto i = static_cast<std::size_t>(w);
            loss[i] += boxStep * (kBoxKeeps * (back[i] - 2.0 / kWays * sum) - loss[i]);
            way[i].Write(static_cast<float>(drive[i] + loss[i]));
        }
        wall += wallStep * (sum - wall);
        from += fromStep * (wall - from);
        out.box = -eff * kBoxLevel * boxScale * boxGain * (wall - from);
        return out;
    }

    void FlushTiny() {
        if (quiet) return;
        for (double v : { clothL, clothR, clothLC, clothRC, wall, from, loss[0], loss[1], loss[2] })
            if (Abs(v) >= 1.0e-30) return;
        for (const auto& w : way)
            for (int k = 0; k < w.Filled(); ++k)
                if (Abs(w.Tap(k)) >= 1.0e-30f) return;
        Clear();
    }
};

} // namespace respira
