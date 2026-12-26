#pragma once

// Every setting the application keeps: its name in the store, and the value it
// has when nothing is stored.

#include <string>
#include <string_view>
#include <vector>

namespace lsp {

template <typename T>
struct Setting {
    std::string_view key;
    T fallback{};
};

namespace settings {

inline const Setting<int> window_x{"window_x"};
inline const Setting<int> window_y{"window_y"};
inline const Setting<int> window_width{"window_width"};
inline const Setting<int> window_height{"window_height"};
inline const Setting<bool> window_maximized{"window_maximized"};
inline const Setting<bool> keep_transparency{"keep_transparency"};
inline const Setting<bool> show_brush_size_sliders{"show_brush_size_sliders"};
inline const Setting<bool> show_circle_color_picker{"show_circle_color_picker"};
inline const Setting<bool> dark_mode{"dark_mode"};
inline const Setting<bool> material_palette{"material_palette"};
inline const Setting<int> floating_wheel_right{"floating_wheel_right"};
inline const Setting<int> floating_wheel_bottom{"floating_wheel_bottom"};
inline const Setting<int> floating_wheel_size{"floating_wheel_size"};
inline const Setting<bool> show_rulers{"show_rulers"};
inline const Setting<bool> show_gridlines{"show_gridlines"};
inline const Setting<bool> show_status_bar{"show_status_bar", true};
inline const Setting<bool> show_ribbon{"show_ribbon", true};
inline const Setting<std::string> font_family{"font_family"};
inline const Setting<std::vector<std::string>> recent_files{"recent_files"};
inline const Setting<std::vector<std::string>> palette_customs{"palette_customs"};
inline const Setting<std::vector<std::string>> dialog_customs{"dialog_customs"};
inline const Setting<std::string> last_directory{"last_directory"};
inline const Setting<std::string> brush_kind{"brush_kind"};

}  // namespace settings

}  // namespace lsp
