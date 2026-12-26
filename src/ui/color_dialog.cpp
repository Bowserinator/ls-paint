#include "ui/color_dialog.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <utility>

#include "ui/defaults.hpp"
#include "ui/slint_converters.hpp"
#include "core/color.hpp"
#include "util/math.hpp"
#include "util/strings.hpp"

namespace lsp {

namespace {

void set_hsv(lsp_colors::EditColorsWindow& picker, const Hsv& hsv) {
    picker.set_hue(hsv.hue);
    picker.set_saturation(hsv.saturation);
    picker.set_value(hsv.value);
}

constexpr int kPercent = 100;

static_assert(kDefaultPalette.size() == kMaterialPalette.size());

}  // namespace

ColorDialogController::ColorDialogController(AppWindow& window, std::function<void()> on_colors_changed)
    : m_window(window), m_on_colors_changed(std::move(on_colors_changed)) {}

void ColorDialogController::init_palette() {
    m_palette = std::make_shared<slint::VectorModel<slint::Color>>();
    for (std::size_t i = 0; i < kDefaultPalette.size() + kCustomColorSlots; ++i)
        m_palette->push_back(kWhiteColor);
    show_presets();
    m_window.global<UserState>().set_color_palette(m_palette);
}

void ColorDialogController::show_presets() {
    if (!m_palette) return;
    const auto& presets = m_material_palette ? kMaterialPalette : kDefaultPalette;
    for (std::size_t i = 0; i < presets.size(); ++i)
        m_palette->set_row_data(i, slint::Color::from_rgb_uint8(presets[i].r, presets[i].g, presets[i].b));
}

void ColorDialogController::set_material_palette(bool material) {
    m_material_palette = material;
    show_presets();
}

void ColorDialogController::set_palette_color(int index, const slint::Color& color) {
    if (!m_palette || index < 0 || index >= static_cast<int>(m_palette->row_count())) return;
    m_palette->set_row_data(static_cast<std::size_t>(index), color);
    if (index >= static_cast<int>(kDefaultPalette.size())) m_dirty = true;
}

void ColorDialogController::set_dark_mode(bool dark) {
    m_dark_mode = dark;
    if (m_color_window) (*m_color_window)->set_dark_mode(dark);
}

std::vector<std::string> ColorDialogController::palette_custom_strings() const {
    std::vector<std::string> customs;
    if (!m_palette) return customs;
    for (std::size_t i = 0; i < kCustomColorSlots; ++i) {
        const std::optional<slint::Color> color = m_palette->row_data(kDefaultPalette.size() + i);
        customs.push_back(color_text(color.value_or(kWhiteColor)));
    }
    return customs;
}

std::vector<std::string> ColorDialogController::dialog_custom_strings() const {
    std::vector<std::string> out;
    if (m_dialog_customs) {
        for (int i = 0; i < kDialogCustomColorSlots; ++i) {
            const std::optional<slint::Color> color =
                m_dialog_customs->row_data(static_cast<std::size_t>(i));
            out.push_back(color_text(color.value_or(kWhiteColor)));
        }
    } else {
        for (const slint::Color& color : m_dialog_customs_stored) out.push_back(color_text(color));
    }
    return out;
}

void ColorDialogController::apply_stored_palette_customs(std::span<const std::string> entries) {
    if (!m_palette) return;
    for (std::size_t i = 0; i < entries.size() && i < kCustomColorSlots; ++i) {
        if (const std::optional<slint::Color> color = color_from_text(entries[i]))
            m_palette->set_row_data(kDefaultPalette.size() + i, *color);
    }
}

void ColorDialogController::apply_stored_dialog_customs(std::span<const std::string> entries) {
    m_dialog_customs_stored.clear();
    for (const std::string& entry : entries) {
        if (m_dialog_customs_stored.size() >= kDialogCustomColorSlots) break;
        if (const std::optional<slint::Color> color = color_from_text(entry))
            m_dialog_customs_stored.push_back(*color);
    }
}

void ColorDialogController::seed_dialog_customs() {
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    m_dialog_customs = std::make_shared<slint::VectorModel<slint::Color>>();
    for (int i = 0; i < kDialogCustomColorSlots; ++i) {
        slint::Color color = kWhiteColor;
        if (i < static_cast<int>(m_dialog_customs_stored.size())) {
            color = m_dialog_customs_stored[static_cast<std::size_t>(i)];
        } else if (i < kCustomColorSlots && m_palette) {
            const std::size_t row = kDefaultPalette.size() + static_cast<std::size_t>(i);
            if (const std::optional<slint::Color> stored = m_palette->row_data(row)) color = *stored;
        }
        m_dialog_customs->push_back(color);
    }
    dlg->set_custom_colors(m_dialog_customs);
}

void ColorDialogController::write_dialog_custom(int index, const slint::Color& color) {
    if (!m_dialog_customs || index < 0 || index >= kDialogCustomColorSlots) return;
    m_dialog_customs->set_row_data(static_cast<std::size_t>(index), color);
    if (static_cast<std::size_t>(index) < m_dialog_customs_stored.size())
        m_dialog_customs_stored[static_cast<std::size_t>(index)] = color;
    m_dirty = true;
}

void ColorDialogController::rotate_strip(const slint::Color& color) {
    if (!m_palette) return;
    for (int i = kCustomColorSlots - 1; i > 0; --i) {
        const std::size_t prev = kDefaultPalette.size() + static_cast<std::size_t>(i - 1);
        set_palette_color(static_cast<int>(kDefaultPalette.size()) + i,
                          m_palette->row_data(prev).value_or(kWhiteColor));
    }
    set_palette_color(static_cast<int>(kDefaultPalette.size()), color);
}

void ColorDialogController::ensure_window() {
    if (m_color_window) return;
    m_color_window = lsp_colors::EditColorsWindow::create();
    (*m_color_window)->set_dark_mode(m_dark_mode);
    (*m_color_window)->set_rtl(m_window.get_rtl());
    lsp_colors::EditColorsWindow& dlg = **m_color_window;
    seed_dialog_customs();
    dlg.on_accepted([this] { do_accepted(); });
    dlg.on_cancelled([this] { close(); });
    dlg.on_add_custom([this] { do_add_custom(); });
    dlg.on_basic_picked([this](const slint::Color& color) { do_basic_picked(color); });
    dlg.on_custom_picked([this](const slint::Color& color, int index) { do_custom_picked(color, index); });
    dlg.on_ring_picked([this](float x, float y) { do_ring_picked(x, y); });
    dlg.on_square_picked([this](float x, float y) { do_square_picked(x, y); });
    dlg.on_color_entered([this](const slint::SharedString& text) { do_entered(text); });
    dlg.on_hex_edited([this](const slint::SharedString& text) { do_hex_edited(text); });
}

lsp_colors::EditColorsWindow* ColorDialogController::picker() {
    return m_color_window ? &**m_color_window : nullptr;
}

lsp_colors::EditColorsWindow& ColorDialogController::window() {
    ensure_window();
    return **m_color_window;
}

bool ColorDialogController::is_open() const noexcept { return is_shown(m_color_window); }

void ColorDialogController::open() {
    ensure_window();
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    const auto& state = m_window.global<UserState>();
    const slint::Color active =
        state.get_color_idx() == 0 ? state.get_primary_color() : state.get_secondary_color();
    set_hsv(*dlg, hsv_from_rgb(to_rgba(active)));
    push_dialog();
    (*m_color_window)->show();
    center_dialog(m_window, (*m_color_window)->window());
}

void ColorDialogController::push_dialog() {
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    const Hsv hsv{wrap_hue(dlg->get_hue()), std::clamp(dlg->get_saturation(), 0.0f, 1.0f),
                  std::clamp(dlg->get_value(), 0.0f, 1.0f)};
    const Rgba8 color = rgb_from_hsv(hsv);
    const Rgba8 hue_color = rgb_from_hsv(Hsv{hsv.hue, 1.0f, 1.0f});
    set_hsv(*dlg, hsv);
    dlg->set_current(to_slint(color));
    dlg->set_hue_color(to_slint(hue_color));
    dlg->set_red_text(slint::SharedString(std::to_string(color.r)));
    dlg->set_green_text(slint::SharedString(std::to_string(color.g)));
    dlg->set_blue_text(slint::SharedString(std::to_string(color.b)));
    dlg->set_hex_text(slint::SharedString(uppered(to_hex(color).substr(1))));
    dlg->set_hue_text(slint::SharedString(std::to_string(round_to_int(hsv.hue))));
    dlg->set_sat_text(slint::SharedString(std::to_string(round_to_int(hsv.saturation * kPercent))));
    dlg->set_lum_text(slint::SharedString(std::to_string(round_to_int(hsv.value * kPercent))));
}

void ColorDialogController::do_accepted() {
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    auto& state = m_window.global<UserState>();
    if (state.get_color_idx() == 0)
        state.set_primary_color(dlg->get_current());
    else
        state.set_secondary_color(dlg->get_current());
    const int slot = std::clamp(dlg->get_custom_index(), 0, kDialogCustomColorSlots - 1);
    if (m_dialog_customs) {
        if (const std::optional<slint::Color> chosen = m_dialog_customs->row_data(static_cast<std::size_t>(slot)))
            rotate_strip(*chosen);
    }
    close();
    if (m_on_colors_changed) m_on_colors_changed();
}

void ColorDialogController::close() { hide_dialog(m_window, m_color_window); }

void ColorDialogController::do_add_custom() {
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    const int slot = std::clamp(dlg->get_custom_index(), 0, kDialogCustomColorSlots - 1);
    write_dialog_custom(slot, dlg->get_current());
    dlg->set_custom_index((slot + 1) % kDialogCustomColorSlots);
}

void ColorDialogController::do_basic_picked(const slint::Color& color) {
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    set_hsv(*dlg, hsv_from_rgb(to_rgba(color)));
    push_dialog();
}

void ColorDialogController::do_custom_picked(const slint::Color& color, int index) {
    if (lsp_colors::EditColorsWindow* dlg = picker())
        dlg->set_custom_index(std::clamp(index, 0, kDialogCustomColorSlots - 1));
    do_basic_picked(color);
}

void ColorDialogController::do_ring_picked(float x, float y) {
    const float dx = x - 0.5f;
    const float dy = y - 0.5f;
    if (dx == 0.0f && dy == 0.0f) return;
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    dlg->set_hue(wrap_hue(degrees_from_radians(std::atan2(dx, -dy))));
    push_dialog();
}

void ColorDialogController::do_square_picked(float x, float y) {
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    dlg->set_saturation(std::clamp(x, 0.0f, 1.0f));
    dlg->set_value(std::clamp(1.0f - y, 0.0f, 1.0f));
    push_dialog();
}

void ColorDialogController::do_entered(const slint::SharedString& text) {
    lsp_colors::EditColorsWindow* dlg = picker();
    if (!dlg) return;
    const std::optional<Rgba8> parsed = parse_color(std::string_view(text));
    if (!parsed) {
        push_dialog();
        return;
    }
    set_hsv(*dlg, hsv_from_rgb(*parsed));
    push_dialog();
}

void ColorDialogController::do_hex_edited(const slint::SharedString& text) {
    const std::string cleaned = clean_hex_entry(std::string_view(text));
    if (cleaned != std::string_view(text)) {
        if (lsp_colors::EditColorsWindow* dlg = picker()) dlg->set_hex_text(slint::SharedString(cleaned));
    }
    if (cleaned.size() == kLongHexDigits && parse_color(cleaned))
        do_entered(slint::SharedString(cleaned));
}

}  // namespace lsp
