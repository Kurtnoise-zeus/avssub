// Text subtitles (ASS / SSA / SRT) rendered with libass.
#include "common.h"

#include <ass/ass.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace avssub {

namespace {

// ------------------------------------------------------------------------------------------------
// character set conversion to UTF-8
// ------------------------------------------------------------------------------------------------

bool IsValidUtf8(const uint8_t* p, size_t n) {
    size_t i = 0;
    while (i < n) {
        uint8_t c = p[i];
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!len || i + len > n) return false;
        for (int k = 1; k < len; k++) if ((p[i + k] & 0xC0) != 0x80) return false;
        i += len;
    }
    return true;
}

#ifdef _WIN32
std::string ToUtf8(const wchar_t* w, int n) {
    int len = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    if (len) WideCharToMultiByte(CP_UTF8, 0, w, n, &out[0], len, nullptr, nullptr);
    return out;
}

std::string CodePageToUtf8(const uint8_t* p, size_t n, UINT cp) {
    int wl = MultiByteToWideChar(cp, 0, (const char*)p, (int)n, nullptr, 0);
    std::wstring w(wl, L'\0');
    if (wl) MultiByteToWideChar(cp, 0, (const char*)p, (int)n, &w[0], wl);
    return ToUtf8(w.data(), (int)w.size());
}

unsigned CharsetToCodePage(int charset) {
    switch (charset) {
    case 0:   return 1252;  // ANSI_CHARSET
    case 2:   return 42;    // SYMBOL
    case 128: return 932;   // SHIFTJIS
    case 129: return 949;   // HANGUL
    case 134: return 936;   // GB2312
    case 136: return 950;   // CHINESEBIG5
    case 161: return 1253;  // GREEK
    case 162: return 1254;  // TURKISH
    case 163: return 1258;  // VIETNAMESE
    case 177: return 1255;  // HEBREW
    case 178: return 1256;  // ARABIC
    case 186: return 1257;  // BALTIC
    case 204: return 1251;  // RUSSIAN
    case 222: return 874;   // THAI
    case 238: return 1250;  // EASTEUROPE
    case 255: return 437;   // OEM
    default:  return CP_ACP;
    }
}
#endif

// Returns the file content as UTF-8 text without BOM.
std::string DecodeText(const std::vector<uint8_t>& raw, int charset) {
    const uint8_t* p = raw.data();
    size_t n = raw.size();

    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) return std::string((const char*)p + 3, n - 3);

#ifdef _WIN32
    if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) {          // UTF-16 LE
        return ToUtf8((const wchar_t*)(p + 2), (int)((n - 2) / 2));
    }
    if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) {          // UTF-16 BE
        std::wstring w((n - 2) / 2, L'\0');
        for (size_t i = 0; i < w.size(); i++) w[i] = (wchar_t)((p[2 + 2 * i] << 8) | p[3 + 2 * i]);
        return ToUtf8(w.data(), (int)w.size());
    }
    if (charset == 1) {                                     // DEFAULT_CHARSET: UTF-8 if valid, else system ANSI
        if (IsValidUtf8(p, n)) return std::string((const char*)p, n);
        return CodePageToUtf8(p, n, CP_ACP);
    }
    return CodePageToUtf8(p, n, CharsetToCodePage(charset));
#else
    (void)charset;
    return std::string((const char*)p, n);
#endif
}

// ------------------------------------------------------------------------------------------------
// SRT -> ASS
// ------------------------------------------------------------------------------------------------

std::string AssTime(long long ms) {
    if (ms < 0) ms = 0;
    long long cs = (ms + 5) / 10;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%d:%02d:%02d.%02d", (int)(cs / 360000), (int)(cs / 6000 % 60), (int)(cs / 100 % 60), (int)(cs % 100));
    return buf;
}

bool ParseSrtTime(const std::string& s, size_t& pos, long long& ms) {
    int h, m, sec, milli;
    int used = 0;
    if (std::sscanf(s.c_str() + pos, " %d:%d:%d%*[,.]%d%n", &h, &m, &sec, &milli, &used) != 4) return false;
    // normalise the fraction: "5" -> 500, "50" -> 500, "5000" -> 500
    const char* q = s.c_str() + pos;
    const char* sep = std::strpbrk(q, ",.");
    int digits = 0;
    if (sep) { const char* d = sep + 1; while (std::isdigit((unsigned char)*d)) { digits++; d++; } }
    while (digits < 3) { milli *= 10; digits++; }
    while (digits > 3) { milli /= 10; digits--; }
    ms = ((long long)h * 3600 + m * 60 + sec) * 1000 + milli;
    pos += used;
    return true;
}

std::string ConvertSrtText(const std::string& in) {
    std::string out;
    size_t i = 0;
    while (i < in.size()) {
        char c = in[i];
        if (c == '<') {
            size_t e = in.find('>', i);
            if (e == std::string::npos) { out += c; i++; continue; }
            std::string tag = in.substr(i + 1, e - i - 1);
            std::string t = tag;
            std::transform(t.begin(), t.end(), t.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
            if (t == "b") out += "{\\b1}";
            else if (t == "/b") out += "{\\b0}";
            else if (t == "i") out += "{\\i1}";
            else if (t == "/i") out += "{\\i0}";
            else if (t == "u") out += "{\\u1}";
            else if (t == "/u") out += "{\\u0}";
            else if (t == "s") out += "{\\s1}";
            else if (t == "/s") out += "{\\s0}";
            else if (t.compare(0, 4, "font") == 0) {
                size_t k = t.find("color");
                if (k != std::string::npos) {
                    size_t h = t.find('#', k);
                    if (h != std::string::npos && h + 7 <= t.size()) {
                        std::string rgb = t.substr(h + 1, 6);
                        std::string bgr = rgb.substr(4, 2) + rgb.substr(2, 2) + rgb.substr(0, 2);
                        out += "{\\c&H" + bgr + "&}";
                    }
                }
            } else if (t == "/font") out += "{\\c}";
            // any other tag is dropped
            i = e + 1;
        } else if (c == '\n') {
            out += "\\N"; i++;
        } else if (c == '\r') {
            i++;
        } else {
            out += c; i++;
        }
    }
    return out;
}

std::string SrtToAss(const std::string& text) {
    std::ostringstream ass;
    ass << "[Script Info]\nScriptType: v4.00+\nPlayResX: 384\nPlayResY: 288\nWrapStyle: 0\nScaledBorderAndShadow: yes\n\n"
        << "[V4+ Styles]\n"
        << "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, "
           "ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
        << "Style: Default,Arial,18,&H00FFFFFF,&H000000FF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,1,1,1,2,10,10,10,1\n\n"
        << "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";

    std::vector<std::string> lines;
    {
        std::istringstream is(text);
        std::string l;
        while (std::getline(is, l)) {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            lines.push_back(l);
        }
    }
    size_t i = 0;
    while (i < lines.size()) {
        size_t arrow = lines[i].find("-->");
        if (arrow == std::string::npos) { i++; continue; }
        size_t pos = 0;
        long long t0, t1;
        if (!ParseSrtTime(lines[i], pos, t0)) { i++; continue; }
        pos = arrow + 3;
        if (!ParseSrtTime(lines[i], pos, t1)) { i++; continue; }
        i++;
        std::string body;
        while (i < lines.size() && !lines[i].empty()) {
            if (!body.empty()) body += "\n";
            body += lines[i];
            i++;
        }
        ass << "Dialogue: 0," << AssTime(t0) << "," << AssTime(t1) << ",Default,,0,0,0,," << ConvertSrtText(body) << "\n";
    }
    return ass.str();
}

// ------------------------------------------------------------------------------------------------
// provider
// ------------------------------------------------------------------------------------------------

void AssLog(int, const char*, va_list, void*) { /* silent */ }

class TextProvider : public ISubProvider {
public:
    TextProvider(const std::string& path, const OpenOptions& opt) {
        std::vector<uint8_t> raw;
        if (!ReadWholeFile(path, raw)) throw std::runtime_error("Can't open \"" + path + "\"");
        std::string text = DecodeText(raw, opt.charset);

        const std::string ext = LowerExt(path);
        if (ext == ".srt" || (text.find("[Script Info]") == std::string::npos && text.find("-->") != std::string::npos))
            text = SrtToAss(text);

        lib_ = ass_library_init();
        if (!lib_) throw std::runtime_error("libass initialisation failed");
        ass_set_message_cb(lib_, AssLog, nullptr);
        if (!opt.fontDir.empty()) ass_set_fonts_dir(lib_, opt.fontDir.c_str());
        ass_set_extract_fonts(lib_, 1);

        rend_ = ass_renderer_init(lib_);
        if (!rend_) throw std::runtime_error("libass renderer initialisation failed");
        ass_set_fonts(rend_, nullptr, "Arial", ASS_FONTPROVIDER_AUTODETECT, nullptr, 1);

        track_ = ass_read_memory(lib_, const_cast<char*>(text.data()), text.size(), nullptr);
        if (!track_ || track_->n_events == 0) {
            Cleanup();
            throw std::runtime_error("\"" + path + "\": no subtitle event found (unsupported format?)");
        }
        for (int i = 0; i < track_->n_events; i++)
            duration_ = std::max<int64_t>(duration_, track_->events[i].Start + track_->events[i].Duration);
    }

    ~TextProvider() override { Cleanup(); }

    void Render(int64_t ms, int fw, int fh, std::vector<SubImage>& out, int& refW, int& refH) override {
        refW = refH = 0;
        if (fw != w_ || fh != h_) {
            ass_set_frame_size(rend_, fw, fh);
            ass_set_storage_size(rend_, fw, fh);
            w_ = fw; h_ = fh;
        }
        int changed = 0;
        for (ASS_Image* img = ass_render_frame(rend_, track_, ms, &changed); img; img = img->next) {
            if (img->w <= 0 || img->h <= 0) continue;
            const uint32_t color = img->color;                        // 0xRRGGBBTT, TT = transparency
            const uint32_t r = (color >> 24) & 255, g = (color >> 16) & 255, b = (color >> 8) & 255;
            const uint32_t opacity = 255 - (color & 255);
            if (!opacity) continue;

            SubImage s;
            s.x = img->dst_x; s.y = img->dst_y; s.w = img->w; s.h = img->h;
            s.argb.resize((size_t)s.w * s.h);
            for (int y = 0; y < s.h; y++) {
                const uint8_t* src = img->bitmap + (size_t)y * img->stride;
                uint32_t* dst = &s.argb[(size_t)y * s.w];
                for (int x = 0; x < s.w; x++) {
                    uint32_t a = (src[x] * opacity + 127) / 255;
                    dst[x] = (a << 24) | (r << 16) | (g << 8) | b;
                }
            }
            out.push_back(std::move(s));
        }
    }

    int64_t DurationMs() const override { return duration_; }

private:
    void Cleanup() {
        if (track_) { ass_free_track(track_); track_ = nullptr; }
        if (rend_) { ass_renderer_done(rend_); rend_ = nullptr; }
        if (lib_) { ass_library_done(lib_); lib_ = nullptr; }
    }

    ASS_Library* lib_ = nullptr;
    ASS_Renderer* rend_ = nullptr;
    ASS_Track* track_ = nullptr;
    int w_ = 0, h_ = 0;
    int64_t duration_ = 0;
};

} // namespace

std::shared_ptr<ISubProvider> OpenTextSub(const std::string& path, const OpenOptions& opt) {
    return std::make_shared<TextProvider>(path, opt);
}

} // namespace avssub
