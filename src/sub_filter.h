// The AviSynth+ clip that draws a subtitle provider on top of a clip.
#pragma once

#include "blend.h"
#include "common.h"
#include "timing.h"

#include <avisynth.h>

#include <memory>
#include <mutex>

namespace avssub {

class SubFilter : public GenericVideoFilter {
public:
    SubFilter(PClip child, std::shared_ptr<ISubProvider> provider, FrameTimer timer,
              Matrix matrix, Range range, bool maskMode, int shiftMs, const char* name, IScriptEnvironment* env);

    PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override;

    int __stdcall SetCacheHints(int cachehints, int /*frame_range*/) override {
        // provider access is serialised by a mutex, frames can be requested from several threads
        return cachehints == CACHE_GET_MTMODE ? MT_NICE_FILTER : 0;
    }

private:
    std::shared_ptr<ISubProvider> provider_;
    FrameTimer timer_;
    Matrix matrix_;
    Range range_;
    bool maskMode_;
    int shiftMs_;
    bool hasV8_ = false;
    std::mutex mutex_;
};

} // namespace avssub
