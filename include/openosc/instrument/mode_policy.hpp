#pragma once
#include "openosc/instrument/mode.hpp"

namespace openosc {
// MODE tap: alternate Scope and DMM. From the generator, return to Scope.
constexpr MeasurementMode nextMode(MeasurementMode mode) {
    return mode == MeasurementMode::Oscilloscope ? MeasurementMode::Multimeter : MeasurementMode::Oscilloscope;
}
// MODE hold: open the generator from Scope or DMM. From the generator, open DMM.
constexpr MeasurementMode heldMode(MeasurementMode mode) {
    return mode == MeasurementMode::Generator ? MeasurementMode::Multimeter : MeasurementMode::Generator;
}
} // namespace openosc
