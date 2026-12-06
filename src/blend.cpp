#include "blend.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <type_traits>

namespace avssub {

// ------------------------------------------------------------------------------------------------
// helpers
// ------------------------------------------------------------------------------------------------

Matrix ParseMatrix(const char* s) {
    if (!s || !*s) return Matrix::Auto;
    std::string v(s);
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (v == "auto") return Matrix::Auto;
    if (v == "601" || v == "bt601" || v == "bt.601" || v == "470bg" || v == "170m" || v == "smpte170m") return Matrix::BT601;
    if (v == "709" || v == "bt709" || v == "bt.709") return Matrix::BT709;
    if (v == "2020" || v == "bt2020" || v == "bt.2020" || v == "2020ncl") return Matrix::BT2020;
    throw std::runtime_error("Unknown matrix \"" + v + "\" (use auto, 601, 709 or 2020)");
}

bool IsSupportedFormat(const VideoInfo& vi) {
    if (vi.IsYUY2()) return true;
    if (vi.IsRGB24() || vi.IsRGB32() || vi.IsRGB48() || vi.IsRGB64()) return true;
    if (vi.IsPlanar()) return vi.IsYUV() || vi.IsPlanarRGB() || vi.IsPlanarRGBA();
    return false;
}

SubImage ScaleSubImage(const SubImage& s, double sx, double sy) {
    SubImage d;
    if (s.w <= 0 || s.h <= 0 || sx <= 0 || sy <= 0) return d;
    int x0 = (int)std::lround(s.x * sx), x1 = (int)std::lround((s.x + s.w) * sx);
    int y0 = (int)std::lround(s.y * sy), y1 = (int)std::lround((s.y + s.h) * sy);
    d.x = x0; d.y = y0;
    d.w = std::max(1, x1 - x0);
    d.h = std::max(1, y1 - y0);

    struct Tap { int idx; float w; };
    auto makeTaps = [](int dstN, int srcN, double scale, std::vector<std::vector<Tap>>& taps) {
        taps.assign(dstN, {});
        for (int i = 0; i < dstN; i++) {
            if (scale >= 1.0) {                                    // bilinear
                double u = (i + 0.5) / scale - 0.5;
                int a = (int)std::floor(u);
                float f = (float)(u - a);
                int ia = std::clamp(a, 0, srcN - 1), ib = std::clamp(a + 1, 0, srcN - 1);
                taps[i].push_back({ ia, 1.f - f });
                taps[i].push_back({ ib, f });
            } else {                                               // box
                double a = i / scale, b = (i + 1) / scale;
                int ia = (int)std::floor(a), ib = (int)std::ceil(b);
                double sum = 0;
                for (int k = ia; k < ib; k++) {
                    double w = std::min<double>(k + 1, b) - std::max<double>(k, a);
                    if (w <= 0) continue;
                    taps[i].push_back({ std::clamp(k, 0, srcN - 1), (float)w });
                    sum += w;
                }
                if (taps[i].empty()) taps[i].push_back({ std::clamp(ia, 0, srcN - 1), 1.f });
                else for (auto& t : taps[i]) t.w = (float)(t.w / sum);
            }
        }
    };
    std::vector<std::vector<Tap>> tx, ty;
    makeTaps(d.w, s.w, (double)d.w / s.w, tx);
    makeTaps(d.h, s.h, (double)d.h / s.h, ty);

    d.argb.resize((size_t)d.w * d.h);
    for (int j = 0; j < d.h; j++) {
        for (int i = 0; i < d.w; i++) {
            float a = 0, r = 0, g = 0, b = 0;
            for (const Tap& py : ty[j]) {
                for (const Tap& px : tx[i]) {
                    uint32_t p = s.argb[(size_t)py.idx * s.w + px.idx];
                    float wgt = px.w * py.w;
                    float pa = ((p >> 24) & 255) * wgt;
                    a += pa;
                    r += ((p >> 16) & 255) * pa;
                    g += ((p >> 8) & 255) * pa;
                    b += (p & 255) * pa;
                }
            }
            uint32_t out = 0;
            if (a > 0.5f) {
                int ia = std::clamp((int)std::lround(a), 0, 255);
                int ir = std::clamp((int)std::lround(r / a), 0, 255);
                int ig = std::clamp((int)std::lround(g / a), 0, 255);
                int ib = std::clamp((int)std::lround(b / a), 0, 255);
                out = ((uint32_t)ia << 24) | ((uint32_t)ir << 16) | ((uint32_t)ig << 8) | (uint32_t)ib;
            }
            d.argb[(size_t)j * d.w + i] = out;
        }
    }
    return d;
}

// ------------------------------------------------------------------------------------------------
// canvas: all the images merged (premultiplied float RGBA) in their bounding box
// ------------------------------------------------------------------------------------------------

namespace {

struct Canvas {
    int x0 = 0, y0 = 0, w = 0, h = 0;
    std::vector<float> p;           // 4 floats per pixel: premultiplied R, G, B and alpha, 0..1
};

bool BuildCanvas(const std::vector<SubImage>& imgs, int fw, int fh, Canvas& c) {
    int minx = INT_MAX, miny = INT_MAX, maxx = INT_MIN, maxy = INT_MIN;
    for (const SubImage& im : imgs) {
        if (im.w <= 0 || im.h <= 0 || im.argb.size() < (size_t)im.w * im.h) continue;
        minx = std::min(minx, std::max(0, im.x));
        miny = std::min(miny, std::max(0, im.y));
        maxx = std::max(maxx, std::min(fw, im.x + im.w));
        maxy = std::max(maxy, std::min(fh, im.y + im.h));
    }
    if (minx >= maxx || miny >= maxy) return false;

    c.x0 = minx; c.y0 = miny; c.w = maxx - minx; c.h = maxy - miny;
    c.p.assign((size_t)c.w * c.h * 4, 0.f);

    for (const SubImage& im : imgs) {
        if (im.w <= 0 || im.h <= 0 || im.argb.size() < (size_t)im.w * im.h) continue;
        int xa = std::max(0, im.x), xb = std::min(fw, im.x + im.w);
        int ya = std::max(0, im.y), yb = std::min(fh, im.y + im.h);
        for (int y = ya; y < yb; y++) {
            const uint32_t* src = &im.argb[(size_t)(y - im.y) * im.w + (xa - im.x)];
            float* dst = &c.p[((size_t)(y - c.y0) * c.w + (xa - c.x0)) * 4];
            for (int x = xa; x < xb; x++, src++, dst += 4) {
                uint32_t px = *src;
                uint32_t a8 = px >> 24;
                if (!a8) continue;
                float a = a8 * (1.f / 255.f);
                float inv = 1.f - a;
                float k = a * (1.f / 255.f);
                dst[0] = ((px >> 16) & 255) * k + dst[0] * inv;
                dst[1] = ((px >> 8) & 255) * k + dst[1] * inv;
                dst[2] = (px & 255) * k + dst[2] * inv;
                dst[3] = a + dst[3] * inv;
            }
        }
    }
    return true;
}

// Average of the canvas over the block [lx, lx+bw) x [ly, ly+bh) in frame coordinates.
inline void BlockAvg(const Canvas& c, int lx, int ly, int bw, int bh, float o[4]) {
    o[0] = o[1] = o[2] = o[3] = 0.f;
    int xa = std::max(lx, c.x0), xb = std::min(lx + bw, c.x0 + c.w);
    int ya = std::max(ly, c.y0), yb = std::min(ly + bh, c.y0 + c.h);
    if (xa >= xb || ya >= yb) return;
    for (int y = ya; y < yb; y++) {
        const float* s = &c.p[((size_t)(y - c.y0) * c.w + (xa - c.x0)) * 4];
        for (int x = xa; x < xb; x++, s += 4) { o[0] += s[0]; o[1] += s[1]; o[2] += s[2]; o[3] += s[3]; }
    }
    float k = 1.f / (float)(bw * bh);
    o[0] *= k; o[1] *= k; o[2] *= k; o[3] *= k;
}

struct Coef { float kr, kg, kb; };

Coef GetCoef(Matrix m) {
    switch (m) {
    case Matrix::BT709:  return { 0.2126f, 0.7152f, 0.0722f };
    case Matrix::BT2020: return { 0.2627f, 0.6780f, 0.0593f };
    default:             return { 0.2990f, 0.5870f, 0.1140f };
    }
}

enum class PK { Y, U, V, R, G, B, A };

struct PlaneCfg {
    PK kind;
    float off, scale, maxv;
    bool isFloat;
    Coef k;
};

template <typename T>
inline void Store(T* p, float v, float maxv) {
    if constexpr (std::is_floating_point<T>::value) {
        *p = v;
    } else {
        *p = (T)std::clamp((int)std::lround(v), 0, (int)maxv);
    }
}

// Value of a plane sample from premultiplied canvas colour v (v[3] = alpha).
inline float Contribution(const PlaneCfg& cfg, const float v[4]) {
    const float a = v[3];
    float val;
    switch (cfg.kind) {
    case PK::Y: val = cfg.k.kr * v[0] + cfg.k.kg * v[1] + cfg.k.kb * v[2]; break;
    case PK::U: { float y = cfg.k.kr * v[0] + cfg.k.kg * v[1] + cfg.k.kb * v[2]; val = (v[2] - y) / (2.f * (1.f - cfg.k.kb)); break; }
    case PK::V: { float y = cfg.k.kr * v[0] + cfg.k.kg * v[1] + cfg.k.kb * v[2]; val = (v[0] - y) / (2.f * (1.f - cfg.k.kr)); break; }
    case PK::R: val = v[0]; break;
    case PK::G: val = v[1]; break;
    case PK::B: val = v[2]; break;
    default:    val = a; break;
    }
    // premultiplied: the offset (black level / chroma centre) is multiplied by the alpha too
    return cfg.off * a + cfg.scale * val;
}

template <typename T>
void ProcessPlane(BYTE* base, int pitch, int planeW, int planeH, int sw, int sh, const Canvas& c, const PlaneCfg& cfg) {
    int pyA = std::max(0, c.y0 >> sh), pyB = std::min(planeH - 1, (c.y0 + c.h - 1) >> sh);
    int pxA = std::max(0, c.x0 >> sw), pxB = std::min(planeW - 1, (c.x0 + c.w - 1) >> sw);
    for (int py = pyA; py <= pyB; py++) {
        T* row = reinterpret_cast<T*>(base + (ptrdiff_t)py * pitch);
        for (int px = pxA; px <= pxB; px++) {
            float v[4];
            BlockAvg(c, px << sw, py << sh, 1 << sw, 1 << sh, v);
            float a = v[3];
            if (a <= 0.f) continue;
            float out = (float)row[px] * (1.f - a) + Contribution(cfg, v);
            Store(&row[px], out, cfg.maxv);
        }
    }
}

void ProcessPlaneDispatch(int bytesPerSample, BYTE* base, int pitch, int w, int h, int sw, int sh, const Canvas& c, const PlaneCfg& cfg) {
    if (bytesPerSample == 1) ProcessPlane<uint8_t>(base, pitch, w, h, sw, sh, c, cfg);
    else if (bytesPerSample == 2) ProcessPlane<uint16_t>(base, pitch, w, h, sw, sh, c, cfg);
    else ProcessPlane<float>(base, pitch, w, h, sw, sh, c, cfg);
}

// Level/scale of a plane for a given bit depth, range.
PlaneCfg MakeCfg(PK kind, int bits, bool isFloat, bool limited, Coef k) {
    PlaneCfg c;
    c.kind = kind; c.k = k; c.isFloat = isFloat;
    c.maxv = isFloat ? 1.f : (float)((1u << bits) - 1);
    const float sh = isFloat ? 1.f : (float)(1u << (bits - 8));
    const bool chroma = (kind == PK::U || kind == PK::V);
    if (isFloat) {
        c.off = 0.f; c.scale = 1.f;
    } else if (kind == PK::R || kind == PK::G || kind == PK::B || kind == PK::A) {
        c.off = 0.f; c.scale = c.maxv;
    } else if (limited) {
        c.off = (chroma ? 128.f : 16.f) * sh;
        c.scale = (chroma ? 224.f : 219.f) * sh;
    } else {
        c.off = chroma ? 128.f * sh : 0.f;
        c.scale = c.maxv;
    }
    return c;
}

// Packed RGB (bottom-up, BGR(A) order)
template <typename T>
void BlendPacked(const VideoInfo& vi, PVideoFrame& frame, const Canvas& c, int channels, bool maskMode) {
    BYTE* base = frame->GetWritePtr();
    const int pitch = frame->GetPitch();
    const float maxv = sizeof(T) == 1 ? 255.f : 65535.f;
    for (int y = c.y0; y < c.y0 + c.h; y++) {
        T* row = reinterpret_cast<T*>(base + (ptrdiff_t)(vi.height - 1 - y) * pitch);
        for (int x = c.x0; x < c.x0 + c.w; x++) {
            const float* s = &c.p[((size_t)(y - c.y0) * c.w + (x - c.x0)) * 4];
            float a = s[3];
            if (a <= 0.f) continue;
            T* d = row + (size_t)x * channels;
            float inv = 1.f - a;
            Store(&d[0], d[0] * inv + s[2] * maxv, maxv);       // B
            Store(&d[1], d[1] * inv + s[1] * maxv, maxv);       // G
            Store(&d[2], d[2] * inv + s[0] * maxv, maxv);       // R
            if (channels == 4 && maskMode) Store(&d[3], d[3] * inv + a * maxv, maxv);
        }
    }
}

void BlendYUY2(const VideoInfo& vi, PVideoFrame& frame, const Canvas& c, Matrix m, bool limited) {
    BYTE* base = frame->GetWritePtr();
    const int pitch = frame->GetPitch();
    const Coef k = GetCoef(m);
    PlaneCfg cy = MakeCfg(PK::Y, 8, false, limited, k);
    PlaneCfg cu = MakeCfg(PK::U, 8, false, limited, k);
    PlaneCfg cv = MakeCfg(PK::V, 8, false, limited, k);

    int pxA = c.x0 >> 1, pxB = std::min((vi.width >> 1) - 1, (c.x0 + c.w - 1) >> 1);
    for (int y = c.y0; y < c.y0 + c.h; y++) {
        BYTE* row = base + (ptrdiff_t)y * pitch;
        for (int px = pxA; px <= pxB; px++) {
            BYTE* d = row + px * 4;                      // Y0 U Y1 V
            float v0[4], v1[4], vc[4];
            BlockAvg(c, px * 2, y, 1, 1, v0);
            BlockAvg(c, px * 2 + 1, y, 1, 1, v1);
            BlockAvg(c, px * 2, y, 2, 1, vc);
            if (v0[3] > 0.f) Store(&d[0], d[0] * (1.f - v0[3]) + Contribution(cy, v0), 255.f);
            if (v1[3] > 0.f) Store(&d[2], d[2] * (1.f - v1[3]) + Contribution(cy, v1), 255.f);
            if (vc[3] > 0.f) {
                Store(&d[1], d[1] * (1.f - vc[3]) + Contribution(cu, vc), 255.f);
                Store(&d[3], d[3] * (1.f - vc[3]) + Contribution(cv, vc), 255.f);
            }
        }
    }
}

} // namespace

// ------------------------------------------------------------------------------------------------
// entry point
// ------------------------------------------------------------------------------------------------

bool BlendImages(const VideoInfo& vi, PVideoFrame& frame, const std::vector<SubImage>& images,
                 Matrix matrix, Range range, bool maskMode) {
    if (!IsSupportedFormat(vi)) return false;

    Canvas canvas;
    if (!BuildCanvas(images, vi.width, vi.height, canvas)) return true;   // nothing visible

    const bool limited = (range != Range::Full);
    if (matrix == Matrix::Auto) matrix = vi.height >= 720 ? Matrix::BT709 : Matrix::BT601;
    const Coef k = GetCoef(matrix);

    if (vi.IsYUY2()) { BlendYUY2(vi, frame, canvas, matrix, limited); return true; }

    if (vi.IsRGB24()) { BlendPacked<uint8_t>(vi, frame, canvas, 3, maskMode);  return true; }
    if (vi.IsRGB32()) { BlendPacked<uint8_t>(vi, frame, canvas, 4, maskMode);  return true; }
    if (vi.IsRGB48()) { BlendPacked<uint16_t>(vi, frame, canvas, 3, maskMode); return true; }
    if (vi.IsRGB64()) { BlendPacked<uint16_t>(vi, frame, canvas, 4, maskMode); return true; }

    // planar formats
    const int bits = vi.BitsPerComponent();
    const int bps = vi.ComponentSize();
    const bool isFloat = (bps == 4);

    struct PlaneDef { int plane; PK kind; bool subsampled; };
    std::vector<PlaneDef> planes;
    if (vi.IsYUV()) {
        planes.push_back({ PLANAR_Y, PK::Y, false });
        if (!vi.IsY()) {
            planes.push_back({ PLANAR_U, PK::U, true });
            planes.push_back({ PLANAR_V, PK::V, true });
        }
        if (vi.IsYUVA() && maskMode) planes.push_back({ PLANAR_A, PK::A, false });
    } else {
        planes.push_back({ PLANAR_R, PK::R, false });
        planes.push_back({ PLANAR_G, PK::G, false });
        planes.push_back({ PLANAR_B, PK::B, false });
        if (vi.IsPlanarRGBA() && maskMode) planes.push_back({ PLANAR_A, PK::A, false });
    }

    for (const PlaneDef& pd : planes) {
        PlaneCfg cfg = MakeCfg(pd.kind, bits, isFloat, limited, k);
        int sw = 0, sh = 0;
        if (pd.subsampled) {
            sw = vi.GetPlaneWidthSubsampling(pd.plane);
            sh = vi.GetPlaneHeightSubsampling(pd.plane);
        }
        BYTE* base = frame->GetWritePtr(pd.plane);
        int pitch = frame->GetPitch(pd.plane);
        int w = frame->GetRowSize(pd.plane) / bps;
        int h = frame->GetHeight(pd.plane);
        ProcessPlaneDispatch(bps, base, pitch, w, h, sw, sh, canvas, cfg);
    }
    return true;
}

} // namespace avssub
