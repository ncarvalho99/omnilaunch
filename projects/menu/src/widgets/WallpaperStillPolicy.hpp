#pragma once
// Decode bound for the still shown under a video wallpaper and for any still
// loaded while a game is suspended (fast return).
//
// Observed on hardware: the first 1920x1080 RGBA poster the
// menu ever uploaded, on a fast return with a suspended homebrew application,
// was followed by three queue faults at confirm-first-frame-after-wait. This is a
// CORRELATION, not a proven root cause, and the arithmetic below narrows what it
// can mean:
//
//   * 1916x1080 (uploaded successfully in earlier builds) and 1920x1080 both stage
//     8,294,400 bytes: the 32-byte pitch alignment turns 7,664 into 7,680 and 7,680
//     stays 7,680. "The staging slot is 98.9% full" therefore does NOT separate the
//     faulting upload from the working ones.
//   * What differs is only the source pitch (the memcpy fast path vs. the row-copy
//     path) and the context: a fast return, ~103 MiB of process headroom and a
//     nearly exhausted application pool.
//
// So the bound is a RESOURCE-PRESSURE mitigation (an 8.3 MB image plus an 8.3 MB
// staging copy become 3.7 MB plus 3.7 MB), applied only where that pressure was
// observed. Ordinary stills on a normal start keep their full resolution: they
// are not the evidenced context and a docked 1080p wallpaper should not get softer
// for a hypothesis. It stays a diagnostic-backed mitigation until hardware accepts
// it; bounded fault diagnostics (UploadDiagnostics.hpp) record what the next
// failure, if any, actually looked like.
namespace switchu::wallpaper {

inline constexpr int kStillMaxSide = 1280;   // logical UI width (GpuDevice::FB_WIDTH)

enum class StillContext {
    // Poster under a video wallpaper, startup prefetch, or any load while the
    // frontend is returning from a suspended title.
    PressuredStart,
    // A plain wallpaper still on a normal start or a theme change.
    Ordinary,
};

// 0 means "no bound", which is what Texture::decodeFile/loadFromFile already take.
constexpr int stillMaxSide(StillContext ctx) {
    return ctx == StillContext::PressuredStart ? kStillMaxSide : 0;
}

} // namespace switchu::wallpaper
