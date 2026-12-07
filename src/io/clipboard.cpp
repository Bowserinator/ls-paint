#include "io/clipboard.hpp"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

#include "config.hpp"
#include "io/document_io.hpp"
#include "utils/env.hpp"

#include <clip.h>

namespace lsp {
namespace {

using namespace std::chrono_literals;

// The most bytes read from the clipboard in one go.
constexpr std::size_t kMaxClipboardBytes = 256u * kBytesPerMiB;
// How long a program is given to answer before it is given up on.
constexpr std::chrono::milliseconds kListTimeout = 1000ms;
constexpr std::chrono::milliseconds kReadTimeout = 5000ms;
// How long an answer about what the clipboard holds is trusted.
constexpr std::chrono::milliseconds kTypesFreshFor = 300ms;
// How long the writer is given to finish at shutdown.
constexpr std::chrono::milliseconds kWriteGrace = 3000ms;

#if !defined(_WIN32)
// Runs `argv` directly, with no shell, and returns what it printed. Nothing
// comes back when it fails, runs past `timeout`, or prints more than the
// limit, in which case `too_large` is set. A program that is cut off is killed.
std::optional<std::string> run_capture(const std::vector<std::string>& argv, std::chrono::milliseconds timeout,
                                       bool* too_large = nullptr) {
    int fds[2];
    if (pipe(fds) != 0) return std::nullopt;
    for (int fd : fds) fcntl(fd, F_SETFD, FD_CLOEXEC);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    std::vector<char*> args;
    for (const std::string& argument : argv) args.push_back(const_cast<char*>(argument.c_str()));
    args.push_back(nullptr);

    pid_t child = 0;
    const int spawned = posix_spawnp(&child, args[0], &actions, nullptr, args.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fds[1]);
    if (spawned != 0) {
        close(fds[0]);
        return std::nullopt;
    }

    std::string output;
    bool cut_off = false;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    char buffer[8192];
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            cut_off = true;
            break;
        }
        pollfd waiting{fds[0], POLLIN, 0};
        const int ready = poll(&waiting, 1, static_cast<int>(left.count()));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) {
            cut_off = true;
            break;
        }
        const ssize_t count = read(fds[0], buffer, sizeof buffer);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        output.append(buffer, static_cast<std::size_t>(count));
        if (output.size() > kMaxClipboardBytes) {
            if (too_large != nullptr) *too_large = true;
            cut_off = true;
            break;
        }
    }
    close(fds[0]);
    if (cut_off) kill(child, SIGKILL);
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    if (cut_off || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
    return output;
}
#else
std::optional<std::string> run_capture(const std::vector<std::string>&, std::chrono::milliseconds, bool* = nullptr) {
    return std::nullopt;
}
#endif

// A type name is only ever an argument, but a name of anything but the
// characters of a media type is not one.
bool is_safe_type(const std::string& type) {
    return !type.empty() &&
           type.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/+.-") ==
               std::string::npos;
}

bool is_image_type(const std::string& type) { return type.starts_with("image/"); }

// What the Wayland clipboard advertises. Empty without a Wayland session. It is
// read before the X11 bridge, which truncates large images.
std::vector<std::string> wayland_types() {
    if (!env_value("WAYLAND_DISPLAY")) return {};
    const std::optional<std::string> listed = run_capture({"wl-paste", "--list-types"}, kListTimeout);
    if (!listed) return {};

    std::vector<std::string> types;
    std::string type;
    const auto take = [&types, &type] {
        if (!type.empty() && is_safe_type(type) && std::find(types.begin(), types.end(), type) == types.end())
            types.push_back(type);
        type.clear();
    };
    for (char letter : *listed) {
        if (letter == '\n')
            take();
        else if (letter != '\r')
            type.push_back(letter);
    }
    take();
    return types;
}

std::optional<std::string> wayland_bytes(const std::string& type, bool* too_large = nullptr) {
    return run_capture({"wl-paste", "--type", type}, kReadTimeout, too_large);
}

// What the clipboard last said it holds, so a screen that asks on every
// refresh does not start a program each time.
struct TypesAnswer {
    std::mutex mutex;
    std::chrono::steady_clock::time_point asked{};
    bool answered = false;
    bool has_image = false;
};

TypesAnswer& types_answer() {
    static TypesAnswer answer;
    return answer;
}

void forget_types_answer() {
    TypesAnswer& answer = types_answer();
    const std::lock_guard lock(answer.mutex);
    answer.answered = false;
}

bool wayland_has_image() {
    TypesAnswer& answer = types_answer();
    const std::lock_guard lock(answer.mutex);
    const auto now = std::chrono::steady_clock::now();
    if (answer.answered && now - answer.asked < kTypesFreshFor) return answer.has_image;
    const std::vector<std::string> types = wayland_types();
    answer.has_image = std::any_of(types.begin(), types.end(), is_image_type);
    answer.asked = std::chrono::steady_clock::now();
    answer.answered = true;
    return answer.has_image;
}

std::optional<PixelBuffer> wayland_image(std::string* error) {
    bool too_large = false;
    for (const std::string& type : wayland_types()) {
        if (!is_image_type(type)) continue;
        const std::optional<std::string> bytes = wayland_bytes(type, &too_large);
        if (!bytes) continue;
        LoadResult decoded = load_from_memory(bytes->data(), bytes->size());
        if (decoded.ok) return std::move(decoded.pixels);
    }
    if (too_large && error != nullptr)
        *error = "The clipboard image is too large to paste";
    return std::nullopt;
}

// One little-endian Rgba8 word: red in the low byte, alpha in the high byte.
clip::image_spec rgba8_spec(int width, int height) {
    clip::image_spec spec;
    spec.width = static_cast<unsigned long>(width);
    spec.height = static_cast<unsigned long>(height);
    spec.bits_per_pixel = 32;
    spec.bytes_per_row = static_cast<unsigned long>(width) * 4;
    spec.red_mask = 0x000000ff;
    spec.green_mask = 0x0000ff00;
    spec.blue_mask = 0x00ff0000;
    spec.alpha_mask = 0xff000000;
    spec.red_shift = 0;
    spec.green_shift = 8;
    spec.blue_shift = 16;
    spec.alpha_shift = 24;
    return spec;
}

std::uint32_t read_word(const unsigned char* pixel, int bytes) {
    std::uint32_t word = 0;
    for (int i = 0; i < bytes && i < 4; ++i) word |= static_cast<std::uint32_t>(pixel[i]) << (8 * i);
    return word;
}

// Whether a channel's mask and shift can be applied to a 32-bit word.
bool usable_channel(unsigned long mask, unsigned long shift) {
    return mask == 0 || (mask <= 0xFFFFFFFFul && shift < 32);
}

// Whether the picture's layout is one this can read without leaving its data.
bool usable_spec(const clip::image_spec& spec, int bytes_per_pixel) {
    if (spec.bits_per_pixel != 24 && spec.bits_per_pixel != 32) return false;
    if (spec.bytes_per_row / static_cast<unsigned long>(bytes_per_pixel) < spec.width) return false;
    return usable_channel(spec.red_mask, spec.red_shift) && usable_channel(spec.green_mask, spec.green_shift) &&
           usable_channel(spec.blue_mask, spec.blue_shift) && usable_channel(spec.alpha_mask, spec.alpha_shift);
}

// Pulls one masked channel out of a pixel word and scales it to eight bits.
// The mask and shift were checked with usable_spec().
std::uint8_t read_channel(std::uint32_t word, unsigned long mask, unsigned long shift) {
    if (mask == 0) return 255;
    const auto bits = static_cast<std::uint32_t>(mask);
    const std::uint64_t full = (std::uint64_t{1} << std::popcount(bits)) - 1u;
    // A mask in pieces can read more than its bits hold once shifted down.
    const std::uint64_t value = std::min<std::uint64_t>((word & bits) >> shift, full);
    return static_cast<std::uint8_t>(value * 255u / full);
}

// Writes images to the clipboard one after another, away from the thread that
// asks for them. An image that is replaced before its turn is never written.
class ImageWriter {
public:
    ImageWriter() : m_state(std::make_shared<State>()) {}
    ImageWriter(const ImageWriter&) = delete;
    ImageWriter& operator=(const ImageWriter&) = delete;

    ~ImageWriter() {
        {
            const std::lock_guard lock(m_state->mutex);
            m_state->stop = true;
        }
        m_state->wake.notify_all();
        if (!m_thread.joinable()) return;
        // A write stuck inside the system's clipboard must not hold the
        // program's exit: the thread keeps its own share of the state and is
        // left behind.
        if (finish(kWriteGrace))
            m_thread.join();
        else
            m_thread.detach();
    }

    void submit(PixelBuffer image) {
        {
            const std::lock_guard lock(m_state->mutex);
            m_state->served = std::move(image);
            m_state->unwritten = true;
            m_state->busy = true;
            if (!m_thread.joinable()) m_thread = std::thread([state = m_state] { run(*state); });
        }
        m_state->wake.notify_one();
    }

    // Whether an image is waiting to be written, or has failed to be.
    [[nodiscard]] bool has_pending() const {
        const std::lock_guard lock(m_state->mutex);
        return m_state->served.has_value();
    }

    // The newest image that is not on the system clipboard.
    [[nodiscard]] std::optional<PixelBuffer> pending() const {
        const std::lock_guard lock(m_state->mutex);
        return m_state->served;
    }

    // Whether everything given has been written (or has failed) in time.
    bool finish(std::chrono::milliseconds limit) {
        std::unique_lock lock(m_state->mutex);
        return m_state->idle.wait_for(lock, limit, [this] { return !m_state->busy; });
    }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable wake;
        std::condition_variable idle;
        // What this program shows as the clipboard's image until the system
        // has it: an image that could not be written stays, so pasting inside
        // the program still gives what was copied.
        std::optional<PixelBuffer> served;
        bool unwritten = false;
        bool busy = false;
        bool stop = false;
    };

    static void run(State& state) {
        std::unique_lock lock(state.mutex);
        for (;;) {
            state.wake.wait(lock, [&state] { return state.unwritten || state.stop; });
            if (!state.unwritten) return;
            const PixelBuffer image = *state.served;
            state.unwritten = false;
            lock.unlock();
            bool written = false;
            try {
                written = Clipboard::set_image(image, image.bounds());
            } catch (...) {
            }
            if (!written) std::fprintf(stderr, "ls_paint: the system clipboard did not take the image\n");
            lock.lock();
            if (!state.unwritten) {
                if (written) state.served.reset();
                state.busy = false;
                state.idle.notify_all();
            }
        }
    }

    std::shared_ptr<State> m_state;
    std::thread m_thread;
};

ImageWriter& image_writer() {
    static ImageWriter writer;
    return writer;
}

}  // namespace

bool Clipboard::set_image(const PixelBuffer& image, RectI region) {
    forget_types_answer();
    region = region.intersected(image.bounds());
    if (region.empty()) return false;
    const std::vector<Rgba8> pixels = image.contiguous_copy(region);
    const clip::image wrapped(pixels.data(), rgba8_spec(region.width, region.height));
    return clip::set_image(wrapped);
}

void Clipboard::set_image_async(PixelBuffer image) {
    if (image.width() <= 0 || image.height() <= 0) return;
    forget_types_answer();
    image_writer().submit(std::move(image));
}

void Clipboard::finish_writes() { (void)image_writer().finish(kWriteGrace); }

std::optional<PixelBuffer> Clipboard::get_image(std::string* error) {
    if (std::optional<PixelBuffer> pending = image_writer().pending()) return pending;
    if (std::optional<PixelBuffer> image = wayland_image(error)) return image;

    clip::image image;
    if (!clip::get_image(image) || !image.is_valid()) return std::nullopt;

    const clip::image_spec& spec = image.spec();
    if (spec.width == 0 || spec.height == 0) return std::nullopt;
    if (spec.width > static_cast<unsigned long>(kMaxImageDimension) ||
        spec.height > static_cast<unsigned long>(kMaxImageDimension)) {
        if (error != nullptr)
            *error = "The clipboard image is too large to paste";
        return std::nullopt;
    }

    const int bytes = static_cast<int>(spec.bits_per_pixel / 8);
    if (!usable_spec(spec, std::max(bytes, 1))) {
        if (error != nullptr) *error = "The clipboard image is in a format that cannot be pasted";
        return std::nullopt;
    }
    PixelBuffer pixels(static_cast<int>(spec.width), static_cast<int>(spec.height));
    const unsigned char* data = reinterpret_cast<const unsigned char*>(image.data());
    for (std::size_t y = 0; y < spec.height; ++y) {
        const unsigned char* row = data + y * spec.bytes_per_row;
        Rgba8* out = pixels.row(static_cast<int>(y)).data();
        for (std::size_t x = 0; x < spec.width; ++x) {
            const std::uint32_t word = read_word(row + x * static_cast<std::size_t>(bytes), bytes);
            out[x] = Rgba8{read_channel(word, spec.red_mask, spec.red_shift),
                           read_channel(word, spec.green_mask, spec.green_shift),
                           read_channel(word, spec.blue_mask, spec.blue_shift),
                           read_channel(word, spec.alpha_mask, spec.alpha_shift)};
        }
    }
    return pixels;
}

bool Clipboard::has_image() {
    if (image_writer().has_pending()) return true;
    if (wayland_has_image()) return true;
    return clip::has(clip::image_format());
}

}  // namespace lsp
