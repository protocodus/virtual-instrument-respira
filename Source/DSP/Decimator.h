#pragma once

// Each rank and the bass path keep the host-rate stages when the
// oversampling factor changes. Fast2 uses one allpass per phase.

#include "ProtocodusDSP/Oversampling/PolyphaseHalfband.h"

namespace respira {

using Decimator = protocodus::dsp::oversampling::PolyphaseDecimator<
    float, 4, protocodus::dsp::oversampling::Fast2Decimator2x>;

} // namespace respira
