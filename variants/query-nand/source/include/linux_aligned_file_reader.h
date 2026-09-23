// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#pragma once
#ifndef _WINDOWS

#include "aligned_file_reader.h"
#include "host_page_cache.h"

#include <memory>

class LinuxAlignedFileReader : public AlignedFileReader
{
  private:
    uint64_t file_sz;
    FileHandle file_desc;
    io_context_t bad_ctx = (io_context_t)-1;
    // This pool belongs to the currently open read-only O_DIRECT file. It is
    // never shared across reader instances or retained across close/open.
    std::unique_ptr<diskann::HostPageCache> host_page_cache_;

  public:
    LinuxAlignedFileReader();
    ~LinuxAlignedFileReader();

    IOContext &get_ctx();

    // register thread-id for a context
    void register_thread();

    // de-register thread-id for a context
    void deregister_thread();
    void deregister_all_threads();

    // Open & close ops
    // Blocking calls
    void open(const std::string &fname);
    void close();

    // Configure only after opening/loading the index, outside measured work.
    // Default construction leaves the original blocking O_DIRECT path intact.
    void enable_host_page_cache(const diskann::HostPageCache::Config &config);
    diskann::HostPageCache *host_page_cache() const;

    // process batch of aligned requests in parallel
    // NOTE :: blocking call
    void read(std::vector<AlignedRead> &read_reqs, IOContext &ctx, bool async = false);
};

#endif
