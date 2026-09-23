// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "tsc_calibration.h"
#include "serialized_tsc.h"

#include <cmath>
#include <stdexcept>

int main()
{
    uint32_t start_aux = 0, end_aux = 0;
    const uint64_t start_cycles = diskann::read_serialized_rdtscp(start_aux);
    volatile uint64_t serialization_probe = start_cycles;
    for (uint64_t i = 0; i < 10000; ++i)
        serialization_probe += i;
    const uint64_t end_cycles = diskann::read_serialized_rdtscp(end_aux);
    if (end_cycles <= start_cycles || serialization_probe == 0)
        throw std::runtime_error("serialized RDTSCP did not advance");

    const diskann::TscCalibration calibration = diskann::calibrate_tsc(3, 10000000ULL);
    if (!std::isfinite(calibration.hz) || calibration.hz < 1.0e8 || calibration.hz > 1.0e10)
        throw std::runtime_error("implausible calibrated TSC frequency");
    if (calibration.samples != 3 || calibration.requested_interval_ns != 10000000ULL)
        throw std::runtime_error("TSC calibration provenance mismatch");
    if (std::abs(calibration.cycles_per_microsecond() - calibration.hz / 1.0e6) > 1.0e-9)
        throw std::runtime_error("cycles-per-microsecond conversion mismatch");
    return 0;
}
