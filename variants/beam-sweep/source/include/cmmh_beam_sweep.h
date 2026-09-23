// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace diskann
{
struct CmmhBeamPass
{
    uint32_t beamwidth;
    uint32_t search_l;
};

// A deliberately bounded paper03-B protocol. Empty sweep preserves the old
// single-W path, including W=0 tuning. A sweep can never silently tune W.
inline std::vector<CmmhBeamPass> make_cmmh_beam_passes(const std::vector<uint32_t> &sweep,
                                                    const std::vector<uint32_t> &search_lists,
                                                    uint32_t fixed_beamwidth)
{
    if (!sweep.empty() &&
        (sweep != std::vector<uint32_t>{1, 2, 4, 8} ||
         search_lists != std::vector<uint32_t>{50, 100, 150, 200, 250, 300, 350, 400}))
        throw std::invalid_argument("--cmmh_beamwidth_sweep requires exactly W=1 2 4 8 and L=50 100 150 200 250 300 350 400");
    std::vector<CmmhBeamPass> passes;
    const std::vector<uint32_t> widths = sweep.empty() ? std::vector<uint32_t>{fixed_beamwidth} : sweep;
    for (const auto width : widths)
        for (const auto search_l : search_lists)
            passes.push_back({width, search_l});
    return passes;
}

inline std::string cmmh_beam_output_prefix(const std::string &root, const CmmhBeamPass &pass)
{
    return root + "/W" + std::to_string(pass.beamwidth) + "/L" + std::to_string(pass.search_l) + "/search";
}
} // namespace diskann
