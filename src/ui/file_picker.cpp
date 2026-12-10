#include "ui/file_picker.hpp"

#include <string>
#include <vector>

#include "platform/path_text.hpp"

namespace lsp {
namespace {

std::string image_glob(const CodecRegistry& codecs) {
    std::string glob;
    for (const std::string_view extension : codecs.readable_extensions()) {
        if (!glob.empty()) glob += ' ';
        glob += "*" + std::string(extension);
    }
    return glob;
}

}  // namespace

bool file_dialogs_available(const FileDialogPort& dialogs) { return dialogs.available(); }

std::optional<std::filesystem::path> pick_image_to_open(const std::string& title,
                                                        const std::filesystem::path& directory,
                                                        const CodecRegistry& codecs, const PickerWords& words,
                                                        const FileDialogPort& dialogs) {
    const std::vector<FileDialogFilter> filters{
        {words.images, image_glob(codecs)},
        {words.all_files, "*"},
    };
    return dialogs.open_file(title, directory, filters);
}

std::optional<std::filesystem::path> pick_image_to_save(const std::filesystem::path& directory,
                                                        const std::string& file_name, const CodecRegistry& codecs,
                                                        const PickerWords& words,
                                                        const FileDialogPort& dialogs) {
    std::vector<FileDialogFilter> filters;
    for (const Codec* writer : codecs.writers()) {
        std::string glob;
        for (const std::string_view extension : writer->extensions())
            glob += (glob.empty() ? "*" : " *") + std::string(extension);
        filters.push_back({std::string(writer->display_name()), std::move(glob)});
    }
    return dialogs.save_file(words.save_as, directory / path_from_utf8(file_name), filters);
}

}  // namespace lsp
