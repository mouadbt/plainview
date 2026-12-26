# Plainview

![Version](https://img.shields.io/badge/version-1.0.0-purple)
![Linux](https://img.shields.io/badge/Linux-supported-blue?logo=linux&logoColor=white)
![C](https://img.shields.io/badge/C-GTK_3-blue?logo=c&logoColor=white)
![No Tracking](https://img.shields.io/badge/tracking-none-lightgrey)
[![License: GPL v3](https://img.shields.io/badge/License-GPL_v3-yellow.svg)](LICENSE)

A minimal image viewer for Linux: just the picture, on the background of your terminal. The arrow keys follow the order of your file manager. Rotate, mirror, crop and copy are one key away, in Material 3 Expressive, and your originals stay safe.

Free and open-source under GPL-3.0.

![The picture and its info](./screenshots/main.webp)

## Table of Contents

- [Screenshots](#screenshots)
- [Features](#features)
- [Tech Stack](#tech-stack)
- [Project Structure](#project-structure)
- [Installation](#installation)
- [Usage](#usage)
- [Settings](#settings)
- [Image Safety](#image-safety)
- [Privacy](#privacy)
- [Contributing](#contributing)
- [License](#license)
- [Support](#support)

## Screenshots

![Only the picture](./screenshots/clean.webp)

![All commands](./screenshots/commands.webp)

![Crop](./screenshots/crop.webp)

![Save as copy or replace the original](./screenshots/save.webp)

![Light theme](./screenshots/light.webp)

## Features

- **Only the Picture**: No toolbars. The info strip and its button can be hidden for good.
- **Terminal Background**: Takes the color and transparency of kitty, foot, alacritty or ghostty, and follows changes while running.
- **File Manager Order**: Left and right go to the picture left and right of it in Nemo, Nautilus, Caja, Thunar or Dolphin.
- **About 80 File Types**: JPEG, PNG, WebP, AVIF, HEIC, JPEG XL, GIF, SVG, TIFF, BMP, ICO, QOI, TGA, Krita and more. With ImageMagick also PSD, XCF, EXR and camera raws.
- **Rotate and Mirror**: JPEGs are not compressed again if their size allows it.
- **Crop**: Fixed shapes or free, upright or wide, with a grid.
- **Safe Saving**: Edits go to a new file. Replacing the original is only offered after a crop, and the old one goes to the trash.
- **Copy**: The edited picture, ready to paste.
- **Lightweight**: 260 KB, some 30 MB of memory, no CPU when idle.
- **Keyboard and Mouse**: Works with both, also with non-latin keyboard layouts.

## Tech Stack

- **C**: Two small programs and a plain Makefile
- **GTK 3 and cairo**: Window and drawing
- **libjpeg-turbo, libpng, lcms2**: JPEG, PNG and color profiles
- **libwebp, libavif, libheif, libjxl, libtiff, librsvg**: Their formats, each one optional
- **ImageMagick**: Rare formats (optional)
- **seccomp and Landlock**: Lock up the program that opens the files

## Project Structure

```
plainview/
├── src/
│   ├── app/                # The window
│   │   ├── main.c          # Start
│   │   ├── viewer.c        # State, and what every command does
│   │   ├── input.c         # Keys and mouse
│   │   ├── screen.c        # Picture, info, lists and crop bar
│   │   ├── draw.c          # Shapes, text and motion
│   │   ├── crop.c          # Crop box
│   │   ├── picture.c       # One picture of the list
│   │   ├── reader.c        # Starts plainview-codec and checks its answers
│   │   ├── save.c          # Saving and copying
│   │   ├── file.c          # Writes files without losing one
│   │   ├── folder.c        # Order of the file manager
│   │   └── theme.c         # Colors and settings
│   ├── codec/              # plainview-codec: opens one picture, locked up
│   │   ├── box.c           # The lock
│   │   └── ...             # Formats, color and photo details
│   ├── formats.h           # All file types
│   └── proto.h             # What the two programs tell each other
├── data/                   # App launcher entry and manual page
├── arch/                   # Arch package
├── tests/                  # Tests and fuzzer
├── tools/                  # Makes the icons
├── screenshots/            # Screenshots for README
└── Makefile
```

## Installation

### From Source (Recommended)

1. Install what it needs.

Arch:

```bash
sudo pacman -S --needed base-devel git gtk3 libjpeg-turbo libpng lcms2 \
    libwebp libavif libheif libjxl libtiff librsvg
```

Debian, Ubuntu:

```bash
sudo apt install build-essential git pkg-config libgtk-3-dev libjpeg-dev libpng-dev liblcms2-dev \
    libwebp-dev libavif-dev libheif-dev libjxl-dev libtiff-dev librsvg2-dev libturbojpeg0-dev
```

Fedora:

```bash
sudo dnf install gcc make git gtk3-devel libjpeg-turbo-devel libpng-devel lcms2-devel \
    libwebp-devel libavif-devel libheif-devel libjxl-devel libtiff-devel librsvg2-devel turbojpeg-devel
```

2. Clone and build:

```bash
git clone https://github.com/mouadbt/plainview.git
cd plainview
make
```

3. Install, for you only or for all users:

```bash
make install PREFIX=~/.local
# or
sudo make install
```

`make uninstall` with the same `PREFIX` takes it away again.

> Note: The libraries on the last line of each list can be left out. Their formats then go through ImageMagick, or are not there. Without turbojpeg, turned JPEGs are compressed again. ImageMagick itself is optional too.

### Arch Package

In the cloned folder:

```bash
cd arch
makepkg -si
```

### Development Mode

Run it without installing:

```bash
make && ./build/plainview FILE
```

Run the tests, also with memory checks, and throw broken files at the readers (needs clang):

```bash
make -j check
make fuzz SECONDS=60
```

## Usage

Open a picture from your file manager, or in a terminal:

```bash
plainview FILE
plainview FOLDER
```

To make it the default, choose Plainview under "Open With" in your file manager, or:

```bash
xdg-mime default plainview.desktop image/jpeg image/png image/webp image/gif
```

### Keyboard Shortcuts

**View**

- `←` / `→` - Previous or next.
- Wheel, `+` / `-` - Zoom. Drag to move.
- `0` - Fit again.
- `f` - Full screen.
- `i` - Show or hide the info.
- `d` - Show the info on every start, or not.
- `?` - List of commands.
- `b` - Show or hide their button.
- `q` / `Esc` - Close.

**Edit**

- `r` / `Shift+r` - Rotate right or left.
- `h` / `v` - Mirror, or turn upside down.
- `c` - Crop.
- `Ctrl+Z` - Undo.
- `Ctrl+S` - Save as a new file.
- `Ctrl+C` - Copy.

**Crop**

- `1`-`8` / `Tab` - Shape.
- `x` - Turn the shape.
- `g` - Grid.
- Arrows - Move the box.
- `Enter` - Done. Then `Enter` saves a copy, `r` replaces the original.

### File Manager

Nautilus, Caja, Thunar and Dolphin need nothing. Their sort setting is read, also the one they remember for a folder.

Nemo can send exactly what it shows. Tell it once, by adding the command to this list:

```bash
gsettings get org.nemo.preferences image-viewers-with-external-sort
gsettings set org.nemo.preferences image-viewers-with-external-sort "['xviewer', 'plainview']"
```

> Note: Nemo compares it with the `Exec=` line of `plainview.desktop`. If you installed with `PREFIX=~/.local`, use the full path, like `/home/you/.local/bin/plainview`.

### Good to Know

- SVG and animations are view only.
- HDR photos are shown without their extra brightness.
- HEIC, AVIF and JPEG XL are saved in the same format if the library can write it, otherwise as PNG.
- TIFF keeps only the basic photo details. Captions and ratings (XMP, IPTC) are not copied.
- Blur behind the window is made by your compositor (picom, KWin, Hyprland). Give the window class `plainview` the same rule as your terminal.
- So far used on X11 with i3 and Nemo. If something is off on Wayland or with another file manager, please open an issue.

## Settings

`~/.config/plainview.conf`, all of it optional, read again when it changes:

```ini
[plainview]
show_info=true
show_commands=true
background=#1a1b26
opacity=0.9
accent=#b2b6fe
```

- Without `background` it is the one of your terminal.
- The other colors: `card`, `card_hi`, `card_top`, `text`, `sub`, `accent`, `on_accent`, `main`, `on_main`, `soft`, `on_soft`, `red`.
- `colors=~/some/theme.json` reads them from a file with `"name": "#rrggbb"` in it.

## Image Safety

- **Originals are never written to**: `Ctrl+S` makes a new file, `photo-edited.jpg`, and never takes a name that exists. It gets that name when all of it is on the disk, so there is never half a file.
- **Replacing is checked**: The new file is written, opened again and checked first. Then the original goes to the trash. Refused if something could get lost: no trash on that disk, or a file that changed meanwhile, is damaged, has more in it than you see (pages, a video), or another format than its name.
- **Full quality**: Edits are done on the file itself, not on what the screen shows: all pixels, 16 bits, the color profile and the photo details. JPEGs are not even compressed again if their size and the start of the crop are multiples of 8 or 16 pixels, as in most photos. Otherwise once more, at quality 95.
- **Bad files are locked up**: The window never reads an image. For each one a small helper starts that can't open files, use the network or start programs. ImageMagick is locked up in a similar way.

> Note: The full lock needs Linux 5.13 with Landlock. Without it, ImageMagick and the SVG reader could read other files, but still not write any or use the network.

## Privacy

- The app does not collect or send any data.
- Settings stay on your computer.
- What you crop away is gone. The small preview that cameras hide in a photo is not copied to the new file.
- The place where a photo was taken is copied. Remove it yourself before you share the photo.

## Contributing

By submitting a contribution, you agree that your contribution will be licensed under the GNU General Public License v3.0 or later (GPL-3.0-or-later).

## License

Copyright (C) 2026 Mouad

This project is licensed under the GNU General Public License v3.0 or later (GPL-3.0-or-later).

See the [LICENSE](LICENSE) file for details. The icons are from Material Symbols (Google, Apache-2.0).

## Support

If you find a bug or have an idea, open an issue on [GitHub](https://github.com/mouadbt/plainview/issues).
