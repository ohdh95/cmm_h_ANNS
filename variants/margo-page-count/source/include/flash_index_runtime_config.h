// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once

#include <memory>
#include <string>

#include "cmmh_helper_load_prefetcher.h"
#include "cmmh_timing_policy.h"

namespace diskann
{

class CmmhIndexBacking;
class PageReferenceTrace;

enum class FlashIndexBackend
{
    Ssd,
    CmmhSystemRam
};

struct FlashIndexRuntimeConfig
{
    FlashIndexBackend backend = FlashIndexBackend::Ssd;
    bool zero_copy = true;
    bool cpu_prefetch = false;
    CmmhHelperLoadConfig helper_load;
    CmmhTimingPolicy timing_policy = CmmhTimingPolicy::CpuidInvariantTscV1;
    std::string layout_map_file;
    std::shared_ptr<CmmhIndexBacking> cmmh_backing;
    std::shared_ptr<PageReferenceTrace> page_reference_trace;
};

} // namespace diskann
