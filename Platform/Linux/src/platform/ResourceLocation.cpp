#include "Source/Resources/Internal/ResourceLocation.h"
#if UIUI_LINUX_SYSTEM_RESOURCES
#include "LinuxSymbols.h"
#endif

namespace uiui::detail {
namespace {
std::filesystem::path executable() {
    std::error_code error;
    return std::filesystem::read_symlink("/proc/self/exe", error);
}
} // namespace

// <prefix>/share/<program> of a program installed in <prefix>/bin.
std::optional<std::filesystem::path> mainResourceDirectory() {
    const auto program = executable();
    if (program.empty()) {
        return std::nullopt;
    }
    auto directory = program.parent_path().parent_path() / "share" / program.filename();
    std::error_code error;
    return std::filesystem::is_directory(directory, error) ? std::optional(std::move(directory))
                                                           : std::nullopt;
}

std::optional<std::filesystem::path> executableDirectory() {
    const auto program = executable();
    return program.empty() ? std::nullopt : std::optional(program.parent_path());
}

std::span<const uint8_t> platformEmbeddedResource([[maybe_unused]] std::string_view name) {
#if UIUI_LINUX_SYSTEM_RESOURCES
    if (name == "UiUi.resources") {
        return linuxSystemResourceArchive();
    }
#endif
    return {};
}
} // namespace uiui::detail
