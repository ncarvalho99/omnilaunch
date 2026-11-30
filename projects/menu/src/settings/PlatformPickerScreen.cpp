#include "PlatformPickerScreen.hpp"

#include "core/DebugLog.hpp"
#include "details/GameMetadataClient.hpp"
#include "SettingsGlassTuning.hpp"
#include "steamgriddb/SteamGridDbManager.hpp"
#include "themeshop/ThemeHttp.hpp"

#include <nlohmann/json.hpp>
#include <nxui/core/I18n.hpp>
#include <nxui/core/Renderer.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>

namespace {

std::string encodeUrlComponent(const std::string& text) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() * 3);
    for (unsigned char ch : text) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out.push_back((char)ch);
        } else {
            out += '%';
            out += hex[ch >> 4];
            out += hex[ch & 0x0F];
        }
    }
    return out;
}

} // namespace

PlatformPickerScreen::PlatformPickerScreen(nxui::GpuDevice& gpu, nxui::Renderer& renderer,
                                           nxui::ThreadPool& threadPool)
    : m_gpu(gpu), m_renderer(renderer), m_threadPool(threadPool) {
    const auto& catalog = platform::portPlatforms();
    for (std::size_t i = 0; i < kPlatformCount; ++i) {
        const auto& info = catalog[i];
        const bool whiteIcon = (std::string(info.slug) == "playstation-3" ||
                                std::string(info.slug) == "psp" ||
                                std::string(info.slug) == "playstation-vita" ||
                                std::string(info.slug) == "nintendo-ds");
        m_platforms[i] = {info.label, info.slug, info.icon, whiteIcon, Availability::Checking, {}};
    }
    setRect({0.f, 0.f, 1280.f, 720.f});
    setVisible(false);
    setFocusable(true);
    setFrameworkTouchEnabled(false);
    addAction(static_cast<std::uint64_t>(nxui::Button::DLeft), [this]() { moveSelection(-1, 0); });
    addAction(static_cast<std::uint64_t>(nxui::Button::LStickL), [this]() { moveSelection(-1, 0); });
    addAction(static_cast<std::uint64_t>(nxui::Button::DRight), [this]() { moveSelection(1, 0); });
    addAction(static_cast<std::uint64_t>(nxui::Button::LStickR), [this]() { moveSelection(1, 0); });
    addAction(static_cast<std::uint64_t>(nxui::Button::DUp), [this]() { moveSelection(0, -1); });
    addAction(static_cast<std::uint64_t>(nxui::Button::LStickU), [this]() { moveSelection(0, -1); });
    addAction(static_cast<std::uint64_t>(nxui::Button::DDown), [this]() { moveSelection(0, 1); });
    addAction(static_cast<std::uint64_t>(nxui::Button::LStickD), [this]() { moveSelection(0, 1); });
    addAction(static_cast<std::uint64_t>(nxui::Button::A), [this]() { selectCurrent(); });
    addAction(static_cast<std::uint64_t>(nxui::Button::B), [this]() { hide(); });
}

void PlatformPickerScreen::showForTitle(std::string title) {
    const std::uint64_t currentGen =
        m_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    for (auto& future : m_availabilityFutures)
        if (future.valid()) m_retiredAvailabilityFutures.push_back(std::move(future));
    m_title = std::move(title);
    m_selected = 0;
    m_spinner = 0.f;
    m_active.store(true, std::memory_order_release);
    m_backdropCacheValid = false;
    m_cachedPreBlurRadius = -1.f;
    m_cachedBlurIterations = -1;
    setVisible(true);

    const auto now = std::chrono::steady_clock::now();
    const auto cacheIt = m_availabilityCache.find(m_title);
    const bool hasCache = cacheIt != m_availabilityCache.end();

    const std::string aliasTitle = SteamGridDbManager::expandQueryAlias(m_title);

    for (std::size_t i = 0; i < m_platforms.size(); ++i) {
        auto& platform = m_platforms[i];
        if (!platform.icon.empty()) {
            const std::string base = m_assetBase.empty() ? "romfs:" : m_assetBase;
            platform.texture.loadFromFile(m_gpu, m_renderer,
                                          base + "/icons/consoles/" + platform.icon, 256);
        }

        if (hasCache) {
            const auto& entry = cacheIt->second[i];
            const auto ageSec = std::chrono::duration_cast<std::chrono::seconds>(now - entry.timestamp).count();
            if (entry.status == Availability::Available ||
                (entry.status == Availability::Unavailable && ageSec < 300)) {
                platform.availability = entry.status;
                m_availabilityResults[i] = std::make_shared<std::atomic<Availability>>(entry.status);
                continue;
            }
        }

        platform.availability = Availability::Checking;
        m_availabilityResults[i] = std::make_shared<std::atomic<Availability>>(Availability::Checking);
        const std::string queryTitle = m_title;
        const std::string queryAlias = aliasTitle;
        const std::string slug = platform.slug;
        const auto result = m_availabilityResults[i];
        m_availabilityFutures[i] = m_threadPool.submit([this, currentGen, queryTitle, queryAlias, slug, result]() {
            if (!m_active.load(std::memory_order_acquire) ||
                m_generation.load(std::memory_order_acquire) != currentGen) return;
            try {
                auto checkUrl = [&](const std::string& t) -> bool {
                    const std::string url = std::string(GameMetadataClient::kServiceUrl)
                        + "/v1/availability?title=" + encodeUrlComponent(t)
                        + "&platform=" + encodeUrlComponent(slug);
                    if (!m_active.load(std::memory_order_acquire) ||
                        m_generation.load(std::memory_order_acquire) != currentGen) return false;
                    const std::string jsonText = themeshop::http::getText(url);
                    if (!m_active.load(std::memory_order_acquire) ||
                        m_generation.load(std::memory_order_acquire) != currentGen) return false;
                    return nlohmann::json::parse(jsonText).value("found", false);
                };

                bool found = checkUrl(queryTitle);
                if (!found && !queryAlias.empty() && queryAlias != queryTitle) {
                    found = checkUrl(queryAlias);
                }
                result->store(found ? Availability::Available : Availability::Unavailable);
            } catch (...) {
                if (m_active.load(std::memory_order_acquire) &&
                    m_generation.load(std::memory_order_acquire) == currentGen) {
                    result->store(Availability::Error);
                }
            }
        });
    }
}

void PlatformPickerScreen::hide() {
    DebugLog::log("[platformpicker] hide() active=%d", m_active.load(std::memory_order_acquire));
    bool expected = true;
    if (!m_active.compare_exchange_strong(expected, false, std::memory_order_acq_rel)) {
        return; // Idempotent: do not re-fire callbacks or retire futures if already inactive
    }
    m_generation.fetch_add(1, std::memory_order_acq_rel);
    setVisible(false);
    for (auto& future : m_availabilityFutures)
        if (future.valid()) m_retiredAvailabilityFutures.push_back(std::move(future));
    if (m_closedCb) {
        DebugLog::log("[platformpicker] hide() calling m_closedCb");
        m_closedCb();
        DebugLog::log("[platformpicker] hide() m_closedCb returned");
    } else {
        DebugLog::log("[platformpicker] hide() no m_closedCb set");
    }
}

void PlatformPickerScreen::wait() {
    for (auto& future : m_availabilityFutures)
        if (future.valid()) future.wait();
    for (auto& future : m_retiredAvailabilityFutures)
        if (future.valid()) future.wait();
    m_retiredAvailabilityFutures.clear();
}

nxui::Rect PlatformPickerScreen::containRect(const nxui::Texture& texture, const nxui::Rect& area) {
    if (!texture.valid()) return area;
    const float scale = std::min(area.width / texture.width(), area.height / texture.height());
    const float width = texture.width() * scale;
    const float height = texture.height() * scale;
    return {area.x + (area.width - width) * 0.5f, area.y + (area.height - height) * 0.5f,
            width, height};
}

void PlatformPickerScreen::onContentRender(nxui::Renderer& renderer) {
    if (!m_active.load(std::memory_order_acquire) || !m_theme) return;

    const auto& tuning = settings::debug::settingsGlassTuning();
    const bool needsBackdropRefresh = !m_backdropCacheValid
        || std::abs(m_cachedPreBlurRadius - tuning.preBlurRadius) > 0.001f
        || m_cachedBlurIterations != tuning.blurIterations;
    if (needsBackdropRefresh) {
        renderer.captureToOffscreenSharp();
        if (tuning.blurIterations > 0 && tuning.preBlurRadius > 0.001f) {
            renderer.applyBlur(tuning.preBlurRadius, tuning.blurIterations);
        }
        renderer.copyOffscreen(nxui::GpuDevice::OFF_SHARP_A, nxui::GpuDevice::OFF_SETTINGS);
        m_backdropCacheValid = true;
        m_cachedPreBlurRadius = tuning.preBlurRadius;
        m_cachedBlurIterations = tuning.blurIterations;
    }

    renderer.drawRect(rect(), nxui::Color(0.f, 0.f, 0.f, 0.50f));

    // Centered unified modal surface
    const nxui::Rect panel{56.f, 36.f, 1168.f, 648.f};

    nxui::LiquidGlassSettings savedGlass = renderer.liquidGlassSettings();
    auto& glass = renderer.liquidGlassSettings();
    glass.refractionIntensity = std::clamp(tuning.refractionIntensity, 0.0f, 1.5f);
    glass.blurIntensity = std::max(0.0f, tuning.shaderBlurIntensity);
    glass.noiseIntensity = 0.0f;
    glass.glowIntensity = std::max(0.0f, tuning.glowIntensity);
    glass.saturation = std::max(0.0f, tuning.saturation);
    glass.opacityMultiplier = 1.0f;
    glass.roughness = std::max(0.0f, tuning.roughness);
    glass.powerFactor = std::max(1.001f, tuning.powerFactor);

    const nxui::Color glassTint = m_theme->panelBase.withAlpha(
        m_theme->mode == nxui::ThemeMode::Dark
            ? std::clamp(tuning.tintAlphaDark, 0.0f, 1.0f)
            : std::clamp(tuning.tintAlphaLight, 0.0f, 1.0f));
    const nxui::Rect glassRect = panel.shrunk(std::max(0.0f, tuning.inset));
    const float glassRadius = std::max(12.0f, 24.f - std::max(0.0f, tuning.inset) * 0.5f);

    renderer.drawLiquidGlass(nxui::GpuDevice::OFF_SETTINGS, glassRect, glassRadius, glassTint, 1.f,
                             std::clamp(tuning.shade, 0.0f, 1.0f));

    const nxui::Color panelBorder = m_theme->panelBorder.withAlpha(
        m_theme->mode == nxui::ThemeMode::Dark ? 0.32f : 0.40f);
    const nxui::Color panelHighlight = m_theme->panelHighlight.withAlpha(0.12f);
    renderer.drawRoundedRectOutline(glassRect,
                                    panelBorder.withAlpha(std::clamp(panelBorder.a * 0.90f, 0.14f, 0.34f)),
                                    glassRadius, 1.2f);
    renderer.drawRoundedRectOutline(glassRect.shrunk(1.5f),
                                    panelHighlight.withAlpha(std::clamp(panelHighlight.a * 0.90f, 0.04f, 0.10f)),
                                    std::max(0.0f, glassRadius - 1.5f), 1.0f);
    renderer.liquidGlassSettings() = savedGlass;

    auto& i18n = nxui::I18n::instance();

    // Header
    if (m_font) {
        renderer.drawText(i18n.tr("platform_picker.title", "Original Platform"), {88.f, 66.f},
                          m_font, m_theme->textPrimary, 1.0f);
    }

    int completedCount = 0;
    int availableCount = 0;
    for (int i = 0; i < kPlatformCount; ++i) {
        if (m_platforms[(std::size_t)i].availability != Availability::Checking) {
            completedCount++;
            if (m_platforms[(std::size_t)i].availability == Availability::Available) {
                availableCount++;
            }
        }
    }

    if (m_smallFont) {
        renderer.drawText(m_title, {88.f, 102.f}, m_smallFont, m_theme->textSecondary, 0.82f);

        if (completedCount < kPlatformCount) {
            char statusBuf[64];
            std::snprintf(statusBuf, sizeof(statusBuf), "%s (%d/%d)",
                          i18n.tr("platform_picker.checking", "Checking...").c_str(),
                          completedCount, kPlatformCount);
            const nxui::Color pulseColor = m_theme->cursorNormal.withAlpha(0.7f + 0.3f * std::sin(m_spinner * 5.f));
            renderer.drawCircle({1040.f, 76.f}, 4.f, pulseColor, 16);
            renderer.drawText(statusBuf, {1054.f, 70.f}, m_smallFont, m_theme->textSecondary, 0.72f);
        } else if (availableCount > 0) {
            char availBuf[64];
            std::snprintf(availBuf, sizeof(availBuf), "%d %s",
                          availableCount, i18n.tr("platform_picker.available", "available").c_str());
            const nxui::Color greenColor(0.25f, 0.92f, 0.48f, 1.f);
            renderer.drawCircle({1040.f, 76.f}, 4.f, greenColor, 16);
            renderer.drawText(availBuf, {1054.f, 70.f}, m_smallFont, greenColor, 0.76f);
        }
    }

    // 5-column, 3-row clean card grid
    constexpr float cardW = 212.f;
    constexpr float cardH = 138.f;
    constexpr float startX = 82.f;
    constexpr float startY = 136.f;
    constexpr float gapX = 18.f;
    constexpr float gapY = 16.f;

    for (int i = 0; i < kPlatformCount; ++i) {
        const int col = i % kColumns;
        const int row = i / kColumns;
        const nxui::Rect card{startX + col * (cardW + gapX),
                              startY + row * (cardH + gapY), cardW, cardH};
        m_cardRects[(std::size_t)i] = card;
        const auto& platform = m_platforms[(std::size_t)i];

        const bool isFocused = (i == m_selected);
        const bool isAvailable = (platform.availability == Availability::Available);

        // Card base background (clean without redundant inner chips)
        nxui::Color cardBase = m_theme->panelBase.withAlpha(
            m_theme->mode == nxui::ThemeMode::Dark ? 0.28f : 0.85f);
        nxui::Color cardBorderColor = m_theme->panelBorder.withAlpha(
            m_theme->mode == nxui::ThemeMode::Dark ? 0.20f : 0.35f);
        float cardBorderWidth = 1.0f;

        if (isFocused) {
            cardBase = m_theme->cursorNormal.withAlpha(0.12f);
            cardBorderColor = m_theme->cursorNormal;
            cardBorderWidth = 2.5f;
        } else if (isAvailable) {
            cardBorderColor = nxui::Color(0.25f, 0.92f, 0.48f, 0.45f);
            cardBorderWidth = 1.2f;
        }

        renderer.drawRoundedRect(card, cardBase, 12.f);
        renderer.drawRoundedRectOutline(isFocused ? card.expanded(2.f) : card,
                                        cardBorderColor, 12.f, cardBorderWidth);

        // Console logo sitting cleanly on card surface
        const nxui::Rect logoArea{card.x + 20.f, card.y + 14.f, card.width - 40.f, 54.f};
        if (platform.texture.valid()) {
            nxui::Color logoTint = nxui::Color::white();
            if (m_theme->mode == nxui::ThemeMode::Light && platform.isWhiteIcon) {
                logoTint = m_theme->textPrimary;
            }
            renderer.drawTexture(&platform.texture, containRect(platform.texture, logoArea), logoTint);
        }

        // Platform name
        if (m_smallFont) {
            const std::string nameText = i18n.tr("platform_picker.name." + platform.slug, platform.label);
            const nxui::Color nameColor = isFocused ? m_theme->textPrimary
                                        : isAvailable ? m_theme->textPrimary
                                        : m_theme->textSecondary;
            // Center text horizontally in card
            const nxui::Vec2 textSize = m_smallFont->measure(nameText);
            const float textX = card.x + (card.width - textSize.x) * 0.5f;
            renderer.drawText(nameText, {textX, card.y + 78.f}, m_smallFont, nameColor, 0.78f);
        }

        // Availability indicator (discrete, avoids repeating No metadata on 14 cells)
        if (platform.availability == Availability::Available) {
            const nxui::Color green(0.25f, 0.92f, 0.48f, 1.f);
            const std::string availText = i18n.tr("platform_picker.available", "Available");
            if (m_smallFont) {
                const nxui::Vec2 sz = m_smallFont->measure(availText);
                const float totalW = sz.x * 0.65f + 14.f;
                const float startIndX = card.x + (card.width - totalW) * 0.5f;
                renderer.drawCircle({startIndX + 4.f, card.y + 115.f}, 3.5f, green, 16);
                renderer.drawText(availText, {startIndX + 14.f, card.y + 109.f}, m_smallFont, green, 0.65f);
            }
        } else if (platform.availability == Availability::Checking) {
            const nxui::Color pulseColor = m_theme->cursorNormal.withAlpha(0.6f + 0.4f * std::sin(m_spinner * 5.f));
            renderer.drawCircle({card.x + card.width * 0.5f, card.y + 115.f}, 3.f, pulseColor, 16);
        } else if (platform.availability == Availability::Error) {
            const nxui::Color amber(1.0f, 0.65f, 0.20f, 1.f);
            if (m_smallFont) {
                renderer.drawCircle({card.x + 36.f, card.y + 115.f}, 3.f, amber, 16);
                renderer.drawText(i18n.tr("platform_picker.network_error", "Network error"),
                                  {card.x + 46.f, card.y + 109.f}, m_smallFont, amber, 0.60f);
            }
        }
    }

    // Unified controller prompts footer
    if (m_smallFont) {
        const std::string confirmText = std::string("A  ") + i18n.tr("button.confirm", "Confirm");
        const std::string backText = std::string("B  ") + i18n.tr("button.back", "Back");
        renderer.drawText(confirmText, {960.f, 638.f}, m_smallFont, m_theme->textPrimary, 0.76f);
        renderer.drawText(backText, {1080.f, 638.f}, m_smallFont, m_theme->textSecondary, 0.76f);
    }
}

void PlatformPickerScreen::onContentUpdate(float dt) {
    if (!m_active.load(std::memory_order_acquire)) return;
    m_spinner += dt;
    for (auto& future : m_retiredAvailabilityFutures) {
        if (future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            future.get();
    }
    m_retiredAvailabilityFutures.erase(
        std::remove_if(m_retiredAvailabilityFutures.begin(), m_retiredAvailabilityFutures.end(),
                       [](const auto& future) { return !future.valid(); }),
        m_retiredAvailabilityFutures.end());
    for (std::size_t i = 0; i < m_availabilityFutures.size(); ++i) {
        auto& future = m_availabilityFutures[i];
        if (future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            future.get();
            if (m_active.load(std::memory_order_acquire)) {
                const Availability avail = m_availabilityResults[i]->load();
                m_platforms[i].availability = avail;
                if (avail == Availability::Available || avail == Availability::Unavailable) {
                    m_availabilityCache[m_title][i] = {avail, std::chrono::steady_clock::now()};
                }
            }
        }
    }
}

void PlatformPickerScreen::moveSelection(int dx, int dy) {
    if (dy > 0) {
        // Moving down
        if (m_selected < 5) {
            m_selected += 5;
        } else if (m_selected < 10) {
            if (m_selected == 9) {
                m_selected = 13;
            } else {
                m_selected += 5;
            }
        }
    } else if (dy < 0) {
        // Moving up
        if (m_selected >= 10) {
            if (m_selected == 13) {
                m_selected = 8;
            } else {
                m_selected -= 5;
            }
        } else if (m_selected >= 5) {
            m_selected -= 5;
        }
    }

    if (dx > 0) {
        if (m_selected == 4 || m_selected == 9 || m_selected == 13) {
            // Right edge clamp
        } else if (m_selected < kPlatformCount - 1) {
            m_selected++;
        }
    } else if (dx < 0) {
        if (m_selected == 0 || m_selected == 5 || m_selected == 10) {
            // Left edge clamp
        } else if (m_selected > 0) {
            m_selected--;
        }
    }
}

void PlatformPickerScreen::selectCurrent() {
    if (!m_active.load(std::memory_order_acquire)) return;
    if (m_selected < 0 || m_selected >= kPlatformCount) return;
    const auto& platform = m_platforms[(std::size_t)m_selected];
    if (m_selectedCb) m_selectedCb(platform.slug);
}

void PlatformPickerScreen::handleTouch(nxui::Input& input) {
    if (!m_active.load(std::memory_order_acquire) || !input.touchUp()) return;
    for (int i = 0; i < kPlatformCount; ++i) {
        if (!m_cardRects[(std::size_t)i].contains(input.touchX(), input.touchY())) continue;
        m_selected = i;
        selectCurrent();
        return;
    }
}
