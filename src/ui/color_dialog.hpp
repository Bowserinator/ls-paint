#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <slint.h>

#include "appwindow.h"
#include "edit-colors-window.h"

namespace lsp {

// Manages the ribbon custom palette strip and the Edit Colors dialog window.
class ColorDialogController {
public:
    ColorDialogController(AppWindow& window, std::function<void()> on_colors_changed);

    void init_palette();
    void set_palette_color(int index, const slint::Color& color);
    // Switches the preset colors, keeping the custom ones.
    void set_material_palette(bool material);
    void open();
    void set_dark_mode(bool dark);

    [[nodiscard]] lsp_colors::EditColorsWindow& window();
    [[nodiscard]] bool is_open() const noexcept;

    [[nodiscard]] std::vector<std::string> palette_custom_strings() const;
    [[nodiscard]] std::vector<std::string> dialog_custom_strings() const;
    void apply_stored_palette_customs(std::span<const std::string> entries);
    void apply_stored_dialog_customs(std::span<const std::string> entries);

    [[nodiscard]] bool dirty() const noexcept { return m_dirty; }
    void clear_dirty() noexcept { m_dirty = false; }

private:
    void ensure_window();
    [[nodiscard]] lsp_colors::EditColorsWindow* picker();
    // Writes the chosen preset colors into the palette.
    void show_presets();
    void seed_dialog_customs();
    void write_dialog_custom(int index, const slint::Color& color);
    void rotate_strip(const slint::Color& color);
    void push_dialog();
    void do_accepted();
    void close();
    void do_add_custom();
    void do_basic_picked(const slint::Color& color);
    void do_custom_picked(const slint::Color& color, int index);
    void do_ring_picked(float x, float y);
    void do_square_picked(float x, float y);
    void do_entered(const slint::SharedString& text);
    void do_hex_edited(const slint::SharedString& text);

    AppWindow& m_window;
    std::function<void()> m_on_colors_changed;
    std::shared_ptr<slint::VectorModel<slint::Color>> m_palette;
    bool m_material_palette = false;
    std::optional<slint::ComponentHandle<lsp_colors::EditColorsWindow>> m_color_window;
    std::shared_ptr<slint::VectorModel<slint::Color>> m_dialog_customs;
    std::vector<slint::Color> m_dialog_customs_stored;
    bool m_dark_mode = false;
    bool m_dirty = false;
};

}  // namespace lsp
