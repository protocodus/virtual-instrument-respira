// Parity contract for Respira's BiquadPair vectorizations (BodyVoicingPair,
// BodyHighPass::resonators, and KeyBed::modes) against the exact pre-03ee054
// scalar Biquad loops across active impulses and multi-mode knocks.
#include "DSP/Mechanics.h"
#include "DSP/ReedBank.h"
#include "DSP/RespiraEngine.h"
#include "DSP/RespiraPresets.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {

namespace filters = protocodus::dsp::filters;
namespace math = protocodus::dsp::math;
using filters::Biquad;
using filters::BiquadPair;
using filters::Shape;

void Require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

inline std::uint64_t UlpDistance(double a, double b) noexcept {
    if (a == b) return 0;
    auto ordered = [](double v) noexcept -> std::int64_t {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        if (bits & (1ULL << 63))
            return -static_cast<std::int64_t>(bits & 0x7fffffffffffffffULL);
        return static_cast<std::int64_t>(bits);
    };
    const std::int64_t ia = ordered(a), ib = ordered(b);
    return static_cast<std::uint64_t>(ia > ib ? ia - ib : ib - ia);
}

void CheckParityVector(const char* label, double rate,
                       const std::vector<double>& actual,
                       const std::vector<double>& reference) {
    Require(actual.size() == reference.size() && !actual.empty(), "size mismatch in parity check");
    double sigEnergy = 0.0;
    double errEnergy = 0.0;
    double sigPeak = 0.0;
    double maxAbsErr = 0.0;
    for (std::size_t i = 0; i < reference.size(); ++i) {
        const double ref = reference[i];
        const double got = actual[i];
        Require(std::isfinite(ref) && std::isfinite(got), "non-finite sample in BiquadPair parity check");
        const double diff = std::abs(got - ref);
        sigEnergy += ref * ref;
        errEnergy += diff * diff;
        sigPeak = std::max(sigPeak, std::abs(ref));
        maxAbsErr = std::max(maxAbsErr, diff);
    }
    Require(sigPeak > 1.0e-5, "parity probe produced silent output");
    const double rmsSig = std::sqrt(sigEnergy / static_cast<double>(reference.size()));
    const double rmsErr = std::sqrt(errEnergy / static_cast<double>(reference.size()));
    const double errDb = 20.0 * std::log10((rmsErr + 1.0e-30) / (rmsSig + 1.0e-30));

    const double peakRelErr = maxAbsErr / std::max(sigPeak, 1.0e-30);
    const double peakUlps = peakRelErr / 2.2204460492503131e-16;
    const std::uint64_t sample0Ulp = (std::abs(reference[0]) >= 0.05 * sigPeak)
        ? UlpDistance(actual[0], reference[0]) : 0;

    if (errDb >= -130.0 || peakRelErr > 1.0e-10 || peakUlps > 1024.0 || sample0Ulp > 4) {
        std::fprintf(stderr, "FAIL %s @ %.0f Hz: errDb=%.2f maxAbsErr=%.3e sample0Ulp=%llu peakUlps=%.1f\n",
                     label, rate, errDb, maxAbsErr, static_cast<unsigned long long>(sample0Ulp), peakUlps);
        throw std::runtime_error("BiquadPair parity threshold exceeded");
    }
    std::printf("PASS %s @ %.0f Hz: errDb=%.1f dB, maxAbsErr=%.3e, sample0Ulp=%llu, peakUlps=%.1f\n",
                label, rate, errDb, maxAbsErr, static_cast<unsigned long long>(sample0Ulp), peakUlps);
}

// Exact pre-03ee054 scalar BodyHighPass.
struct ScalarBodyHighPass {
    Biquad hp, wood, metal;
    void Set(double rate, bool bassSide) {
        hp.SetCoefficients(filters::Design(
            Shape::HighPass, respira::BodyHighPass::kHz, 0.70710678118654752440, 0.0, rate));
        wood.SetCoefficients(filters::DesignResonator(
            bassSide ? 640.0 : 850.0, bassSide ? 4.0 : 4.5, bassSide ? 0.38 : 0.35, rate));
        metal.SetCoefficients(filters::DesignResonator(
            bassSide ? 1850.0 : 2400.0, bassSide ? 5.0 : 5.5, bassSide ? 0.35 : 0.40, rate));
    }
    void Clear() { hp.Clear(); wood.Clear(); metal.Clear(); }
    void FlushTiny() {
        if (respira::BodyHighPass::Tiny(hp)
            && respira::BodyHighPass::Tiny(wood)
            && respira::BodyHighPass::Tiny(metal))
            Clear();
    }
    double Process(double x) {
        const double y = hp.Process(x);
        return y + wood.Process(y) + metal.Process(y);
    }
};

// Exact pre-03ee054 scalar KeyBed.
struct ScalarKeyBed {
    static constexpr double kTop = 4000.0, kQ = 25.0;
    Biquad modes[respira::kKeyBedModes];
    double hz[respira::kKeyBedModes] {};
    int count = 0;
    double level = 1.0, rate = 48000.0, panelLength = 0.42;
    math::Random luck { 1 };
    bool quiet = true;

    void UpdateModes(double length, bool keepState) {
        panelLength = length;
        const double h = 0.004;
        const double stiffness = 8.0e9 * h * h * h / (12.0 * (1.0 - 0.3 * 0.3));
        const double c = 1.5707963267948966 * respira::Sqrt(stiffness / (650.0 * h));
        const double across = respira::BodyHighPass::kHz / c - 1.0 / (length * length);
        const int prevCount = count;
        count = 0;
        for (int m = 1; m <= respira::kKeyBedModes; ++m) {
            const double f = c * (m * m / (length * length) + across);
            if (f > kTop || f > 0.45 * rate) break;
            hz[count++] = f;
        }
        for (int m = 0; m < count; ++m) {
            if (!keepState || m >= prevCount) modes[m].Clear();
            modes[m].SetCoefficients(filters::DesignResonator(hz[m], kQ, 1.0, rate));
        }
        for (int m = count; m < respira::kKeyBedModes; ++m) modes[m].Clear();
        if (!keepState) Clear();
    }
    void Set(double hostRate, bool bassSide, double length = 0.0) {
        rate = hostRate;
        level = bassSide ? respira::kKeyBedBassLevel : respira::kKeyBedTrebleLevel;
        luck = math::Random(bassSide ? 2u : 1u);
        UpdateModes(length > 0.0 ? length : (bassSide ? 0.30 : 0.42), false);
    }
    void SetLength(double length) {
        if (length > 0.0 && length != panelLength) UpdateModes(length, !quiet);
    }
    void Scatter(double spread) {
        if (spread <= 0.0) return;
        for (int m = 0; m < count; ++m) {
            const double moved = hz[m] * (1.0 + spread * luck.Bipolar());
            modes[m].SetCoefficients(filters::DesignResonator(
                respira::Clamp(moved, respira::BodyHighPass::kHz, kTop), kQ, 1.0, rate));
        }
    }
    void Clear() {
        for (auto& mode : modes) mode.Clear();
        quiet = true;
    }
    void FlushTiny() {
        if (quiet) return;
        quiet = true;
        for (int m = 0; m < count; ++m) {
            if (respira::BodyHighPass::Tiny(modes[m])) modes[m].Clear();
            else quiet = false;
        }
    }
    double Process(const double* drive, bool driven) {
        if (quiet && !driven) return 0.0;
        quiet = false;
        double out = 0.0;
        for (int m = 0; m < count; ++m) out += modes[m].Process(drive[m]);
        return level * out;
    }
};

Biquad MakeLowShelf(double hz, double gainDb, double rate) {
    if (respira::Abs(gainDb) < 1.0e-6) return {};
    const double a = math::DecibelsToGain(gainDb * 0.5);
    const double q = 1.0 / respira::Sqrt((a + 1.0 / a) * (1.0 / 0.7 - 1.0) + 2.0);
    return filters::Design(Shape::LowShelf, hz, q, gainDb, rate);
}

Biquad MakePeak(double hz, double q, double gainDb, double rate) {
    if (respira::Abs(gainDb) < 1.0e-6) return {};
    return filters::Design(Shape::Peak, hz, q, gainDb, rate);
}

void VerifyBodyHighPassParity() {
    for (double rate : { 8000.0, 44100.0, 48000.0, 96000.0, 192000.0 }) {
        for (bool bassSide : { false, true }) {
            respira::BodyHighPass actual;
            ScalarBodyHighPass scalar;
            actual.Set(rate, bassSide);
            scalar.Set(rate, bassSide);

            const int total = static_cast<int>(std::lround(2.0 * rate));
            std::vector<double> actualOut(static_cast<std::size_t>(total));
            std::vector<double> scalarOut(static_cast<std::size_t>(total));
            constexpr double twoPi = 6.28318530717958647692;
            for (int i = 0; i < total; ++i) {
                double x = 0.0;
                if (i == 0) x = 1.0;
                else if (i == static_cast<int>(0.4 * rate)) x = -0.65;
                else if (i >= static_cast<int>(0.8 * rate) && i < static_cast<int>(1.6 * rate)) {
                    const double t = static_cast<double>(i) / rate;
                    x = 0.25 * std::sin(twoPi * 320.0 * t)
                      + 0.20 * std::sin(twoPi * 910.0 * t + 0.5)
                      + 0.15 * std::sin(twoPi * 2150.0 * t + 1.2);
                }
                actualOut[static_cast<std::size_t>(i)] = actual.Process(x);
                scalarOut[static_cast<std::size_t>(i)] = scalar.Process(x);
                if (i % 256 == 255) {
                    actual.FlushTiny();
                    scalar.FlushTiny();
                }
            }
            CheckParityVector(bassSide ? "BodyHighPass(bass)" : "BodyHighPass(treble)",
                              rate, actualOut, scalarOut);
        }
    }
}

void VerifyKeyBedParity() {
    struct Case {
        bool bassSide;
        double rate;
        double length;
    };
    const std::array<Case, 10> cases{ {
        { false, 8000.0, 0.42 },
        { true,  8000.0, 0.30 },
        { false, 11025.0, 0.35 },
        { false, 44100.0, 0.42 },
        { true,  44100.0, 0.30 },
        { false, 48000.0, 0.42 },
        { true,  48000.0, 0.30 },
        { false, 96000.0, 0.42 },
        { true,  96000.0, 0.29 },
        { false, 48000.0, 0.25 },
    } };

    for (const Case& tc : cases) {
        respira::KeyBed actual;
        ScalarKeyBed scalar;
        actual.Set(tc.rate, tc.bassSide, tc.length);
        scalar.Set(tc.rate, tc.bassSide, tc.length);
        Require(actual.count == scalar.count, "KeyBed mode count mismatch");

        const int total = static_cast<int>(std::lround(1.5 * tc.rate));
        const double dt = 1.0 / tc.rate;
        std::vector<double> actualOut(static_cast<std::size_t>(total));
        std::vector<double> scalarOut(static_cast<std::size_t>(total));

        struct KnockEvent { int sample; double place; double speed; const respira::Stop* stop; };
        const std::array<KnockEvent, 4> events{ {
            { 0, 0.17, respira::kTrebleKey.travel / respira::kKeyBedStroke, &respira::kTrebleKey },
            { static_cast<int>(0.08 * tc.rate), 0.63, 0.85 * respira::kTrebleKey.travel / respira::kKeyBedStroke, &respira::kTrebleKey },
            { static_cast<int>(0.35 * tc.rate), 0.41, 1.15 * respira::kTreblePallet.travel / respira::kKeyBedStroke, &respira::kTreblePallet },
            { static_cast<int>(0.75 * tc.rate), 0.84, 0.95 * respira::kButton.travel / respira::kKeyBedStroke, &respira::kButton },
        } };
        std::vector<respira::Knock> knocks(events.size());
        std::size_t nextEvent = 0;

        for (int i = 0; i < total; ++i) {
            while (nextEvent < events.size() && events[nextEvent].sample == i) {
                const auto& ev = events[nextEvent];
                auto& k = knocks[nextEvent];
                k.Start(*ev.stop, ev.speed, 1.0);
                respira::KeyBed::Couple(ev.place, k.coupling);
                actual.Scatter(respira::kKeyBedScatter);
                scalar.Scatter(respira::kKeyBedScatter);
                ++nextEvent;
            }
            if (i == static_cast<int>(0.50 * tc.rate)) {
                // Exercise SetLength with keepState on ringing modes.
                actual.SetLength(tc.length * 0.92);
                scalar.SetLength(tc.length * 0.92);
            }
            double drive[respira::kKeyBedModes]{};
            bool driven = false;
            if (i == 12) {
                // Direct unit impulse across all modes to test odd-mode zero lane too.
                for (int m = 0; m < respira::kKeyBedModes; ++m) drive[m] += 0.25;
                driven = true;
            }
            for (auto& k : knocks) {
                if (!k.active) continue;
                const double change = k.Step(dt) * tc.rate;
                for (int m = 0; m < respira::kKeyBedModes; ++m) drive[m] += k.coupling[m] * change;
                driven = true;
            }
            actualOut[static_cast<std::size_t>(i)] = actual.Process(drive, driven);
            scalarOut[static_cast<std::size_t>(i)] = scalar.Process(drive, driven);
            if (i % 128 == 127) {
                actual.FlushTiny();
                scalar.FlushTiny();
            }
        }
        Require(actual.quiet == scalar.quiet, "KeyBed quiet state diverged");
        CheckParityVector(tc.bassSide ? "KeyBed(bass knocks)" : "KeyBed(treble knocks)",
                          tc.rate, actualOut, scalarOut);
    }
}

void VerifyBodyVoicingPairParity() {
    for (int type = 0; type < respira::kTypeCount; ++type) {
        const auto& build = respira::BuildOf(type);
        if (!build.voicing.active) continue;
        for (double rate : { 8000.0, 44100.0, 48000.0, 96000.0, 192000.0 }) {
            BiquadPair lowPair, midPair, highPair;
            const Biquad lowCoeff = MakeLowShelf(build.voicing.lowHz, build.voicing.lowDb, rate);
            const Biquad midCoeff = MakePeak(build.voicing.midHz, build.voicing.midQ, build.voicing.midDb, rate);
            const Biquad highCoeff = MakePeak(build.voicing.highHz, build.voicing.highQ, build.voicing.highDb, rate);
            lowPair.SetBoth(lowCoeff);
            midPair.SetBoth(midCoeff);
            highPair.SetBoth(highCoeff);

            Biquad lowL = lowCoeff, midL = midCoeff, highL = highCoeff;
            Biquad lowR = lowCoeff, midR = midCoeff, highR = highCoeff;

            const int total = static_cast<int>(std::lround(2.0 * rate));
            std::vector<double> actualL(static_cast<std::size_t>(total));
            std::vector<double> actualR(static_cast<std::size_t>(total));
            std::vector<double> scalarL(static_cast<std::size_t>(total));
            std::vector<double> scalarR(static_cast<std::size_t>(total));

            constexpr double twoPi = 6.28318530717958647692;
            for (int i = 0; i < total; ++i) {
                const double t = static_cast<double>(i) / rate;
                double inL = (i == 0 ? 1.0 : 0.0) + (i == static_cast<int>(0.3 * rate) ? -0.5 : 0.0);
                double inR = (i == 0 ? -0.8 : 0.0) + (i == static_cast<int>(0.45 * rate) ? 0.6 : 0.0);
                if (i >= static_cast<int>(0.6 * rate) && i < static_cast<int>(1.7 * rate)) {
                    inL += 0.35 * std::sin(twoPi * 240.0 * t) + 0.20 * std::cos(twoPi * 1100.0 * t);
                    inR += 0.30 * std::cos(twoPi * 310.0 * t) - 0.25 * std::sin(twoPi * 2700.0 * t);
                }

                const math::Double2 y = highPair.Process(midPair.Process(lowPair.Process(math::Double2::Of(inL, inR))));
                actualL[static_cast<std::size_t>(i)] = y[0];
                actualR[static_cast<std::size_t>(i)] = y[1];

                scalarL[static_cast<std::size_t>(i)] = highL.Process(midL.Process(lowL.Process(inL)));
                scalarR[static_cast<std::size_t>(i)] = highR.Process(midR.Process(lowR.Process(inR)));
            }
            CheckParityVector(build.name, rate, actualL, scalarL);
            CheckParityVector(build.name, rate, actualR, scalarR);
        }
    }
}

void VerifyFullEngineIntegration() {
    for (int type : { 1, 2, 3 }) {
        auto renderOnce = [type]() {
            auto engine = std::make_unique<respira::Engine>();
            engine->Prepare(48000.0);
            respira::Controls controls = respira::kPresets[0].ToControls();
            controls[respira::kType] = static_cast<double>(type);
            controls[respira::kAuto] = 0.0;
            controls[respira::kRoom] = 0.4;
            controls[respira::kWidth] = 0.85;
            controls[respira::kMechanics] = 1.0;
            controls[respira::kLife] = 0.5;
            engine->SetControls(controls);
            engine->Reset();

            const std::uint8_t onC4[3] = { 0x90, 60, 110 };
            const std::uint8_t onBass[3] = { 0x90, 43, 105 };
            engine->Midi(onC4, 3);
            engine->Midi(onBass, 3);

            constexpr int total = 24000;
            std::vector<float> l(total), r(total);
            for (int pos = 0; pos < total; pos += 128) {
                engine->SetHand(pos < 12000 ? 0.5 + 0.4 * (pos / 12000.0) : 0.9 - 0.5 * ((pos - 12000) / 12000.0));
                engine->Render(l.data() + pos, r.data() + pos, std::min(128, total - pos));
            }
            return std::pair<std::vector<float>, std::vector<float>>(std::move(l), std::move(r));
        };
        const auto runA = renderOnce();
        const auto runB = renderOnce();
        double energy = 0.0;
        for (std::size_t i = 0; i < runA.first.size(); ++i) {
            Require(std::isfinite(runA.first[i]) && std::isfinite(runA.second[i]),
                    "non-finite output in Engine BiquadPair integration");
            Require(runA.first[i] == runB.first[i] && runA.second[i] == runB.second[i],
                    "Engine output not deterministic across reset");
            energy += static_cast<double>(runA.first[i]) * runA.first[i]
                    + static_cast<double>(runA.second[i]) * runA.second[i];
        }
        Require(energy > 1.0e-5, "Engine BiquadPair integration produced silence");
    }
    std::printf("PASS full Engine integration across Irish/German/Balkan voicing + BodyHighPass + KeyBed\n");
}

} // namespace

int main() {
    try {
        VerifyBodyHighPassParity();
        VerifyKeyBedParity();
        VerifyBodyVoicingPairParity();
        VerifyFullEngineIntegration();
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
