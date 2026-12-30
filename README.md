# LS Paint
*A faithful FOSS MS paint clone.*

Built with [Slint](https://slint.dev) and C++.

![Screenshot](screenshots/screenshot2.png)

## Download

**<https://github.com/Bowserinator/ls-paint/releases>** (Windows 64-bit zip/installer, Linux 64-bit)

## Features

- Most features of Window 10's Paint app (minus: black and white mode, fullscreen, edit with paint 3D, thumbnail, and some menu options like print/set as wallpaper)
- Free rotation
- Liquify and blur tools
- Better color picker
- New shortcuts (See shorts section below)
- Webp/jxl support
- GPU accelerated canvas when available
- **(Enable in File > Settings)**: Image transparency support
- **(Enable in File > Settings)**: Brush size sliders and floating color picker
- **(Enable in File > Settings)**: Dark mode

**New Shortcuts:**

- `Ctrl+shift+Z`: Redo (Also Ctrl+Y works)
- `Ctrl+E`: Image properties dialog
- `Ctrl+Alt+drag`: Change brush space
- `Ctrl+space+drag`: Zoom in/out
- `Space+drag`: pan
- `E`: Switch to eraser
- `P`: Switch to pencil or brush (whichever you last used)
- `Esc`: Cancel current action

Note: some custom cursors won't work on Wayland because of Wayland limitations.

## Install dependencies

### Windows (VS 2022 Preview Native Tools Command Prompt)

```bat
winget install Git.Git Kitware.CMake Ninja-build.Ninja Rustlang.Rustup LLVM.LLVM
```

### Ubuntu

```sh
sudo apt install build-essential cmake ninja-build git curl pkg-config clang libclang-dev libfontconfig-dev libfreetype-dev libxcb1-dev libxcb-randr0-dev libwayland-dev libxcb-shape0-dev libxcb-xfixes0-dev libxkbcommon-dev libssl-dev libpng-dev
```

### Fedora

```sh
sudo dnf install gcc-c++ cmake ninja-build git curl pkgconf-pkg-config clang clang-devel fontconfig-devel freetype-devel libxcb-devel wayland-devel libxkbcommon-devel openssl-devel libpng-devel
```

## Building

You will need to have the slint headers and compiler installed (see slint repo for more info). Then:

```
mkdir build
cmake -B build
cmake --build build -j16
```

## Translations

The language follows the system's: the locale on Windows, and `LANGUAGE`, `LC_ALL`, `LC_MESSAGES` or `LANG` elsewhere.

Set the `LS_PAINT_LANG` environment variable to force a language regardless of the system's settings, for example `LS_PAINT_LANG=fr` or `LS_PAINT_LANG=zh_TW` (any locale name the program has a translation for). A value with no translation, such as `en`, gives the English interface.

The translations are compiled into the program from `lang/<locale>/LC_MESSAGES/ls_paint.po`. To add a language, copy `lang/ls_paint.pot` to a new locale folder, translate it and add the locale to `translation_for_locale` in `src/platform/language.cpp`. After the text of the interface changes, make the template again with `slint-tr-extractor` over every `.slint` file in `ui/`.

## Debugging

- `ls_paint --debug [file]`: redirect stdout and stderr to `debug.log` in the same folder as the executable.
- `LS_CANVAS_BACKEND=cpu` forces the processor canvas, `opengl` (the default) the GPU canvas.
- `LS_PAINT_LANG`: force the interface language (see Translations).
- `LS_DEBUG=1`: show render statistics in the window. `LSP_TRACE=1`: print refresh counters once a second.
- `ls_paint <path>` where the path is not a file opens a blank canvas.

## Known Issues

- **ZH font fallback may not work properly on windows.**: Known slint issue where ZH falls back onto a font that doesn't have the complete chinese character set.
- **Flatpak may crash on newer AMD GPUs.**: This is not an issue related to LS Paint.