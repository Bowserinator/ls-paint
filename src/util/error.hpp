#pragma once

#include <expected>
#include <string>
#include <utility>

namespace lsp {

enum class ErrorCode {
    InvalidArgument,
    NotFound,
    Unsupported,
    Unavailable,
    IoFailed,
    Corrupt,
    TooLarge,
};

// Why an operation did not work. `detail` is for the log and for people; no
// caller reads it to decide what to do.
struct Error {
    ErrorCode code = ErrorCode::IoFailed;
    std::string detail;
};

template <typename T>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> fail(ErrorCode code, std::string detail = {}) {
    return std::unexpected<Error>(Error{code, std::move(detail)});
}

}  // namespace lsp
