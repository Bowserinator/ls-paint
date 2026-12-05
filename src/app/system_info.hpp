#pragma once

#include <string>

namespace lsp {

// Writes what is known about the machine and its graphics to stderr.
void log_system_info();

// Whether the graphics driver offers the OpenGL the canvas needs. When it does
// not, the reason is stored in `reason`.
[[nodiscard]] bool opengl_available(std::string* reason);

}  // namespace lsp
