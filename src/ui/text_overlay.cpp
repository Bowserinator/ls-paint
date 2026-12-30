#include "ui/text_overlay.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "platform/font_catalog.hpp"
#include "render/slint_bridge.hpp"
#include "drawing/tools/text_tool.hpp"
#include "ui/slint_converters.hpp"
#include "util/strings.hpp"

namespace lsp {
namespace {

constexpr int kMinFontSize = 1;
constexpr int kMaxFontSize = 9999;

float sanitized_font_size(std::string_view text, float previous) {
    text = trimmed(text);
    const bool negative = text.starts_with('-');
    const std::string_view digits = negative ? text.substr(1) : text;
    if (digits.empty() || !std::ranges::all_of(digits, [](char c) { return c >= '0' && c <= '9'; })) return previous;
    const std::optional<int> value = parse_int(text);
    // Digits too long for an int are still a number, only a very large one.
    const int number = value.value_or(negative ? kMinFontSize : kMaxFontSize);
    return static_cast<float>(std::clamp(number, kMinFontSize, kMaxFontSize));
}

}  // namespace

TextOverlayController::TextOverlayController(AppWindow& window, AppController& controller, Diagnostics diagnostics,
                                             std::function<void()> on_refresh)
    : m_window(window),
      m_controller(controller),
      m_diagnostics(diagnostics),
      m_on_refresh(std::move(on_refresh)) {

    m_window.global<UserState>().on_commit_text([this](const slint::SharedString& text) {
        commit_text(std::string(text));
    });
    m_window.global<UserState>().on_cancel_text([this] { cancel_text(); });
    m_window.global<UserState>().on_measure_text([this](const slint::SharedString& text) {
        publish_preview(std::string_view(text));
    });
    m_window.global<FontStyle>().on_toggle_style([this](EFontToggle toggle) { toggle_style(toggle); });
    m_window.global<TextOverlay>().on_recolor([this](const slint::Color& color) { recolor_text(color); });
    m_window.global<TextOverlay>().on_edge_left([this] { edge_left(); });
    m_window.global<FontStyle>().on_filter_families([this](const slint::SharedString& query) {
        publish_font_families(std::string_view(query));
    });
    m_window.global<FontStyle>().on_sanitize_size([](const slint::SharedString& text, float previous) {
        return sanitized_font_size(std::string_view(text), previous);
    });
    m_window.global<FontStyle>().on_family_changed([this] {
        ensure_preview_scale(std::string_view(m_window.global<FontStyle>().get_family()));
    });
}

void TextOverlayController::ensure_preview_scale(std::string_view family) {
    if (m_preview_scale_family == family) return;
    m_preview_scale_family = std::string(family);
    m_window.global<FontStyle>().set_preview_scale(text_preview_scale(family));
}

void TextOverlayController::publish_font_families(std::string_view query) {
    if (!m_families_loaded) {
        m_font_families = text_font_families();
        m_families_loaded = true;
    }
    const std::string needle = font_family_key(query);
    auto families = std::make_shared<slint::VectorModel<slint::SharedString>>();
    for (const std::string& family : m_font_families) {
        if (!needle.empty() && font_family_key(family).find(needle) == std::string::npos) continue;
        families->push_back(slint::SharedString(family));
    }
    m_window.global<FontStyle>().set_families(families);
}

void TextOverlayController::sync_font_style() {
    const auto& style = m_window.global<FontStyle>();
    TextOptions& options = m_controller.text_options();
    options.family = std::string(style.get_family());
    options.size = style.get_size();
    options.bold = style.get_bold();
    options.italic = style.get_italic();
    options.underline = style.get_underline();
    options.strikethrough = style.get_strike();
    options.opaque_background = style.get_opaque_background();
    options.background = to_rgba(m_window.global<UserState>().get_secondary_color());
}

bool TextOverlayController::text_open() const noexcept {
    const TextTool* tool = m_controller.text_tool();
    return tool != nullptr && tool->overlay().visible;
}

bool TextOverlayController::grabs(Point2f position, float zoom) const noexcept {
    const TextTool* tool = m_controller.text_tool();
    return tool != nullptr && text_box_grabs(tool->overlay(), position, zoom);
}

void TextOverlayController::update_overlay() {
    const TextTool* tool = m_controller.text_tool();
    const TextOverlayState& text = tool != nullptr ? tool->overlay() : TextOverlayState{};
    auto& text_box = m_window.global<TextOverlay>();
    if (!text.visible && !m_text_was_visible) return;
    if (text.visible) ensure_preview_scale(std::string_view(m_window.global<FontStyle>().get_family()));
    if (text_box.get_visible() != text.visible) text_box.set_visible(text.visible);
    if (text.visible && !m_text_was_visible) text_box.set_content(slint::SharedString());
    m_text_was_visible = text.visible;
    text_box.set_x(text.origin.x);
    text_box.set_y(text.origin.y);
    text_box.set_color(to_slint(text.color));
    publish_preview(text.visible ? std::string_view(text_box.get_content()) : std::string_view{});
}

void TextOverlayController::publish_preview(std::string_view text) {
    TextTool* tool = m_controller.text_tool();
    if (tool == nullptr) return;
    sync_font_style();
    const TextOptions& options = m_controller.text_options();
    TextOverlayState& box = tool->overlay();
    const Rgba8 color = box.color;
    auto& overlay = m_window.global<TextOverlay>();
    const int cursor = overlay.get_cursor();
    const ByteRange selection{static_cast<std::size_t>(std::max(overlay.get_selection_start(), 0)),
                              static_cast<std::size_t>(std::max(overlay.get_selection_end(), 0))};

    const TextStyle typing{options.bold, options.italic, options.underline, options.strikethrough, box.color};
    if (text != m_text_last) {
        box.styles = restyled_after_edit(m_text_last, text, box.styles, typing,
                                         static_cast<std::size_t>(std::max(cursor, 0)));
        m_text_last = std::string(text);
    }
    box.styles.resize(text.size(), typing);
    show_text_style();
    if (!box.sized) {
        box.width = std::max(m_text_auto_width, static_cast<float>(kMinTextBoxSize));
        box.height = std::max(m_text_auto_height, static_cast<float>(kMinTextBoxSize));
    }
    overlay.set_box_width(box.width);
    overlay.set_box_height(box.height);
    overlay.set_sized(box.sized);

    const bool dark = m_window.get_dark_mode();
    std::string key = options.family;
    key += '|' + std::to_string(options.size) + '|' + std::to_string(cursor);
    key += '|' + std::to_string(selection.begin) + ',' + std::to_string(selection.end);
    key += options.bold ? 'b' : '-';
    key += options.italic ? 'i' : '-';
    key += options.underline ? 'u' : '-';
    key += options.strikethrough ? 's' : '-';
    key += options.opaque_background ? 'o' : '-';
    key += dark ? 'd' : '-';
    key += '|' + std::to_string(color.r) + ',' + std::to_string(color.g) + ',' + std::to_string(color.b) + ',' +
           std::to_string(color.a);
    key += '|' + std::to_string(options.background.r) + ',' + std::to_string(options.background.g) + ',' +
           std::to_string(options.background.b) + ',' + std::to_string(options.background.a);
    key += '|';
    key += text;
    key += '|';
    for (const TextStyle& style : box.styles) {
        key += static_cast<char>('0' + (style.bold ? 1 : 0) + (style.italic ? 2 : 0) + (style.underline ? 4 : 0) +
                                 (style.strikethrough ? 8 : 0));
        key += {static_cast<char>(style.color.r), static_cast<char>(style.color.g),
                static_cast<char>(style.color.b), static_cast<char>(style.color.a)};
    }
    if (key == m_text_preview_key) return;
    m_text_preview_key = std::move(key);

    const TextPreview preview = render_text_preview(text, options, color, box.styles, selection,
                                                    dark ? kTextSelectionDark : kTextSelectionLight);
    overlay.set_preview(preview.pixels.width() > 0 ? image_from(preview.pixels, m_diagnostics) : slint::Image());
    overlay.set_preview_margin(static_cast<float>(preview.margin));
    m_text_auto_width = static_cast<float>(preview.width);
    m_text_auto_height = static_cast<float>(preview.height);
    overlay.set_text_width(m_text_auto_width);
    overlay.set_text_height(m_text_auto_height);
    if (!box.sized) {
        box.width = std::max(m_text_auto_width, static_cast<float>(kMinTextBoxSize));
        box.height = std::max(m_text_auto_height, static_cast<float>(kMinTextBoxSize));
        overlay.set_box_width(box.width);
        overlay.set_box_height(box.height);
    }

    const TextCaret caret = text_caret(text, static_cast<std::size_t>(std::max(cursor, 0)), options);
    overlay.set_caret_x(static_cast<float>(caret.x));
    overlay.set_caret_y(static_cast<float>(caret.y));
    overlay.set_caret_height(static_cast<float>(caret.height));
}

void TextOverlayController::commit_text(const std::string& text) {
    if (!text_open()) return;
    publish_preview(text);
    const TextOverlayState state = m_controller.text_tool()->overlay();
    m_controller.input().deactivate(ToolId::Text);
    if (text.empty()) {
        report_cancelled();
    } else {
        sync_font_style();
        m_controller.commit_text(state.origin, text, state.color,
                                 state.sized ? std::optional<RectI>(text_box_bounds(state)) : std::nullopt,
                                 state.styles);
    }
    if (m_on_refresh) m_on_refresh();
}

void TextOverlayController::cancel_text() {
    if (!text_open()) return;
    m_controller.input().deactivate(ToolId::Text);
    m_window.global<TextOverlay>().set_content(slint::SharedString());
    report_cancelled();
    if (m_on_refresh) m_on_refresh();
}

void TextOverlayController::report_cancelled() {
    auto& overlay = m_window.global<TextOverlay>();
    overlay.set_cancel_count(overlay.get_cancel_count() + 1);
}

std::pair<std::size_t, std::size_t> TextOverlayController::text_selection() const {
    const TextTool* tool = m_controller.text_tool();
    if (tool == nullptr) return {0, 0};
    const auto& overlay = m_window.global<TextOverlay>();
    const std::size_t size = tool->overlay().styles.size();
    const std::size_t begin = std::min(static_cast<std::size_t>(std::max(overlay.get_selection_start(), 0)), size);
    const std::size_t end = std::min(static_cast<std::size_t>(std::max(overlay.get_selection_end(), 0)), size);
    return {begin, std::max(begin, end)};
}

void TextOverlayController::toggle_style(EFontToggle toggle) {
    auto& font = m_window.global<FontStyle>();
    bool TextStyle::*member = &TextStyle::bold;
    bool shown = font.get_bold();
    switch (toggle) {
        case EFontToggle::BOLD: break;
        case EFontToggle::ITALIC:
            member = &TextStyle::italic;
            shown = font.get_italic();
            break;
        case EFontToggle::UNDERLINE:
            member = &TextStyle::underline;
            shown = font.get_underline();
            break;
        case EFontToggle::STRIKE:
            member = &TextStyle::strikethrough;
            shown = font.get_strike();
            break;
    }

    bool value = !shown;
    if (text_open()) {
        publish_preview(std::string_view(m_window.global<TextOverlay>().get_content()));
        std::vector<TextStyle>& styles = m_controller.text_tool()->overlay().styles;
        auto [begin, end] = text_selection();
        const bool selected = begin < end;
        if (!selected) {
            begin = 0;
            end = styles.size();
        }
        if (selected) {
            value = !std::all_of(styles.begin() + static_cast<std::ptrdiff_t>(begin),
                                 styles.begin() + static_cast<std::ptrdiff_t>(end),
                                 [member](const TextStyle& style) { return style.*member; });
        }
        for (std::size_t i = begin; i < end; ++i) styles[i].*member = value;
    }

    switch (toggle) {
        case EFontToggle::BOLD: font.set_bold(value); break;
        case EFontToggle::ITALIC: font.set_italic(value); break;
        case EFontToggle::UNDERLINE: font.set_underline(value); break;
        case EFontToggle::STRIKE: font.set_strike(value); break;
    }
    if (m_on_refresh) m_on_refresh();
}

void TextOverlayController::recolor_text(const slint::Color& color) {
    if (!text_open()) return;
    publish_preview(std::string_view(m_window.global<TextOverlay>().get_content()));
    TextOverlayState& box = m_controller.text_tool()->overlay();
    auto [begin, end] = text_selection();
    if (begin == end) {
        begin = 0;
        end = box.styles.size();
    }
    const Rgba8 ink = to_rgba(color);
    for (std::size_t i = begin; i < end; ++i) box.styles[i].color = ink;
    box.color = ink;
    if (m_on_refresh) m_on_refresh();
}

void TextOverlayController::edge_left() {
    if (m_controller.input().active()) return;
    if (TextTool* tool = m_controller.text_tool()) tool->clear_hover();
    if (m_on_refresh) m_on_refresh();
}

void TextOverlayController::show_text_style() {
    TextTool* tool = m_controller.text_tool();
    if (tool == nullptr) return;
    TextOverlayState& box = tool->overlay();
    if (!box.visible || box.styles.empty()) return;
    auto& font = m_window.global<FontStyle>();
    const auto [begin, end] = text_selection();
    if (begin < end) {
        const auto first = box.styles.begin() + static_cast<std::ptrdiff_t>(begin);
        const auto last = box.styles.begin() + static_cast<std::ptrdiff_t>(end);
        const auto all = [first, last](bool TextStyle::*member) {
            return std::all_of(first, last, [member](const TextStyle& style) { return style.*member; });
        };
        font.set_bold(all(&TextStyle::bold));
        font.set_italic(all(&TextStyle::italic));
        font.set_underline(all(&TextStyle::underline));
        font.set_strike(all(&TextStyle::strikethrough));
        return;
    }
    const std::size_t caret = static_cast<std::size_t>(std::max(m_window.global<TextOverlay>().get_cursor(), 0));
    if (caret == 0 || caret > box.styles.size()) return;
    const TextStyle& before = box.styles[caret - 1];
    font.set_bold(before.bold);
    font.set_italic(before.italic);
    font.set_underline(before.underline);
    font.set_strike(before.strikethrough);
    box.color = before.color;
}

}  // namespace lsp
