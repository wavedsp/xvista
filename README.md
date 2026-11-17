# XVista

XVista is the native Ubuntu port of **WVista**, WaveDSP's folder-focused image and
video viewer. Version 1.0.0. It uses C++17, gtkmm 4, gdk-pixbuf and GStreamer,
not WPF, Wine, libmpv or Magick.NET. The layout, menus, shortcuts, playback modes,
settings and texts follow WVista as closely as the platform allows; the
differences are listed under [Differences from WVista](#differences-from-wvista).

## Three applications

Like WVista, which ships as WVista, WinIPV and WinVMP, one code base builds three
programs. They share every source file except the product selection
(`src/CurrentProduct.cpp`, compiled once per program with `XVISTA_PRODUCT`); the
differences are described by `src/Product.h`.

| Program | Name | Shows | Application ID, icon and desktop file | Settings |
| --- | --- | --- | --- | --- |
| `xvista` | XVista | Images and videos | `org.tianwang.xvista` | `~/.local/share/xvista` |
| `xipv` | XIPV, Image and Photo Viewer for Linux | Images only | `org.tianwang.xipv` | `~/.local/share/xipv` |
| `xvmp` | XVMP, Movie and Video Player for Linux | Videos only | `org.tianwang.xvmp` | `~/.local/share/xvmp` |

XVista keeps the identity and settings of XVista 1.0. XIPV and XVMP hide the
Images / Videos switch, list and open only their own kind in the folder browser,
the Open dialog and **Open With**, and title their windows `photo.jpg - XIPV` or
`clip.mp4 - XVMP`. Opening a file of the other kind shows a message such as
"XIPV opens images only. Open videos with XVMP or XVista." and leaves the current
file on screen. Settings naming the other kind (edited by hand or copied from
XVista) are reset to the program's kind on start.

## Build on Ubuntu 24.04 or later

```sh
sudo apt install build-essential cmake pkg-config libgtkmm-4.0-dev nlohmann-json3-dev \
    liblcms2-dev libjpeg-dev zlib1g-dev libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
    gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-plugins-bad gstreamer1.0-libav
# Ubuntu 24.10 or later only: GPU video sink
sudo apt install gstreamer1.0-gtk4
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/xvista    # or ./build/xipv, ./build/xvmp
```

The build produces `xvista`, `xipv` and `xvmp`; the user interface is compiled once
and linked into all three.

`gstreamer1.0-libav` provides H.264/HEVC/MPEG-4/WMV decoding; `plugins-good` and
`plugins-bad` provide the MP4, Matroska/WebM, AVI and MPEG-TS demuxers and the
subtitle overlay; `gstreamer1.0-gtk4` provides the GPU video sink (without it
frames are converted to RGBA on the CPU). Ubuntu 24.04 has no `gstreamer1.0-gtk4`
package, so XVista uses the CPU path there; it builds with 24.04's gtkmm 4.10.
GStreamer 1.24 (Ubuntu 24.04) ignores `.srt`/`.sub` sidecar files shorter than
129 bytes because it cannot detect their format. Optional runtime packages:

- `libgexiv2-2` adds EXIF / IPTC / XMP fields to image metadata (loaded at run time).
- `heif-gdk-pixbuf`, `webp-pixbuf-loader`, `libavif-gdk-pixbuf` and the JPEG XL
  pixbuf loader add HEIC, WebP, AVIF and JXL images. Without a loader those files
  are not listed (see [Media and color](#media-and-color)).
- Hardware video decoding (Settings, on by default) uses the `va` (VA-API) or
  `nvcodec` (NVDEC) plugins from `plugins-bad`. VA-API needs a driver such as
  `intel-media-va-driver-non-free` (Intel) or `mesa-va-drivers` (AMD); NVDEC needs
  the NVIDIA driver. VA decoders are preferred because their DMABuf frames are
  shown by GTK without copies; NVDEC frames are copied to system memory first.
  Software decoding is used otherwise. The info pane shows the decoder in use.

Install for the current user (no sudo; `~/.local/bin` must be on `PATH`):

```sh
cmake --install build --prefix ~/.local
update-desktop-database ~/.local/share/applications
gtk-update-icon-cache -f -t ~/.local/share/icons/hicolor
```

or system-wide with `sudo cmake --install build`. Each program installs
`bin/<program>`, `share/applications/org.tianwang.<program>.desktop`,
`share/icons/hicolor/scalable/apps/org.tianwang.<program>.svg` and
`share/licenses/<program>/LICENSE`; XIPV uses the XVista icon and XVMP the WinVMP icon.

The install step refreshes the hicolor icon theme and the desktop database so the
launcher icon appears without logging out. If an earlier install still shows no
icon, remove stale per-user copies (`~/.local/share/applications/org.tianwang.<program>.desktop`,
written by a `~/.local` install or **Register in Open with**, shadows the system one)
and log out and back in.

## Use

`xvista [--settings-dir DIRECTORY] [file-or-folder]` (likewise `xipv` and `xvmp`)

Launching without an argument returns to the active folder tab of the last media
kind and its remembered file. Restored videos are paused at their saved position;
opening a video argument starts autoplay. Images
and videos remember separate main-window sizes and maximized states. New profiles
start maximized. F11 enters fullscreen and Escape returns to the main window.
Every window is an independent process; **File > New window** (Ctrl+N) starts
another one with the same settings directory.

**Help > Help Topics** (F1) opens a scrollable guide matching the product: folders
and tabs, picture size and zoom, playing videos, playing order, shortcut keys
and settings. Esc closes it.

The left browser lists `..`, subfolders and the media of the current kind in
natural order. Double-click a folder, or select it and press Enter, to open it.
In XVista, the Images / Videos switch selects between two sets of three folder tabs, shown below the file list
(XIPV and XVMP have only the set of their kind). Image
tabs start in the Pictures folder and video tabs in the Videos folder (or the home
folder when it does not exist); a tab whose folder disappears falls back to that
default. Browsing, opening a file and drag and drop change the active tab's folder,
and each tab keeps its own folder while another one is active. A folder is the
playback queue.

XVista remembers the selected file of the last 200 folders, and the playback
position of videos. Entering a folder or switching tabs selects its remembered
file; if that file was deleted, the file now sorted in its place; otherwise the
first file. Videos open paused; double-click the paused video, or press Play, to
start it. A folder without media selects its first subfolder.
Going up with `..` keeps the current file on screen and selects the folder that was
left. Right-click an entry for **Show in file manager**. Drag and drop one
file or folder onto the window to open it.

The top-right caret folds the file information. Click a video to pause/resume it;
double-click toggles fullscreen and leaves the pause state unchanged. In fullscreen,
clicking a video to pause it shows the control overlay and clicking to resume hides
it; click an image in fullscreen to show/hide the control overlay.
Right-click a video to pause/resume. Volume goes up to 125%; above 100% GStreamer
amplifies the audio digitally to lift quietly mastered clips (loud sources may
clip). Volume, playback mode and fullscreen move to a
second, right-aligned toolbar row on narrow windows.

Video subtitles are rendered by GStreamer. A subtitle beside the video
(`movie.mp4` with `movie.srt` or `movie.ass`) loads automatically. Use
**Playback > Load subtitles...** to choose another SRT/ASS file and
**Playback > Show subtitles** or the **CC** button to hide and restore them. The
arrow next to CC lists embedded and external tracks. Both are disabled when the
video has no subtitles.

**Auto, 1:1 and Fit are image-only sizing buttons.** Exactly one is shown
pressed, and the choice is remembered. **Auto**, the default, shows an image 1:1
when it fits the view and fits it when it is larger. **1:1** maps one image pixel
to one physical screen pixel (accounting for display scaling). **Fit** scales the
whole image to the view, enlarging small images, keeping its aspect ratio. The
zoom percentage is shown next to the buttons.

Ctrl+scroll (around the pointer), touchpad pinch, Ctrl+Plus / Ctrl+Minus and the
View menu zoom from a quarter of the fitted size up to 3200%. Zoom steps stop at
100% and at the fitted size on the way through. While zoomed, no sizing button is
pressed; click one to return to it. When an image is larger than the view, drag
it with the left mouse button, scroll it, or use W/A/S/D or Ctrl+arrow keys to move left, right, up
and down. Zooming beyond the loaded preview decodes the image at full size
(larger than 24 megapixels: as large as fits in 24 megapixels). Video always fits
the view.

Expand the file information, then **EXIF / media metadata**, to read metadata on
demand. Values can be selected and copied.

| Key | Action |
| --- | --- |
| Ctrl+O / Ctrl+Shift+O | Open file / folder |
| Ctrl+N | Another independent window |
| Left / Right | Previous/next image; seek playing video by five seconds; step paused video one frame |
| Ctrl+Left / Ctrl+Right | Previous/next video file (images: move, see below) |
| Space | Play/pause video; start/stop a three-second image slideshow |
| Period / comma | Next / previous video frame |
| F11 / Escape | Fullscreen / return to main window |
| F1 | Help Topics (Esc closes the help window) |
| Alt+X | Exit |
| I | Fold/unfold file information |
| Ctrl+Enter (or Ctrl+0) / 0 / 1 | Auto / Fit / actual image pixels |
| Ctrl+scroll, Ctrl+Plus / Ctrl+Minus | Zoom the image in / out |
| Drag, W / A / S / D, Ctrl+arrow keys | Move an image larger than the view |
| F5 | Refresh the folder |

Playback modes: one file, in order, list loop, shuffle, random and repeat one.

**File > Register Open with associations** writes
`~/.local/share/applications/org.tianwang.<program>.desktop` and the icon for the
current user, so the program appears in the file manager's **Open With** list for
the media kinds it shows. It does not change default applications.

Settings are stored in `~/.local/share/<program>/settings.json` (`$XDG_DATA_HOME/xvista`,
`xipv` or `xvmp`; atomically saved, same fields as WVista's `settings.json`). An existing `~/.xvista`
from older versions is moved there on first launch. The last window closed wins shared preferences; window
placement is saved per media kind without overwriting the other kind.
`--settings-dir` isolates settings, for example for tests.

## Media and color

The formats a program opens are detected on first run and saved in `settings.json`
(`FormatCapabilities`, with the probe and program versions; detection runs again after
an upgrade). Images: the candidates JPEG (`.jpg .jpeg .jpe .jfif`), PNG, BMP, GIF,
TIFF, WebP, HEIC/HEIF, AVIF, JPEG XL, Radiance HDR, OpenEXR, ICO, SVG, TGA, PSD,
DNG/CR2/NEF/ARW, XPM and QOI are offered when an enabled gdk-pixbuf loader lists the
extension. Videos: `.mp4 .m4v .mov .3gp .3g2 .f4v .mkv .webm .avi .wmv .asf .mpg
.mpeg .vob .ts .m2ts .mts .flv .ogv .mxf` are offered when GStreamer has a demuxer
for the container and a decoder for its usual video codec (H.264, VP8/VP9, MPEG-2,
WMV, Theora). The folder browser, the Open dialog, drag and drop and the command
line use the detected lists; if nothing is detected the built-in lists are used.
After installing loaders or plugins, use **Options > Detect Supported Formats**.
**Open With** associations always use the built-in lists.

Images are decoded at the size of the view (at most 4,096 pixels; SVG is rendered
straight at that size), with the image size read from the file header so no image is
decoded twice (glycin-based gdk-pixbuf would otherwise decode it fully to report its size),
auto-oriented, and converted from embedded ICC profiles to sRGB with Little CMS.
JPEG files are decoded in process by libjpeg-turbo, which scales in the DCT
(1/2, 1/4 or 1/8) the way WIC does for WinIPV; other formats go through gdk-pixbuf.
The size of JPEG, PNG, GIF, BMP and WebP files is read from their header, because
gdk-pixbuf 2.44 on glycin (Ubuntu 26.04) decodes the whole image to report it,
which made switching pictures about four times slower there.
At most three images / 64 MiB of decoded output are cached and the next image in
the folder is preloaded. Images above 100 megapixels, and 1:1 display above
24 megapixels, are not supported. GIF and multi-page TIFF show their first
frame/page.

Video frames go from the decoder to `gtk4paintablesink`, which GTK renders on the
GPU (DMABuf zero-copy with VA-API). `XVISTA_VIDEO_SINK=appsink` forces the CPU RGBA
path, which is also used when `gstreamer1.0-gtk4` is missing.

**Output is always SDR sRGB.** HDR display output is not enabled.

## Differences from WVista

- Folder tabs and per-folder file memory work the same way in WVista.
- GStreamer replaces libmpv. Styled ASS subtitles are shown as plain text, and one
  external subtitle file can be loaded per video.
- gdk-pixbuf replaces WIC/Magick.NET. PQ/HLG tone mapping of HEIC/AVIF images,
  EXR/Radiance HDR images and HEIC gain maps depend on the installed pixbuf
  loaders; XVista does not add its own HDR image pipeline.
- Window positions are not restored on Wayland (the compositor places windows);
  sizes and maximized state are.
- Associations are registered through a per-user desktop file instead of the
  Windows registry.
- Image EXIF/IPTC/XMP fields need the optional libgexiv2 runtime library.
- The dark appearance uses the darker palette shared with XPlayer.

## License

MIT; see `LICENSE`. GTK, GStreamer and their plugins are used under their own
licenses.
