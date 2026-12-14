#pragma once

// Free-reed cell of an accordion: one reed chamber with its push reed, its pull
// reed and the pallet hole that vents the chamber to the room.
//
// Air path (push): bellows -> push reed slot -> chamber -> pallet hole -> room.
// Air path (pull): room -> pallet hole -> chamber -> pull reed slot -> bellows.
// Each reed is blown closed (the pressure drop pushes its tongue into its slot)
// and has a leather valve on the far side of the plate, so it passes air in
// one direction only: the push reed speaks on push, the pull reed on pull.
//
// Self-oscillation: the air in the slot and in the pallet hole has inertia.
// As the tongue closes the gap the slot flow cannot stop at once, so the
// pressure drop across the narrowing gap (and the force it puts on the tongue)
// rises while the tongue moves into the slot: the force leads the
// displacement, which pumps energy into the tongue (a blown-closed valve on an
// inertive load; Fletcher 1979, Ricot, Causse & Misdariis 2005, Millot &
// Baumann 2007). The tongue itself moves almost sinusoidally; the sound is the
// pulsed volume flow through the gap, radiated from the pallet hole.
//
// The tongue is its first cantilever mode (tip coordinate). Geometry comes from
// typical accordion reed dimensions scaled with pitch; nothing here is a
// measurement of a particular instrument.

#include "DspMath.h"
#include "ProtocodusDSP/Filters/OrificeFlow.h"
#include "ProtocodusDSP/Math/FastMath.h"
#include "ProtocodusDSP/Math/Simd.h"

namespace respira {

constexpr double kPi = 3.14159265358979323846;
constexpr double kRho = 1.2;          // air density, kg/m^3
constexpr double kRhoC2 = 1.4118e5;   // rho * c^2, Pa (c = 343 m/s)
constexpr double kCd = 0.65;          // discharge coefficient of the reed gap
constexpr double kSteelDensity = 7850.0;
constexpr double kSteelE = 2.0e11;
constexpr double kMaxPressure = 2500.0;  // what the player's arm can put on the bellows, Pa
// Beside the tongue in its slot: a repairer gives 0.0015 in (0.038 mm) beside
// a properly voiced high A's tongue (Accordion Revival).
constexpr double kClearance = 0.03e-3;
// Laminar term of the gap pressure drop, so the flow law stays smooth near zero
// flow: it equals the Bernoulli term at about 1 m/s.
constexpr double kLaminar = 0.6;
constexpr double kMu = 1.8e-5;   // air's viscosity, Pa s
// How far a pallet's pad covers the board round its hole: an estimate, as no
// measurement was found. 1-6 mm moves a half-pressed A#2-A3 within a cent.
constexpr double kPadOverlap = 0.003;

struct ReedSpec {
    double length = 0.026, width = 0.0024;   // tongue, m
    double plate = 0.0012;                   // slot depth (plate thickness), m
    double exit = 0.0012;                    // tip depth where the tongue's upper face clears the bottom of the plate, m
    double arch = 0.0;                       // half-thickness slot-entry fillet depth at the top of the plate, m
    double rest = -0.0004;                   // tip rest position ("set"), m; < 0 is above the plate
    double clearArea = 0.0;                  // gap area while the tongue is inside the slot, m^2
    double area = 0.0, pistonArea = 0.0;     // effective pressure area and slot-sealing piston area, m^2
    double invMass = 0.0, omega2 = 0.0, damping = 0.0; // 1/m_eff, (2 pi f0)^2, omega0 / Q
    double stepOmega2 = 0.0;                 // omega2 as the tongue's integrator needs it at its step rate (StepStiffness)
    double drag = 0.0;                       // quadratic air drag on the tongue / m_eff, 1/m
    double slotInertance = 0.0;              // rho * depth / slot area, kg/m^4
    double slitLaminar = 0.0;                // plane Poiseuille clearance-slit resistance, Pa s/m
    double breath = 0.0;                     // the gap flow's turbulent fluctuation per unit noise and sqrt(m) of the tip's opening
    double eddyShare = 0.0;                  // the gap's eddies' mean size over the tip's opening
    double vortexShare = 0.0;                // turbulent jet-vortex modulation of the slot's unsteady flow inertia
    double edge = 0.0, cube = 0.0, cube3 = 0.0;   // 2L/3 + W, L^3, 3L^2: GapArea's constants, made once
};

struct ReedState {
    double x = 0.0, v = 0.0;   // tip displacement into the slot (m), velocity (m/s)
    double flow = 0.0;         // volume flow through the gap, m^3/s (>= 0, the valve blocks reverse flow)
};

// Physical reed for a target natural frequency. The tongue is a steel
// cantilever whose length and width follow typical accordion reed sizes; its
// thickness is whatever gives f0 with that length. Real tongues are profiled
// (thinner towards the tip), which leaves less mass at the tip than a uniform
// strip; short treble tongues are profiled hardest. profileMass is that share:
// 0.6 for long tongues, falling from 30 mm (E4) to 0.18 at 19 mm (A5) and
// above. 0.18 is a linear taper to the 0.05 mm tip a repairer gives the
// smallest piccolo tongues (Accordion Revival, "Accordion Repair 3") and a
// reed maker the highest notes (rec.music.makers.squeezebox, 2004). Where the
// fall ends, A5, puts A5-B6's attacks at 36-127 ms from -50 to -5 dB, where
// Llanos-Vazquez et al. (2014, Acta Acustica 100, Table I) measured 50-100;
// with 0.3 they took 111-311. The share above 30 mm stays a voicing estimate.
inline ReedSpec MakeReed(double f0, double q, double setScale = 1.0,
                         double clearanceScale = 1.0, double plateScale = 1.0, double profileScale = 1.0,
                         double imperfection = 1.0, double lengthScale = 1.0, double widthScale = 1.0) {
    // q is the bare tongue's quality factor in air.
    ReedSpec r;
    const double clearance = kClearance * clearanceScale;
    r.length = Min(0.075, Max(0.008, 0.026 * protocodus::dsp::math::Pow(440.0 / f0, 0.45) * lengthScale));
    r.width = Min(0.0052, Max(0.0014, 0.0024 * protocodus::dsp::math::Pow(440.0 / f0, 0.15) * widthScale));
    // The reed plate's thickness, the slot's depth: it varies between
    // instruments. 2.0-3.5 mm was chosen by ear over two thirds of it
    // (Docs/decisions.md). At 70 dBA it keeps A#2-A3 inside their slots,
    // which puts their 4th harmonic on the one published measurement
    // (Elejalde-Garcia et al. 2021; Tools/CompareHarmonics). The one plate
    // measured, under a 27 mm B4 tongue, is 3.1 mm (Babanis, NTUA diploma
    // thesis, 2014, Fig. 8.5; caliper), where this gives 2.4; scaled to it,
    // A#2-A3's 2nd harmonic fell 12 dB under that measurement and a
    // half-pressed key fell silent.
    const double basePlate = 0.0018 + 0.0225 * r.length;
    r.plate = basePlate * plateScale;
    // The set: the tip's rest height above the plate, growing with the
    // tongue's length, 0.3 mm at C4 as Okada measured on one reed (Adachi et
    // al., Forum Acusticum 2026). Set that low a reed speaks at once at
    // pianissimo, and a sudden forte accent can blow a still tongue into its
    // slot, where it chokes, as repairers report of reeds set low
    // (accordionists.info, "reed doesn't sound at low volume";
    // rec.music.makers.squeezebox): here a jab of about 1 kPa onto a held
    // C3-G#4, while a tongue already swinging carries on to the arm's full
    // pressure. The owner chose that voicing (Docs/decisions.md, 2026-11-07)
    // over sets high enough that 2.5 kPa could not reach the slot, 0.8-0.9 mm
    // from C2 to G#4, whose soft attacks were 1.5-2.4 times slower than
    // Llanos-Vazquez et al. (2014) measured.
    r.rest = -0.704 * (0.0001 + 0.010 * r.length) * setScale;
    r.clearArea = (2.0 * r.length + r.width) * clearance;
    // First cantilever mode: f = 0.1615 (t / L^2) sqrt(E / rho).
    const double thickness = f0 * r.length * r.length / (0.1615 * Sqrt(kSteelE / kSteelDensity));
    const double profileMass = 0.18 + 0.42 * Min(1.0, Max(0.0, (r.length - 0.019) / 0.011));
    const double tongueMass = profileMass * 0.25 * kSteelDensity * r.length * r.width * thickness;
    r.area = 0.39 * r.length * r.width;
    r.pistonArea = Clamp(profileMass * profileScale, 0.14, 0.72) * r.area;
    const double w0 = 2.0 * kPi * f0;
    // Low reeds carry brass tip weights, which keep the tongue stiff enough not
    // to be blown statically through its slot: at most an eighth of the slot
    // depth of static deflection at 1 kPa. Weighting them further, so that
    // the arm's full pressure could not reach the slot, made the low reeds
    // rise more slowly (Docs/decisions.md). At C4 this gives 0.32 mm/kPa of
    // tip compliance, where Okada measured 0.24 (Adachi et al., Forum
    // Acusticum 2026). The weight adds mass, not air loss, so the damping
    // stays that of the bare tongue (and Q rises).
    const double stiffness = Max(tongueMass * w0 * w0, r.area * 1000.0 / (0.125 * basePlate));
    // A voiced tongue's finite distal thickness (profileMass * thickness) means
    // its upper face clears the bottom of the plate at r.exit = r.plate +
    // tipThickness, and its half-thickness camber sweeps upper-slot closure
    // across [-r.arch, +r.arch] (GapArea), keeping dA/dx < 0 into the slot mouth.
    const double baseTip = profileMass * thickness;
    const double tipThickness = baseTip * profileScale;
    r.exit = r.plate + tipThickness;
    r.arch = 0.5 * tipThickness;
    const double mass = stiffness / (w0 * w0);
    r.invMass = 1.0 / mass;
    r.omega2 = w0 * w0;
    r.stepOmega2 = r.omega2;
    r.damping = tongueMass * w0 / q / mass;
    // Face-on drag of an oscillating plate, F = rho/2 * Cd * A * v|v|. At these
    // small excursion-to-width ratios Cd is several times the steady value of 2:
    // a flat plate's measured Cd = 10 KC^-1/3, KC = 2 pi (tip swing) / width
    // (Keulegan and Carpenter 1958, as Graham 1980 fitted it), is 5-10 over the
    // swings of ordinary playing, 0.4-4 mm on tongues 2.2-2.6 mm wide. 8 keeps
    // tip excursions near a tenth of the length.
    r.drag = 0.5 * kRho * 8.0 * r.area / mass;
    r.slotInertance = kRho * (basePlate + baseTip) / (r.length * r.width);
    // Plane Poiseuille laminar resistance 12 mu h / c^2 through the clearance
    // slit while the distal fifth of the tongue's perimeter engages the slot wall.
    r.slitLaminar = 0.2 * 12.0 * kMu * tipThickness / (clearance * clearance);
    // Turbulent vortex shedding in the reed slot modulates the unsteady jet
    // inertia during oscillation, scaled by Life (imperfection = 0 at Life 0,
    // 1 at default Life 0.5, 2 at Life 1).
    r.vortexShare = imperfection * 0.35;
    // The jet through the gap is turbulent (a Reynolds number near 10^3 at
    // 26 m/s through a 0.5 mm gap), so its volume flow fluctuates. Its eddies
    // are the size of the gap where they form, h, so along the edge the jet
    // leaves by there are 1/h of them per metre, each passing U h^2 with a
    // turbulence intensity estimated at ~10 % and, by ear, half that
    // (Docs/decisions.md). The gap is the tongue's bend, h = tip (s/L)^2,
    // along both sides and the tip across its width, so the flow fluctuates by
    // 0.05 sqrt(integral h^3) / integral h = 0.05 sqrt(tip (W + 2L/7)) /
    // (W + 2L/3) of itself: most of it from the widest part of the gap, near
    // the tip, whose eddies average (W + 2L/9) / (W + 2L/7) of the tip's
    // opening (the engine shapes the noise to them). A single 0.3 mm eddy size
    // left the low and middle reeds' breath 10-25 dB under a bandoneon's below
    // 2 kHz, against their harmonics. The noise it is scaled by is uniform,
    // with an RMS of 1 / sqrt(3).
    r.breath = Sqrt(3.0) * 0.05 * Sqrt(r.width + 2.0 * r.length / 7.0) / (r.width + 2.0 * r.length / 3.0);
    r.eddyShare = (r.width + 2.0 * r.length / 9.0) / (r.width + 2.0 * r.length / 7.0);
    r.edge = 2.0 * r.length / 3.0 + r.width;
    r.cube = r.length * r.length * r.length;
    r.cube3 = 3.0 * r.length * r.length;
    return r;
}

// The same tongue retuned by `scale` at its root, its set kept. Rebuilding
// the reed at the new pitch instead changed its tip share, which left A4 1 cent
// short of a 100-cent master tune.
inline void Retune(ReedSpec& r, double scale) {
    r.omega2 *= scale * scale;
    r.stepOmega2 = r.omega2;
}

// Rate the tuning table is made at (Tools/ReedProbe.h): the engine's internal
// rate at 48 kHz.
constexpr double kTuningRate = 96000.0;

// omega2 as StepReed must use it when stepping at stepRate. StepReed updates
// the speed, then the position with the new speed, so a tongue of stiffness
// w^2 swings at W = 2 rate asin(w / (2 rate)), sharp of w by (w / rate)^2 / 24:
// 5.4 cents at C8 on 96 kHz steps, which the tuning table, made at that
// rate, takes out. At another rate the same table would leave the difference:
// by this formula C8 1.0 cent sharp in a 44.1 kHz session, 4.1 flat in a
// 96 kHz session or at Oversampling 2x and 5.1 flat at 4x, and a quarter as
// much an octave lower, so octave ranks would beat against each other. This
// returns the stiffness that swings at the tuned W at stepRate.
inline double StepStiffness(double omega2, double stepRate) {
    if (stepRate == kTuningRate) return omega2;   // the table's own rate, to the bit
    const double tuned = kTuningRate * protocodus::dsp::math::Asin(0.5 * Sqrt(omega2) / kTuningRate);
    const double w = 2.0 * stepRate * protocodus::dsp::math::Sin(tuned / stepRate);
    return w * w;
}

// Gap area for tip displacement x. The tongue bends as (s/L)^2 along its length,
// so its sides open as a wedge. Inside the slot only the clearance passes air;
// past the slot the part of the tongue below the plate opens again.
inline double GapArea(const ReedSpec& r, double x) {
    double open = 0.0;
    if (x < r.arch) {
        if (x <= -r.arch) {
            open = r.edge * -x;
        } else {
            const double d = r.arch - x;
            open = r.edge * (d * d) / (4.0 * r.arch);
        }
    } else if (x > r.exit) {
        const double L = r.length, s = L * Sqrt(r.exit / x);
        open = r.width * (x - r.exit) + 2.0 * (x * (r.cube - s * s * s) / r.cube3 - r.exit * (L - s));
    }
    return Sqrt(open * open + r.clearArea * r.clearArea);
}

// One step of a reed with pressure drop dp (upstream minus downstream).
// The gap flow obeys unsteady Bernoulli, M dU/dt = dp - (rho/2)(U/(Cd A))^2 - lam U/A,
// solved implicitly (the gap can be tiny, which makes it stiff). The tongue
// feels the part of dp that falls across the gap itself. Returns the volume
// leaving the upstream side per second (gap flow plus the volume the tongue
// pushes through the slot). tune2 scales the tongue's stiffness, so its pitch
// moves by sqrt(tune2): the pitch wheel, which no real reed has. flowNoise is
// the jet's turbulent fluctuation as a share of its flow (breath).
inline double StepReed(const ReedSpec& r, ReedState& s, double dp, double dt, double invDt, double force,
                       double tune2 = 1.0, double flowNoise = 0.0) {
    const double area = GapArea(r, s.x);
    const double inertia = r.slotInertance * invDt;
    const double c = dp + inertia * s.flow;
    double flow = 0.0, drop = 0.0;
    if (c > 0.0) {   // else the valve holds the gap shut: the silent reed of the pair
        const double engaged = Clamp(s.x / r.plate, 0.0, 1.0);
        const double a = protocodus::dsp::filters::OrificeFlow::Resistance(area, kRho, kCd);
        const double b = (kLaminar + r.slitLaminar * engaged * (r.clearArea / area)) / area + inertia;
        flow = protocodus::dsp::filters::OrificeFlow::Magnitude(c, a, b);
        const double pulsedFlow = flow * (1.0 + r.vortexShare * flowNoise);
        drop = dp - inertia * (pulsedFlow - s.flow);
    }
    s.flow = flow;
    s.v += dt * ((r.area * drop + force) * r.invMass - r.stepOmega2 * tune2 * (s.x - r.rest)
                 - (r.damping + r.drag * Abs(s.v)) * s.v);
    s.x += dt * s.v;
    // The tongue only acts as a piston between the two sides while its profiled
    // distal tip share (profileMass * area) seals the slot; above or below the
    // plate, and along the thicker root section above the slot mouth, the air it
    // pushes escapes around it. Using the full pressure area generated an
    // oversized 2*f0 doublet in antiphase (184 deg) with the jet's 2nd harmonic,
    // cancelling H2 by 4-12 dB (Tools/CompareHarmonics: H2 -11.5 -> -7.5 dB,
    // mean H2-H4 -8.5 -> -5.3 dB against -5.7 dB measured).
    return flow * (1.0 + flowNoise) + r.pistonArea * s.v * (r.clearArea / area);
}

// The reed chamber as a duct in as many sections as fit it at kSectionLength
// or more each (four to a wavelength at 16 kHz), and at least 1.46 steps of
// sound's travel, which is 5.2 mm at 96 kHz steps and 5.7 mm at the 88.2 kHz
// of a 44.1 kHz session. Half that length moves the harmonics by under
// 1 dB below 8 kHz and 2.5 dB above (Tools/CompareHarmonics, the demos). The
// bass side once took 10 mm while its bass box took off what they change;
// since the box passes its depth modes (RespiraEngine.cpp), 10 mm moves the
// demos' 8-16 kHz octave by 0.7-6.3 dB against 5 mm, to save under 2 % of
// their work.
constexpr double kSectionLength = 0.005;
constexpr int kMaxSections = 16;   // the longest chamber, 75 mm, in 5 mm sections

struct ChamberSpec {
    double ventArea = 0.0;           // this chamber's share of the open pallet hole, m^2
    double palletInertance = 0.0;    // air mass of the open pallet hole, kg/m^4
    double endInertance = 0.0;       // the part of it that is the outer end's air mass, kg/m^4
    double padFilm = 0.0;            // the air film under the pad's rim, Pa s/m^3 at an opening of 1
    double channelInertance = 0.0;   // air mass from the last section's middle to the hole, kg/m^4
    int sections = 1;
    double sectionStiffness = 0.0;   // rho c^2 / a section's volume, Pa per m^3
    double sectionInertance = 0.0;   // air mass between two sections' middles, kg/m^4
    double wallLoss = 0.0;           // Kirchhoff viscothermal + leather-valve relaxation time, s
    double weight[kMaxSections] = {};   // each section's share of the gap's flow (and of its pressure on the tongue)
};

// The reed chamber is a channel alongside the tongue, closed at the tongue's
// tip and open at its root end to the pallet hole. Its depth grows with the
// reed; a chamber whose resonance would fall near the reed is made smaller,
// as reed makers do with wax in the top octaves, because a blown-closed reed
// only speaks on an inertive (below-resonance) load.
//
// The channel is as long as the reed, so k L is near 1 at that resonance: as
// a single lumped resonator it held only up to there, and fell 12 dB an octave
// above it, leaving A#2-A3's 15th-20th harmonics 7 dB under the one published
// measurement (Elejalde-Garcia et al. 2021). As a duct it passes its standing
// waves, which puts them on it (Tools/CompareHarmonics). The gap's air enters
// where the gap opens: along both sides as the tongue's (s/L)^2 bend from the
// root, and across the tip (GapArea), and the tongue feels the pressure there
// with the same weights. Tips at the closed end match the measurement; at the
// pallet hole the 15th-20th fell 16 dB under it, and with the two tongues
// riveted at opposite ends some keys stayed silent on a sudden hard push
// (Docs/decisions.md). Viscothermal wall losses (Kirchhoff boundary layer
// sqrt(nu_eff) = 1.474 sqrt(mu / rho) across the chamber perimeter, doubled by
// the opposing reed's leather check valve and waxed wood walls) take 2.5-4 dB
// off the chamber's standing-wave peaks.
//
// Bass-side reeds sit behind the larger pallets and longer air passages of the
// bass mechanism (bassBox): 1.7x the hole area and twice the air path. Without
// that the long bass tongues, choked by a small hole, fall 50+ cents flat
// between soft and loud playing.
//
// stepRate is the lowest rate the cell will be stepped at: sound must not
// cross a section in less than a step, or the duct goes unstable.
inline ChamberSpec MakeChamber(const ReedSpec& r, double f0, bool bassBox, double stepRate,
                               double chamberScale = 1.0, double ventScale = 1.0, double depthScale = 1.0,
                               double holeScale = 1.0) {
    // depthScale and holeScale are the build's (ReedBank.h, Build): its reed
    // blocks' chamber depth and its pallet holes' area over these.
    ChamberSpec c;
    const double width = r.width + 0.004, L = r.length;
    double depth = (0.003 + 0.2 * L) * depthScale;
    const double path = bassBox ? 2.0 : 1.0;
    c.ventArea = 6.0e-5 * Sqrt(L / 0.026) * (bassBox ? 1.7 : 1.0) * holeScale;
    c.palletInertance = path * kRho * (0.006 + 1.7 * Sqrt(c.ventArea / kPi)) / c.ventArea;
    c.endInertance = kRho * 0.85 * Sqrt(c.ventArea / kPi) / c.ventArea;
    const double rim = 2.0 * Sqrt(kPi * c.ventArea);
    c.padFilm = 12.0 * kMu * kPadOverlap * rim * rim / (c.ventArea * c.ventArea * c.ventArea);
    const auto inertance = [&] { return c.palletInertance + path * kRho * 0.6 * L / (width * depth); };
    const double minResonance = 1.4 * f0, w = 2.0 * kPi * minResonance;
    // f_H = 1 / (2 pi sqrt(M V / (rho c^2))), lumped: shrink the depth until
    // f_H >= minResonance. The duct's first resonance sits 10-15 % above it.
    for (int i = 0; i < 40 && kRhoC2 / (inertance() * L * width * depth) < w * w; ++i) depth *= 0.9;
    const double area = width * depth;
    const int n = static_cast<int>(Clamp(protocodus::dsp::math::Floor(L / Max(kSectionLength, 500.0 / stepRate)), 1.0, static_cast<double>(kMaxSections)));
    const double dx = L / n;
    c.sections = n;
    c.sectionStiffness = kRhoC2 / (area * dx);
    c.sectionInertance = kRho * dx / area;
    const double w1 = kPi * 343.0 / (2.0 * L);
    const double tauKirchhoff = ((width + depth) / area) * (1.474 * Sqrt(kMu / kRho)) / Sqrt(2.0 * w1 * w1 * w1);
    c.wallLoss = Min(2.0 * chamberScale * tauKirchhoff, Max(0.0, 0.25 * (dx * dx * stepRate / (343.0 * 343.0) - 1.0 / stepRate)));
    // Half a section to the hole; the bass air path's second length as before.
    c.channelInertance = kRho * 0.5 * dx / area + (path - 1.0) * kRho * 0.6 * L / area;
    double sum = 0.0;
    for (int i = 0; i < n; ++i) {   // section 0 at the closed end, under the tip
        const double near = 1.0 - (i + 1) * dx / L, far = 1.0 - i * dx / L;   // distance from the root over L
        c.weight[i] = 2.0 * L / 3.0 * (far * far * far - near * near * near) + (i == 0 ? r.width * ventScale : 0.0);
        sum += c.weight[i];
    }
    for (int i = 0; i < n; ++i) c.weight[i] /= sum;
    return c;
}

struct CellState {
    ReedState push, pull;
    double vent = 0.0;       // flow out of the pallet hole, m^3/s
    double endFlow = 0.0;    // the part of it that moves the outer end's air mass, m^3/s
    double p[kMaxSections] = {};       // each section's pressure, Pa (relative to the room)
    double u[kMaxSections + 1] = {};   // flow into each section from the closed end's side; u[sections] is the vent
};

// The pallet hole's flow law at opening `open` (0 closed .. 1 open) and time
// step 1 / invDt. It changes only while the pallet moves, so the engine keeps
// it from step to step.
//
// The hole's outer end radiates into the room: its end correction's air mass
// (0.85 a, flanged) works in parallel with the radiation resistance rho c / A,
// Beranek's circuit for a piston in a baffle (Acoustics, 1954): a resistance
// rising as f^2 under the mass well below ka = 1, and rho c / A above. Without
// it the chambers' standing waves rang at Q 70-370 (A3, E4 and A5 under a
// swept flow); with it at 26-48, and with the duct's wall loss at 20-26.
//
// A pad lifted h opens a ring round the hole's rim (as a circle, like its end
// corrections), rim h = open A, and the air leaves through the film between
// the pad and the board: plane Poiseuille flow, 12 mu kPadOverlap / (rim h^3).
// It takes over from the orifice below about a tenth of the opening, so the
// flow comes to rest smoothly as the pad lands. Without it the hole's air
// mass, over the closing opening, kept the flow going until the pallet shut
// and cut it in one step: a click at every key release.
struct Vent {
    protocodus::dsp::filters::OrificeFlow orifice;
    double inertia = 0.0;
    double end = 0.0, endStep = 0.0;   // the outer end's load per step, and dt over its air mass
};

inline Vent MakeVent(const ChamberSpec& c, double open, double invDt) {
    Vent v;
    if (open <= 0.0) return v;
    const double area = c.ventArea * open;
    v.inertia = (c.channelInertance + (c.palletInertance - c.endInertance) / open) * invDt;
    v.endStep = open / (c.endInertance * invDt);
    v.end = 1.0 / (v.endStep + area / (kRhoC2 / 343.0));
    const double a = protocodus::dsp::filters::OrificeFlow::Resistance(area, kRho, kCd);
    const double b = kLaminar / area + c.padFilm / (open * open * open) + v.inertia + v.end;
    v.orifice = protocodus::dsp::filters::OrificeFlow(a, b);
    return v;
}

// Flow through the pallet hole (positive out to the room), implicit like the gap.
inline double StepVent(const Vent& v, double pressure, double flow, double& endFlow) {
    if (!v.orifice.IsOpen()) return endFlow = 0.0;
    const double drive = pressure + v.inertia * flow + v.end * endFlow;
    const double flowOut = v.orifice.Signed(drive);
    endFlow += v.endStep * v.end * (flowOut - endFlow);
    return flowOut;
}

// One step of a whole cell at bellows pressure pb through the pallet hole
// `vent`, with optional back-pressure `palletPressure` from sibling ranks
// sharing the same pallet hole and optional orifice-jet fluctuation `ventNoise`
// while the pallet rim is unseating or seating. Returns the volume flow out of
// the pallet hole's time derivative (the radiated monopole source strength) and
// adds the flow drawn from the bellows to `fromBellows`.
inline double StepCell(const ReedSpec& push, const ReedSpec& pull, const ChamberSpec& chamber, const Vent& hole,
                       CellState& s, double pb, double dt, double invDt, double pushForce, double pullForce,
                       double& fromBellows, double tune2 = 1.0, double flowNoise = 0.0, double palletPressure = 0.0,
                       double ventNoise = 0.0) {
    const int n = chamber.sections;
    double reedPressure = 0.0;
    for (int i = 0; i < n; ++i) reedPressure += chamber.weight[i] * s.p[i];
    const double intoChamber = StepReed(push, s.push, pb - reedPressure, dt, invDt, pushForce, tune2, flowNoise);
    const double outOfChamber = StepReed(pull, s.pull, reedPressure - pb, dt, invDt, pullForce, tune2, flowNoise);
    const double vent = StepVent(hole, s.p[n - 1] - palletPressure, s.vent, s.endFlow) * (1.0 + ventNoise);
    const double radiated = (vent - s.vent) * invDt;
    s.vent = vent;
    // Flows from the old pressures, then pressures from the new flows plus the
    // wall boundary layer's rate-of-compression stress.
    const double g = dt / chamber.sectionInertance, k = dt * chamber.sectionStiffness;
    const double q = k * (intoChamber - outOfChamber), gd = g * chamber.wallLoss * invDt;
    int i = 1;
    // Adjacent duct sections use the same old pressures, two to a vector. For
    // the wall loss below, carry the preceding pressure increment into the
    // first lane. Each multiply-add is MulAdd with the scalar line's operands,
    // so a compiler that fuses (arm64) fuses both forms alike.
    using protocodus::dsp::math::Double2;
    using protocodus::dsp::math::MulAdd;
    const Double2 g2 = Double2::Splat(g), q2 = Double2::Splat(q), k2 = Double2::Splat(k), gd2 = Double2::Splat(gd);
    for (; i + 1 < n; i += 2)
        MulAdd(Double2::Load(s.u + i), g2, Double2::Load(s.p + i - 1) - Double2::Load(s.p + i)).Store(s.u + i);
    for (; i < n; ++i) s.u[i] += g * (s.p[i - 1] - s.p[i]);
    s.u[n] = vent;
    double prevDp = q * chamber.weight[0] + k * (s.u[0] - s.u[1]);
    s.p[0] += prevDp;
    i = 1;
    for (; i + 1 < n; i += 2) {
        const Double2 flow = Double2::Load(s.u + i);
        const Double2 dp = MulAdd(k2 * (flow - Double2::Load(s.u + i + 1)), q2, Double2::Load(chamber.weight + i));
        (Double2::Load(s.p + i) + dp).Store(s.p + i);
        MulAdd(flow, gd2, Double2::Of(prevDp, dp[0]) - dp).Store(s.u + i);
        prevDp = dp[1];
    }
    for (; i < n; ++i) {
        const double dp = q * chamber.weight[i] + k * (s.u[i] - s.u[i + 1]);
        s.p[i] += dp;
        s.u[i] += gd * (prevDp - dp);
        prevDp = dp;
    }
    fromBellows += intoChamber - outOfChamber;
    return radiated;
}

} // namespace respira
