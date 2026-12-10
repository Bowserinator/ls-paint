#pragma once

#include <string>

namespace lsp {

// What the environment asks of this run, read once at start-up.
struct RuntimeOptions {
    // The canvas engine to use: "auto", or the name of one.
    std::string engine = "auto";

    // Whether the interface counts its work and logs it once a second.
    bool trace = false;
    // Whether the on-screen debug panel is shown.
    bool debug = false;

    // Whether the canvas may be drawn by the graphics card.
    [[nodiscard]] bool wants_card() const noexcept { return engine != "cpu"; }
};

[[nodiscard]] RuntimeOptions read_runtime_options();

}  // namespace lsp
