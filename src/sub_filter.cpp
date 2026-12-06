#include "sub_filter.h"

namespace avssub {

SubFilter::SubFilter(PClip child, std::shared_ptr<ISubProvider> provider, FrameTimer timer,
                     Matrix matrix, Range range, bool maskMode, int shiftMs, const char* name, IScriptEnvironment* env)
    : GenericVideoFilter(child), provider_(std::move(provider)), timer_(timer),
      matrix_(matrix), range_(range), maskMode_(maskMode), shiftMs_(shiftMs) {
    if (!IsSupportedFormat(vi)) {
        env->ThrowError("%s: unsupported pixel format. Use YUY2, YV12/YV16/YV24/Y8 and their 10-32 bit variants "
                        "(with or without alpha), planar RGB(A), RGB24/32/48/64.", name);
    }
    try { env->CheckVersion(8); hasV8_ = true; }
    catch (const AvisynthError&) { hasV8_ = false; }
}

PVideoFrame __stdcall SubFilter::GetFrame(int n, IScriptEnvironment* env) {
    PVideoFrame src = child->GetFrame(n, env);

    const int64_t ms = timer_.FrameToMs(n) + shiftMs_;

    std::vector<SubImage> images;
    int refW = 0, refH = 0;
    try {
        std::lock_guard<std::mutex> lock(mutex_);
        provider_->Render(ms, vi.width, vi.height, images, refW, refH);
    } catch (const std::exception& e) {
        env->ThrowError("AVSSub: %s", e.what());
    }
    if (images.empty()) return src;

    // bitmap formats come with their own resolution
    if (refW > 0 && refH > 0 && (refW != vi.width || refH != vi.height)) {
        const double sx = (double)vi.width / refW, sy = (double)vi.height / refH;
        for (SubImage& im : images) im = ScaleSubImage(im, sx, sy);
    }

    env->MakeWritable(&src);

    // colour matrix / range: parameters first, then the frame properties, then a size based guess
    Matrix m = matrix_;
    Range r = range_;
    if (hasV8_ && (m == Matrix::Auto || r == Range::Auto)) {
        const AVSMap* props = env->getFramePropsRO(src);
        int err = 0;
        if (m == Matrix::Auto) {
            int64_t v = env->propGetInt(props, "_Matrix", 0, &err);
            if (!err) {
                if (v == 1) m = Matrix::BT709;
                else if (v == 5 || v == 6) m = Matrix::BT601;
                else if (v == 9 || v == 10) m = Matrix::BT2020;
            }
        }
        if (r == Range::Auto) {
            err = 0;
            int64_t v = env->propGetInt(props, "_ColorRange", 0, &err);
            if (!err) r = (v == 0) ? Range::Full : Range::Limited;
        }
    }
    if (m == Matrix::Auto) m = vi.height >= 720 || vi.width > 1024 ? Matrix::BT709 : Matrix::BT601;
    if (r == Range::Auto) r = Range::Limited;

    BlendImages(vi, src, images, m, r, maskMode_);
    return src;
}

} // namespace avssub
