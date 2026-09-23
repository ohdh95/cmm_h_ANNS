// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "cmmh_index_backing.h"

#include <numa.h>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace
{

void require(bool condition, const std::string &message)
{
    if (!condition)
        throw std::runtime_error(message);
}

std::string make_file(size_t bytes, char fill)
{
    char pattern[] = "/tmp/diskann-cmmh-stage-XXXXXX";
    const int fd = ::mkstemp(pattern);
    if (fd < 0)
        throw std::runtime_error("mkstemp failed");
    ::close(fd);
    std::ofstream out(pattern, std::ios::binary | std::ios::trunc);
    std::string chunk(bytes, fill);
    out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    if (!out)
        throw std::runtime_error("fixture write failed");
    return pattern;
}

int first_online_node()
{
    if (numa_available() < 0)
        throw std::runtime_error("NUMA unavailable on test host");
    for (int node = 0; node <= numa_max_node(); ++node)
        if (numa_bitmask_isbitset(numa_all_nodes_ptr, static_cast<unsigned int>(node)) != 0)
            return node;
    throw std::runtime_error("no online NUMA node");
}

} // namespace

int main()
{
    const std::string first = make_file(4096, 'A');
    const std::string second = make_file(6144, 'B');
    const std::string replacement = make_file(6144, 'D');
    const std::string too_large = make_file(8193, 'C');
    try
    {
        diskann::CmmhIndexBacking backing(first_online_node(), 8192);
        char *const original = backing.data();

        std::ostringstream staging_log;
        std::streambuf *const original_stdout = std::cout.rdbuf(staging_log.rdbuf());
        try
        {
            backing.stage_file(first);
        }
        catch (...)
        {
            std::cout.rdbuf(original_stdout);
            throw;
        }
        std::cout.rdbuf(original_stdout);
        require(staging_log.str().find("CMMH_STAGE_BEGIN bytes=4096 requested_threads=16 chunk_bytes=67108864") !=
                    std::string::npos,
                "sixteen-worker staging begin record missing");
        require(staging_log.str().find("CMMH_STAGE_RESULT status=ok bytes=4096 requested_threads=16 actual_threads=16 ") !=
                    std::string::npos,
                "sixteen-worker staging result record missing");
        require(backing.data() == original, "allocation address changed after first stage");
        require(backing.generation() == 1 && backing.active_bytes() == 4096, "first stage metadata mismatch");
        require(backing.data()[0] == 'A' && backing.data()[4095] == 'A', "first stage bytes mismatch");
        backing.require_staged_file(first);
        bool unstaged_path_rejected = false;
        try
        {
            backing.require_staged_file(second);
        }
        catch (const std::logic_error &)
        {
            unstaged_path_rejected = true;
        }
        require(unstaged_path_rejected, "a path that was not staged was accepted");

        backing.stage_file(second);
        require(backing.data() == original, "allocation address changed between cells");
        require(backing.generation() == 2 && backing.active_bytes() == 6144, "second stage metadata mismatch");
        require(backing.data()[0] == 'B' && backing.data()[6143] == 'B', "second stage bytes mismatch");
        backing.require_staged_file(second);

        std::ostringstream hooks;
        backing.emit_verification_hooks(hooks, "starling");
        require(hooks.str().find("CMMH_NUMA_RESIDENCY_HOOK") != std::string::npos, "NUMA hook missing");
        require(hooks.str().find("CMMH_PFN_DIGEST_HOOK") != std::string::npos, "PFN hook missing");

        if (::rename(replacement.c_str(), second.c_str()) != 0)
            throw std::runtime_error("fixture replacement failed");
        bool replacement_rejected = false;
        try
        {
            backing.require_staged_file(second);
        }
        catch (const std::logic_error &)
        {
            replacement_rejected = true;
        }
        require(replacement_rejected, "post-stage inode replacement was accepted");

        bool overflow_failed = false;
        try
        {
            backing.stage_file(too_large);
        }
        catch (const std::length_error &)
        {
            overflow_failed = true;
        }
        require(overflow_failed, "oversized staged file was accepted");
        require(backing.generation() == 2, "failed stage changed generation");
    }
    catch (...)
    {
        std::remove(first.c_str());
        std::remove(second.c_str());
        std::remove(replacement.c_str());
        std::remove(too_large.c_str());
        throw;
    }
    std::remove(first.c_str());
    std::remove(second.c_str());
    std::remove(replacement.c_str());
    std::remove(too_large.c_str());
    return 0;
}
