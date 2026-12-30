# Linux system symbols

The symbols `Image::systemNamed(...)` finds in UiUi's Linux build. They answer to the names UiUi's
controls use, which are the names of Apple's SF Symbols, but the drawings are original: none is
extracted or traced from SF Symbols (see `Documentation/SystemSymbols.md`).

- `Symbols/<name>.svg`: one drawing per symbol, at regular weight and medium scale.
- `LinuxSymbols.json`: the manifest, in the format of `Resources/System.json`.
- `build_symbols.py`: draws every symbol in nine weights and three scales and writes the outlines
  `script/resources/build_resources.py` compiles. Its header describes the drawings.
- `LinuxSymbols.cmake`, `LinuxSymbols.h`, `LinuxSymbols.cpp`: compile the archive into a target.

To add a symbol, draw `Symbols/<name>.svg` and list it in `LinuxSymbols.json`, in order.

To use the symbols as a separate `UiUi.resources` instead:

```sh
Resources/LinuxSymbols/build_symbols.py --output .build/linux-symbols
cmake -S . -B .build/linux -DUIUI_BUILD_SYSTEM_RESOURCES=ON -DUIUI_SYSTEM_SYMBOLS_DIR="$PWD/.build/linux-symbols"
```
