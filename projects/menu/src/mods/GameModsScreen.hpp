#pragma once

#include "GameModManager.hpp"
#include "settings/TabbedOverlayScreen.hpp"
#include "details/DossierLogic.hpp"

#include <nxui/core/Texture.hpp>

#include <functional>
#include <string>
#include <vector>

// A title-local LayeredFS manager. It exposes individual folders/files rather
// than pretending all content in atmosphere/contents is one opaque "mod".
class GameModsScreen final : public TabbedOverlayScreen {
public:
    GameModsScreen();
    void openForGame(std::uint64_t titleId, std::string title);
    void removeSelected();
    std::string selectedName() const;
    std::string selectedDisplayName() const;

    using RemoveRequestCb = std::function<void()>;
    void onRequestRemove(RemoveRequestCb cb) { m_removeRequestCb = std::move(cb); }
    // The dossier underneath lends its hero for the backdrop; resolved on every
    // frame and never retained, so this screen owns no artwork texture.
    using BackdropProvider = std::function<const nxui::Texture*()>;
    void setBackdropProvider(BackdropProvider cb) { m_backdrop = std::move(cb); }
    int focusIndex() const { return m_focus; }

protected:
    void buildTabs() override;
    bool usesCustomContentLayout() const override { return true; }
    bool customContentUsesPanel() const override { return true; }
    bool drawsCustomContentPanel() const override { return false; }
    bool hidesTabRail() const override { return true; }
    bool ownsFullScreen() const override { return true; }
    void drawCustomContent(nxui::Renderer& ren, const nxui::Rect& panel,
                           const nxui::Rect& content, float opacity) override;
    bool handleCustomPressA() override;
    bool handleCustomPressB() override;
    bool handleCustomPressX() override;
    bool handleCustomNavUp() override;
    bool handleCustomNavDown() override;
    bool handleCustomNavLeft() override;
    bool handleCustomNavRight() override;
    bool handleCustomTouch(nxui::Input& input, const nxui::Rect& panel, const nxui::Rect& tabs,
                           const nxui::Rect& content) override;
    std::string currentAccessibilitySummary() const override;

private:
    void reload();
    void toggleSelected();
    std::string kindLabel(mods::Kind kind) const;
    bool isCheatBuildFile(const mods::Entry& entry) const;
    std::string displayName(const mods::Entry& entry) const;

    std::uint64_t m_titleId = 0;
    std::string m_title;
    std::vector<mods::Entry> m_entries;
    std::vector<std::pair<std::string, std::size_t>> m_cheatCounts;
    int m_selected = 0;
    int m_focus = 0; // 0 list, 1 enable/disable button, 2 remove button
    BackdropProvider m_backdrop;
    dossier::TouchGesture m_gesture;
    std::vector<std::pair<int, nxui::Rect>> m_hitRows;
    nxui::Rect m_hitToggle{0.f, 0.f, 0.f, 0.f};
    nxui::Rect m_hitRemove{0.f, 0.f, 0.f, 0.f};
    RemoveRequestCb m_removeRequestCb;
};