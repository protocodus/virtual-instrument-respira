#pragma once

#include "DspMath.h"
#include "ProtocodusDSP/Control/Smoother.h"
#include "ProtocodusDSP/Filters/Biquad.h"
#include "ProtocodusDSP/Math/FastMath.h"
#include "ProtocodusDSP/Math/RandomBits.h"

#include <cstdint>

namespace respira {

// The virtual player's slow, aperiodic movement. It does not generate audio:
// effort moves Auto's hand; the other coordinates move the sources relative
// to the fixed microphones. One state serves the entire accordion, including
// held notes. A separate seed leaves the reeds' turbulent excitation alone.
//
// Low-frequency force variation is supported by motor-control measurements
// (Castronovo et al., 2018, doi:10.1152/jn.00093.2018;
// https://pmc.ncbi.nlm.nih.gov/articles/PMC6230772/). This is NOT an accordion
// calibration. The slow rates and user-selected performance extent below are
// authored performer choices, not measured physiological constants.
struct Life {
    static constexpr double kControlRate = 200.0;
    // Upper-limb isometric/isotonic force steadiness exhibits both slow (<1 Hz)
    // common-drive drift and a physiological stretch-reflex / motor-unit firing
    // tremor band around 6-8 Hz (Castronovo et al., 2018; Enoka & Farina,
    // J Physiol 599, 2021). A bilinear-prewarped bandpass at 6.5 Hz (Q = 3.5),
    // driven by the same white draw as effortDrift, adds zero-DC micro-shiver
    // to the player's effort without shifting bar-level air consumption.
    static constexpr double kTremorShare = 0.12;
    struct Drift {
        double a = 0.0, b = 0.0, step = 0.0, scale = 0.0;
        void Set(double hz) {
            step = 1.0 - protocodus::dsp::math::Exp(-2.0 * 3.141592653589793 * hz / kControlRate);
            scale = 1.0 / Sqrt(CascadeVariance(step));
        }
        double Tick(double draw) {
            a += step * (draw - a);
            b += step * (a - b);
            return Clamp(b * scale, -1.5, 1.5);
        }
        void Clear() { a = b = 0.0; }
    } effortDrift, sideDrift, depthDrift;
    struct Tremor {
        protocodus::dsp::filters::Biquad filter;
        double scale = 0.0;
        void Set(double hz, double q) {
            filter.SetCoefficients(protocodus::dsp::filters::Design(
                protocodus::dsp::filters::Shape::BandPass, hz, q, 0.0, kControlRate));
            // The (1 - z^-2) zeros make the output x[n] - x[n-2] of the all-pole
            // process, whose variance is 2 (r0 - r2) = 2 / (1 - a2) for unit
            // white noise, so normalize by that. The all-pole variance alone
            // left the tremor at 0.4 RMS, not 1.
            scale = Sqrt((1.0 - filter.a2) * 0.5) / filter.b0;
        }
        double Tick(double draw) {
            return Clamp(filter.Process(draw) * scale, -1.5, 1.5);
        }
        void Clear() { filter.Clear(); }
    } effortTremor;

    std::uint32_t seed = 0x6c696665u;
    double phase = 0.0, phaseStep = 0.0, glide = 0.0;
    double amount = 0.0, active = 0.0;
    double effort = 0.0, side = 0.0, depth = 0.0;

    void Prepare(double rate) {
        phaseStep = kControlRate / rate;
        glide = 1.0 - protocodus::dsp::math::Exp(-1.0 / (0.04 * kControlRate));
        effortDrift.Set(0.65);
        effortTremor.Set(6.5, 3.5);
        sideDrift.Set(0.27);
        depthDrift.Set(0.37);
    }
    void Reset() {
        seed = 0x6c696665u;
        phase = amount = active = effort = side = depth = 0.0;
        effortDrift.Clear(); effortTremor.Clear(); sideDrift.Clear(); depthDrift.Clear();
    }
    double Draw() {
        seed = protocodus::dsp::math::Lcg32(seed);
        return 1.7320508075688772 * (2.0 * (seed >> 8) / double(1u << 24) - 1.0);
    }
    // Return true only when microphone targets need updating. The counter is
    // sample-driven, independent of host block size and MIDI event splitting.
    bool Step(double target, bool moving) {
        if (target == 0.0 && amount == 0.0) return false;
        phase += phaseStep;
        if (phase < 1.0) return false;
        phase -= 1.0;
        amount = protocodus::dsp::control::SettlingGlide(amount, target, glide, 1.0e-9);
        // Stopped, it falls towards zero for ever and would reach the
        // subnormal numbers 28 s on, for the microphones' geometry to square.
        active = protocodus::dsp::control::SettlingGlide(active, moving ? 1.0 : 0.0, glide, moving ? 0.0 : 1.0e-30);
        const double effortDraw = Draw();
        effort = Clamp(effortDrift.Tick(effortDraw) + kTremorShare * effortTremor.Tick(effortDraw), -1.5, 1.5) * active;
        side = sideDrift.Tick(Draw()) * active;
        depth = depthDrift.Tick(Draw()) * active;
        return true;
    }
};

} // namespace respira
