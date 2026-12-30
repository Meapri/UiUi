# uiui-kitgallery

UiUi's controls and glass in a native Wayland window (1000×720), with Korean text input and a light/dark toggle.

```sh
cmake -S . -B .build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C .build-linux uiui-kitgallery
cmake --install .build-linux --prefix ~/.local
```

`--light` and `--dark` choose the first appearance; without them it follows `~/.local/state/system-theme`.
`--stats` prints launch times and reads `stats`, `field` and `quit` from standard input. The scenes
`gallery` and `gallery-cost` in `Platform/Linux/tests/e2e` use it in a nested, headless Hyprland:

```sh
bash Platform/Linux/tests/e2e/run.sh "$PWD/.build-linux/Platform/Linux" /tmp/out gallery
```

`LensStage.cpp` shows how to keep a `LiquidLensView` lifted without drawing frames while it is still.
