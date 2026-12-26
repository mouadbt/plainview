# plainview

Just the picture, on the background of your terminal. No bars, no buttons in
the way. Everything is a key away, and `?` lists the keys.

- Opens about 80 kinds of files: JPEG, PNG, WebP, AVIF, HEIC, JPEG XL, GIF, SVG,
  TIFF, BMP, ICO, QOI, TGA, Krita and, with ImageMagick, PSD, XCF, EXR, camera raws ...
- The arrows follow the order of your file manager.
- Rotate, mirror, crop (fixed shapes, grid), copy, save.
- Your originals are safe, see below.
- Small: 260 KB, some 30 MB of memory, no CPU when idle.

## Keys

| | |
|---|---|
| `←` `→` | previous, next |
| wheel, `+` `-`, drag, `0` | zoom, move, fit |
| `f` | full screen |
| `i` / `d` | info / info on every start |
| `?` / `b` | commands / show or hide their button |
| `r` `Shift+r` `h` `v` | rotate right, left, mirror, upside down |
| `c` | crop: `1`-`8` or `Tab` shape, `x` turn it, `g` grid, `Enter` done |
| `Ctrl+Z` `Ctrl+S` `Ctrl+C` | undo, save as new file, copy |
| `q` `Esc` | close |

## Install

It needs Linux, a C compiler, make, pkg-config and these libraries. Those on the
last line of each list can be left out; their formats then go through ImageMagick,
or are not there. Without turbojpeg, turned JPEGs are compressed again.

    # Arch
    sudo pacman -S --needed base-devel gtk3 libjpeg-turbo libpng lcms2 \
        libwebp libavif libheif libjxl libtiff librsvg

    # Debian, Ubuntu
    sudo apt install build-essential pkg-config libgtk-3-dev libjpeg-dev libpng-dev liblcms2-dev \
        libwebp-dev libavif-dev libheif-dev libjxl-dev libtiff-dev librsvg2-dev libturbojpeg0-dev

    # Fedora
    sudo dnf install gcc make gtk3-devel libjpeg-turbo-devel libpng-devel lcms2-devel \
        libwebp-devel libavif-devel libheif-devel libjxl-devel libtiff-devel librsvg2-devel turbojpeg-devel

Then

    make
    sudo make install                   # or: make install PREFIX=~/.local

`make uninstall` takes it away again. ImageMagick is optional, for rare formats.

### The order of the file manager

Nautilus, Caja, Thunar and Dolphin: nothing to do. Their sort setting is read,
also the one they remember for a folder.

Nemo can send exactly what it shows. It wants to be told once; add `plainview`
(or the full path, if you installed it with another PREFIX) to this list:

    gsettings get org.nemo.preferences image-viewers-with-external-sort
    gsettings set org.nemo.preferences image-viewers-with-external-sort "['xviewer', 'plainview']"

## Your images are safe

- **Originals are never written to.** `Ctrl+S` makes a new file, `photo-edited.jpg`,
  and never takes a name that exists. It gets that name when all of it is on the
  disk, so there is never half a file.
- **Replace original**, only offered after a crop: the new file is written,
  opened again and checked first. Then the original goes to the trash. Refused if
  something could get lost: no trash on that disk, a file that changed meanwhile, is
  damaged, has more in it than you see (pages, a video), or another format than its name.
- **Nothing is lost on the way.** Edits are done on the file itself, not on what
  the screen shows: all pixels, 16 bits, the color profile, the photo details. JPEGs
  are not even compressed again if their size and the start of the crop are multiples
  of 8 or 16 pixels, as in most photos; otherwise once more, at quality 95.
- **What you cut off is gone.** The small preview that cameras hide in a photo is
  not copied to the new file. The place where it was taken is: remove that yourself
  before you share a photo.
- **Bad files are locked up.** The window never reads an image. For each one a small
  helper starts that can't open files, use the network or start programs (seccomp,
  Landlock). ImageMagick is locked up in a similar way.

## Settings

`~/.config/plainview.conf`, all of it optional, read again when it changes:

    [plainview]
    show_info=true
    show_commands=true
    background=#1a1b26
    opacity=0.9
    accent=#b2b6fe

Without `background` it is the one of kitty, foot, alacritty or ghostty. The other
colors: `card` `card_hi` `card_top` `text` `sub` `accent` `on_accent` `main` `on_main`
`soft` `on_soft` `red`. `colors=~/some/theme.json` reads them from a file with
`"name": "#rrggbb"` in it.

A blur behind the window is made by your compositor (picom, KWin, Hyprland ...): give
the window class `plainview` the same rule as your terminal.

## Limits

- SVG and animations are view only. HDR photos are shown without their extra brightness.
- HEIC, AVIF and JPEG XL are saved in the same format if the library can write it,
  else as PNG. TIFF keeps only the basic photo details. Captions and ratings (XMP,
  IPTC) are not copied.
- The full lock-up needs Linux 5.13 with Landlock. Without it, ImageMagick and the SVG
  reader could read other files, but still not write any or use the network.

## Development

`make -j check` runs the tests, also with address and undefined behavior checks;
`make fuzz SECONDS=60` throws broken files at our own readers (needs clang).

`src/app` is the window, `src/codec` the locked-up reader, `src/proto.h` what they
tell each other.

GPL-3.0-or-later. The icons are from Material Symbols (Google, Apache-2.0).
