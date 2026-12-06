// AVSSub - AviSynth+ subtitle rendering plugin
// Common types shared by all subtitle providers and the compositor.
#pragma once

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace avssub {

// One bitmap to be drawn on the video. Pixels are NON-premultiplied 0xAARRGGBB.
struct SubImage {
    int x = 0, y = 0, w = 0, h = 0;
    std::vector<uint32_t> argb;     // w * h pixels
};

// Everything a subtitle format has to implement.
// Providers are NOT required to be thread safe: SubFilter serialises the calls.
class ISubProvider {
public:
    virtual ~ISubProvider() = default;

    // Renders the images visible at time `ms` (relative to the start of the clip).
    // (frameW, frameH): size of the video frame being rendered.
    // refW/refH: if > 0, the coordinate space of the returned images (bitmap formats such as PGS or
    //            VobSub); the compositor rescales them to the frame. 0 = images already match the frame.
    virtual void Render(int64_t ms, int frameW, int frameH, std::vector<SubImage>& out, int& refW, int& refH) = 0;

    // Native resolution of the subtitles (0 if unknown); used by MaskSub for its default size.
    virtual bool NativeSize(int& w, int& h) const { w = h = 0; return false; }

    // End of the last event in ms (0 if unknown); used by MaskSub for its default length.
    virtual int64_t DurationMs() const { return 0; }
};

struct OpenOptions {
    int charset = 1;            // Windows charset id, like VSFilter (1 = DEFAULT_CHARSET -> auto detect)
    std::string fontDir;        // optional extra font directory
    int track = -1;             // VobSub language index / PGS stream index (-1 = default)
};

// Opens a subtitle file, the format is chosen from the extension:
//   .ass .ssa .srt            -> text (libass)
//   .idx (.sub with .idx)     -> VobSub
//   .sup .m2ts .mts .ts .mpls -> PGS (Blu-ray)
// Throws std::runtime_error with a readable message.
std::shared_ptr<ISubProvider> OpenProvider(const std::string& path, const OpenOptions& opt);

std::shared_ptr<ISubProvider> OpenTextSub(const std::string& path, const OpenOptions& opt);
std::shared_ptr<ISubProvider> OpenVobSub(const std::string& path, const OpenOptions& opt);
std::shared_ptr<ISubProvider> OpenPgsSub(const std::string& path, const OpenOptions& opt);

// Small helpers
std::string LowerExt(const std::string& path);
bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& data);

} // namespace avssub
