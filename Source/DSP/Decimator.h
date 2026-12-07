#pragma once

// 2^n to 1 decimation, n = 1..kMaxStages: cascaded half-band stages, each a
// two-path polyphase allpass. The same structure and coefficients as
// Maremba's Oversampler.h (protocodus/virtual-instrument-maremba), which the
// Respira prototype was voiced with.

#include "ProtocodusDSP/Oversampling/PolyphaseHalfband.h"

namespace respira {

using Decimator = protocodus::dsp::oversampling::PolyphaseDecimator<
    float, 4, protocodus::dsp::oversampling::Fast2Halfband2x<float>>;

} // namespace respira
