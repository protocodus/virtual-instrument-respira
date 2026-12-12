#pragma once

// The room around the microphones: Init and the factory presets play in it at
// 0.5 %, a touch of air around the instrument (RespiraControls.h). Its late diffuse field comes from a sixteen-line feedback delay network
// (Jot and Chaigne, AES 90, 1991) with a Householder matrix: the two
// microphones decode two approximately independent field components with the
// diffuse-field correlation of coincident cardioids, where the direct sound reaches
// both microphones at once. Four Schroeder allpasses spread the sound before it
// enters the lines, so the field is dense from its start: fed straight in, an
// impulse came back as a dozen separate echoes in the first 50 ms, which a
// staccato note flutters through. Each line's length drifts by an eighth of a
// millisecond, slowly and at its own rate, so the field's modes never stand
// still: a fixed network rings metallic on a held chord, its modes 2.5 Hz
// apart beating against the reeds. Before the late field come the first
// reflections of a small hall, each from its own direction, so the pair
// hears them by level as it hears the instrument. It is a voiced room, not a
// model of any one room.

#include "ProtocodusDSP/Reverbs/Room.h"

namespace respira {

// Respira's voiced room around the microphones (Init and factory presets play
// in it at 0.5 %, RespiraControls.h), backed by ProtocodusDSP's DiffuseRoom
// (16-line Householder FDN with golden-angle drift, 4 Schroeder input
// diffusers, and 5 geometric XY early reflections).
//
// Early reflections model a player seated on a wooden stage (1.0 m above it)
// with the microphones 1 m in front at 1.2 m in a 12 x 9 x 4 m hall (player
// 2 m from the rear wall, midway between side walls; stage 4.07 ms, rear wall
// 11.62 ms, ceiling 14.19 ms, side walls 23.43 ms at 343 m/s).
class Room {
public:
    // Diffuser gain for the 4 Schroeder input allpasses before the FDN.
    static constexpr double kDiffuserGain = 0.7;

    // The audience's clothes and the walls' own absorption take the treble off
    // each reflection: a one-pole at 2 kHz on their sum, voiced dark (owner,
    // 2026-10-31: "quite dark").
    static constexpr double kEarlyCorner = 2000.0;

    // The same darkness on what enters the late field: a one-pole at 3 kHz
    // before the diffusers, voiced, so the hall's tail is warm from its start
    // rather than only darkening as it decays.
    static constexpr double kLateCorner = 3000.0;

    // A hundred people sit in it (owner, 2026-10-31: "as if in a room with
    // 100 people"). The hall above, 432 m^3 with 384 m^2 of surface, is taken
    // as bare plaster and wood at a mean coefficient of 0.10 (as the living
    // room before it was), and each listener adds the average absorption per
    // person Chagok et al. (University of Jos) measured in an occupied hall:
    // 0.29, 0.43, 0.51, 0.68, 0.71 and 0.73 m^2 at 125 Hz to 4 kHz. The air
    // takes 4mV more (ISO 9613-1 at 20 C and 50 % RH: 1.1, 3.9 and 11.8 m^2 at
    // 1, 2 and 4 kHz). Sabine then gives 1.03, 0.85, 0.77, 0.64, 0.61 and
    // 0.56 s; the one-pole's two settings below fit those bands best in log
    // time, within 21 % (its bass short, its 1-2 kHz long).
    static constexpr double kDecaySeconds = 0.825;
    static constexpr double kTrebleShare = 0.250;

    void Set(double rt60, double trebleShare, double rate) {
        protocodus::dsp::reverbs::DiffuseRoomConfig config;
        config.rt60 = rt60;
        config.trebleShare = trebleShare;
        config.width = width_;
        config.earlyCornerHz = kEarlyCorner;
        config.lateCornerHz = kLateCorner;
        config.diffuserGain = kDiffuserGain;
        room_.Prepare(config, rate);
    }

    void SetWidth(double next, bool immediate = false) {
        width_ = protocodus::dsp::math::IsFinite(next)
            ? protocodus::dsp::math::Clamp(next, 0.0, 1.0)
            : 0.6;
        room_.SetWidth(width_, immediate);
    }

    void Clear() { room_.Clear(); }

    void Process(double left, double right, double& roomLeft, double& roomRight) {
        room_.Process(left, right, roomLeft, roomRight);
    }

    void FlushTiny() { room_.FlushTiny(); }

private:
    // Keep the original drift oscillator's multiply-add order in both lanes.
    protocodus::dsp::reverbs::DiffuseRoomSized<1, protocodus::dsp::oscillators::RotationOrder::Scalar> room_;
    double width_ = 0.6;
};

} // namespace respira
