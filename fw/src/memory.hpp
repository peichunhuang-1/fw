#pragma once
// How long this process keeps memory that was freed.

#include <cstdlib>
#include <cstring>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace fw::internal {

// glibc gives the end of a heap back to the system once it is twice as large as the largest block so far. A message of
// several MB that goes out over DDS takes three such blocks (the output's value, its serialized form, DDS's copy).
// Freed one after the other they go back, and the next message gets every page of them anew, which takes longer than
// everything else that is done with it. From now on up to 24 MB stay in each heap. False: malloc is as the user set it
// up, or it is not glibc's. For a process of fw's own, before it starts threads
inline bool keep_freed_memory() {
#if defined(__GLIBC__)
    for (const char* set : {"MALLOC_TRIM_THRESHOLD_", "MALLOC_MMAP_THRESHOLD_", "MALLOC_TOP_PAD_", "MALLOC_MMAP_MAX_"})
        if (std::getenv(set)) return false;
    const char* tunables = std::getenv("GLIBC_TUNABLES");
    if (tunables && std::strstr(tunables, "glibc.malloc.")) return false;
    // Setting one of the two stops glibc from adjusting the other: the size from which a block is no part of a heap is
    // the largest it would get to
    return mallopt(M_TRIM_THRESHOLD, 24 << 20) == 1 && mallopt(M_MMAP_THRESHOLD, 32 << 20) == 1;
#else
    return false;
#endif
}

}  // namespace fw::internal
