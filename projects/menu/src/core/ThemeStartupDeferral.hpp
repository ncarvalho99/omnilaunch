#pragma once
// Optional custom-theme background still deferred off the first HOME frame of
// an application-hosted return (a suspended homebrew application).
//
// A custom 1280x720 video poster used to be staged and submitted in the first
// run-loop frame of a HOME return above a suspended homebrew application, the
// frame where GPU faults were observed. The cause is not proven. This
// gate is a narrowly scoped preventive ordering: the theme's colors, shapes and
// the leave-frame splash (or solid fallback) keep HOME usable, and the optional
// still is released only after Application's first-frame GPU confirmation.
//
// Lifetime: arm() replaces any stale path, applyThemeResources() and onDestroy()
// cancel, and confirm(false) cancels on a failed confirmation. The first-frame
// callback is invoked by Application only after confirmLastFrame() succeeds; a
// queue fault or early exit never invokes it, so a pending still never runs.
#include <string>
#include <utility>

namespace switchu::startup {

class ThemeStartupGate {
public:
    // Only a fast return above a suspended homebrew application defers the
    // optional custom background still. Normal/native returns and boot-guard
    // safe mode keep their existing synchronous behavior.
    static bool shouldDefer(bool fastReturn, bool suspendedHomebrewApplication,
                            bool safeMode) {
        return fastReturn && suspendedHomebrewApplication && !safeMode;
    }

    // Arm the single deferred still. Always cancels a previous path first; an
    // empty path leaves the gate disarmed.
    void arm(std::string path) {
        m_path = std::move(path);
        m_armed = !m_path.empty();
        m_confirmed = false;
    }

    bool pending() const { return m_armed; }
    const std::string& path() const { return m_path; }

    // Theme change, backend teardown or early exit: no deferred work may run.
    void cancel() {
        m_path.clear();
        m_armed = false;
        m_confirmed = false;
    }

    // A theme may carry a frame sequence (tried first) plus a still fallback.
    // If the sequence loaded, the deferred still is no longer wanted; if it
    // failed, the still stays armed for the first-frame release.
    bool settleAfterSequence(bool sequenceLoaded) {
        if (sequenceLoaded)
            cancel();
        return m_armed;
    }

    // Called at the first-frame readiness boundary. A failed confirmation
    // cancels; a successful one returns the deferred path exactly once.
    std::string confirm(bool gpuConfirmed) {
        if (!m_armed)
            return {};
        if (!gpuConfirmed) {
            cancel();
            return {};
        }
        m_confirmed = true;
        m_armed = false;
        std::string out = std::move(m_path);
        m_path.clear();
        return out;
    }

    bool confirmed() const { return m_confirmed; }

private:
    std::string m_path;
    bool m_armed = false;
    bool m_confirmed = false;
};

// What to do with an in-flight deferred still when a theme is applied again.
// Re-applying the same still keeps the existing request (no second decode);
// changing to a different/absent background cancels the widget request even
// when the new theme needs no background reload.
enum class PendingStillDisposition { None, Keep, Cancel };

inline PendingStillDisposition pendingStillOnThemeApply(const std::string& pendingPath,
                                                        const std::string& desiredPath,
                                                        bool widgetHasPending) {
    if (pendingPath.empty() || !widgetHasPending)
        return PendingStillDisposition::None;
    return (!desiredPath.empty() && desiredPath == pendingPath)
        ? PendingStillDisposition::Keep
        : PendingStillDisposition::Cancel;
}

// Same-path pending still is kept to avoid a duplicate decode, but it may
// suppress a background reload only when nothing else needs that reload:
// video work, a frame sequence or a forced resource reload must still run.
inline bool pendingStillOnlyBackgroundWork(bool pendingStillKept, bool forceReload,
                                           bool videoNeedsWork, bool framesNeedWork) {
    return pendingStillKept && !forceReload && !videoNeedsWork && !framesNeedWork;
}

// Shared theme-apply reload decision: a pending still vetoes only reloads
// whose sole work is that still.
inline bool backgroundReloadWithPendingStill(bool backgroundImageNeedsReload,
                                             bool preservePendingStill, bool forceReload,
                                             bool videoNeedsWork, bool framesNeedWork) {
    return backgroundImageNeedsReload &&
           !pendingStillOnlyBackgroundWork(preservePendingStill, forceReload,
                                           videoNeedsWork, framesNeedWork);
}

// A ready deferred still must be discarded before pumpImageSequence() runs if
// an exit was requested on this tick; otherwise the pump could publish its
// texture while the menu is shutting down.
inline bool discardPendingStillBeforePump(bool applicationRunning) {
    return !applicationRunning;
}

// A video is admitted on theme apply only when the clip exists and the player
// has not already rejected it. Consuming a failure notification for fallback
// must leave that rejected-clip record intact.
inline bool videoRequestAllowed(bool videoExists, bool videoKnownBad) {
    return videoExists && !videoKnownBad;
}

// Shared production state for a rejected video clip and its one-shot worker
// failure notification. Consuming the notification must not clear the
// rejected-clip record; only an explicit theme-switch forget clears both.
class VideoFailureState {
public:
    void recordFailure(const std::string& path, bool terminal) {
        if (path.empty())
            return;
        rejectedPath_ = path;
        if (terminal)
            notification_ = path;
    }
    const std::string& rejectedPath() const { return rejectedPath_; }
    bool isKnownBad(const std::string& path) const {
        return !path.empty() && rejectedPath_ == path;
    }
    std::string takeNotification() {
        std::string path = std::move(notification_);
        notification_.clear();
        return path;
    }
    void forgetRejected() {
        rejectedPath_.clear();
        notification_.clear();
    }
    void markRecovered() {
        rejectedPath_.clear();
        notification_.clear();
    }
    bool requestAllowed(bool videoExists, const std::string& path) const {
        return videoExists && !isKnownBad(path);
    }

private:
    std::string rejectedPath_;
    std::string notification_;
};

// Arm a video theme's sequence fallback only when no frame sequence is
// already loaded; an active video alone must not look like loaded frames on a
// same-path re-apply with a still poster pending.
inline bool armThemeSequenceFallback(bool videoTheme, bool hasResolvedFrames,
                                     bool sequenceAttempted, bool sequenceLoaded,
                                     bool hasFramesLoaded) {
    return videoTheme && hasResolvedFrames && !sequenceAttempted &&
           !sequenceLoaded && !hasFramesLoaded;
}

// Whether a video theme's sequence fallback should be armed for this apply:
// no-reload re-applies rebuild it from current state; reload applies use the
// sequence attempt/loaded outcome.
inline bool themeVideoFallbackArmedForApply(bool backgroundReloadNeeded,
                                            bool wantsVideo, bool hasResolvedFrames,
                                            bool sequenceAttempted, bool sequenceLoaded,
                                            bool hasFramesLoaded) {
    if (!wantsVideo || !hasResolvedFrames)
        return false;
    return armThemeSequenceFallback(true, true, backgroundReloadNeeded && sequenceAttempted,
                                    backgroundReloadNeeded && sequenceLoaded, hasFramesLoaded);
}

// Only a terminal failure for the current theme's expected video path may be
// forwarded to the current theme; a failure for the previous clip must not
// affect the newly selected clip even when the poster path is shared.
inline bool videoFailureMatchesTheme(bool videoExpected,
                                     const std::string& failedPath,
                                     const std::string& expectedPath) {
    return videoExpected && !expectedPath.empty() && failedPath == expectedPath;
}

// Frames declared by a video theme are a fallback; they are pending work only
// when no healthy video owns the background or no sequence has loaded yet.
// A sequence that is already loaded is also work when the next theme wants
// neither frames nor video (for example a static image at the same fallback
// path), so the old animation is retired instead of keeping priority over the
// new background.
inline bool framesNeedWork(bool wantsFrames, bool wantsVideo, bool videoHealthy,
                           bool hasFramesLoaded) {
    const bool loadFrames = wantsFrames && !hasFramesLoaded && (!wantsVideo || !videoHealthy);
    const bool retireLoadedFrames = hasFramesLoaded && !wantsFrames && !wantsVideo;
    return loadFrames || retireLoadedFrames;
}

// A previous theme may still own an open video player, its texture, or an
// active recovery retry even when the new apply sees no open player and its
// still-loaded flag is false. An apply that has no existing video resource
// (for example a switch to a theme without background) must schedule the
// teardown path; same-theme reapplies that still own a clip keep their
// existing no-churn behavior.
inline bool videoTeardownNeeded(bool previousThemeVideoExpected, bool hasVideoResource) {
    return previousThemeVideoExpected && !hasVideoResource;
}

// Shared video-work decision for a theme apply: new/changed clip, clip removal,
// or a switch away from a previous video theme that can no longer provide a
// video resource.
inline bool videoWorkNeededForApply(bool wantsVideo, bool isVideoLoaded,
                                    bool videoResourceChanged, bool videoTeardown) {
    return wantsVideo != isVideoLoaded || videoResourceChanged || videoTeardown;
}

// Tear down previous background resources only when this apply produced no
// replacement and does not preserve a valid pending still request; clearImage
// must not drop a new replacement or cancel a preserved pending still.
inline bool backgroundResourcesNeedTeardown(bool replacementLoaded, bool wantsVideo,
                                            bool preservePendingStill) {
    return !replacementLoaded && !wantsVideo && !preservePendingStill;
}

// Final loaded-state publication is allowed only when this apply actually
// loaded a still/frame background and no async poster request is still pending
// publication. A video open request is not a published poster.
inline bool backgroundLoadedStateMayUpdate(bool imageLoaded, bool preservePendingStill,
                                           bool posterRequestPending) {
    return imageLoaded && !preservePendingStill && !posterRequestPending;
}

// Theme-apply reload decision. A poster that already completed with a
// recorded failure for the same video/poster is a stable outcome, not an
// initial missing load: re-applying the same theme must not force a reload
// that restarts the video/retry budget. Forced reload and real frame/video
// work still decide reload.
inline bool themeBackgroundNeedsReload(bool forceReload, bool stillPathMismatch,
                                       bool stillLoadedFlagMismatch, bool stillExpected,
                                       bool videoExpected, bool framesNeedWork,
                                       bool videoNeedsWork, bool knownSamePosterFailure) {
    // Absent still is benign only for a video theme (video is the background).
    // With no video, an absent still plus a previously loaded image means the
    // old image must be cleared through reload/teardown.
    const bool stillMismatch = (stillExpected || !videoExpected) &&
        (stillPathMismatch || stillLoadedFlagMismatch);
    return forceReload ||
           (stillMismatch && !knownSamePosterFailure) ||
           framesNeedWork || videoNeedsWork;
}

// A video theme that no longer desires a poster/still must drop any previously
// published still texture/state without restarting the healthy video.
inline bool videoWithoutPosterMustClearStill(bool videoExpected, bool posterExpected) {
    return videoExpected && !posterExpected;
}

// Only an actual still/poster may be loaded as a poster. When imagePath itself
// names the video, that selected path must not be requested/loaded as an image.
inline std::string posterStillPathForApply(bool desiredPosterIsStill,
                                           const std::string& desiredPath) {
    return desiredPosterIsStill ? desiredPath : std::string();
}

// Generic still fallback may load only a real desired still, never a video
// path, and only when no video request handled the apply and no deferred or
// pending poster owns the background.
inline bool fallbackStillMayLoad(bool imageLoaded, bool videoRequestHandled,
                                 bool desiredPosterIsStill, bool startupGatePending,
                                 bool preservePendingStill, bool posterRequestPending) {
    return !imageLoaded && !videoRequestHandled && desiredPosterIsStill &&
           !startupGatePending && !preservePendingStill && !posterRequestPending;
}

// Whether a video failure is terminal under the widget's retry budget: no
// active path to retry, or all three recovery attempts are used. Used for both
// asynchronous worker failures and synchronous open() failures.
inline bool videoFailureIsTerminal(bool hasActivePath, int retryCount) {
    return !hasActivePath || retryCount >= 3;
}

// A video theme's frame sequence may be attempted only once, while running,
// after both its poster and its video failed, and with neither outcome still
// pending (or the theme changed and cleared the fallback state).
inline bool sequenceFallbackMayRun(bool fallbackPending, bool running,
                                   bool videoExpected, bool posterFailed,
                                   bool videoFailed, bool posterStillPending,
                                   bool videoStillPending) {
    return fallbackPending && running && videoExpected && posterFailed &&
           videoFailed && !posterStillPending && !videoStillPending;
}

// Shared ordering point for WaraWaraBackground::loadImageSequence: the first
// frame must load before the previous background (including any pending
// fallback still) is retired. A failed first frame leaves the pending fallback
// intact so it can still publish.
template <typename LoadFirstFrame, typename RetirePrevious>
bool loadSequenceFirstFrame(bool keepPreviousUntilLoaded,
                            LoadFirstFrame&& loadFirstFrame,
                            RetirePrevious&& retirePrevious) {
    if (!keepPreviousUntilLoaded) {
        // Baseline order: retire the old sequence/arena first so its memory is
        // available for the new first frame under a tight image budget.
        retirePrevious();
        return loadFirstFrame();
    }
    // Preserve a pending fallback still until the new first frame succeeds.
    if (!loadFirstFrame())
        return false;
    retirePrevious();
    return true;
}

} // namespace switchu::startup
