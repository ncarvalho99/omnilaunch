#pragma once
#if defined(__SWITCH__)
#include <switch.h>
#else
#include <cstdint>
using Result = std::uint32_t;
inline Result fsdevCommitDevice(const char*) { return 0; }
inline void svcOutputDebugString(const char*, std::size_t) {}
#ifndef R_FAILED
#define R_FAILED(res) ((res) != 0)
#endif
#ifndef R_SUCCEEDED
#define R_SUCCEEDED(res) ((res) == 0)
#endif
#endif
#include <cstdio>
#include <cstring>

namespace switchu {

// Flush the SD card's filesystem metadata.
//
// Writes made through the fsdev devoptab are not durable when they return.
// fsdevCommitDevice maps to fsFsCommit, and until that runs the FAT metadata
// for anything just written may still be dirty.
//
// Call after writing anything worth keeping, and before any reboot, shutdown
// or sleep sequence. Cheap when there is nothing outstanding.
inline bool commitSdCard(const char* reason) {
    const Result rc = fsdevCommitDevice("sdmc");
    if (R_FAILED(rc)) {
        char msg[96];
        std::snprintf(msg, sizeof(msg), "[sd] commit FAIL (%s) rc=0x%X", reason, rc);
        svcOutputDebugString(msg, std::strlen(msg));
        return false;
    }
    (void)reason;
    return true;
}

} // namespace switchu
