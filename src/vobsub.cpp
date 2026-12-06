// VobSub (.idx + .sub) - DVD bitmap subtitles.
#include "common.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace avssub {

namespace {

struct VobEvent {
    int64_t startMs = 0;        // absolute start (idx timestamp + SPU delay)
    int64_t endMs = -1;         // -1: until the next event
    std::vector<uint8_t> spu;   // complete SPU packet
};

struct Decoded {
    SubImage image;
    bool valid = false;
};

inline uint32_t RgbToArgb(uint32_t rgb, uint32_t alpha8) { return (alpha8 << 24) | (rgb & 0xFFFFFF); }

class VobSubProvider : public ISubProvider {
public:
    VobSubProvider(const std::string& idxPath, const OpenOptions& opt) {
        ParseIdx(idxPath, opt.track);
        const std::string subPath = idxPath.substr(0, idxPath.size() - 4) + ".sub";
        LoadEvents(subPath);
        if (events_.empty()) throw std::runtime_error("\"" + idxPath + "\": no subtitle found in the selected track");
        ResolveEnds();
    }

    void Render(int64_t ms, int, int, std::vector<SubImage>& out, int& refW, int& refH) override {
        refW = width_; refH = height_;
        // last event with start <= ms
        size_t lo = 0, hi = events_.size();
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (events_[mid].startMs <= ms) lo = mid + 1; else hi = mid;
        }
        if (lo == 0) return;
        size_t idx = lo - 1;
        const VobEvent& e = events_[idx];
        if (ms >= e.endMs) return;

        if (cacheIdx_ != idx) {
            cached_ = Decode(e);
            cacheIdx_ = idx;
        }
        if (cached_.valid) out.push_back(cached_.image);
    }

    bool NativeSize(int& w, int& h) const override { w = width_; h = height_; return w > 0 && h > 0; }
    int64_t DurationMs() const override { return events_.empty() ? 0 : events_.back().endMs; }

private:
    // ---------------------------------------------------------------------------------- .idx
    struct IdxEntry { int64_t ms; uint64_t pos; };

    void ParseIdx(const std::string& path, int wantTrack) {
        std::ifstream f(path);
        if (!f) throw std::runtime_error("Can't open \"" + path + "\"");

        std::map<int, std::vector<IdxEntry>> tracks;
        std::map<int, std::string> langs;
        int cur = -1, langidx = 0;
        std::string line;
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty() || line[0] == '#') continue;

            if (line.compare(0, 5, "size:") == 0) {
                std::sscanf(line.c_str() + 5, " %dx%d", &width_, &height_);
            } else if (line.compare(0, 8, "palette:") == 0) {
                std::string v = line.substr(8);
                std::replace(v.begin(), v.end(), ',', ' ');
                std::istringstream is(v);
                std::string tok;
                int i = 0;
                while (i < 16 && is >> tok) palette_[i++] = (uint32_t)std::strtoul(tok.c_str(), nullptr, 16);
            } else if (line.compare(0, 8, "langidx:") == 0) {
                langidx = std::atoi(line.c_str() + 8);
            } else if (line.compare(0, 3, "id:") == 0) {
                char lang[16] = {};
                int index = -1;
                const char* p = std::strstr(line.c_str(), "index:");
                if (p) index = std::atoi(p + 6);
                std::sscanf(line.c_str(), "id: %15[^,]", lang);
                cur = index >= 0 ? index : cur + 1;
                langs[cur] = lang;
                tracks[cur];
            } else if (line.compare(0, 10, "timestamp:") == 0 && cur >= 0) {
                int h, m, s, ms;
                char sign = '+';
                const char* p = line.c_str() + 10;
                while (*p == ' ') p++;
                if (*p == '-') { sign = '-'; p++; }
                unsigned long long pos = 0;
                const char* fp = std::strstr(p, "filepos:");
                if (std::sscanf(p, "%d:%d:%d:%d", &h, &m, &s, &ms) == 4 && fp &&
                    std::sscanf(fp + 8, " %llx", &pos) == 1) {
                    int64_t t = (((int64_t)h * 60 + m) * 60 + s) * 1000 + ms;
                    if (sign == '-') t = -t;
                    tracks[cur].push_back({ t, pos });
                }
            }
        }
        if (tracks.empty()) throw std::runtime_error("\"" + path + "\": no subtitle track in the .idx file");

        track_ = wantTrack >= 0 ? wantTrack : langidx;
        if (!tracks.count(track_)) {
            if (wantTrack >= 0) throw std::runtime_error("track " + std::to_string(wantTrack) + " not found in the .idx file");
            track_ = tracks.begin()->first;
        }
        entries_ = tracks[track_];
        if (width_ <= 0 || height_ <= 0) { width_ = 720; height_ = 480; }
    }

    // ---------------------------------------------------------------------------------- .sub
    // MPEG-2 program stream: PES private stream 1 (0xBD), substream 0x20 + track
    void LoadEvents(const std::string& subPath) {
        std::vector<uint8_t> data;
        if (!ReadWholeFile(subPath, data)) throw std::runtime_error("Can't open \"" + subPath + "\"");

        const uint8_t sid = (uint8_t)(0x20 + track_);
        for (size_t i = 0; i < entries_.size(); i++) {
            size_t start = (size_t)entries_[i].pos;
            size_t end = (i + 1 < entries_.size()) ? (size_t)entries_[i + 1].pos : data.size();
            if (start >= data.size()) continue;
            end = std::min(end, data.size());

            std::vector<uint8_t> spu;
            size_t want = 0;
            size_t p = start;
            while (p + 4 <= end) {
                // find next start code
                if (data[p] != 0 || data[p + 1] != 0 || data[p + 2] != 1) { p++; continue; }
                uint8_t code = data[p + 3];
                if (code == 0xBA) {                              // pack header
                    if (p + 14 > end) break;
                    size_t stuff = data[p + 13] & 7;
                    p += 14 + stuff;
                } else if (code == 0xBD) {                       // private stream 1
                    if (p + 9 > end) break;
                    size_t plen = ((size_t)data[p + 4] << 8) | data[p + 5];
                    size_t pesEnd = std::min(p + 6 + plen, data.size());
                    size_t hlen = data[p + 8];
                    size_t q = p + 9 + hlen;
                    if (q < pesEnd && data[q] == sid) {
                        q++;
                        if (spu.empty() && q + 2 <= pesEnd) want = ((size_t)data[q] << 8) | data[q + 1];
                        spu.insert(spu.end(), data.begin() + q, data.begin() + pesEnd);
                    }
                    p = pesEnd;
                    if (want && spu.size() >= want) break;
                } else if (code >= 0xB9) {                       // other system / PES packets: skip by length
                    if (p + 6 > end) break;
                    size_t plen = ((size_t)data[p + 4] << 8) | data[p + 5];
                    p += 6 + plen;
                } else {
                    p++;
                }
            }
            if (spu.size() < 4) continue;
            if (want && spu.size() > want) spu.resize(want);

            VobEvent ev;
            ev.startMs = entries_[i].ms;
            ev.spu = std::move(spu);
            if (!ParseTimes(ev)) continue;
            events_.push_back(std::move(ev));
        }
        std::stable_sort(events_.begin(), events_.end(), [](const VobEvent& a, const VobEvent& b) { return a.startMs < b.startMs; });
    }

    // delays of the display (0x01 / 0x00) and stop (0x02) commands -> start / end times
    static bool ParseTimes(VobEvent& ev) {
        const std::vector<uint8_t>& d = ev.spu;
        size_t size = ((size_t)d[0] << 8) | d[1];
        size_t off = ((size_t)d[2] << 8) | d[3];
        if (size > d.size()) size = d.size();
        bool haveStart = false;
        int64_t base = ev.startMs, start = base, stop = -1;

        size_t guard = 0;
        while (off + 4 <= size && guard++ < 64) {
            int64_t date = (((int64_t)d[off] << 8) | d[off + 1]) * 1024 / 90;      // ms
            size_t next = ((size_t)d[off + 2] << 8) | d[off + 3];
            size_t p = off + 4;
            bool end = false;
            while (p < size && !end) {
                uint8_t cmd = d[p++];
                switch (cmd) {
                case 0x00: case 0x01: if (!haveStart) { start = base + date; haveStart = true; } break;
                case 0x02: stop = base + date; break;
                case 0x03: case 0x04: p += 2; break;
                case 0x05: p += 6; break;
                case 0x06: p += 4; break;
                case 0xFF: end = true; break;
                default: end = true; break;
                }
            }
            if (next == off || next >= size) break;
            off = next;
        }
        if (!haveStart) start = base;
        ev.startMs = start;
        ev.endMs = stop;
        return true;
    }

    void ResolveEnds() {
        for (size_t i = 0; i < events_.size(); i++) {
            int64_t next = (i + 1 < events_.size()) ? events_[i + 1].startMs : events_[i].startMs + 5000;
            if (events_[i].endMs < 0 || events_[i].endMs > next + 60000) events_[i].endMs = next;
            if (events_[i].endMs <= events_[i].startMs) events_[i].endMs = std::max(next, events_[i].startMs + 1);
        }
    }

    // ---------------------------------------------------------------------------------- SPU bitmap
    Decoded Decode(const VobEvent& ev) const {
        Decoded res;
        const std::vector<uint8_t>& d = ev.spu;
        size_t size = std::min<size_t>(((size_t)d[0] << 8) | d[1], d.size());
        size_t off = ((size_t)d[2] << 8) | d[3];

        int colors[4] = { 0, 1, 2, 3 }, alpha[4] = { 15, 15, 15, 15 };
        int x1 = 0, x2 = -1, y1 = 0, y2 = -1;
        size_t top = 0, bottom = 0;
        bool haveArea = false, haveRle = false;
        size_t guard = 0;

        while (off + 4 <= size && guard++ < 64) {
            size_t next = ((size_t)d[off + 2] << 8) | d[off + 3];
            size_t p = off + 4;
            bool end = false;
            while (p < size && !end) {
                uint8_t cmd = d[p++];
                switch (cmd) {
                case 0x00: case 0x01: case 0x02: break;
                case 0x03:
                    if (p + 2 > size) { end = true; break; }
                    colors[3] = d[p] >> 4; colors[2] = d[p] & 15; colors[1] = d[p + 1] >> 4; colors[0] = d[p + 1] & 15;
                    p += 2; break;
                case 0x04:
                    if (p + 2 > size) { end = true; break; }
                    alpha[3] = d[p] >> 4; alpha[2] = d[p] & 15; alpha[1] = d[p + 1] >> 4; alpha[0] = d[p + 1] & 15;
                    p += 2; break;
                case 0x05:
                    if (p + 6 > size) { end = true; break; }
                    x1 = (d[p] << 4) | (d[p + 1] >> 4);
                    x2 = ((d[p + 1] & 15) << 8) | d[p + 2];
                    y1 = (d[p + 3] << 4) | (d[p + 4] >> 4);
                    y2 = ((d[p + 4] & 15) << 8) | d[p + 5];
                    haveArea = true;
                    p += 6; break;
                case 0x06:
                    if (p + 4 > size) { end = true; break; }
                    top = ((size_t)d[p] << 8) | d[p + 1];
                    bottom = ((size_t)d[p + 2] << 8) | d[p + 3];
                    haveRle = true;
                    p += 4; break;
                default: end = true; break;      // 0xFF and unknown commands
                }
            }
            if (next == off || next >= size) break;
            off = next;
        }
        if (!haveArea || !haveRle) return res;

        const int w = x2 - x1 + 1, h = y2 - y1 + 1;
        if (w <= 0 || h <= 0 || w > 2048 || h > 2048) return res;

        uint32_t pal[4];
        bool anyVisible = false;
        for (int i = 0; i < 4; i++) {
            uint32_t a = (uint32_t)alpha[i] * 17;
            pal[i] = RgbToArgb(palette_[colors[i] & 15], a);
            if (a) anyVisible = true;
        }
        if (!anyVisible) return res;

        SubImage& im = res.image;
        im.x = x1; im.y = y1; im.w = w; im.h = h;
        im.argb.assign((size_t)w * h, 0);

        // two interlaced fields, 4 bit RLE
        auto decodeField = [&](size_t start, int firstRow) {
            size_t pos = start * 2;                 // in nibbles
            const size_t limit = d.size() * 2;
            auto nibble = [&]() -> int {
                if (pos >= limit) return 0;
                int v = (d[pos >> 1] >> ((pos & 1) ? 0 : 4)) & 15;
                pos++;
                return v;
            };
            int x = 0, y = firstRow;
            while (y < h && pos < limit) {
                int v = nibble();
                if (v < 4) { v = (v << 4) | nibble(); if (v < 16) { v = (v << 4) | nibble(); if (v < 64) v = (v << 4) | nibble(); } }
                int len = v >> 2, color = v & 3;
                if (len == 0) len = w - x;           // up to the end of the line
                for (int k = 0; k < len && x < w; k++, x++)
                    im.argb[(size_t)y * w + x] = pal[color];
                if (x >= w) {
                    x = 0; y += 2;
                    if (pos & 1) pos++;              // byte alignment at the end of a line
                }
            }
        };
        decodeField(top, 0);
        decodeField(bottom, 1);

        res.valid = true;
        return res;
    }

    int width_ = 0, height_ = 0;
    int track_ = 0;
    uint32_t palette_[16] = {};
    std::vector<IdxEntry> entries_;
    std::vector<VobEvent> events_;

    size_t cacheIdx_ = (size_t)-1;
    Decoded cached_;
};

} // namespace

std::shared_ptr<ISubProvider> OpenVobSub(const std::string& path, const OpenOptions& opt) {
    return std::make_shared<VobSubProvider>(path, opt);
}

} // namespace avssub
