//
//  UiUi's Linux system symbols.
//

#include "LinuxSymbols.h"

// The assembler copies the archive in as it is, which takes no time to compile.
__asm__(".pushsection .rodata\n"
        ".balign 8\n"
        ".hidden uiuiLinuxSymbolsBegin\n"
        ".hidden uiuiLinuxSymbolsEnd\n"
        ".globl uiuiLinuxSymbolsBegin\n"
        ".globl uiuiLinuxSymbolsEnd\n"
        "uiuiLinuxSymbolsBegin:\n"
        ".incbin \"" UIUI_LINUX_SYMBOLS_ARCHIVE "\"\n"
        "uiuiLinuxSymbolsEnd:\n"
        ".byte 0\n"
        ".popsection\n");

extern "C" {
__attribute__((visibility("hidden"))) extern const uint8_t uiuiLinuxSymbolsBegin[];
__attribute__((visibility("hidden"))) extern const uint8_t uiuiLinuxSymbolsEnd[];
}

namespace uiui::detail {
std::span<const uint8_t> linuxSystemResourceArchive() {
    return {uiuiLinuxSymbolsBegin, uiuiLinuxSymbolsEnd};
}
} // namespace uiui::detail
