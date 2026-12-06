# AVSSub

AviSynth+ plugin (x86 and x64) for rendering subtitles: **TextSub**, **VobSub**, **MaskSub** and **PgsSub**.

Function names and signatures follow those of xy-VSFilter's `VSFilter.dll`. The plugin does not reuse its code
(MFC/ATL/DirectShow): it is a standalone C++17 engine with no Windows dependency other than character set conversion.

## Functions

```
TextSub  (clip, string file, int charset=1, float fps, string vfr, string matrix, string fontdir, int shift, int track)
VobSub   (clip, string file, int track, float fps, string vfr, string matrix, int shift)
PgsSub   (clip, string file, int track, float fps, string vfr, string matrix, int shift)
MaskSub  (string file, int width, int height, float fps, int length, int charset, string vfr,
          string pixel_type="RGB32", int track, string fontdir, string matrix, int shift)
TextSubSwapUV(bool)     # accepted for compatibility, has no effect
AVSSubVersion()
```

The format is chosen from the file extension, so all three rendering functions accept every format:

| Extension | Format | Engine |
|---|---|---|
| `.ass` `.ssa` `.srt` | text | libass (SRT is converted to ASS; `<b> <i> <u> <s> <font color>` tags are supported) |
| `.idx` (+ `.sub`) | DVD VobSub | native MPEG-PS parser and SPU decoder |
| `.sup` | raw PGS | native decoder |
| `.m2ts` `.ts` | PGS inside a transport stream | native demuxer (`track` = rank of the PGS stream) |
| `.mpls` | Blu-ray playlist | clips from `../STREAM`, timeline rebased like MeGUI's PgsExtractor |

Common parameters:

- `fps`: frame rate used to convert frame numbers to time (default: the clip's frame rate).
- `vfr`: v1 or v2 timecode file for variable frame rate video.
- `shift`: offset in milliseconds (positive = subtitles appear later in the video).
- `matrix`: `auto` (default), `601`, `709`, `2020`. With `auto`, the `_Matrix` frame property is used if present, otherwise the height decides (>= 720: BT.709). `_ColorRange` is read the same way (limited range by default).
- `charset`: Windows character set id, as in VSFilter (1 = auto-detect: UTF-8/UTF-16 with BOM, valid UTF-8, otherwise the system ANSI code page).
- `track`: VobSub track (index in the `.idx`, default `langidx`) or PGS stream (default 0).

`MaskSub` creates a black clip (`Blackness`) and draws the subtitles on it. In RGB32/RGB64, YUVA and planar RGBA, the alpha channel
receives the subtitle coverage, for use with `Overlay(mask=ShowAlpha(...))` or `Mask()`. For bitmap formats, the default size is
that of the subtitles (720x480 for VobSub, 1920x1080 for HD PGS) and the default length comes from the last event.

```avisynth
LoadPlugin("AVSSub.dll")
v = FFVideoSource("movie.mkv")
v.TextSub("movie.en.ass")
v.PgsSub("movie.sup")
v.PgsSub("00800.mpls", track=1)           # 2nd PGS stream of the disc
v.VobSub("movie.idx", track=2)
MaskSub("movie.sup", fps=23.976)          # RGB32 with alpha
```

## Video formats

YUY2, Y8/YV12/YV16/YV24/YV411 at every bit depth (8, 10, 12, 14, 16 bit and 32-bit float), with or without alpha,
planar RGB (with or without alpha), RGB24, RGB32, RGB48, RGB64. VSFilter's semi-planar P010/P016 formats are no longer needed:
the compositor works directly on AviSynth+ planes. Bitmaps are merged into a premultiplied float canvas, then blended
plane by plane; chroma is computed from the average of the covered pixels. Bitmap subtitles (DVD, PGS) are scaled
to the video size (box filter when shrinking, bilinear when enlarging).

The filter declares `MT_NICE_FILTER`: access to the subtitle provider is serialised by a mutex, so it works with `Prefetch()`.

## Building

Requirements: Visual Studio 2022, CMake >= 3.21, vcpkg (`VCPKG_ROOT` set).

```
cmake --preset x64 && cmake --build --preset x64    # build/x64/Release/AVSSub.dll
cmake --preset x86 && cmake --build --preset x86    # build/x86/Release/AVSSub.dll
```

The AviSynth+ header directory is the `AVS_INCLUDE_DIR` variable
(default: `D:/media-autobuild_suite/build/AviSynthPlus-git/avs_core/include`).
libass is installed by vcpkg (static triplets `x64-windows-static` / `x86-windows-static`, static CRT `/MT`).

## Layout

```
src/plugin.cpp           AvisynthPluginInit3 and script functions
src/sub_filter.*         AviSynth+ clip (GenericVideoFilter): timing, rendering, matrix/range, scaling
src/blend.*              multi-format compositor and bitmap scaling
src/timing.*             frame -> ms (constant frame rate, v1/v2 timecodes)
src/provider_factory.cpp format selection from the file extension
src/text_sub.cpp         ASS/SSA/SRT through libass, character set conversion
src/vobsub.cpp           .idx/.sub (MPEG-PS, SPU, interlaced 4-colour RLE)
src/pgs_sub.cpp          PGS: .sup, M2TS, MPLS, display set state machine
src/ts_demux.*           MPEG-TS / M2TS demuxer (C++ port of TsDemuxer.cs)
```

To add a format, implement `ISubProvider` (`src/common.h`) and add it to `OpenProvider`.

## Known limitations

- Encrypted (AACS) PGS streams are not read: decrypt the disc first.
- Opening an `.m2ts`/`.mpls` scans the whole stream (like PgsExtractor). For repeated use, extract a `.sup` once.
- No native ASS renderer from VSFilter (libass is used instead): output may differ slightly on scripts that depend on VSFilter's quirks.
- Supported text formats: ASS, SSA, SRT. No MicroDVD, text SUB, USF, SSF, RealText or DVB subtitles.
- The `YCbCr Matrix` header of ASS scripts is ignored: colour conversion follows `matrix`.

## Verification status

The code was checked by syntax-only compilation (g++ 13, C++17, `-Wall -Wextra`, against the AviSynth+ interface v14 headers and libass),
and the PGS (`.sup`) and VobSub decoders were run on synthetic files (position, colours, start and end times).
Not verified in that environment: MSVC compilation, libass rendering, compositing on real AviSynth+ frames and reading real discs.
