#pragma once

// Respira: a physically modelled accordion whose bellows is the player's hand.
//
// Every sounding note of every register rank is a reed cell (ReedModel.h): a
// push reed and a pull reed in one chamber, vented through the key's pallet.
// The cells draw their air from one bellows. The bellows is moved by the hand,
// read from the mod wheel: opening draws (pull reeds speak), closing presses
// (push reeds speak), and only the hand's speed moves air, so the wheel has to
// keep moving back and forth. Nothing here is an oscillator.
//
// MIDI (Midi)
//   channel 1  treble keyboard. With Keyboard = split, C1..B1 are bass buttons
//              and C2..B2 chord buttons (one pitch class each, so any chord can
//              be played), C3 and up the treble.
//   channel 2  bass buttons (pitch class, folded into the bass octaves)
//   channel 3  chord buttons (pitch class, folded into the chord octave)
//   CC1 + CC33 hand position, 14-bit: 0 bellows closed .. 16383 fully open
//              (CC1 alone is read as 7-bit until a CC33 arrives)
//   CC64       air button, held with Air: vents the bellows so the hand can
//              move without sound
//   CC120/123  all notes off
//   channel pressure  holds that channel's keys part way down: full pressure
//              leaves each pallet lifted 1 mm, so a strong bellows bends
//              the reeds flat and quieter, as a half-pressed key does
//   pitch bend +-2 semitones, retuning every sounding tongue
//   C0 / C#0   (MIDI 12 / 13, channel 1) with Auto on: keyswitches that latch
//              the bellows to pull or push; with Auto off they are keys
// Other channels play as channel 1. Velocity sets how fast the pallet lifts.
// With Auto on, the hand plays the bellows by itself while keys are held, at
// full playing speed with the wheel at 0 and slowing down as the wheel rises.
// Its bellows are endless and never turn by themselves; the keyswitches turn
// them.
// The register switches act on held keys too, as the slides they move do.
// The keys, buttons, pallets and switches knock on their stops, and the
// bellows' folds flip as the bellows turn and rustle as they move
// (Mechanics.h).
//
// JUCE-free, C++17, no allocation, locks or exceptions after construction.

#include "Decimator.h"
#include "Mechanics.h"
#include "MicrophoneMotion.h"
#include "NearField.h"
#include "Life.h"
#include "Touch.h"
#include "OutputStage.h"
#include "Room.h"
#include "ReedBank.h"
#include "RespiraControls.h"
#include "ProtocodusDSP/Control/Drift.h"
#include "ProtocodusDSP/Filters/Biquad.h"
#include "ProtocodusDSP/Filters/OnePole.h"
#include "ProtocodusDSP/Math/Random.h"
#include "ProtocodusDSP/Math/Simd.h"

#include <array>
#include <cstdint>

namespace respira {

struct Register {
    const char* name;
    std::array<bool, 5> ranks;   // kRankL .. kRankH
};

// The treble register switches, in Register control order.
inline constexpr std::array<Register, 8> kRegisters { {
    { "Clarinet", { false, true, false, false, false } },
    { "Bassoon", { true, false, false, false, false } },
    { "Violin", { false, true, false, true, false } },
    { "Musette", { false, true, true, true, false } },
    { "Bandoneon", { true, true, false, false, false } },
    { "Organ", { true, false, false, false, true } },
    { "Oboe", { false, true, false, false, true } },
    { "Master", { true, true, true, true, true } },
} };

struct Diagnostics {
    double hand = 0.0;           // 0..1
    double handVelocity = 0.0;   // wheel ranges per second
    double pressure = 0.0;       // bellows pressure, Pa (> 0 push, < 0 pull)
    double airFlow = 0.0;        // air through the reeds, L/s (smoothed)
    int cells = 0;               // sounding reed chambers
};

class Engine {
public:
    // The reeds step baseOversample times per host sample, and Oversampling
    // multiplies that by 1, 2 or 4, or halves it (Eco).
    static constexpr int kMaxOversample = 16;
    static constexpr int kMaxCells = 72;

    Engine();
    void Prepare(double sampleRate);
    void Reset();                         // silence, bellows at rest, hand unplaced
    void SetControls(const Controls& controls);
    const Controls& GetControls() const { return controls; }
    static constexpr double kBendSemitones = 2.0;

    void SetMasterTune(double cents);     // applies to the next notes
    void SetPitchBend(double amount);     // -1 .. 1, kBendSemitones each way, sounding reeds too
    void SetHand(double position);        // 0 closed .. 1 open
    void SetChannelPressure(int channel, double amount);   // 0 keys fully down .. 1 half pressed
    void Midi(const std::uint8_t* bytes, int size);
    void AllNotesOff();
    void Render(float* left, float* right, int frames);
    // Other levels over the near field's own, for tests and listening sets.
    void SetNearField(double paths, double box) { nearField.pathScale = paths; nearField.boxScale = box; }
    bool Sounding() const { return sounding > 0; }
    // The output stage's look-ahead, samples at the host rate: a front end
    // reports it to its host as latency.
    int LatencySamples() const { return output.DelaySamples(); }
    const Diagnostics& Diag() const { return diag; }

private:
    struct NoteTuning {
        double master = 0.0, musette = 0.0;
    };
    struct Cell {
        bool active = false, held = false;
        int source = 0;          // channel * 128 + played key, for the note-off
        int reed = 0;            // rank * 128 + table key: one chamber per reed
        int rank = 0;
        NoteTuning tuning;
        std::uint64_t order = 0;
        double open = 0.0, openRate = 0.0, closedFor = 0.0;   // key travel, 0 closed .. 1 down
        double closeStroke = 1.0;   // this closing's speed against the spring's (Stroke)
        double depth = 1.0;      // travel the held key rests at (channel pressure)
        bool settled = false;    // the pallet has reached the held key's travel
        double lift = 0.0;       // pallet opening for `open`
        CellSpec spec;
        Vent vent;               // the pallet hole's flow law at `lift`
        CellState state;
        double radiated = 0.0;   // volume acceleration out of the pallet hole, m^3/s^2
        bool valveOpen = false;  // the push reed's valve is lifted (Mechanics.h, kFlapDensity)
        bool pullValveOpen = false;
        double valveMass = 0.0, pullValveMass = 0.0;
        double breathA = 0.0, breathB = 0.0;   // the gap turbulence, shaped to its eddies
    };

    // A shallow compartment the pallets open into, radiating through a
    // perforated cover: a Helmholtz resonator per unit of cover area, so a
    // second-order low-pass, and beside it the leak of its depth modes, a
    // one-pole low-pass and a second-order high-pass (Engine::Compartment::Set).
    // Each is bilinear and prewarped, in transposed direct form II.
    struct Compartment {
        protocodus::dsp::filters::Biquad box, modes;
        protocodus::dsp::filters::OnePoleSection leak;
        double leakGain = 1.0;
        // depth m, open fraction of the cover, effective hole length m
        // (thickness plus end corrections), cloth behind it in rayl, the
        // fraction of the sound's energy the box absorbs on a round trip, and
        // where in Hz the depth modes take over from the lumped resonator.
        // leakScale sets the depth-mode leak's sign and level against the box.
        void Set(double depth, double open, double neck, double rayl, double absorbed, double modesHz, double sampleRate,
                 double leakScale = 1.0);
        void Clear() { box.Clear(); leak.Reset(); modes.Clear(); }
        void FlushTiny();
        double Process(double x) { return box.Process(x) + leakGain * modes.Process(leak.Process(x)); }
    };

    // Passive treble cabinet/grille acoustic coloration for each national build
    // (Voicing in ReedBank.h), placed ahead of Grille in direct + reflections.
    struct BodyVoicing {
        protocodus::dsp::filters::Biquad low, mid, high;
        static protocodus::dsp::filters::Biquad MakeLowShelf(double hz, double gainDb, double rate);
        static protocodus::dsp::filters::Biquad MakePeak(double hz, double q, double gainDb, double rate);
        void Set(const Voicing& v, double sampleRate);
        void Clear() { low.Clear(); mid.Clear(); high.Clear(); }
        void FlushTiny();
        double Process(double x) { return high.Process(mid.Process(low.Process(x))); }
    };
    // L/R grille reflection coloration stepped in parallel via 3 BiquadPairs.
    struct BodyVoicingPair {
        protocodus::dsp::filters::BiquadPair low, mid, high;
        void Set(const Voicing& v, double sampleRate);
        void Clear() { low.Clear(); mid.Clear(); high.Clear(); }
        void FlushTiny();
        protocodus::dsp::math::Double2 Process(protocodus::dsp::math::Double2 x) {
            return high.Process(mid.Process(low.Process(x)));
        }
    };

    // The hand on the bellows, from a stepwise controller stream. The wheel's
    // path is rebuilt first: between steps it keeps the speed of the last one
    // (a slow wheel sends a step only every so often), slowing as a step fails
    // to arrive, and closes on the latest position, so even a 7-bit wheel gives
    // a continuous air flow. The arm then follows that path with Momentum: a
    // critically damped mass with that time constant, so the bellows reverse
    // and stop smoothly, a little behind the wheel, and never overshoot it.
    struct Hand {
        // The first position received is where the hand starts, taken at the
        // next tick so that a 14-bit CC1 + CC33 pair places it as one value.
        bool received = false, placed = false;
        double target = 0.0, lastTarget = 0.0;
        double wheel = 0.0, speed = 0.0, lastStep = 0.0, sinceStep = 1.0;
        double position = 0.0, velocity = 0.0;   // the arm, which moves the bellows
        // The arm follows the wheel, or with `drive` the player's own path.
        void Tick(double dt, double momentum, const double* drive = nullptr, double driveVelocity = 0.0);
    };

    // Auto supplies air while keys are held, from an endless bellows: the
    // hand goes the way the keyswitches last latched (pull until one is
    // played) and turns only when they change it, also in a rest, so the
    // next note speaks the new way at once. On a bisonoric build the treble
    // notes latch it too, each the way its button gives it (NoteOn). The wheel sets pressure and Life
    // varies the player's effort; all sound still comes from the physical
    // hand, bellows, pallets and reeds.
    struct Player {
        bool running = false, ready = false;
        bool pull = true;             // the way the keyswitches, or a bisonoric box's notes, latched the bellows
        double drive = 0.0, velocity = 0.0;   // the hand's path, in wheel ranges, which the arm follows
        bool pulled = false;          // the way the hand moved last sample
        bool swinging = false;        // turning: the hand goes as fast as it can
        double hold = 0.0;            // the air the player expects the reeds to take, m^3/s
        // The person's unevenness (kHandWander, kHandStroke): their own
        // random draws, so the reeds' noise is the same whoever moves the bellows.
        std::uint32_t luck = 1u;
        protocodus::dsp::control::UnitDrift2 wander {};   // the arm's wander, two one-poles
        double wanderValue = 0.0;
        double level = 0.0;                    // this stroke's level, against the pressure wanted
    };

    void StepPlayer(double dt);
    void NewStroke();
    double PlayerEffort() const;
    double Extension() const;
    void UpdateMicrophones();

    enum Group : std::uint8_t { kTreble, kBassButtons, kChordButtons };
    static Group GroupOf(int channel, int key, bool split);
    // A key or button of one channel (channel * 128 + key): its travel, 0 up
    // .. 1 down, which its pallets follow, and where it is headed.
    struct Key {
        double travel = 0.0, target = 0.0, rate = 0.0;   // rate: travel per sample going down
        double up = 1.0;   // this release's return speed against the spring's (Stroke)
        std::uint8_t velocity = 0;
        std::uint64_t order = 0; // latest press wins a reed shared with other keys
        NoteTuning tuning;       // also used by ranks opened while the key is held
        Group group = kTreble;   // latched when the key is pressed
        bool listed = false;
    };

    void NoteOn(int channel, int key, int velocity);
    void NoteOff(int channel, int key);
    void BuildReed(Cell& cell);
    void TuneForKey(Cell& cell, int source);
    void StartCell(int rank, int key, int source, double openSeconds);
    void TakeTargets();   // every glided gain to its target at once
    void SwitchRegister(const Register& before, const Register& after, double stroke);
    void MoveKey(int source);
    double Stroke();   // this finger stroke's velocity against the one asked for (kStrokeScatter)
    void StartKnock(const Stop& stop, double speed, double massScale, bool bass, bool stroke, double place);
    void StartSlap(double mass, const FlapLanding& landing, bool bass);
    FlapLanding ValveLanding(const Cell& c, bool pull, bool turn, double turnRate) const;
    void StepKeys(double seatScale);

    Controls controls;
    double rate = 48000.0, internalRate = 96000.0;
    int baseOversample = 2;                // Prepare's choice for the host rate
    double chamberRate = 96000.0;          // the slowest step rate the cells' chambers are divided for
    int StepsPerSample(int setting) const;
    int oversample = 2, stages = 1;        // internal steps per sample, its log2
    double noiseScale = 1.0, turbulence = 0.0;
    double masterTune = 0.0;
    double bend2 = 1.0, bend2Target = 1.0, bendSmoothing = 0.0;   // tongue stiffness scale
    Hand hand;
    Player player;
    Life life;
    Touch touch;
    bool autoHand = false;
    int heldCells = 0;
    double pressure = 0.0, airFlow = 0.0, airFlowSmoothed = 0.0, demand = 0.0;
    double airSmoothing = 0.002;   // the air meter's 10 ms, per sample (Prepare)
    bool airPedal = false;
    double valve = 0.0;   // air valve opening, 0..1
    double valveNoiseA = 0.0, valveNoiseB = 0.0, valveSound = 0.0;   // its jet's flow fluctuation
    int registerIndex = static_cast<int>(kControlInfo[kRegister].initial);
    std::array<double, 3> channelDepth { 1.0, 1.0, 1.0 };
    int msb = 0, lsb = 0;
    bool fineWheel = false;
    std::uint64_t order = 0;
    // The turbulence and valve draws, one per internal step per sounding
    // reed: a SplitMix64 stream, which never repeats in a session.
    protocodus::dsp::math::Random noise { 1 };
    int sounding = 0;
    std::array<Cell, kMaxCells> cells {};
    // Each treble rank comes down to the host rate by itself, since each
    // reaches the microphones by its own paths (NearField.h).
    std::array<Decimator, NearField::kRanks> rankSide {};
    Decimator bassSide;
    Compartment bassBox;   // under the bass end cover
    // The tone chamber the cassotto ranks of a build sound into (Build), and
    // whether it has been heard since Reset: a build without one never steps
    // it, so the Default build renders as it did before builds existed.
    // [0] the direct sound, [1] and [2] its reflections to the left and
    // right (NearField.h), here and in the treble box and the grille.
    std::array<Compartment, 3> cassottoBox {};
    bool cassottoRunning = false;
    // The box a build's treble sounds out through (Build::body), if it has one.
    std::array<Compartment, 3> trebleBox {};
    bool trebleBoxRunning = false;
    BodyVoicing bodyVoicingDirect {};
    BodyVoicingPair bodyVoicingReflections {};
    bool bodyVoicingRunning = false;
    void SetBody();
    double grilleCoeff = 0.0, grilleCoeffBase = 0.0, grilleCoeffTarget = 0.0;
    std::array<double, 3> grille {};
    NearField nearField;
    int nearFieldCount = 0;   // samples since the near field was last told where things stand
    double Travel() const;
    double gain = 0.0, gainTarget = 0.0, bassGain = 0.0, bassGainTarget = 0.0, smoothing = 0.0;
    double trebleGain = 1.0, trebleGainTarget = 1.0;   // the register's trim
    protocodus::OutputStage<2> output;
    Room room;
    double roomGain = 0.0, roomGainTarget = 0.0;
    bool untouched = true;   // nothing rendered since Reset() (SetControls)
    // The microphones' gains for each side (MicPair, RespiraEngine.cpp).
    float treblePanL = 0.0f, treblePanR = 0.0f, treblePanLTarget = 0.0f, treblePanRTarget = 0.0f;
    float bassPanL = 0.0f, bassPanR = 0.0f, bassPanLTarget = 0.0f, bassPanRTarget = 0.0f;
    float foldsPanL = 0.70710678f, foldsPanR = 0.70710678f, foldsPanLTarget = 0.70710678f, foldsPanRTarget = 0.70710678f;
    float trebleMicL = 0.0f, trebleMicR = 0.0f, bassMicL = 0.0f, bassMicR = 0.0f;
    double micCos = 1.0, micSin = 0.0;
    std::array<MicrophoneMotion, 2> trebleMicMotion {}, bassMicMotion {};
    std::array<Key, 3 * 128> keys {};
    std::array<std::uint16_t, 3 * 128> movingKeys {};   // the keys whose travel is changing
    int movingCount = 0;
    std::array<Knock, 32> knocks {};
    std::array<Knock, 64> slaps {};   // the check valves'
    int knocksUsed = 0, slapsUsed = 0;   // one past the last active knock and slap: no later one need be visited
    protocodus::dsp::math::Random strokeLuck { 1 };   // each stroke's scatter (kStrokeScatter)
    bool airHeld = false;      // the air button as last pressed or let go
    double airStroke = 1.0;    // that press's or release's speed (Stroke)

    Folds folds;
    Rustle rustle;
    double rustleForce = 0.0;
    bool strapPushed = false;
    KeyBed keyBedTreble, keyBedBass;
    double mechanicsGain = 0.0, mechanicsGainTarget = 0.0;
    Diagnostics diag;
};

} // namespace respira
