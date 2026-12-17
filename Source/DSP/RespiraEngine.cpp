#include "RespiraEngine.h"

#include "ProtocodusDSP/Control/Smoother.h"
#include "ProtocodusDSP/Filters/OrificeFlow.h"
#include "ProtocodusDSP/Math/FastMath.h"
#include "ProtocodusDSP/Math/RandomBits.h"
#include "ReedTuning.h"

namespace respira {

namespace {

// Pa per m^3 of air the hand moves but the reeds do not take. The air in a
// ~6 L bellows alone is 2.4e7; the folds and the player's arm give a few
// times more, which keeps the pressure from collapsing whenever a chord opens.
// As the bellows open from their closed frame and fold dead space, the
// enclosed air volume grows, so the stiffness falls around kBellowsStiffness
// at mid-extension (BellowsStiffness, Engine::Extension).
constexpr double kBellowsStiffness = 4.0e6;
constexpr double kBellowsVolumeSlope = 0.30;
// A ~6 L bellows' air alone has bulk stiffness 2.4e7 Pa/m^3; the remaining
// compliance comes from the cardboard/leather folds bowing and the player's
// arm yielding. When the hand moves against closed or throttled pallets,
// kFoldDistensionShare of the hand's stroke distends or compresses the fold
// walls themselves, rubbing their cloth and leather hinges even before air
// leaves through the reeds.
constexpr double kFoldDistensionShare = 0.35;
constexpr double kPalletCoupling = 0.25;   // shared outer end-correction share between sibling ranks under one pallet pad
constexpr double kPalletChiff = 1.5;       // extra orifice-jet turbulence across the unseating pallet rim at mid-lift
constexpr double kPalletVentChiff = 0.35;  // pallet-hole orifice-jet fluctuation share while the pad lifts or seats
constexpr double kEddyForceShare = 0.65;   // coherent gap-eddy pressure fluctuation on the speaking reed tongue

// At `extension` of the bellows' travel, 0 closed .. 1 fully open.
double BellowsStiffness(double extension, double stiffnessScale = 1.0) {
    return kBellowsStiffness * stiffnessScale / (1.0 + kBellowsVolumeSlope * (extension - 0.5));
}
constexpr double kBellowsLeak = 2.0e-8;     // m^3/s per Pa: 0.02 L/s at 1 kPa
// The air button lifts a pad off a 25 mm hole in the bass end. Air leaves
// through it as through the reed gaps (Bernoulli with Cd = 0.65, plus the
// laminar term): 4.0 L/s at 100 Pa, so an ordinary stroke stays below the
// reeds' speaking pressure.
constexpr double kAirValveArea = 4.9e-4;    // m^2
// The jet through the valve is turbulent. Eddies about the pad's lift, ~3 mm,
// are roughly independent around the hole's 79 mm edge, each fluctuating by
// ~10 %: the valve flow fluctuates by 0.1 / sqrt(26) of itself, its spectrum
// falling above the eddies' rate U / (2 pi l). It radiates as the reeds do,
// as the rate of change of that flow: the hiss of a working air button.
constexpr double kValveEddy = 3.0e-3;       // m
constexpr double kValveBreath = 0.0196;
constexpr double kHandCatchUp = 25.0;       // 1/s: how fast the hand closes on the wheel position
// Auto's hand holds 400 Pa with the wheel at rest, the pressure the demo
// phrases' ordinary strokes are fitted to (Tools/write_preset_midi.py), and
// the wheel scales whatever pressure the velocity asks, down to
// kAutoSoftShare of it at the top, so it softens and swells a held note by
// the same share at every velocity: the wheel is Auto's volume (owner,
// 2026-11-04). 0.1.12 to 0.1.14 swelled notes struck under 64 instead, by
// only 3-8 dB, and 0.1.15 brought every velocity to one 60 Pa at the top.
// Voiced, not measured.
constexpr double kAutoPressure = 400.0;     // Pa
constexpr double kAutoSoftShare = 0.15;     // of the velocity's pressure with the wheel at the top
// An otherwise undefined controller sets who moves the bellows on the engine's
// own MIDI: below 64 the wheel, from 64 Auto's hand. The demo phrases send it
// at their start, since they play the bellows on the wheel.
constexpr int kHandModeCc = 85;
// With Auto on, these treble-channel keys latch which way its hand moves the
// bellows, the player's own choice of turn (owner, 2026-11-03). They sit an
// octave under the bass buttons, where the split keyboard only repeats them;
// with Auto off they play as keys.
constexpr int kPullKey = 12, kPushKey = 13;   // C0, C#0 (C4 = 60, as Respira names notes)
// A full-size accordion's bellows hold about 6 L between closed and open, an
// estimate: with its 0.41 x 0.19 m section, 77 mm of travel at the bass end.
// Per-build capacities live in Build::frame.bellowsVolume (ReedBank.h).
constexpr double kAutoFastest = 4.0e-3;     // m^3/s: the most air the hand moves, opening or closing
// Auto's player is a person, whose arm never presses quite evenly. In a
// steady contraction the force wanders by a few percent of itself, most of
// that power below 2-3 Hz (force steadiness, e.g. Enoka and Farina, J
// Physiol 599, 2021: a coefficient of variation of 1-5 %, larger for a moving
// limb than a held one), and no two strokes are pressed alike. The pressure
// the player wants wanders by kHandWander of itself through two one-poles at
// kHandWanderHz, and each stroke takes its own level, kHandStroke of it at one
// standard deviation. Voiced within those ranges, not measured on players.
constexpr double kHandWander = 0.08;
constexpr double kHandWanderHz = 1.5;
constexpr double kHandStroke = 0.06;
// Auto's player closes on the pressure they want in 0.1 s, a hand's reaction,
// whatever their arm's Momentum: they lead the arm (Hand::Tick), so its lag
// is not in their loop.
constexpr double kReaction = 0.1;
// The radiated sound is the pallet flow's rate of change as from a small
// source 1 m away; 0.67 Pa there (90.5 dB SPL) is digital full scale, so the
// notes of the demo phrases read -9 on Reason's VU meter (the louder channel's
// RMS over 300 ms, +12 dB) at their median (Tests/EngineTests.cpp,
// TypicalLevel). It was 1 Pa until the Grille's default fell from 9 kHz to
// 1 kHz, which took 2.5 dB off them. A bass, a chord and a triad at the arm's full pressure are
// some 23 dB louder; the output stage below keeps them out of the red. The
// factory presets set their Volume so each sits within 1 dB of Init on a
// moderate stroke (PresetsSitTogether).
constexpr double kPascalToFullScale = 1.5;
// Each register's trim on the treble side, so switching one does not jump the
// level: on Init's controls and the reference stroke (Tests/EngineTests.cpp,
// PresetsSitTogether), a C3, a C4-E4-G4 triad, a G4, a C5 and a C6 average the
// Musette register's RMS. More reeds are louder on a real accordion too (the
// Master register 1.9 dB, one reed 3.5-3.9 dB); the owner asked for registers
// that change the colour, not the level (RegistersSitTogether).
// Re-trimmed for the near field (NearField.h), which adds to a register's
// level, the bellows' box the most on the registers with the 16' rank: at its
// levels since 0.7.3, over fifteen keys from C3 to F6, 0.2-0.6 dB on the 8'
// registers and 0.7-1.0 dB on those four, against 0.6.2. Each trim gave that
// back, so a register plays as loud as it did; before the near field they
// were 2.34, 2.98, 1.08, 0, 0.48, 0.78, 1.16 and -1.90. A key's level
// depends on where its partials fall in the box (1-1.9 dB between keys,
// standard deviation), so the three gestures below find the registers
// further apart than one trim explains.
constexpr std::array<double, 8> kRegisterTrimDb { { 1.73, 1.29, 0.82, -0.24, -1.12, -0.45, 0.70, -2.89 } };
// The output stage, which the owner asked for: no red on Reason's meters
// however hard the bellows are pushed (OutputStage.h, shared by the newer
// instruments). Its compressor follows the louder channel's power over 20 ms
// and brings it down 5:1 above -18 dBFS (-6 VU) over a 6 dB knee, from -9 to
// -3 VU, so it takes hold gently from where ordinary playing sits: chosen by
// ear over 20:1 from -5 VU and 3.5:1 from -12 VU (Docs/decisions.md,
// 2026-10-28). It takes hold at once
// and lets go over 300 ms, slower than a musette's beating, so the beats keep
// their depth. The plucked instruments' guard reads the meter's 300 ms over a knee
// centred at -15 dBFS and 16 dB wide: the bellows reach the arm's full
// pressure within tens of milliseconds and 23 dB above ordinary playing,
// where a chord struck at velocity 127 is 7-9 dB, so they need a faster,
// firmer guard. Its 2 ms look-ahead limiter holds what gets past at -1.5 dBFS.
constexpr protocodus::CompressorSettings kBellowsGuard { -18.0, 6.0, 5.0, 0.02, 0.0, 0.3 };
// The bass pallets open into the bass box, the space under the bass end cover
// round the bass mechanism, which vents through the cover's holes: a
// perforated-panel Helmholtz resonator (Compartment::Set). Typical values: 40
// mm deep, 10 % open, holes 6 mm across in 3 mm wood (8.1 mm effective, with
// both end corrections), cloth of 30 rayl: 960 Hz at Q 1.3, rising 3 dB before
// the roll-off. The plausible spread (30-50 mm, 5-20 %, 5-10 mm) is 0.55-2.0
// kHz. Lumped, the box must be shallow against the wavelength: at resonance k
// depth = sqrt(open depth / l') = 0.70. As a plane-wave layer, the flow out
// over the flow in is 1 / (cos kd - k (l' / open) sin kd + j (1 + cloth / rho
// c) sin kd); the lumped box is within 2 dB of it up to 2 kHz. Above that the
// layer rings at its depth modes, from c / 2 depth (4.3 kHz), where the lumped
// box alone fell 12 dB an octave: 9, 17 and 23 dB under even a box that
// absorbs every reflection at 2-4, 4-8 and 8-16 kHz. Over the box's irregular
// depth (30-50 mm) the modes average out to a leak: the holes pass |t|^2 =
// (2 rho c / w m)^2 of what reaches them and the rest goes round again, less
// the fraction a of its energy the box absorbs on each round trip, so the leak
// is |t|^2 / (a + |t|^2), flat up to w = 2 c open / (l' sqrt a) and 6 dB an
// octave down above. Joined to the lumped box through two high-passes at 2 kHz, the sum's
// octave bands from 1 to 16 kHz come within 2.6 dB (RMS 1.6) of the exact
// layer's averaged over 30-50 mm, for a from 2 to 10 %. Two sample libraries'
// bass buttons (La Melodiosa by Petri Pohjanmies, CC BY; a Hohner by Marek
// Kintosh, Pianobook) fit a = 4-6 % best: at 4 % Respira's octave bands from
// 2 to 16 kHz against 0.5-1 kHz sit within 2.3 dB of both, but for the
// Hohner's 8-16 kHz (7 dB), and 0.2 dB over them on average, where the lumped
// box read 11-44 dB under them (Tools/compare_accordion_tone.py,
// Docs/decisions.md). Bare wood absorbs 1-3 % at
// 2-4 kHz (larch, J. Wood Sci. 2017, doi:10.1007/s10086-017-1662-z); the felt
// and leather of the mechanism would add to it. The treble
// compartment under the grille is no resonator: 35 mm deep under a grille 30 %
// open with 3.6 mm slots, its lumped resonance would fall at k depth = 1.7,
// and as a layer, averaged over its plausible depths (25-45 mm), it passes the
// reeds within 3 dB up to 16 kHz.
// The cassotto: the reed blocks of a build's tone-chamber ranks stand in a
// deep wooden channel and their sound turns out of it through its open top
// before reaching the grille, which strengthens the lower-mid formant around
// 760 Hz (Wikipedia, "Cassotto": 500-1000 Hz reinforced, above 1 kHz subdued)
// and rolls off upper harmonics monotonically. Inverting and scaling the
// depth-mode leak (-0.18) aligns phase with the 2nd-order low-pass above its
// corner so there is no 3 kHz phase-cancellation notch.
constexpr double kCassottoDepth = 0.048, kCassottoOpen = 0.14, kCassottoNeck = 0.015;
constexpr double kCassottoRayl = 18.0, kCassottoAbsorbed = 0.12, kCassottoModes = 2200.0;
constexpr double kCassottoLeakScale = -0.18;
constexpr double kOpenSeconds = 0.012;     // register slide / air button; key strokes: Touch.h
constexpr double kCloseSeconds = 0.008;
constexpr double kQuietSeconds = 0.02;      // a closed chamber is let go after this
// Key travel at full channel pressure: the pallet opening (raised cosine of
// the travel) at which the model's C4 falls the 5.1 Hz per kPa of bellows
// pressure Okada measured with the pallet lifted 1 mm (Adachi et al.,
// "Aerodynamic mechanism of accordion pitch bending", Forum Acusticum 2026),
// 0.32 of the open area. Okada's own model fits that pallet with 150/35 the
// open one's loss coefficient, 0.48 of its area; a fifth of a 5 mm lift, 0.2,
// silenced half-pressed low keys at mezzo forte, where Elejalde-Garcia et al.
// (2021) measured them bent 11 dB under open.
constexpr double kHalfPressed = 0.38278;    // acos(1 - 2 * 0.32) / pi
constexpr double kTurbulence = 2.0e-3;      // gap turbulence force per Pa of bellows pressure and m^2
constexpr double kNoiseRate = 192000.0;     // internal rate the turbulence levels are set at
// The reeds step twice per host sample (four times until 0.1.25: the owner's
// choice by ear, Docs/decisions.md, 2026-11-10), and four times still at a
// host rate too low for that. The chamber's pressure and the pallet hole's
// flow step in turn, which holds only while the step is shorter than 1 / pi
// of their resonance's period, and the top chambers are made to resonate from
// 1.4 times their reed up (MakeChamber): 5.9 kHz at C8, more with the duct
// and the gap. At 22.05 kHz steps A#7-C8 ran away and at 16 kHz most keys
// did; at 32 kHz none does (Tests/EngineTests.cpp, LowHostRatesHold). So no
// reed steps under 32 kHz: a host rate under kLowestRate is not one.
constexpr double kHalfRateFrom = 40000.0;   // Hz: host rates from here step the reeds twice a sample
constexpr double kLowestRate = 8000.0;      // Hz
constexpr double kLowestStepRate = 32000.0; // Hz: no reed steps slower (above)
// The gap jet's flow fluctuation (ReedModel.h, breath) has the spectrum of its
// eddies, the size of the gap near the tongue's tip as it opens and closes:
// flat up to their rate U / (2 pi l), with U the jet's speed sqrt(2 p / rho),
// and falling above it, as the air valve's does; at 500 Pa near 6 kHz for a
// C4 tongue 1 mm open and 18 kHz for an A5 one 0.3 mm open. White noise per
// internal step would spread most of the estimated fluctuation above 24 kHz,
// where no one hears it.

double DbToGain(double db) { return protocodus::dsp::math::DecibelsToGain(db); }

// The bellows' folds' levels against their estimate (Mechanics.h, Pleat and
// Rustle), voiced by ear. Literal gains, not DbToGain: the Rack toolchain
// refuses any global it has to initialise at run time.
constexpr double kFoldVoicing = 0.012589254117941675;   // -38 dB
constexpr double kRustleVoicing = 0.1778279410038923;   // -15 dB
// The room (Room.h), a hall with a hundred people. Its level keeps what Room
// means on the knob: at 70 % the Paris Musette demo's channels correlate as
// they did in each room before it (0.49 by the phase transform, 170 ms
// frames, the median peak at zero lag), where the owner's five solo
// recordings read 0.20-0.51, median 0.38. The hall's longer tail needs 0.71
// times the twenty-person room's level for that (the same 0.29 zero-lag
// correlation, plain, as that room gave at 3.25).
constexpr double kRoomLevel = 2.32;
constexpr double kValveVoicing = 0.031622776601683794;   // -30 dB: the push valves' slaps (kFlapDensity), against their estimate

// Where a part lands along its side's key bed (KeyBed), 0..1: a treble key
// by its place on the keyboard, C3 to C8 across the panel; a bass or chord
// button by its column, the Stradella board's circle of fifths. The register
// switches sit over the keyboard's top end, the air button at the bass
// board's end and the strap across its middle; all estimates.
constexpr double kSwitchPlace = 0.93, kAirButtonPlace = 0.9, kStrapPlace = 0.5;
double KeyPlace(int source, bool button) {
    const int key = source % 128;
    if (button) return 0.1 + 0.8 * ((key * 7) % 12) / 11.0;
    return 0.08 + 0.84 * Clamp((key - 48) / 60.0, 0.0, 1.0);
}

// Whether a register sounds `rank` for a (folded) treble key. Broken back
// above C#7, the 4' would double the 8' in unison, a cent or so apart, and
// the two would beat slowly down to near silence; where the 8' is open the
// 4' stays shut there instead.
// The ranks a register sounds on a build: those it opens that the build
// carries. A register that asks only for reeds the build lacks sounds its
// 8' (M), or the 16' where there is no 8', as the nearest the instrument has.
Register Effective(const Register& reg, const Build& build) {
    Register out = reg;
    bool any = false;
    for (std::size_t i = 0; i < out.ranks.size(); ++i) any = (out.ranks[i] = reg.ranks[i] && build.ranks[i]) || any;
    if (!any) out.ranks[build.ranks[kRankM] ? kRankM : kRankL] = true;
    return out;
}

Register EffectiveRegister(double reg, double type) {
    return Effective(kRegisters[static_cast<std::size_t>(reg)], BuildOf(static_cast<int>(type)));
}

bool Sounds(const Register& reg, int rank, int key) {
    if (!reg.ranks[static_cast<std::size_t>(rank)]) return false;
    return rank != kRankH || key + 12 <= kHighestReed || !reg.ranks[kRankM];
}

// The microphones: a coincident pair of cardioids (XY) kMicDistance in front
// of the instrument, in the player's view, the treble on the right. The treble
// keyboard stands upright, so its pallet holes and the grille over them are
// one place across the pair, not spread by pitch; the bass end cover is the
// other end of the instrument. A coincident pair hears them by level alone,
// consistent with the owner's five solo recordings, though not proof of their
// microphone setup: their channels align at zero lag and differ by 0.1-2.2 dB
// in every band from 60 Hz to 12 kHz, where
// panning by pitch put the bass side 8-10 dB to one side (Docs/decisions.md).
// The positions are a full-size instrument's halves, estimated.
constexpr double kMicDistance = 1.0;                        // m
constexpr double kTrebleSideX = 0.20, kBassSideX = -0.25;   // m right of the bellows' middle
// Width turns the pair's axes apart: 0 one microphone, 0.6 (the default) the
// usual XY pair's 90 degrees, 1 150 degrees.
constexpr double kMicHalfAngle = 75.0 * kPi / 180.0;

// The pair's gains for a source x m to the right, at the source's power.
void MicPair(double x, double width, float& left, float& right) {
    const double azimuth = protocodus::dsp::math::Atan2(x, kMicDistance), axis = width * kMicHalfAngle;
    const double l = 1.0 + protocodus::dsp::math::Cos(azimuth + axis), r = 1.0 + protocodus::dsp::math::Cos(azimuth - axis);
    const double norm = 1.0 / Sqrt(l * l + r * r);
    left = static_cast<float>(l * norm);
    right = static_cast<float>(r * norm);
}

// Repartition a sounding chamber on a new spatial grid. Pressure is a
// section average, so integrate each old section over its overlap with the
// new one. Flow lives at the section boundaries and is interpolated there.
// Integer coordinates in units of 1 / (oldCount * newCount) avoid rounding
// at a shared boundary. Every new section comes from the current active duct.
void RegridChamber(CellState& state, int oldCount, int newCount) {
    double pressure[kMaxSections], flow[kMaxSections + 1];
    for (int i = 0; i < newCount; ++i) {
        const int start = i * oldCount, end = start + oldCount;
        double sum = 0.0;
        for (int j = start / newCount; j * newCount < end; ++j) {
            const int overlap = Min(end, (j + 1) * newCount) - Max(start, j * newCount);
            sum += overlap * state.p[j];
        }
        pressure[i] = sum / oldCount;
    }
    flow[0] = 0.0;
    for (int i = 1; i < newCount; ++i) {
        const int at = i * oldCount, j = at / newCount;
        const double fraction = static_cast<double>(at % newCount) / newCount;
        flow[i] = state.u[j] + fraction * (state.u[j + 1] - state.u[j]);
    }
    flow[newCount] = state.vent;
    for (int i = 0; i < newCount; ++i) state.p[i] = pressure[i];
    for (int i = 0; i <= newCount; ++i) state.u[i] = flow[i];
}

} // namespace

static_assert(alignof(Engine) <= 8, "Engine must keep alignof <= 8 for Rack phdsp64");

protocodus::dsp::filters::Biquad Engine::BodyVoicing::MakeLowShelf(double hz, double gainDb, double rate) {
    if (Abs(gainDb) < 1.0e-6) return {};
    const double a = protocodus::dsp::math::DecibelsToGain(gainDb * 0.5);
    const double q = 1.0 / Sqrt((a + 1.0 / a) * (1.0 / 0.7 - 1.0) + 2.0);
    return protocodus::dsp::filters::Design(
        protocodus::dsp::filters::Shape::LowShelf, hz, q, gainDb, rate);
}

protocodus::dsp::filters::Biquad Engine::BodyVoicing::MakePeak(double hz, double q, double gainDb, double rate) {
    if (Abs(gainDb) < 1.0e-6) return {};
    return protocodus::dsp::filters::Design(
        protocodus::dsp::filters::Shape::Peak, hz, q, gainDb, rate);
}

// Per unit of cover area the holes' air mass is rho l' / open and the
// compartment's compliance depth / (rho c^2), so f = c / (2 pi) sqrt(open /
// (depth l')). The cover is large against the wavelength there, so radiation
// loads it with rho c, and the cloth behind it adds its flow resistance:
// Q = sqrt(mass / compliance) / (rho c + cloth).
void Engine::Compartment::Set(double depth, double open, double neck, double rayl, double absorbed, double modesHz,
                              double sampleRate, double leakScale) {
    leakGain = leakScale;
    const double mass = kRho * neck / open, compliance = depth / kRhoC2;
    const double hz = 1.0 / (2.0 * kPi * Sqrt(mass * compliance)), q = Sqrt(mass / compliance) / (Sqrt(kRho * kRhoC2) + rayl);
    box.SetCoefficients(protocodus::dsp::filters::Design(
        protocodus::dsp::filters::Shape::LowPass, hz, q, 0.0, sampleRate));
    const double leakHz = Sqrt(kRhoC2 / kRho) * open / (kPi * neck * Sqrt(absorbed));
    leak.SetLowPass(sampleRate, leakHz);
    modes.SetCoefficients(protocodus::dsp::filters::Design(
        protocodus::dsp::filters::Shape::HighPass, modesHz, 0.5, 0.0, sampleRate));
}

void Engine::Compartment::FlushTiny() {
    if (Abs(box.z1) < 1.0e-30 && Abs(box.z2) < 1.0e-30
        && Abs(leak.z1) < 1.0e-30
        && Abs(modes.z1) < 1.0e-30 && Abs(modes.z2) < 1.0e-30)
        Clear();
}

void Engine::BodyVoicing::Set(const Voicing& v, double sampleRate) {
    low.SetCoefficients(MakeLowShelf(v.lowHz, v.lowDb, sampleRate));
    mid.SetCoefficients(MakePeak(v.midHz, v.midQ, v.midDb, sampleRate));
    high.SetCoefficients(MakePeak(v.highHz, v.highQ, v.highDb, sampleRate));
}

void Engine::BodyVoicing::FlushTiny() {
    if (Abs(low.z1) < 1.0e-30 && Abs(low.z2) < 1.0e-30
        && Abs(mid.z1) < 1.0e-30 && Abs(mid.z2) < 1.0e-30
        && Abs(high.z1) < 1.0e-30 && Abs(high.z2) < 1.0e-30)
        Clear();
}

void Engine::BodyVoicingPair::Set(const Voicing& v, double sampleRate) {
    low.SetBoth(BodyVoicing::MakeLowShelf(v.lowHz, v.lowDb, sampleRate));
    mid.SetBoth(BodyVoicing::MakePeak(v.midHz, v.midQ, v.midDb, sampleRate));
    high.SetBoth(BodyVoicing::MakePeak(v.highHz, v.highQ, v.highDb, sampleRate));
}

void Engine::BodyVoicingPair::FlushTiny() {
    for (int lane = 0; lane < 2; ++lane) {
        if (Abs(low.z1[lane]) < 1.0e-30 && Abs(low.z2[lane]) < 1.0e-30
            && Abs(mid.z1[lane]) < 1.0e-30 && Abs(mid.z2[lane]) < 1.0e-30
            && Abs(high.z1[lane]) < 1.0e-30 && Abs(high.z2[lane]) < 1.0e-30) {
            low.z1.v[lane] = low.z2.v[lane] = 0.0;
            mid.z1.v[lane] = mid.z2.v[lane] = 0.0;
            high.z1.v[lane] = high.z2.v[lane] = 0.0;
        }
    }
}

void Engine::Hand::Tick(double dt, double momentum, const double* drive, double driveVelocity) {
    if (!placed && received) {
        wheel = lastTarget = target;
        if (!drive) position = target;
        placed = true;
    }
    if (!placed && !drive) return;
    if (target != lastTarget) {
        const double interval = Clamp(sinceStep, dt, 0.3);
        lastStep = target - lastTarget;
        speed = lastStep / interval;
        lastTarget = target;
        sinceStep = 0.0;
    }
    sinceStep += dt;
    if (Abs(speed) * sinceStep > Abs(lastStep)) speed = lastStep / sinceStep;
    const double next = Clamp(wheel + dt * (speed + kHandCatchUp * (target - wheel)), 0.0, 1.0);
    const double wheelVelocity = (next - wheel) / dt;
    wheel = next;
    // Auto's player leads their own arm by the trail it would keep behind a
    // steady stroke (2 / w for this critically damped arm), so it follows the
    // stroke they mean and its mass shows only where the stroke changes, at a
    // turn. The wheel's arm keeps its trail: there the arm is the player's.
    const double w = momentum > 0.0 ? Min(1.0e3 / momentum, 0.5 / dt) : 0.0;
    const double goal = drive ? *drive + (w > 0.0 ? 2.0 / w * driveVelocity : 0.0) : wheel;
    if (momentum <= 0.0) {
        position = goal;
        velocity = drive ? driveVelocity : wheelVelocity;
        return;
    }
    // Semi-implicit Euler, kept well inside its stable range (w dt <= 0.5)
    // for a Momentum shorter than two samples.
    velocity += dt * w * (w * (goal - position) - 2.0 * velocity);
    position = drive ? position + dt * velocity : Clamp(position + dt * velocity, 0.0, 1.0);
}

Engine::Engine() { Prepare(48000.0); }

void Engine::SetBody() {
    const Build& build = BuildOf(static_cast<int>(controls[kType]));
    const Body& body = build.body;
    trebleBoxRunning = body.depth > 0.0;
    for (auto& box : trebleBox) {
        if (trebleBoxRunning) box.Set(body.depth, body.open, body.neck, body.rayl, body.absorbed, body.modes, rate);
        else box.Clear();   // a disconnected body cannot retain the last sound until it is selected again
    }
    const bool wasVoicing = bodyVoicingRunning;
    bodyVoicingRunning = build.voicing.active;
    if (bodyVoicingRunning) {
        bodyVoicingDirect.Set(build.voicing, rate);
        bodyVoicingReflections.Set(build.voicing, rate);
        if (!wasVoicing) {
            bodyVoicingDirect.Clear();
            bodyVoicingReflections.Clear();
        }
    } else {
        bodyVoicingDirect.Clear();
        bodyVoicingReflections.Clear();
    }
    bassBox.Set(build.bass.depth, build.bass.open, build.bass.neck, build.bass.rayl,
                build.bass.absorbed, build.bass.modes, rate);
    if (!cassottoRunning)
        for (auto& box : cassottoBox) box.Clear();
    keyBedTreble.SetLength(build.frame.keybedLength);
    // The build's own size rings its own box of bellows air (NearField.h).
    // Blocks in a tone chamber lie flat, a quarter turned against the
    // standing ones.
    NearField::Frame frame;
    frame.length = build.frame.length;
    frame.width = build.frame.width;
    frame.closed = build.frame.closed;
    frame.reach = build.frame.reach;
    frame.bellowsVolume = build.frame.bellowsVolume;
    for (std::size_t r = 0; r < frame.flat.size(); ++r) frame.flat[r] = build.cassotto[r];
    nearField.SetFrame(frame);
    if (untouched) nearField.TakeFrame();
}

// Internal steps per host sample at an Oversampling setting. Eco halves the
// 1x count where the step rate stays at or above kLowestStepRate.
int Engine::StepsPerSample(int setting) const {
    if (setting != kOversamplingEco) return baseOversample << setting;
    return rate * (baseOversample / 2) >= kLowestStepRate ? baseOversample / 2 : baseOversample;
}

void Engine::Prepare(double sampleRate) {
    rate = sampleRate >= kLowestRate && sampleRate < 1.0e6 ? sampleRate : 48000.0;
    baseOversample = rate < kHalfRateFrom ? 4 : 2;
    chamberRate = rate * StepsPerSample(static_cast<int>(controls[kOversampling]) == kOversamplingEco ? kOversamplingEco : 0);
    for (auto& box : cassottoBox)
        box.Set(kCassottoDepth, kCassottoOpen, kCassottoNeck, kCassottoRayl, kCassottoAbsorbed, kCassottoModes, rate,
                kCassottoLeakScale);
    nearField.Prepare(rate);
    SetBody();
    rustle.Set(rate);
    smoothing = 1.0 - protocodus::dsp::math::Exp(-1.0 / (0.02 * rate));
    // 0.002 a sample at 48 kHz, as it was at every rate until 0.1.26: a
    // 96 kHz session's meter then smoothed over 5 ms and shook twice as much.
    airSmoothing = 0.002 * 48000.0 / rate;
    bendSmoothing = 1.0 - protocodus::dsp::math::Exp(-1.0 / (0.005 * rate));
    life.Prepare(rate);
    touch.Prepare(rate);
    output.Prepare(rate, kBellowsGuard, protocodus::kTruePeakLimiter);
    room.Set(Room::kDecaySeconds, Room::kTrebleShare, rate);
    SetControls(controls);
    Reset();
}

void Engine::Reset() {
    for (auto& c : cells) c = Cell {};
    hand = Hand {};
    player = Player {};
    player.wander.Prepare(kHandWanderHz, rate);
    life.Reset();
    touch.Reset();
    heldCells = 0;
    pressure = airFlow = airFlowSmoothed = demand = 0.0;
    valve = valveNoiseA = valveNoiseB = valveSound = 0.0;
    bend2 = bend2Target = 1.0;
    airPedal = false;
    channelDepth = { 1.0, 1.0, 1.0 };
    msb = lsb = 0;
    fineWheel = false;
    order = 0;
    noise = protocodus::dsp::math::Random(1);
    sounding = 0;
    for (auto& side : rankSide) side.Reset();
    bassSide.Reset();
    bassBox.Clear();
    for (auto& box : cassottoBox) box.Clear();
    for (auto& box : trebleBox) box.Clear();
    bodyVoicingDirect.Clear();
    bodyVoicingReflections.Clear();
    nearField.Move(0.5, 0.0, 0.0);
    nearField.Clear();
    nearFieldCount = 0;
    const Build& build = BuildOf(static_cast<int>(controls[kType]));
    cassottoRunning = false;
    for (const bool chambered : build.cassotto) cassottoRunning = cassottoRunning || chambered;
    bodyVoicingRunning = build.voicing.active;
    grille.fill(0.0);
    output.Reset();
    room.Clear();
    for (auto& mic : trebleMicMotion) mic.Clear();
    for (auto& mic : bassMicMotion) mic.Clear();
    keys.fill(Key {});
    movingCount = 0;
    knocks.fill(Knock {});
    slaps.fill(Knock {});
    knocksUsed = slapsUsed = 0;
    strokeLuck = protocodus::dsp::math::Random(1);
    airHeld = false;
    airStroke = 1.0;
    // A quarter of the panels in each wall, two long and two short; each
    // panel's mass and play differ a little from its neighbours' (+-20 %,
    // fixed per instrument), so a turn's panels land one after another.
    for (int i = 0; i < kPleats; ++i) {
        Pleat& p = folds.pleats[static_cast<std::size_t>(i)];
        p = Pleat {};
        const std::uint32_t h = Hash(3u, static_cast<std::uint32_t>(i));
        p.area = kPleatDepth * ((i / (kPleats / 4)) % 2 == 0 ? kPleatLongWall : kPleatShortWall);
        p.mass = kPleatSurfaceMass * p.area * (1.0 + 0.2 * Unit(h));
        p.play = kPleatPlay * (1.0 + 0.2 * Unit(Hash(h, 1)));
    }
    folds.Rest();
    rustle = Rustle {};
    rustle.Set(rate);
    rustleForce = 0.0;
    strapPushed = false;
    // Afresh, as every landing's scatter moved their modes and drew on their
    // luck (KeyBed::Scatter).
    keyBedTreble.Set(rate, false, build.frame.keybedLength);
    keyBedBass.Set(rate, true);
    UpdateMicrophones();
    TakeTargets();
    diag = Diagnostics {};
    untouched = true;
}

void Engine::TakeTargets() {
    gain = gainTarget;
    bassGain = bassGainTarget;
    trebleGain = trebleGainTarget;
    grilleCoeff = grilleCoeffTarget;
    treblePanL = treblePanLTarget;
    treblePanR = treblePanRTarget;
    bassPanL = bassPanLTarget;
    bassPanR = bassPanRTarget;
    foldsPanL = foldsPanLTarget;
    foldsPanR = foldsPanRTarget;
    roomGain = roomGainTarget;
    mechanicsGain = mechanicsGainTarget;
    for (auto& mic : trebleMicMotion) mic.TakeTarget();
    for (auto& mic : bassMicMotion) mic.TakeTarget();
}

void Engine::SetControls(const Controls& next) {
    const double prevLife = controls[kLife], prevType = controls[kType];
    for (int i = 0; i < kControlCount; ++i) {
        const ControlInfo& info = kControlInfo[static_cast<std::size_t>(i)];
        const double v = next[i];
        controls[i] = v == v ? Clamp(v, info.min, info.max) : info.initial;
        if (info.steps > 0) controls[i] = protocodus::dsp::math::Floor(controls[i] + 0.5);
    }
    const int type = static_cast<int>(controls[kType]);
    grilleCoeffBase = 1.0 - protocodus::dsp::math::Exp(-2.0 * kPi * Min(controls[kGrille] * BuildOf(type).cover, 0.45 * rate) / rate);
    grilleCoeffTarget = grilleCoeffBase;
    const int setting = static_cast<int>(controls[kOversampling]);
    const int nextOversample = StepsPerSample(setting);
    const double nextRate = rate * nextOversample;
    const double prevChamberRate = chamberRate;
    chamberRate = rate * StepsPerSample(setting == kOversamplingEco ? setting : 0);
    if (nextRate != internalRate)
        for (auto& c : cells) {   // a lifting or closing pallet keeps its travel time
            c.openRate *= internalRate / nextRate;
            c.vent = MakeVent(c.spec.chamber, c.lift, nextRate);
            c.spec.push.stepOmega2 = StepStiffness(c.spec.push.omega2, nextRate);
            c.spec.pull.stepOmega2 = StepStiffness(c.spec.pull.omega2, nextRate);
        }
    const int previousStages = stages;
    oversample = nextOversample;
    stages = 0;
    while ((1 << stages) < oversample) ++stages;
    if (stages < previousStages) {
        for (auto& side : rankSide) side.KeepStages(stages);
        bassSide.KeepStages(stages);
    }
    internalRate = nextRate;
    bool wantCassotto = false;
    for (const bool chambered : BuildOf(type).cassotto) wantCassotto = wantCassotto || chambered;
    cassottoRunning = wantCassotto;
    // A new build reaches the sounding reeds too, as a new Life does: their
    // tongues, plates and chambers are rebuilt where they swing. So does Eco,
    // whose longer step needs longer chamber sections.
    if (controls[kLife] != prevLife || controls[kType] != prevType || chamberRate != prevChamberRate)
        for (auto& c : cells)
            if (c.active) BuildReed(c);
    // A build that carries other ranks opens and shuts them under held keys,
    // as a register switch does, but with no switch to knock.
    if (controls[kType] != prevType) {
        SetBody();
        SwitchRegister(EffectiveRegister(registerIndex, prevType), EffectiveRegister(registerIndex, controls[kType]), 1.0);
    }
    const int reg = static_cast<int>(controls[kRegister]);
    // Until it first renders, the engine has made no sound: controls set then
    // (a patch loaded into a new instance) take hold at once, with no knock
    // and no glide, so a new instance plays as one after Reset() does.
    if (reg != registerIndex) {
        // The thumb's press moves the slides and lands the switch alike.
        const double stroke = untouched ? 1.0 : Stroke();
        SwitchRegister(EffectiveRegister(registerIndex, controls[kType]), EffectiveRegister(reg, controls[kType]), stroke);
        if (!untouched) {
            StartKnock(kRegisterSwitch, stroke * kRegisterSwitch.travel / kOpenSeconds, 1.0, false, false, kSwitchPlace);
            // The switch it pushes off springs back up onto its stop, in the
            // time a pallet's spring takes.
            StartKnock(kRegisterSwitch, kRegisterSwitch.travel / kCloseSeconds, 1.0, false, true, kSwitchPlace);
        }
    }
    registerIndex = reg;
    const bool nextAuto = controls[kAuto] >= 0.5;
    if (autoHand && !nextAuto) {   // the wheel takes the hand where it is, without a stroke
        if (hand.placed) hand.position = hand.wheel;
        else hand.velocity = 0.0;
    }
    if (nextAuto != autoHand) {
        touch.ClearGesture();
        player.running = player.ready = false;
        player.drive = hand.position;
    }
    autoHand = nextAuto;
    // The gap turbulence's force on the tongues is white per internal step; it
    // scales with the square root of the step rate so its spectrum, the noise
    // the reeds hear, stays the same at every rate and Oversampling. The flow's
    // fluctuation, the noise they make, is shaped to its eddies.
    noiseScale = Sqrt(internalRate / kNoiseRate);
    turbulence = kTurbulence * noiseScale;
    gainTarget = kRho / (4.0 * kPi) * kPascalToFullScale * DbToGain(controls[kVolume]);
    bassGainTarget = DbToGain(controls[kBass]);
    // The trim belongs to the ranks that sound: on a build that lacks some of
    // the register's, the register with just those ranks lends its trim. When
    // no register has just those, the chosen register's trim is raised by the
    // power of the reeds missing from it, as unrelated reeds add in power.
    const Register activeRegister = EffectiveRegister(reg, controls[kType]);
    const auto count = [](const Register& r) { int n = 0; for (bool on : r.ranks) n += on ? 1 : 0; return n; };
    double trimDb = kRegisterTrimDb[static_cast<std::size_t>(reg)];
    if (activeRegister.ranks != kRegisters[static_cast<std::size_t>(reg)].ranks)
        trimDb += 10.0 * protocodus::dsp::math::Log10(static_cast<double>(count(kRegisters[static_cast<std::size_t>(reg)])) / count(activeRegister));
    for (std::size_t i = 0; i < kRegisters.size(); ++i)
        if (kRegisters[i].ranks == activeRegister.ranks) trimDb = kRegisterTrimDb[i];
    trebleGainTarget = DbToGain(trimDb + BuildOf(type).trim);
    mechanicsGainTarget = kForceToFlow * DbToGain(controls[kMechanics]);
    roomGainTarget = kRoomLevel * controls[kRoom];
    room.SetWidth(controls[kWidth], untouched || (roomGain == 0.0 && roomGainTarget == 0.0));
    MicPair(kTrebleSideX, controls[kWidth], trebleMicL, trebleMicR);
    MicPair(kBassSideX, controls[kWidth], bassMicL, bassMicR);
    protocodus::dsp::math::SinCos(controls[kWidth] * kMicHalfAngle, micSin, micCos);
    const auto reference = [&](double x, std::array<MicrophoneMotion, 2>& pair) {
        const double r = Sqrt(x * x + kMicDistance * kMicDistance);
        pair[0].SetReference(r, (kMicDistance * micCos - x * micSin) / r, rate);
        pair[1].SetReference(r, (kMicDistance * micCos + x * micSin) / r, rate);
    };
    reference(kTrebleSideX, trebleMicMotion);
    reference(kBassSideX, bassMicMotion);
    UpdateMicrophones();
    if (untouched) TakeTargets();
}

void Engine::UpdateMicrophones() {
    // Life=0 is the original pickup, including its exact normalization.
    treblePanLTarget = trebleMicL; treblePanRTarget = trebleMicR;
    bassPanLTarget = bassMicL; bassPanRTarget = bassMicR;
    foldsPanLTarget = 0.70710678f; foldsPanRTarget = 0.70710678f;
    grilleCoeffTarget = grilleCoeffBase;
    for (auto& mic : trebleMicMotion) mic.RestoreReference();
    for (auto& mic : bassMicMotion) mic.RestoreReference();
    if (life.amount == 0.0) return;
    // Movement matters with a fixed microphone: Shure's own accordion test,
    // https://www.shure.com/en-US/insights/eight-ways-to-mic-an-accordion .
    // Ideal cardioid reception and 1/r spreading are geometry, not an EQ.
    // Full Life permits at most +/-5 cm sideways and +/-8 cm toward/away
    // from the pair. These are selectable performer motions, NOT fitted
    // directivity measurements. No Doppler is claimed for the instrument.
    // MicrophoneMotion adds the relative spherical-wave proximity response of
    // these ideal cardioids, while the treble grille's baffled-piston aperture
    // shades its off-axis high-frequency cutoff as the player sways and the
    // bellows fan open (Beranek, Acoustics, 1954, p. 101: 2 J1(k a sin theta)
    // / (k a sin theta) ~= 1 - (k a sin theta)^2 / 8).
    const double side = 0.05 * life.amount * Clamp((life.side + life.effort) / 3.0, -1.0, 1.0);
    const double depth = 0.08 * life.amount * Clamp((life.depth + life.effort) / 3.0, -1.0, 1.0);
    // The bass end also moves with the bellows. Treble stays at the chest.
    const Build& build = BuildOf(static_cast<int>(controls[kType]));
    const double section = build.frame.length * build.frame.width;
    const double extension = life.amount * (build.frame.bellowsVolume / section) * (Extension() - 0.5);
    const double ca = micCos, sa = micSin;
    const auto panAt = [&](double x0, double shift, float& left, float& right) {
        const double r0 = Sqrt(x0 * x0 + kMicDistance * kMicDistance);
        const double x = x0 + side + shift, z = kMicDistance + depth;
        const double r = Sqrt(x * x + z * z);
        const double oldL = 1.0 + (kMicDistance * ca - x0 * sa) / r0;
        const double oldR = 1.0 + (kMicDistance * ca + x0 * sa) / r0;
        left *= static_cast<float>((1.0 + (z * ca - x * sa) / r) / oldL * r0 / r);
        right *= static_cast<float>((1.0 + (z * ca + x * sa) / r) / oldR * r0 / r);
    };
    const auto move = [&](double x0, double shift, float& left, float& right,
                          std::array<MicrophoneMotion, 2>& pair) {
        panAt(x0, shift, left, right);
        const double x = x0 + side + shift, z = kMicDistance + depth;
        const double r = Sqrt(x * x + z * z);
        pair[0].Move(r, (z * ca - x * sa) / r);
        pair[1].Move(r, (z * ca + x * sa) / r);
    };
    move(kTrebleSideX, 0.0, treblePanLTarget, treblePanRTarget, trebleMicMotion);
    move(kBassSideX, -extension, bassPanLTarget, bassPanRTarget, bassMicMotion);
    // The bellows folds sit midway between the chest-anchored treble frame and
    // the moving left-hand bass casing (-0.5 * extension).
    panAt(0.0, -0.5 * extension, foldsPanLTarget, foldsPanRTarget);
    // Upper-body sway and the bellows' fan opening rotate the treble grille's
    // normal relative to the microphone stand, shading its effective cutoff.
    const double r0 = Sqrt(kTrebleSideX * kTrebleSideX + kMicDistance * kMicDistance);
    const double sin0 = kTrebleSideX / r0;
    const double x = kTrebleSideX + side, z = kMicDistance + depth, r = Sqrt(x * x + z * z);
    const double yaw = 0.8 * side / kMicDistance - 0.25 * extension / build.frame.length;
    const double sinTheta = Clamp((x - z * yaw) / r, -0.95, 0.95);
    const double aperture = Clamp((1.0 - 0.85 * sinTheta * sinTheta) / (1.0 - 0.85 * sin0 * sin0), 0.65, 1.35);
    grilleCoeffTarget = Clamp(grilleCoeffBase * aperture, 0.0, 1.0);
}

void Engine::SetMasterTune(double cents) { masterTune = cents == cents ? Clamp(cents, -100.0, 100.0) : 0.0; }

void Engine::SetPitchBend(double amount) {
    const double semitones = kBendSemitones * (amount == amount ? Clamp(amount, -1.0, 1.0) : 0.0);
    bend2Target = protocodus::dsp::math::Exp2(semitones / 6.0);   // (2^(st/12))^2
}

void Engine::SetHand(double position) {
    hand.target = position == position ? Clamp(position, 0.0, 1.0) : hand.target;
    hand.received = true;
}

double Engine::PlayerEffort() const {
    double effort = 1.0 + player.level + kHandWander * player.wanderValue;
    if (life.amount != 0.0)
        effort = Clamp(effort + 0.22 * life.amount * life.effort, 0.65, 1.45);
    if (touch.amount != 0.0)
        effort = Clamp(effort * (1.0 + touch.Effort()), 0.35, 1.45);
    return effort;
}

// Auto's bellows are endless, so nothing that depends on how far open the
// bellows are moves while it plays: they stay at mid-travel. The wheel's run
// from 0 to 1 is the whole travel.
double Engine::Extension() const { return autoHand ? 0.5 : Clamp(hand.position, 0.0, 1.0); }

// Where the bellows stand for what hears them move (NearField.h): the
// wheel's own place, or Auto's endless stroke folded into the bellows' real
// travel, out and back, since air only flows while they move.
double Engine::Travel() const {
    if (!autoHand) return Clamp(hand.position, 0.0, 1.0);
    const double volume = BuildOf(static_cast<int>(controls[kType])).frame.bellowsVolume;
    const double turns = 0.5 + player.drive * controls[kBellows] * 1.0e-3 / volume;
    const double fold = turns - 2.0 * protocodus::dsp::math::Floor(0.5 * turns);
    return fold > 1.0 ? 2.0 - fold : fold;
}

// Runs before the hand's tick, from the keys the last sample held.
void Engine::StepPlayer(double dt) {
    // Auto's arm moves the bellows' own air: the player asks it for the air
    // the reeds need, so Assist only lets the hand go faster for more open
    // reeds. Multiplying the arm's motion by the open reeds' demand, as the
    // wheel's hand does, made a turn in a rest arrive 2-6 times over its
    // pressure when keys went down while the arm still swung at full speed.
    const Build& build = BuildOf(static_cast<int>(controls[kType]));
    const double stiffness = kBellowsStiffness * build.bellowsStiffness;
    const double leakPerPa = kBellowsLeak * build.bellowsLeak;
    const double litres = controls[kBellows] * 1.0e-3;   // per wheel range
    const double perWheel = litres;
    const double fastest = kAutoFastest * (1.0 + controls[kAssist] * (Max(demand, 1.0) - 1.0)) / litres;
    const double momentum = controls[kMomentum];
    const double size = kAutoPressure * (1.0 - (1.0 - kAutoSoftShare) * hand.wheel);
    const bool pulling = player.pull;
    // With every key up the hand rests and the closed pallets keep the
    // bellows at their pressure, unless a keyswitch has turned them: the hand
    // then swings the pressure round with the pallets shut, as a player turns
    // in a rest, so the next note speaks the new way at once. A first note has
    // no pressure to turn.
    if (heldCells == 0 && (!player.ready || (pulling == player.pulled && !player.swinging))) {
        player.running = false;
        player.velocity = 0.0;
        return;
    }
    const double want = pulling ? -size : size;
    if (!player.running) {
        player.running = true;
        player.drive = hand.position;
        player.pulled = pulling;
        // A stroke that finds the bellows short of half the pressure it wants
        // (the first note, or a turn's other side) is swung up at the hand's
        // full speed, as a turn is: closing on it in a reaction time made a
        // first note speak 20-25 dB under itself for its first 100 ms.
        player.swinging = pressure * want < 0.5 * want * want;
        player.ready = true;
        NewStroke();
    }
    player.luck = protocodus::dsp::math::Lcg32(player.luck);
    player.wanderValue = player.wander.Process(1.7320508075688772 * Unit(player.luck), 0.0);
    // The player feels the air the reeds take and gives it, and expects it at
    // the rate the arm can follow, which also keeps the reeds' own ripple out
    // of what they expect.
    const double air = airFlow + leakPerPa * pressure;
    const double arm = momentum > 0.0 ? Min(1.0e3 / momentum, 0.5 / dt) : 0.0;   // as Hand::Tick
    player.hold = arm > 0.0 ? player.hold + Min(1.0, dt * arm) * (air - player.hold) : air;
    // A keyswitch turns the bellows: the player expects the reeds to take the
    // air they took, the other way, and moves the hand as fast as it goes
    // until the pressure the arm will bring is the new one; then they play on.
    if (pulling != player.pulled) {
        player.pulled = pulling;
        player.hold = -player.hold;
        player.swinging = true;
        NewStroke();
    }
    // The pressure once the led arm has caught up with the hand. The player
    // feels their own arm and closes on this, so its lag stays out of their
    // loop.
    const double coming = pressure - stiffness * perWheel * (player.drive - hand.position);
    // They close on the pressure they want in a reaction time
    // (above): the air that time asks of the bellows' stiffness. The hand's
    // air is undone through Assist and Bellows into wheel speed; while
    // swinging through a turn it goes one way at full speed, and once on the
    // stroke it can yield as the wheel eases so a held note softens at once.
    const double closing = player.swinging ? dt : kReaction;
    // Life continues on held notes; Touch sets both initial accent and
    // sustained velocity speed, and the wheel scales the lot.
    const double targetSize = kAutoPressure * PlayerEffort() * (1.0 - (1.0 - kAutoSoftShare) * hand.wheel);
    const double meant = pulling ? -targetSize : targetSize;
    const double flow = air + (meant - coming) / (stiffness * closing);
    const double wanted = -flow / perWheel;
    const double low = player.swinging && pulling ? 0.0 : -fastest;
    const double high = player.swinging && !pulling ? 0.0 : fastest;
    player.velocity = Clamp(wanted, low, high);
    if (player.velocity == wanted) player.swinging = false;
    player.drive += dt * player.velocity;   // no end to run into
}

// A stroke's own level, uniform with kHandStroke's standard deviation.
void Engine::NewStroke() {
    player.luck = protocodus::dsp::math::Lcg32(player.luck);
    player.level = 1.7320508075688772 * kHandStroke * Unit(player.luck);
}

void Engine::SetChannelPressure(int channel, double amount) {
    if (channel < 0 || channel > 2) return;
    const double depth = 1.0 - (amount == amount ? Clamp(amount, 0.0, 1.0) : 0.0) * (1.0 - kHalfPressed);
    channelDepth[static_cast<std::size_t>(channel)] = depth;
    for (auto& c : cells)
        if (c.active && c.held && c.source / 128 == channel) c.depth = depth;
    for (int source = channel * 128; source < channel * 128 + 128; ++source)
        if (keys[static_cast<std::size_t>(source)].target > 0.0) {
            keys[static_cast<std::size_t>(source)].target = depth;
            MoveKey(source);
        }
}

void Engine::MoveKey(int source) {
    Key& k = keys[static_cast<std::size_t>(source)];
    if (k.listed || k.travel == k.target) return;
    k.listed = true;
    movingKeys[static_cast<std::size_t>(movingCount++)] = static_cast<std::uint16_t>(source);
}

// A finger stroke runs a little faster or slower each time (kStrokeScatter):
// this one's velocity against the one asked for, uniform with that SD,
// scaled by Life as the reeds' imperfections are.
double Engine::Stroke() {
    return 1.0 + kStrokeScatter * ImperfectionScale(controls[kLife]) * 1.7320508075688772 * strokeLuck.Bipolar();
}

// A part landing on its stop. A finger's stroke (or the spring's return it
// rides) lands at its own speed (Stroke); a key's descent already carries its
// stroke's (NoteOn), and the strap, taken up at the bellows' own speed, has
// none. It lands at `place` along its side's key bed, which it rings
// (KeyBed). When every knock is still sounding, a new one in that crowd is
// dropped.
void Engine::StartKnock(const Stop& stop, double speed, double massScale, bool bass, bool stroke, double place) {
    if (stroke) speed *= Stroke();
    for (int i = 0; i < static_cast<int>(knocks.size()); ++i) {
        Knock& k = knocks[static_cast<std::size_t>(i)];
        if (k.active) continue;
        k.Start(stop, speed, massScale);
        k.bass = bass;
        KeyBed::Couple(place, k.coupling);
        (bass ? keyBedBass : keyBedTreble).Scatter(kKeyBedScatter * ImperfectionScale(controls[kLife]));
        knocksUsed = static_cast<int>(Max(knocksUsed, i + 1));
        return;
    }
}

// A push valve landing on its plate; when every slap is still sounding, a
// new one is dropped.
void Engine::StartSlap(double mass, const FlapLanding& landing, bool bass) {
    for (int i = 0; i < static_cast<int>(slaps.size()); ++i) {
        Knock& k = slaps[static_cast<std::size_t>(i)];
        if (k.active) continue;
        k.Start(Stop { mass, kFlapLift, &kRestCloth }, landing.speed, 1.0, static_cast<int>(landing.delay * rate + 0.5));
        k.bass = bass;
        slapsUsed = static_cast<int>(Max(slapsUsed, i + 1));
        return;
    }
}

// How a cell's push or pull valve lands: driven shut by a turn reversing at
// turnRate Pa/s, or else by its own curl. Its lift and curl are
// its own (kFlapSpread), fixed per instrument.
FlapLanding Engine::ValveLanding(const Cell& c, bool pull, bool turn, double turnRate) const {
    const std::uint32_t h = Hash(11u, static_cast<std::uint32_t>(c.reed * 2 + (pull ? 1 : 0)));
    const double lift = kFlapLift * (1.0 + kFlapSpread * Unit(h));
    return turn ? FlapTurn(turnRate, lift) : FlapCurl(lift, kFlapOpenPa * (1.0 + kFlapSpread * Unit(Hash(h, 1))));
}

// The keys move as their pallets do (Render): down at the stroke's speed,
// up in the time the spring takes, accelerated by suction on pull and
// cushioned by chamber pressure on push (seatScale). A key knocks on its felt
// when it reaches the bottom and its pallet on its seat when it is back up; a
// key that turns before either does not. Each key's felt and leverage differ a
// little from its neighbours' (mass +-20 %, fixed per instrument, as the reeds
// differ).
void Engine::StepKeys(double seatScale) {
    const double up = seatScale / (kCloseSeconds * rate);
    for (int i = 0; i < movingCount;) {
        const int source = movingKeys[static_cast<std::size_t>(i)];
        Key& k = keys[static_cast<std::size_t>(source)];
        const bool button = k.group != kTreble;
        const Stop* stop = nullptr;
        double speed = 0.0;
        if (k.travel < k.target) {
            k.travel = Min(k.target, k.travel + k.rate);
            if (k.travel >= 1.0) {
                stop = button ? &kButton : TrebleStop(BuildOf(static_cast<int>(controls[kType])).frame.action);
                speed = stop->travel * k.rate * rate;
            }
        } else {
            k.travel = Max(k.target, k.travel - up * k.up);
            if (k.travel <= 0.0) {
                stop = button ? &kBassPallet : &kTreblePallet;
                speed = stop->travel * up * k.up * rate;
            }
        }
        // Both landings already carry the stroke's speed (NoteOn, NoteOff).
        if (stop) StartKnock(*stop, speed, 1.0 + 0.2 * Unit(Hash(2u, static_cast<std::uint32_t>(source))), button, false, KeyPlace(source, button));
        if (k.travel == k.target) {
            k.listed = false;
            movingKeys[static_cast<std::size_t>(i)] = movingKeys[static_cast<std::size_t>(--movingCount)];
        } else {
            ++i;
        }
    }
}

// A rebuild keeps the tuning of this particular note even if the host's
// master tune or the player's Musette setting has moved in the meantime.
void Engine::BuildReed(Cell& c) {
    const int type = static_cast<int>(controls[kType]), key = c.reed % 128;
    const int oldSections = c.spec.chamber.sections;
    c.spec = MakeCell(c.rank, key, c.tuning.musette, kReedTuning[type][c.rank][TuningIndex(c.rank, key)],
                      chamberRate, controls[kLife], type);
    if (c.active && c.spec.chamber.sections != oldSections) RegridChamber(c.state, oldSections, c.spec.chamber.sections);
    if (c.tuning.master != 0.0) {
        const double scale = protocodus::dsp::math::Exp2(c.tuning.master / 1200.0);
        Retune(c.spec.push, scale);
        Retune(c.spec.pull, scale);
    }
    c.spec.push.stepOmega2 = StepStiffness(c.spec.push.omega2, internalRate);
    c.spec.pull.stepOmega2 = StepStiffness(c.spec.pull.omega2, internalRate);
    c.vent = MakeVent(c.spec.chamber, c.lift, internalRate);
    c.valveMass = kFlapDensity * FlapArea(c.spec.push.length, c.spec.push.width);
    c.pullValveMass = kPullValveShare * kFlapDensity * FlapArea(c.spec.pull.length, c.spec.pull.width);
}

void Engine::TuneForKey(Cell& cell, int source) {
    const NoteTuning tuning = keys[static_cast<std::size_t>(source)].tuning;
    if (cell.active && cell.tuning.master == tuning.master && cell.tuning.musette == tuning.musette) return;
    cell.tuning = tuning;
    BuildReed(cell);
}

void Engine::StartCell(int rank, int key, int source, double openSeconds) {
    const int reed = rank * 128 + key;
    Cell* cell = nullptr;
    for (auto& c : cells)   // a releasing chamber of the same reed opens again
        if (c.active && c.reed == reed) cell = &c;
    if (!cell)
        for (auto& c : cells)
            if (!c.active) { cell = &c; break; }
    if (!cell) {   // steal the oldest released cell, else the oldest
        cell = &cells[0];
        for (auto& c : cells)
            if ((c.held == cell->held && c.order < cell->order) || (!c.held && cell->held)) cell = &c;
        cell->active = false;
    }
    if (!cell->active) {
        cell->rank = rank;
        cell->reed = reed;
        cell->lift = 0.0;
    }
    TuneForKey(*cell, source);
    if (!cell->active) {
        cell->state = CellState {};
        cell->breathA = cell->breathB = 0.0;
        cell->state.push.x = cell->spec.push.rest;
        cell->state.pull.x = cell->spec.pull.rest;
        // A closed chamber sits at bellows pressure: air leaks in or out through
        // the clearance of whichever reed the bellows drives.
        for (double& p : cell->state.p) p = pressure;
        cell->open = cell->lift = 0.0;
        cell->radiated = 0.0;
        cell->valveOpen = cell->pullValveOpen = false;
    }
    cell->active = cell->held = true;
    cell->source = source;
    cell->order = ++order;
    cell->closedFor = 0.0;
    cell->depth = channelDepth[static_cast<std::size_t>(source / 128)];
    cell->settled = false;
    // A sharper key stroke lifts the pallet faster; secondary ranks routed
    // through register-slide apertures and side channels unseat with slight
    // mechanical skew scaled by Life (0 at Life=0, +-16 % at default Life=0.5,
    // +-32 % at Life=1), while the primary rank directly under the pallet
    // opens on the key's exact travel.
    const bool primaryRank = rank == kRankM || rank == kRankBass8 || rank == kRankChord8;
    const double rankSkew = primaryRank
        ? 1.0
        : 1.0 + 0.16 * ImperfectionScale(controls[kLife]) * Unit(Hash(7u, static_cast<std::uint32_t>(reed)));
    cell->openRate = rankSkew / (openSeconds * internalRate);
    cell->closeStroke = 1.0;
}

// Which reeds a key of a channel plays: its own treble reeds, or, on the split
// keyboard's low keys, the bass or chord buttons'.
Engine::Group Engine::GroupOf(int channel, int key, bool split) {
    if (channel == 1) return kBassButtons;
    if (channel == 2) return kChordButtons;
    if (split && key < 36) return kBassButtons;
    if (split && key < 48) return kChordButtons;
    return kTreble;
}

void Engine::NoteOn(int channel, int key, int velocity) {
    const Group group = GroupOf(channel, key, controls[kKeyboard] < 0.5);
    const int source = channel * 128 + key;
    Key& k = keys[static_cast<std::size_t>(source)];
    if (k.target > 0.0 && k.group != group) NoteOff(channel, key);
    k.group = group;
    k.order = ++order;
    k.tuning = { masterTune, controls[kMusette] };
    k.target = channelDepth[static_cast<std::size_t>(channel)];
    // The stroke the finger actually makes (Stroke) moves the key and every
    // pallet it lifts, within the mapping's bounded travel. The measured
    // scatter is of MIDI velocity, so it goes through the same mapping: a few
    // tenths of a millisecond either way, the most on the hardest strokes.
    const double opening = KeyOpeningSeconds(Clamp(velocity * Stroke(), 1.0, 127.0));
    k.rate = 1.0 / (opening * rate);
    k.up = 1.0;
    k.velocity = static_cast<std::uint8_t>(velocity);
    MoveKey(source);
    if (autoHand) touch.Press(velocity);
    if (group == kBassButtons) {
        StartCell(kRankBass16, PitchClass(key), source, opening);
        StartCell(kRankBass8, PitchClass(key), source, opening);
    } else if (group == kChordButtons) {
        StartCell(kRankChord8, PitchClass(key), source, opening);
        StartCell(kRankChord4, PitchClass(key), source, opening);
    } else {
        // On a bisonoric box a note comes one way only, so Auto's hand turns
        // for it as a keyswitch would, and plays on that way until a note
        // wants the other: the latest note decides, as it does on the box,
        // where two notes of opposite ways cannot sound together at all.
        const Way way = kBcBoxWays[static_cast<std::size_t>(PitchClass(key))];
        if (autoHand && BuildOf(static_cast<int>(controls[kType])).frame.bisonoric && way != kEitherWay) player.pull = way == kDraw;
        const Register reg = EffectiveRegister(controls[kRegister], controls[kType]);
        for (int rank = kRankL; rank <= kRankH; ++rank)
            if (Sounds(reg, rank, TrebleKey(key))) StartCell(rank, TrebleKey(key), source, opening);
    }
}

// The register switches move slides over the treble reed blocks, so a switch
// pressed while keys are held reaches them: the ranks it opens start to speak
// and the ones it shuts fall silent. A slide opens about as fast as the
// softest key stroke lifts a pallet, and closes as a pallet does, both at the
// speed of this press (stroke).
void Engine::SwitchRegister(const Register& before, const Register& after, double stroke) {
    std::array<int, kTrebleKeys> owner;
    owner.fill(-1);
    for (int key = 0; key < 128; ++key) {
        const Key& held = keys[static_cast<std::size_t>(key)];
        if (held.target <= 0.0 || held.group != kTreble) continue;
        int& previous = owner[static_cast<std::size_t>(TrebleKey(key) - kTrebleLow)];
        if (previous < 0 || held.order > keys[static_cast<std::size_t>(previous)].order) previous = key;
    }
    for (int key = 0; key < 128; ++key) {
        if (owner[static_cast<std::size_t>(TrebleKey(key) - kTrebleLow)] != key) continue;
        for (int rank = kRankL; rank <= kRankH; ++rank) {
            const bool was = Sounds(before, rank, TrebleKey(key)), is = Sounds(after, rank, TrebleKey(key));
            if (is && !was) StartCell(rank, TrebleKey(key), key, KeyOpeningSeconds(0) / stroke);
            else if (was && !is)
                for (auto& c : cells)
                    if (c.active && c.held && c.source == key && c.rank == rank) {
                        c.held = false;
                        c.closeStroke = stroke;
                    }
        }
    }
}

void Engine::NoteOff(int channel, int key) {
    const int source = channel * 128 + key;
    // A bass or chord reed is one per pitch class, so buttons an octave apart
    // open the same chamber, which belongs to the latest of them. It keeps
    // speaking, now for another button still down, until none is. Treble keys
    // outside C2-C8 fold onto the reeds inside it (TrebleKey) and share them
    // the same way.
    int other = -1;
    Key& released = keys[static_cast<std::size_t>(source)];
    const Group group = released.group;
    const auto reedOf = [group](int k) { return group == kTreble ? TrebleKey(k) : PitchClass(k); };
    for (int s = 0; s < 3 * 128; ++s)
        if (s != source && keys[static_cast<std::size_t>(s)].target > 0.0 && keys[static_cast<std::size_t>(s)].group == group
            && reedOf(s % 128) == reedOf(key)
            && (other < 0 || keys[static_cast<std::size_t>(s)].order > keys[static_cast<std::size_t>(other)].order))
            other = s;
    // The finger lets the key up a little faster or slower each time: it
    // rides the spring's return part of the way (kStrokeScatter's note).
    const double lift = Stroke();
    for (auto& c : cells)
        if (c.active && c.held && c.source == source) {
            if (other < 0) {
                c.held = false;
                c.closeStroke = lift;
            } else {
                TuneForKey(c, other);
                c.source = other;
                c.depth = channelDepth[static_cast<std::size_t>(other / 128)];
            }
        }
    released.target = 0.0;
    released.velocity = 0;
    released.up = lift;
    MoveKey(source);
    if (autoHand) {
        int heldVelocity = 0;
        for (const auto& k : keys)
            if (k.target > 0.0 && k.velocity > heldVelocity)
                heldVelocity = k.velocity;
        if (heldVelocity > 0) touch.Hold(heldVelocity);
    }
}

void Engine::AllNotesOff() {
    touch.ClearGesture();
    for (auto& c : cells) c.held = false;
    for (int source = 0; source < 3 * 128; ++source) {
        keys[static_cast<std::size_t>(source)].target = 0.0;
        keys[static_cast<std::size_t>(source)].velocity = 0;
        MoveKey(source);
    }
}

void Engine::Midi(const std::uint8_t* bytes, int size) {
    if (!bytes || size < 2) return;
    const int type = bytes[0] & 0xF0, channel = bytes[0] & 0x0F;
    const int d1 = bytes[1] & 0x7F, d2 = size > 2 ? bytes[2] & 0x7F : 0;
    const int ch = channel <= 2 ? channel : 0;
    const bool keyswitch = autoHand && ch == 0 && (d1 == kPullKey || d1 == kPushKey);
    if (type == 0x90 && d2 > 0) {
        if (keyswitch) player.pull = d1 == kPullKey;
        else NoteOn(ch, d1, d2);
    } else if (type == 0x80 || type == 0x90) {
        // A key pressed before Auto came on is still let go.
        if (!keyswitch || keys[static_cast<std::size_t>(d1)].target > 0.0) NoteOff(ch, d1);
    }
    else if (type == 0xB0) {
        if (d1 == 1) { msb = d2; lsb = 0; }
        else if (d1 == 33) { lsb = d2; fineWheel = true; }
        else if (d1 == 64) airPedal = d2 >= 64;
        else if (d1 == 120 || d1 == 123) AllNotesOff();
        else if (d1 == kHandModeCc) {   // who moves the bellows, as the Auto control
            Controls next = controls;
            next[kAuto] = d2 >= 64 ? 1.0 : 0.0;
            SetControls(next);
        }
        if (d1 == 1 || d1 == 33) SetHand(fineWheel ? (msb * 128 + lsb) / 16383.0 : msb / 127.0);
    } else if (type == 0xD0) {
        SetChannelPressure(ch, d1 / 127.0);
    } else if (type == 0xE0 && size > 2) {
        SetPitchBend((d2 * 128 + d1 - 8192) / 8192.0);
    }
}

void Engine::Render(float* left, float* right, int frames) {
    const double dt = 1.0 / rate, dtIn = 1.0 / internalRate, invDtIn = internalRate;
    const float glide = static_cast<float>(smoothing);
    const double closeRate = 1.0 / (kCloseSeconds * internalRate);
    const double litres = controls[kBellows] * 1.0e-3, assist = controls[kAssist];
    const bool airValve = airPedal || controls[kAir] >= 0.5;
    // The valve opens and closes in the time a pallet takes, at the speed of
    // this press or release of the button.
    if (airValve != airHeld) {
        airHeld = airValve;
        airStroke = Stroke();
    }
    const double valveOpen = airStroke * dt / kOpenSeconds, valveClose = airStroke * dt / kCloseSeconds;
    if (frames > 0) untouched = false;
    const double nearAmount = ImperfectionScale(controls[kLife]);
    // Notes and register changes arrive between Render calls. Build this
    // ordered list once per callback; only a closing cell can leave it while
    // rendering. Preserve cell order for turbulence draws and summed airflow.
    Cell* live[kMaxCells];
    int groupOf[kMaxCells];
    int liveCount = 0, groupCount = 0;
    for (auto& c : cells) {
        if (!c.active) continue;
        int g = groupCount;
        for (int m = 0; m < liveCount; ++m)
            if (live[m]->source == c.source) { g = groupOf[m]; break; }
        if (g == groupCount) ++groupCount;
        groupOf[liveCount] = g;
        live[liveCount++] = &c;
    }
    const Build& build = BuildOf(static_cast<int>(controls[kType]));
    const double section = build.frame.length * build.frame.width;
    for (int i = 0; i < frames; ++i) {
        touch.Step(controls[kTouch], autoHand);
        if (life.Step(controls[kLife], heldCells > 0 || Abs(hand.velocity) > 1.0e-5)) UpdateMicrophones();
        if (autoHand) StepPlayer(dt);
        hand.Tick(dt, controls[kMomentum], autoHand ? &player.drive : nullptr, player.velocity);
        const double bellowsStiffness = BellowsStiffness(Extension(), build.bellowsStiffness);
        // Assist makes the hand's stroke move as much more air as the open
        // reeds take beyond one A4 reed, so one wheel speed gives one pressure
        // whatever is played; at 0 the hand moves the bellows' own air only.
        // In Manual mode, orifice flow scales as sqrt(P), which would make P
        // collapse quadratically at slow wheel speeds (P ~ v^2) and stall the
        // reeds below ~0.06/s; shaping sub-reference wheel speeds by v^0.55
        // linearises steady pressure against wheel speed, while brisk wrist
        // take-up across zero pressure lets gentle manual starts and reversals
        // catch the reeds promptly.
        double effectiveHandVelocity = hand.velocity;
        if (!autoHand && heldCells > 0 && hand.velocity != 0.0) {
            constexpr double kManualRefSpeed = 0.095;
            const double speed = Abs(hand.velocity);
            if (speed < kManualRefSpeed) {
                const double u = speed / kManualRefSpeed;
                const double active = Clamp((speed - 0.001) / 0.004, 0.0, 1.0);
                double shaped = speed + active * (kManualRefSpeed * protocodus::dsp::math::Pow(u, 0.48) - speed);
                const double signedP = hand.velocity < 0.0 ? pressure : -pressure;
                if (signedP < 220.0)
                    shaped *= 1.0 + 2.4 * active * (1.0 - u) * Clamp((220.0 - signedP) / 220.0, 0.0, 2.0);
                effectiveHandVelocity = hand.velocity < 0.0 ? -shaped : shaped;
            } else if (speed < 0.115) {
                const double signedP = hand.velocity < 0.0 ? pressure : -pressure;
                if (signedP >= -20.0 && signedP < 180.0) {
                    const double w = (0.115 - speed) / (0.115 - kManualRefSpeed);
                    effectiveHandVelocity *= 1.0 + 1.5 * w * Clamp((180.0 - signedP) / 180.0, 0.0, 1.2);
                }
            }
        }
        double handFlow = -litres * effectiveHandVelocity * (autoHand ? 1.0 : 1.0 + assist * (Max(demand, 1.0) - 1.0));
        if (!autoHand && heldCells > 0 && hand.velocity != 0.0) {
            constexpr double kManualRefSpeed = 0.095;
            const double speed = Abs(hand.velocity);
            const double signedP = hand.velocity < 0.0 ? pressure : -pressure;
            if (speed > 0.001 && speed < kManualRefSpeed && signedP > 150.0 && Abs(handFlow) < Abs(airFlow)) {
                const double u = speed / kManualRefSpeed;
                const double active = Clamp((speed - 0.001) / 0.004, 0.0, 1.0);
                handFlow += 3.0 * active * (1.0 - u) * (handFlow - airFlow);
            }
        }
        const double valveWas = valve;
        valve = airValve ? Min(1.0, valve + valveOpen) : Max(0.0, valve - valveClose);
        if (valve >= 1.0 && valveWas < 1.0) StartKnock(kButton, airStroke * kButton.travel / kOpenSeconds, 1.0, true, false, kAirButtonPlace);
        if (valve <= 0.0 && valveWas > 0.0) StartKnock(kBassPallet, airStroke * kBassPallet.travel / kCloseSeconds, 1.0, true, false, kAirButtonPlace);
        // Suction on pull accelerates a closing pallet onto its seat; positive
        // chamber pressure on push cushions its landing. Zero pressure stays
        // exact at kCloseSeconds.
        const double seatScale = Clamp(1.0 - 0.20 * pressure / 1000.0, 0.75, 1.30);
        const double stepCloseRate = closeRate * seatScale;
        StepKeys(seatScale);
        double vented = 0.0, hiss = 0.0;
        if (valve > 0.0) {
            const double area = kAirValveArea * valve, p = Abs(pressure);
            const double a = OrificeFlow::Resistance(area, kRho, kCd), b = kLaminar / area;
            // Never more than empties the bellows in one step, which only
            // matters at very low host rates.
            const double q = Min(OrificeFlow::Magnitude(p, a, b), p / (dt * bellowsStiffness));
            vented = pressure >= 0.0 ? q : -q;
            // Two one-pole stages at the eddies' rate shape white noise, scaled
            // back to unit variance.
            const double w = q / (kCd * area) / kValveEddy * dt, c = w / (1.0 + w);
            valveNoiseA += c * (1.7320508075688772 * noise.Bipolar() - valveNoiseA);
            valveNoiseB += c * (valveNoiseA - valveNoiseB);
            const double fluctuation = kValveBreath * q * valveNoiseB / Sqrt(Max(CascadeVariance(c), 1.0e-30));
            hiss = (fluctuation - valveSound) * rate;
            valveSound = fluctuation;
        } else if (valveSound != 0.0) {
            hiss = -valveSound * rate;
            valveSound = valveNoiseA = valveNoiseB = 0.0;
        }
        const double leak = kBellowsLeak * build.bellowsLeak * pressure + vented;
        const double pressureWas = pressure;
        pressure = Clamp(pressure + dt * bellowsStiffness * (handFlow - airFlow - leak), -kMaxPressure, kMaxPressure);
        // On a push-to-pull reversal the left wrist shifts from pressing the
        // bass board to drawing the leather bass strap, taking up its slack
        // at the bellows end's speed: a few mm/s to a few cm/s, so soft
        // (Mechanics.h). It was taken from the hand's speed in wheel ranges
        // a second as though it were m/s, 6 times too hard at the default
        // Bellows and independent of it.
        if (pressure > kPleatHold) strapPushed = true;
        else if (strapPushed && pressure < -kPleatHold) {
            const double slack = BellowsEndSpeed(litres, hand.velocity, section);
            if (slack > kFoldsStick) {
                strapPushed = false;
                StartKnock(kBassPallet, slack, 1.0, true, false, kStrapPlace);
            }
        }
        bend2 = protocodus::dsp::control::SettlingGlide(bend2, bend2Target, bendSmoothing);

        // Below about 1 m/s the gap flow is laminar (ReedModel.h, kLaminar),
        // which also keeps the eddies' rate finite as the bellows pressure
        // passes zero.
        const double jetStep = Max(Sqrt(2.0 * Abs(pressure) / kRho), 1.0) * dtIn;
        const bool pushing = pressure >= 0.0;
        float t[NearField::kRanks][kMaxOversample] = {}, b[kMaxOversample] = {};
        double drawn = 0.0, open = 0.0;
        const int active = liveCount;
        int held = 0;
        // One cell's steps are a serial chain of divisions and square roots,
        // so the cells take each internal step together, where the processor
        // can overlap them. Each cell's turbulence draws and its share of the
        // bellows' air are taken in the order of one cell's steps after
        // another, so the sound is the same to the bit.
        double ec[kMaxCells], breath[kMaxCells], eddyForce[kMaxCells], travel[kMaxCells];
        double draws[kMaxCells * kMaxOversample], taken[kMaxCells * kMaxOversample];
        for (int j = 0; j < active; ++j) {
            Cell& c = *live[j];
            if (c.held) ++held;
            const CellSpec& spec = c.spec;
            travel[j] = c.held ? c.depth : 0.0;
            // The breath's two one-pole stages at the eddies' rate in the
            // flowing reed's gap, scaled back to the white draw's variance; once
            // a host sample, some 20 times a cycle of the highest reed.
            const ReedSpec& flowing = pushing ? spec.push : spec.pull;
            const double tip = GapArea(flowing, (pushing ? c.state.push : c.state.pull).x) / flowing.edge;
            const double eddy = jetStep / (flowing.eddyShare * tip);
            ec[j] = eddy / (1.0 + eddy);
            const double invEddyRms = 1.0 / Sqrt(Max(CascadeVariance(ec[j]), 1.0e-30));
            breath[j] = flowing.breath * Sqrt(tip) * invEddyRms;
            eddyForce[j] = kEddyForceShare * invEddyRms;
            // Turbulence in the gap: a small random force that also seeds the
            // reeds, and the fluctuation of the jet's flow.
            for (int k = 0; k < oversample; ++k) {
                draws[j * oversample + k] = noise.Bipolar();
            }
        }
        // With no reed sounding the internal steps have nothing to do.
        for (int k = 0; active > 0 && k < oversample; ++k) {
            // Ranks opened by one key share a single lifted pallet pad and
            // couple through the mutual acoustic radiation inertance at the
            // pallet mouth. Sum each key group's previous-step volume
            // acceleration (~4 mm acoustic transit at 96 kHz) so sibling
            // ranks hear each other symmetrically regardless of rank order.
            // Every group index is below groupCount, so only those are zeroed.
            double palletRad[kMaxCells];
            for (int g = 0; g < groupCount; ++g) palletRad[g] = 0.0;
            for (int j = 0; j < active; ++j) palletRad[groupOf[j]] += live[j]->radiated;
            // Ranks opened by one key usually share exactly the same travel.
            // Reuse only that identical raised-cosine result; each chamber
            // still computes its own vent law and air/reed state. A newly
            // selected rank or unequal travel automatically misses the cache.
            // Local to this internal sample: no changed timing or approximation.
            double lastTravel = -1.0, lastLift = 0.0;
            for (int j = 0; j < active; ++j) {
                Cell& c = *live[j];
                const CellSpec& spec = c.spec;
                const bool palletMoving = c.open != travel[j];
                if (palletMoving) {
                    c.open = c.open < travel[j] ? Min(travel[j], c.open + c.openRate) : Max(travel[j], c.open - stepCloseRate * c.closeStroke);
                    // The pallet lifts off and settles smoothly: the hole area
                    // follows a raised cosine of the key travel, so the jet
                    // starts and stops without a step in the radiated flow.
                    if (c.open == lastTravel) c.lift = lastLift;
                    else {
                        c.lift = c.open >= 1.0 ? 1.0 : c.open <= 0.0 ? 0.0 : 0.5 - 0.5 * protocodus::dsp::math::Cos(kPi * c.open);
                        lastTravel = c.open;
                        lastLift = c.lift;
                    }
                    c.vent = MakeVent(spec.chamber, c.lift, invDtIn);
                }
                const double draw = draws[j * oversample + k];
                c.breathA += ec[j] * (draw - c.breathA);
                c.breathB += ec[j] * (c.breathA - c.breathB);
                // While the pallet pad is lifting or seating, the narrow
                // crescent rim orifice (peaking at c.lift = 0.5) adds starting
                // jet shear ("chiff") at both the pallet rim and the reed slot
                // before the reed's periodic oscillation locks the flow.
                const double palletPulse = palletMoving ? 4.0 * c.lift * (1.0 - c.lift) : 0.0;
                const double palletChiff = 1.0 + kPalletChiff * palletPulse;
                const double reedArea = (pushing ? spec.push : spec.pull).area;
                const double force = turbulence * (draw + palletChiff * eddyForce[j] * c.breathB) * reedArea * Abs(pressure);
                const double ventNoise = kPalletVentChiff * palletPulse * breath[j] * c.breathB;
                const double siblingRad = palletRad[groupOf[j]] - c.radiated;
                const double palletPressure = Clamp(kPalletCoupling * spec.chamber.endInertance * siblingRad,
                                                    -0.25 * kMaxPressure, 0.25 * kMaxPressure);
                double& share = taken[j * oversample + k];
                share = 0.0;
                const double out = StepCell(spec.push, spec.pull, spec.chamber, c.vent, c.state, pressure, dtIn,
                                            invDtIn, pushing ? force : 0.0, pushing ? 0.0 : force, share, bend2,
                                            breath[j] * palletChiff * c.breathB, palletPressure, ventNoise);
                c.radiated = out;
                const float o = static_cast<float>(out * spec.voiceGain);
                (spec.bass ? b : t[c.rank])[k] += o;
            }
        }
        int nextLiveCount = 0;
        for (int j = 0; j < active; ++j) {
            Cell& c = *live[j];
            const CellSpec& spec = c.spec;
            for (int k = 0; k < oversample; ++k) drawn += taken[j * oversample + k];
            // The push valve lifts with the push air, and slaps shut when the
            // bellows turn or, as the pallet shuts, the chamber fills; the pull
            // valve on the bellows side does the converse on pull strokes.
            const double drop = pressure * c.lift;
            if (!c.valveOpen) c.valveOpen = drop > kFlapHold;
            else if (drop < -kFlapHold || (c.lift < 1.0 && drop < kFlapHold)) {
                c.valveOpen = false;
                StartSlap(c.valveMass, ValveLanding(c, false, drop < -kFlapHold, (pressureWas - pressure) / dt), spec.bass);
            }
            if (!c.pullValveOpen) c.pullValveOpen = drop < -kFlapHold;
            else if (drop > kFlapHold || (c.lift < 1.0 && drop > -kFlapHold)) {
                c.pullValveOpen = false;
                StartSlap(c.pullValveMass, ValveLanding(c, true, drop > kFlapHold, (pressure - pressureWas) / dt), spec.bass);
            }
            // Assist counts a held key in full once its pallet is down, however
            // far channel pressure holds it: a half-open pallet passes 0.3-0.9
            // of the open air, not its share of the opening, and counting the
            // opening took the hand's air away, so half-pressed low notes died.
            c.settled = c.settled || (c.held && c.open == travel[j]);
            double share = 1.0;
            if (!c.held || !c.settled) {
                const double full = c.depth >= 1.0 ? 1.0 : 0.5 - 0.5 * protocodus::dsp::math::Cos(kPi * c.depth);
                share = Min(1.0, c.lift / full);
            }
            open += share * spec.airWeight;
            if (!c.held && c.open <= 0.0) {
                c.closedFor += dt;
                if (c.closedFor > kQuietSeconds) c.active = false;
            }
            // Removal takes effect on the next sample, just as the former
            // per-sample scan did. Compaction never changes the live order.
            if (c.active) {
                groupOf[nextLiveCount] = groupOf[j];
                live[nextLiveCount++] = &c;
            }
        }
        liveCount = nextLiveCount;
        sounding = active;
        heldCells = held;
        demand = open;
        airFlow = drawn / oversample;
        airFlowSmoothed += airSmoothing * (airFlow - airFlowSmoothed);

        mechanicsGain = protocodus::dsp::control::SettlingGlide(mechanicsGain, mechanicsGainTarget, smoothing);
        grilleCoeff = protocodus::dsp::control::SettlingGlide(grilleCoeff, grilleCoeffTarget, smoothing);
        double valveTreble = 0.0, valveBass = 0.0;
        int used = 0;
        for (int n = 0; n < slapsUsed; ++n) {
            Knock& k = slaps[static_cast<std::size_t>(n)];
            if (!k.active) continue;
            k.Step(dt);
            (k.bass ? valveBass : valveTreble) += k.force / kFlapDensity;
            if (k.active) used = n + 1;
        }
        slapsUsed = used;
        const double valves = mechanicsGain * (kValveVoicing / kForceToFlow);
        // Each rank's sound at its holes, the direct sound of the open ranks
        // and of the tone chamber's, and what reaches the pair by other ways.
        double ranks[NearField::kRanks];
        double direct = 0.0, chambered = 0.0;
        for (int r = 0; r < NearField::kRanks; ++r) {
            ranks[r] = rankSide[static_cast<std::size_t>(r)].Process(t[r], stages);
            (build.cassotto[static_cast<std::size_t>(r)] ? chambered : direct) += ranks[r];
        }
        const double bassReeds = bassSide.Process(b, stages);
        if (++nearFieldCount >= 32) {
            nearFieldCount = 0;
            const double sway = 0.05 * life.amount, lean = 0.08 * life.amount;
            nearField.Move(Travel(), sway * Clamp((life.side + life.effort) / 3.0, -1.0, 1.0),
                           lean * Clamp((life.depth + life.effort) / 3.0, -1.0, 1.0));
        }
        const NearField::Out near = nearField.Process(ranks, build.cassotto.data(), bassReeds * bassGain / Max(trebleGain, 1.0e-6), nearAmount,
                                                      micSin * 1.4142135623730951);
        double side0 = direct + valves * valveTreble;
        double side1 = near.left;
        double side2 = near.right;
        if (cassottoRunning) {
            side0 += cassottoBox[0].Process(chambered);
            side1 += cassottoBox[1].Process(near.leftInside);
            side2 += cassottoBox[2].Process(near.rightInside);
        }
        if (trebleBoxRunning) {
            side0 = trebleBox[0].Process(side0);
            side1 = trebleBox[1].Process(side1);
            side2 = trebleBox[2].Process(side2);
        }
        if (bodyVoicingRunning) {
            side0 = bodyVoicingDirect.Process(side0);
            const protocodus::dsp::math::Double2 voiced =
                bodyVoicingReflections.Process(protocodus::dsp::math::Double2::Of(side1, side2));
            side1 = voiced[0];
            side2 = voiced[1];
        }
        grille[0] += grilleCoeff * (side0 - grille[0]);
        grille[1] += grilleCoeff * (side1 - grille[1]);
        grille[2] += grilleCoeff * (side2 - grille[2]);
        gain = protocodus::dsp::control::SettlingGlide(gain, gainTarget, smoothing);
        bassGain = protocodus::dsp::control::SettlingGlide(bassGain, bassGainTarget, smoothing);
        trebleGain = protocodus::dsp::control::SettlingGlide(trebleGain, trebleGainTarget, smoothing);
        // Width glides like the other levels, so automating it never steps.
        treblePanL = protocodus::dsp::control::SettlingGlide(treblePanL, treblePanLTarget, glide, 1.0e-7f);
        treblePanR = protocodus::dsp::control::SettlingGlide(treblePanR, treblePanRTarget, glide, 1.0e-7f);
        bassPanL = protocodus::dsp::control::SettlingGlide(bassPanL, bassPanLTarget, glide, 1.0e-7f);
        bassPanR = protocodus::dsp::control::SettlingGlide(bassPanR, bassPanRTarget, glide, 1.0e-7f);
        foldsPanL = protocodus::dsp::control::SettlingGlide(foldsPanL, foldsPanLTarget, glide, 1.0e-7f);
        foldsPanR = protocodus::dsp::control::SettlingGlide(foldsPanR, foldsPanRTarget, glide, 1.0e-7f);
        double knockTreble[kKeyBedModes] {}, knockBass[kKeyBedModes] {};
        bool trebleLands = false, bassLands = false;
        used = 0;
        for (int n = 0; n < knocksUsed; ++n) {
            Knock& k = knocks[static_cast<std::size_t>(n)];
            if (!k.active) continue;
            const double change = k.Step(dt) * rate;
            double* drive = k.bass ? knockBass : knockTreble;
            for (int m = 0; m < kKeyBedModes; ++m) drive[m] += k.coupling[m] * change;
            (k.bass ? bassLands : trebleLands) = true;
            if (k.active) used = n + 1;
        }
        knocksUsed = used;
        // The folds sit between the halves and radiate straight to the air, not
        // through the body, as panels of their own size (kPleatToFlow).
        const double flips = folds.Step(pressure, dt);
        // The folds rub both as air leaves the bellows and as the hand's stroke
        // distends or compresses the fold walls (kFoldDistensionShare), with
        // higher hinge friction when pleats crowd near closed or pull taut near
        // full extension.
        const double extension = Extension();
        const double foldStrain = 1.0 + 0.35 * (2.0 * extension - 1.0) * (2.0 * extension - 1.0);
        const double foldFlow = (1.0 - kFoldDistensionShare) * (airFlow + leak) + kFoldDistensionShare * handFlow;
        const double rubbing = rustle.Step(foldStrain * foldFlow / section);
        const double foldsOut = (kFoldVoicing * flips + kRustleVoicing * (rubbing - rustleForce)) * rate
                                * (kPleatToFlow / kForceToFlow);
        rustleForce = rubbing;
        // The air valve and the bass mechanism sit in the bass box too: their
        // sound leaves through the bass end cover's holes with the bass reeds'.
        const double bass = bassBox.Process(bassReeds + hiss + valves * valveBass
                                            + mechanicsGain * keyBedBass.Process(knockBass, bassLands)) * bassGain;
        const double treble = grille[0] * trebleGain + mechanicsGain * keyBedTreble.Process(knockTreble, trebleLands);
        // The bellows' own air leaves through the folds, between the halves.
        const double bellowsAir = near.box * trebleGain;
        double l = gain * ((treble + grille[1] * trebleGain) * treblePanL + (mechanicsGain * foldsOut + bellowsAir) * foldsPanL + bass * bassPanL);
        double r = gain * ((treble + grille[2] * trebleGain) * treblePanR + (mechanicsGain * foldsOut + bellowsAir) * foldsPanR + bass * bassPanR);
        if (roomGain != 0.0 || roomGainTarget != 0.0) {
            roomGain = protocodus::dsp::control::SettlingGlide(roomGain, roomGainTarget, static_cast<double>(glide), 1.0e-6);
            double roomL, roomR;
            room.Process(l, r, roomL, roomR);
            l += roomGain * roomL;
            r += roomGain * roomR;
            // Room turned off: start the next room from silence, not from
            // the tail it held.
            if (roomGain == 0.0) room.Clear();
        }
        // Room is the surrounding field. Only the direct source paths take
        // the relative near-field microphone colour caused by Life movement.
        l += gain * (treblePanL * trebleMicMotion[0].Correction(treble, smoothing)
                   + bassPanL * bassMicMotion[0].Correction(bass, smoothing));
        r += gain * (treblePanR * trebleMicMotion[1].Correction(treble, smoothing)
                   + bassPanR * bassMicMotion[1].Correction(bass, smoothing));
        std::array<float, 2> frame { { static_cast<float>(l), static_cast<float>(r) } };
        output.Process(frame);
        left[i] = frame[0];
        right[i] = frame[1];
    }
    // The mechanics' bodies, the bass box and the microphones' integrals sit
    // silent through most of a phrase (no knock, no bass note, no movement),
    // their states decaying into subnormals, which the processor computes
    // tens of times slower. Each is cleared only once all its states are
    // below 1e-30 (-600 dB), so one still sounding is never touched.
    bassBox.FlushTiny();
    for (auto& box : cassottoBox) box.FlushTiny();
    for (auto& box : trebleBox) box.FlushTiny();
    bodyVoicingDirect.FlushTiny();
    bodyVoicingReflections.FlushTiny();
    for (auto& mic : trebleMicMotion) mic.FlushTiny();
    for (auto& mic : bassMicMotion) mic.FlushTiny();
    for (KeyBed* bed : { &keyBedTreble, &keyBedBass }) bed->FlushTiny();
    // The air meter's smoothing falls for ever once the reeds stop.
    if (Abs(airFlowSmoothed) < 1.0e-30) airFlowSmoothed = 0.0;
    if (sounding == 0) {
        for (auto& side : rankSide) side.FlushTiny();
        bassSide.FlushTiny();
        room.FlushTiny();
        nearField.FlushTiny();
        for (double& g : grille)
            if (Abs(g) < 1.0e-30) g = 0.0;
    }
    diag.hand = hand.position;
    diag.handVelocity = hand.velocity;
    diag.pressure = pressure;
    diag.airFlow = airFlowSmoothed * 1.0e3;
    diag.cells = sounding;
}

} // namespace respira
