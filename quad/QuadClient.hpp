#pragma once

#include <cstdint>
#include <optional>

namespace uevr::quadview {
class Journal;

// Only the fixed-focus controls. Do not manufacture tracked settings, enable
// Turbo or write defaults over layer state when the panel opens.
struct LayerOptions {
    float wide{}, focus{}, horizontal{}, vertical{}, offset{}, sharpening{};
    bool tint{};
    bool operator==(const LayerOptions&) const = default;
    bool valid() const {
        // Closed intervals also reject NaN. Limit this pilot to 2x density.
        return wide >= .1f && wide <= 2.f && focus >= .1f && focus <= 2.f &&
            horizontal >= .1f && horizontal <= .9f && vertical >= .1f && vertical <= .9f &&
            offset >= -.5f && offset <= .5f && sharpening >= 0.f && sharpening <= 1.f;
    }
    bool resizes(const LayerOptions& previous) const {
        return wide != previous.wide || focus != previous.focus ||
            horizontal != previous.horizontal || vertical != previous.vertical;
    }
};

enum class LayerResult { idle, unavailable, stale, unsupported, no_space, requested, sent, busy };
struct LayerPanel {
    uint64_t epoch{};
    std::optional<LayerOptions> prior;
    LayerOptions edit{};
    LayerResult result{};
    uint64_t last_update{};
};

// One client per explicit user action. Re-read on Apply so a changed owner or
// another writer cannot silently turn an old draft into new layer settings.
template<class Settings, class Details, class Client, class Fits>
LayerResult transact(Client& client, LayerPanel& panel, bool write, bool resize_enabled, Fits&& fits) {
    Settings current{};
    if (!client.getSettings(current)) { return LayerResult::unavailable; }
    const LayerOptions actual{current.peripheralMultiplier, current.focusMultiplier,
        current.horizontalFixedSection, current.verticalFixedSection, current.verticalFixedOffset,
        current.sharpenFocusView, current.debugFocusView};
    if (!actual.valid() ||
        !(current.horizontalFocusSection >= .1f && current.horizontalFocusSection <= .9f &&
          current.verticalFocusSection >= .1f && current.verticalFocusSection <= .9f &&
          current.verticalFocusOffset >= -.5f && current.verticalFocusOffset <= .5f)) {
        return LayerResult::unavailable;
    }
    if (!write) {
        panel.prior = panel.edit = actual;
        return LayerResult::idle;
    }
    if (!panel.prior || *panel.prior != actual) { return LayerResult::stale; }
    const auto& draft = panel.edit;
    if (!draft.valid()) { return LayerResult::unsupported; }
    if (draft == actual) { return LayerResult::idle; }
    const bool resize = draft.resizes(actual);
    if (resize && !resize_enabled) { return LayerResult::unsupported; }
    current.peripheralMultiplier = draft.wide;
    current.focusMultiplier = draft.focus;
    current.horizontalFixedSection = draft.horizontal;
    current.verticalFixedSection = draft.vertical;
    current.verticalFixedOffset = draft.offset;
    current.sharpenFocusView = draft.sharpening;
    current.debugFocusView = draft.tint;
    if (resize) {
        Details info{};
        if (!client.getDetails(current, info)) { return LayerResult::unavailable; }
        if (!fits(info)) { return LayerResult::no_space; }
    }
    if (!client.setSettings(current)) { return LayerResult::unavailable; }
    panel.prior = draft;
    return resize ? LayerResult::requested : LayerResult::sent;
}

LayerResult layer_settings(LayerPanel& panel, bool write, bool resize_enabled, const Journal& journal);
} // namespace uevr::quadview
