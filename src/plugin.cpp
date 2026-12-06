// AVSSub - AviSynth+ plugin entry point and script functions.
//
//   TextSub  (clip, file, charset, fps, vfr, matrix, fontdir, shift, track)
//   VobSub   (clip, file, track, fps, vfr, matrix, shift)
//   PgsSub   (clip, file, track, fps, vfr, matrix, shift)
//   MaskSub  (file, width, height, fps, length, charset, vfr, pixel_type, track, fontdir, matrix, shift)
//   TextSubSwapUV (bool)     - accepted for compatibility with VSFilter, has no effect
//   AVSSubVersion ()

#include "blend.h"
#include "common.h"
#include "sub_filter.h"
#include "timing.h"

#include <avisynth.h>

#include <cmath>

#define AVSSUB_VERSION "0.1.0"

const AVS_Linkage* AVS_linkage = nullptr;

using namespace avssub;

namespace {

PClip BuildFilter(const char* fname, PClip clip, const char* path, const OpenOptions& oo, double fps,
                  const char* vfr, const char* matrix, int shift, bool mask, IScriptEnvironment* env) {
    try {
        if (!path || !*path) throw std::runtime_error("You must specify a subtitle file");
        std::shared_ptr<ISubProvider> prov = OpenProvider(path, oo);

        const VideoInfo& vi = clip->GetVideoInfo();
        FrameTimer timer(vi.fps_numerator, vi.fps_denominator);
        if (fps > 0) timer.SetFps(fps);
        if (vfr && *vfr) timer.LoadTimecodes(vfr);

        return new SubFilter(clip, prov, timer, ParseMatrix(matrix), Range::Auto, mask, shift, fname, env);
    } catch (const std::exception& e) {
        env->ThrowError("%s: %s", fname, e.what());
    }
    return nullptr;
}

AVSValue __cdecl CreateTextSub(AVSValue args, void*, IScriptEnvironment* env) {
    OpenOptions oo;
    oo.charset = args[2].AsInt(1);
    oo.fontDir = args[6].AsString("");
    oo.track = args[8].AsInt(-1);
    return BuildFilter("TextSub", args[0].AsClip(), args[1].AsString(""), oo, args[3].AsFloat(-1),
                       args[4].AsString(""), args[5].AsString(""), args[7].AsInt(0), false, env);
}

AVSValue __cdecl CreateVobSub(AVSValue args, void*, IScriptEnvironment* env) {
    OpenOptions oo;
    oo.track = args[2].AsInt(-1);
    return BuildFilter("VobSub", args[0].AsClip(), args[1].AsString(""), oo, args[3].AsFloat(-1),
                       args[4].AsString(""), args[5].AsString(""), args[6].AsInt(0), false, env);
}

AVSValue __cdecl CreatePgsSub(AVSValue args, void*, IScriptEnvironment* env) {
    OpenOptions oo;
    oo.track = args[2].AsInt(-1);
    return BuildFilter("PgsSub", args[0].AsClip(), args[1].AsString(""), oo, args[3].AsFloat(-1),
                       args[4].AsString(""), args[5].AsString(""), args[6].AsInt(0), false, env);
}

// MaskSub: a black clip on which the subtitles are drawn; in RGB32 / RGBA formats the alpha channel
// holds the coverage, so that the result can be used with Overlay(mask=ShowAlpha()) or Mask().
AVSValue __cdecl CreateMaskSub(AVSValue args, void*, IScriptEnvironment* env) {
    const char* file = args[0].AsString("");
    if (!file || !*file) env->ThrowError("MaskSub: You must specify a subtitle file to use");

    OpenOptions oo;
    oo.charset = args[5].AsInt(1);
    oo.track = args[8].AsInt(-1);
    oo.fontDir = args[9].AsString("");

    std::shared_ptr<ISubProvider> prov;
    try { prov = OpenProvider(file, oo); }
    catch (const std::exception& e) { env->ThrowError("MaskSub: %s", e.what()); }

    const char* vfr = args[6].AsString("");
    const bool hasVfr = vfr && *vfr;
    if (!args[3].Defined() && !hasVfr)
        env->ThrowError("MaskSub: You must specify either FPS or a VFR timecodes file");

    double fps = args[3].AsFloat(25.0);
    int nativeW = 0, nativeH = 0;
    prov->NativeSize(nativeW, nativeH);

    FrameTimer timer(fps, 1.0);
    if (hasVfr) {
        try { timer.LoadTimecodes(vfr); }
        catch (const std::exception& e) { env->ThrowError("MaskSub: %s", e.what()); }
    }

    int width = args[1].Defined() ? args[1].AsInt() : (nativeW > 0 ? nativeW : 0);
    int height = args[2].Defined() ? args[2].AsInt() : (nativeH > 0 ? nativeH : 0);
    int length = 0;
    if (args[4].Defined()) length = args[4].AsInt();
    else if (hasVfr && timer.KnownFrames() > 0) length = timer.KnownFrames();
    else if (prov->DurationMs() > 0) length = (int)std::ceil((prov->DurationMs() / 1000.0 + 1.0) * fps);

    AVSValue vals[6];
    const char* names[6];
    int n = 0;
    if (width > 0) { vals[n] = width; names[n++] = "width"; }
    if (height > 0) { vals[n] = height; names[n++] = "height"; }
    vals[n] = fps; names[n++] = "fps";
    if (length > 0) { vals[n] = length; names[n++] = "length"; }
    vals[n] = args[7].AsString("RGB32"); names[n++] = "pixel_type";

    AVSValue clipVal = env->Invoke("Blackness", AVSValue(vals, n), names);
    PClip black = clipVal.AsClip();

    try {
        const VideoInfo& vi = black->GetVideoInfo();
        FrameTimer t2(vi.fps_numerator, vi.fps_denominator);
        if (hasVfr) t2 = timer;
        return new SubFilter(black, prov, t2, ParseMatrix(args[10].AsString("")), Range::Auto, true,
                             args[11].AsInt(0), "MaskSub", env);
    } catch (const std::exception& e) {
        env->ThrowError("MaskSub: %s", e.what());
    }
    return AVSValue();
}

AVSValue __cdecl SwapUV(AVSValue, void*, IScriptEnvironment*) { return AVSValue(); }

AVSValue __cdecl Version(AVSValue, void*, IScriptEnvironment*) { return AVSValue("AVSSub " AVSSUB_VERSION); }

} // namespace

extern "C" __declspec(dllexport) const char* __stdcall
AvisynthPluginInit3(IScriptEnvironment* env, const AVS_Linkage* const vectors) {
    AVS_linkage = vectors;

    env->AddFunction("TextSub", "c[file]s[charset]i[fps]f[vfr]s[matrix]s[fontdir]s[shift]i[track]i", CreateTextSub, 0);
    env->AddFunction("VobSub", "cs[track]i[fps]f[vfr]s[matrix]s[shift]i", CreateVobSub, 0);
    env->AddFunction("PgsSub", "cs[track]i[fps]f[vfr]s[matrix]s[shift]i", CreatePgsSub, 0);
    env->AddFunction("MaskSub", "[file]s[width]i[height]i[fps]f[length]i[charset]i[vfr]s[pixel_type]s[track]i[fontdir]s[matrix]s[shift]i", CreateMaskSub, 0);
    env->AddFunction("TextSubSwapUV", "b", SwapUV, 0);
    env->AddFunction("AVSSubVersion", "", Version, 0);
    return "AVSSub: TextSub / VobSub / PgsSub / MaskSub";
}
