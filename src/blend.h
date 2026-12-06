// Compositing of SubImage bitmaps onto AviSynth+ frames (all colour formats / bit depths).
#pragma once

#include "common.h"

#include <avisynth.h>

namespace avssub {

enum class Matrix { Auto, BT601, BT709, BT2020 };
enum class Range { Auto, Full, Limited };

// "", "auto", "601", "bt601", "709", "bt709", "2020", "bt2020"... Throws std::runtime_error.
Matrix ParseMatrix(const char* s);

// Scales a bitmap (box filter when shrinking, bilinear when enlarging, on premultiplied colour).
SubImage ScaleSubImage(const SubImage& src, double sx, double sy);

// Draws the images over `frame` (which must be writable).
//  - matrix/range must be resolved (not Auto) for YUV formats.
//  - maskMode: the alpha channel (RGB32/RGB64/planar RGBA/YUVA) is updated with the coverage,
//    otherwise it is left untouched.
// Returns false (and leaves the frame untouched) if the pixel format is not supported.
bool BlendImages(const VideoInfo& vi, PVideoFrame& frame, const std::vector<SubImage>& images,
                 Matrix matrix, Range range, bool maskMode);

// True if the pixel format can be handled by BlendImages.
bool IsSupportedFormat(const VideoInfo& vi);

} // namespace avssub
