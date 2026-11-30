#pragma once

#include <cstdint>

namespace dossier {

enum class Child { None, Gallery, Mods, Cheats, Artwork };

// A session token prevents delayed close callbacks from restoring a different
// dossier, including a later opening of the same title.
class ChildNavigation {
public:
    std::uint64_t openDossier(std::uint64_t title) {
        ++m_session;
        if (m_session == 0) ++m_session;
        m_title = title;
        m_child = Child::None;
        return m_session;
    }
    void closeDossier(std::uint64_t session) {
        if (session == m_session) { m_title = 0; m_child = Child::None; }
    }
    bool openChild(std::uint64_t session, std::uint64_t title, Child child) {
        if (!title || title != m_title || session != m_session || child == Child::None || m_child != Child::None)
            return false;
        m_child = child;
        return true;
    }
    bool closeChild(std::uint64_t session, std::uint64_t title, Child child) {
        if (session != m_session || !title || title != m_title || child != m_child || child == Child::None)
            return false;
        m_child = Child::None;
        return true;
    }
    std::uint64_t session() const { return m_session; }
private:
    std::uint64_t m_session = 0;
    std::uint64_t m_title = 0;
    Child m_child = Child::None;
};

// Where focus goes when Gallery finishes closing. Pure so the application and the
// host test run the same decision. Everything that can be stale is an input: the
// caller reports what is true now, and anything uncertain resolves to None rather
// than waking an old dossier.
enum class GalleryReturn { None, Dossier, Artwork, LegacyFocus };

struct GalleryReturnInput {
    bool fromDossier = false;          // Gallery was opened with a dossier session
    bool dossierPresent = false;       // the dossier screen exists and is active
    bool dossierTitleMatches = false;  // it still shows the title Gallery was opened for
    bool childClosed = false;          // ChildNavigation accepted this close (same session)
    bool dossierSettled = false;       // dossier is fully visible, not mid-transition
    bool cameFromArtwork = false;      // opened through Active artwork
    bool artworkActive = false;        // Active artwork is still on screen
    bool legacyFocusValid = false;     // saved focus target is still focusable (non-dossier callers)
};

inline GalleryReturn decideGalleryReturn(const GalleryReturnInput& in) {
    if (in.fromDossier) {
        if (!in.dossierPresent || !in.dossierTitleMatches || !in.childClosed || !in.dossierSettled)
            return GalleryReturn::None;
        return in.cameFromArtwork && in.artworkActive ? GalleryReturn::Artwork : GalleryReturn::Dossier;
    }
    return in.legacyFocusValid ? GalleryReturn::LegacyFocus : GalleryReturn::None;
}
}
