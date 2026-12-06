// PGS (HDMV Presentation Graphics) - Blu-ray bitmap subtitles.
//   .sup          raw segment dump ("PG" header, BDSup2Sub / mkvmerge format)
//   .m2ts / .ts   transport stream, the PGS stream is selected with `track` (rank among the 0x90 streams)
//   .mpls         Blu-ray playlist, clips are joined and the time rebased like MeGUI's PgsExtractor does
// AACS encrypted streams are not supported.
#include "common.h"
#include "ts_demux.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace avssub {

namespace {

constexpr uint8_t SEG_PDS = 0x14, SEG_ODS = 0x15, SEG_PCS = 0x16, SEG_WDS = 0x17, SEG_END = 0x80;

struct Segment {
    int64_t pts = 0;            // 90 kHz, already rebased
    uint8_t type = 0;
    std::vector<uint8_t> data;
};

inline int U16(const uint8_t* p) { return (p[0] << 8) | p[1]; }

// ------------------------------------------------------------------------------------------------
// decoded model
// ------------------------------------------------------------------------------------------------

struct PgsObject {
    int w = 0, h = 0;
    std::vector<uint8_t> rle;
    std::vector<uint8_t> idx;       // palette indexes, w * h (filled when the last fragment arrives)
};

struct EvImage {
    std::shared_ptr<PgsObject> obj;
    int x = 0, y = 0;
    bool cropped = false;
    int cx = 0, cy = 0, cw = 0, ch = 0;
};

struct PgsEvent {
    int64_t startMs = 0, endMs = 0;
    int screenW = 0, screenH = 0;
    std::array<uint32_t, 256> palette{};     // 0xAARRGGBB
    std::vector<EvImage> images;             // empty = clear
};

void DecodeRle(PgsObject& o) {
    o.idx.assign((size_t)o.w * o.h, 0);
    const std::vector<uint8_t>& rle = o.rle;
    size_t i = 0;
    int x = 0, y = 0;
    while (i < rle.size() && y < o.h) {
        int b = rle[i++];
        int len = 1, color = b;
        if (b == 0) {
            if (i >= rle.size()) break;
            int c = rle[i++];
            if (c == 0) { x = 0; y++; continue; }               // end of line
            int type = c & 0xC0;
            if (type == 0x00) { len = c & 0x3F; color = 0; }
            else if (type == 0x40) {
                if (i >= rle.size()) break;
                len = ((c & 0x3F) << 8) | rle[i++]; color = 0;
            } else if (type == 0x80) {
                if (i >= rle.size()) break;
                len = c & 0x3F; color = rle[i++];
            } else {
                if (i + 1 >= rle.size()) break;
                len = ((c & 0x3F) << 8) | rle[i++]; color = rle[i++];
            }
        }
        for (int k = 0; k < len && x < o.w; k++, x++) o.idx[(size_t)y * o.w + x] = (uint8_t)color;
    }
    o.rle.clear();
    o.rle.shrink_to_fit();
}

uint32_t YCrCbToArgb(int yy, int cr, int cb, int alpha, bool bt709) {
    const double kr = bt709 ? 0.2126 : 0.299, kb = bt709 ? 0.0722 : 0.114, kg = 1.0 - kr - kb;
    double y = (yy - 16) / 219.0, pcb = (cb - 128) / 224.0, pcr = (cr - 128) / 224.0;
    double r = y + 2.0 * (1.0 - kr) * pcr;
    double b = y + 2.0 * (1.0 - kb) * pcb;
    double g = (y - kr * r - kb * b) / kg;
    auto cl = [](double v) { return (uint32_t)std::clamp((int)std::lround(v * 255.0), 0, 255); };
    return ((uint32_t)std::clamp(alpha, 0, 255) << 24) | (cl(r) << 16) | (cl(g) << 8) | cl(b);
}

// ------------------------------------------------------------------------------------------------
// display set state machine
// ------------------------------------------------------------------------------------------------

class PgsBuilder {
public:
    std::vector<PgsEvent> events;

    // A new clip / playlist item: the next display set must start an epoch again.
    void ResetEpoch() { epoch_ = false; inSet_ = false; objects_.clear(); palettes_.clear(); }

    void Feed(const Segment& s) {
        const std::vector<uint8_t>& d = s.data;
        switch (s.type) {
        case SEG_PCS: OnPcs(s); break;
        case SEG_PDS: if (inSet_ && d.size() >= 2) OnPds(d); break;
        case SEG_ODS: if (inSet_ && d.size() >= 4) OnOds(d); break;
        case SEG_END: if (inSet_) OnEnd(); break;
        default: break;                                   // WDS: windows are not needed
        }
    }

private:
    struct Comp { int id, x, y; bool cropped; int cx, cy, cw, ch; };
    using Palette = std::array<uint32_t, 256>;            // packed Y, Cr, Cb, A (as in the PDS)

    void OnPcs(const Segment& s) {
        const std::vector<uint8_t>& d = s.data;
        inSet_ = false;
        if (d.size() < 11) return;
        screenW_ = U16(&d[0]);
        screenH_ = U16(&d[2]);
        int state = d[7] & 0xC0;
        if (state == 0x80 || state == 0x40) {             // epoch start / acquisition point
            objects_.clear();
            palettes_.clear();
            epoch_ = true;
        }
        if (!epoch_) return;                              // a normal display set can only be decoded after an epoch start

        pts_ = s.pts;
        paletteId_ = d[9];
        int count = d[10];
        comps_.clear();
        size_t p = 11;
        for (int i = 0; i < count && p + 8 <= d.size(); i++) {
            Comp c{};
            c.id = U16(&d[p]);
            c.cropped = (d[p + 3] & 0x80) != 0;
            c.x = U16(&d[p + 4]);
            c.y = U16(&d[p + 6]);
            p += 8;
            if (c.cropped && p + 8 <= d.size()) {
                c.cx = U16(&d[p]); c.cy = U16(&d[p + 2]); c.cw = U16(&d[p + 4]); c.ch = U16(&d[p + 6]);
                p += 8;
            } else c.cropped = false;
            comps_.push_back(c);
        }
        inSet_ = true;
    }

    void OnPds(const std::vector<uint8_t>& d) {
        Palette& pal = palettes_[d[0]];
        for (size_t q = 2; q + 5 <= d.size(); q += 5) {
            pal[d[q]] = ((uint32_t)d[q + 1] << 24) | ((uint32_t)d[q + 2] << 16) | ((uint32_t)d[q + 3] << 8) | d[q + 4];
        }
    }

    void OnOds(const std::vector<uint8_t>& d) {
        int id = U16(&d[0]);
        int flag = d[3];
        if (flag & 0x80) {                                 // first fragment
            if (d.size() < 11) return;
            auto o = std::make_shared<PgsObject>();
            o->w = U16(&d[7]);
            o->h = U16(&d[9]);
            if (o->w <= 0 || o->h <= 0 || (int64_t)o->w * o->h > 16LL * 1024 * 1024) return;
            o->rle.assign(d.begin() + 11, d.end());
            objects_[id] = o;
        } else {
            auto it = objects_.find(id);
            if (it == objects_.end() || it->second->rle.empty()) return;
            it->second->rle.insert(it->second->rle.end(), d.begin() + 4, d.end());
        }
        if (flag & 0x40) {                                 // last fragment
            auto it = objects_.find(id);
            if (it != objects_.end() && it->second->idx.empty()) DecodeRle(*it->second);
        }
    }

    void OnEnd() {
        inSet_ = false;
        PgsEvent ev;
        ev.startMs = pts_ / 90;
        ev.screenW = screenW_; ev.screenH = screenH_;

        const bool bt709 = screenH_ >= 720;
        auto pit = palettes_.find(paletteId_);
        ev.palette.fill(0);
        if (pit != palettes_.end()) {
            for (int i = 0; i < 256; i++) {
                uint32_t v = pit->second[i];
                ev.palette[i] = YCrCbToArgb((v >> 24) & 255, (v >> 16) & 255, (v >> 8) & 255, v & 255, bt709);
            }
        }
        for (const Comp& c : comps_) {
            auto it = objects_.find(c.id);
            if (it == objects_.end() || it->second->idx.empty()) continue;
            EvImage im;
            im.obj = it->second;
            im.x = c.x; im.y = c.y;
            im.cropped = c.cropped; im.cx = c.cx; im.cy = c.cy; im.cw = c.cw; im.ch = c.ch;
            ev.images.push_back(std::move(im));
        }
        events.push_back(std::move(ev));
    }

    bool epoch_ = false, inSet_ = false;
    int screenW_ = 0, screenH_ = 0, paletteId_ = 0;
    int64_t pts_ = 0;
    std::vector<Comp> comps_;
    std::map<int, std::shared_ptr<PgsObject>> objects_;
    std::map<int, Palette> palettes_;
};

// ------------------------------------------------------------------------------------------------
// display set gate: groups the segments from a PCS to the END segment, so that a whole display set
// can be accepted or dropped (play item range of a playlist) before it is given to the builder
// ------------------------------------------------------------------------------------------------

class DsGate {
public:
    DsGate(PgsBuilder& b, int64_t in90, int64_t out90, int64_t shift90)
        : b_(b), in_(in90), out_(out90), shift_(shift90) {}

    void Feed(Segment s) {
        if (s.type == SEG_PCS) { cur_.clear(); active_ = true; }
        if (!active_) return;
        cur_.push_back(std::move(s));
        if (cur_.back().type == SEG_END) {
            active_ = false;
            int64_t pts = cur_[0].pts;
            if (pts >= in_ && pts < out_) {
                for (Segment& x : cur_) {
                    x.pts = std::max<int64_t>(0, x.pts + shift_);
                    b_.Feed(x);
                }
            }
            cur_.clear();
        }
    }

private:
    PgsBuilder& b_;
    int64_t in_, out_, shift_;
    std::vector<Segment> cur_;
    bool active_ = false;
};

// ------------------------------------------------------------------------------------------------
// PES -> segments (a segment may span two PES packets)
// ------------------------------------------------------------------------------------------------

class SegmentParser {
public:
    template <typename Sink>
    void Feed(const PesPacket& pes, Sink&& sink) {
        std::vector<uint8_t> data;
        const size_t carryLen = carry_.size();
        if (carryLen) {
            data = carry_;
            data.insert(data.end(), pes.payload.begin(), pes.payload.end());
        } else data = pes.payload;

        size_t pos = 0;
        while (pos + 3 <= data.size()) {
            size_t size = ((size_t)data[pos + 1] << 8) | data[pos + 2];
            if (pos + 3 + size > data.size()) break;
            Segment s;
            s.type = data[pos];
            s.pts = (pos < carryLen) ? carryPts_ : pes.pts;
            s.data.assign(data.begin() + pos + 3, data.begin() + pos + 3 + size);
            pos += 3 + size;
            if (s.pts >= 0) sink(std::move(s));
        }
        size_t rest = data.size() - pos;
        if (rest > 0 && rest < (1u << 17)) {
            bool fromCarry = pos < carryLen;
            carry_.assign(data.begin() + pos, data.end());
            if (!fromCarry) carryPts_ = pes.pts;
        } else carry_.clear();
    }

private:
    std::vector<uint8_t> carry_;
    int64_t carryPts_ = 0;
};

// ------------------------------------------------------------------------------------------------
// MPLS playlist
// ------------------------------------------------------------------------------------------------

struct PlayItem {
    std::string clip;
    int64_t in90 = 0, out90 = 0;
    int angles = 1;
    std::vector<int> pgPids;            // PGS PIDs in STN_table order
};

struct Mpls {
    std::vector<PlayItem> items;
};

class MplsReader {
public:
    static Mpls Parse(const std::vector<uint8_t>& d, const std::string& path) {
        MplsReader r(d);
        if (d.size() < 40 || r.ascii(0, 4) != "MPLS") throw std::runtime_error("Not an MPLS file: " + path);
        Mpls pl;
        size_t p = r.u32(8);
        int nItems = r.u16(p + 6);
        p += 10;
        for (int i = 0; i < nItems; i++) {
            size_t itemStart = p;
            size_t itemEnd = itemStart + 2 + r.u16(p);
            p += 2;
            PlayItem it;
            it.clip = r.ascii(p, 5);
            p += 5 + 4;
            int flags = r.u16(p); p += 2;
            bool multiAngle = ((flags >> 4) & 1) != 0;
            p += 1;
            it.in90 = (int64_t)r.u32(p) * 2; p += 4;
            it.out90 = (int64_t)r.u32(p) * 2; p += 4;
            p += 8 + 1 + 1 + 2;
            if (multiAngle) {
                int n = r.u8(p); p += 2;
                it.angles = std::max(1, n);
                p += (size_t)(it.angles - 1) * (5 + 4 + 1);
            }
            r.parseStn(p, it);
            pl.items.push_back(std::move(it));
            p = itemEnd;
        }
        if (pl.items.empty()) throw std::runtime_error("MPLS without PlayItem: " + path);
        return pl;
    }

private:
    explicit MplsReader(const std::vector<uint8_t>& d) : d_(d) {}
    void check(size_t p, size_t n) const { if (p + n > d_.size()) throw std::runtime_error("MPLS truncated or invalid"); }
    int u8(size_t p) const { check(p, 1); return d_[p]; }
    int u16(size_t p) const { check(p, 2); return (d_[p] << 8) | d_[p + 1]; }
    size_t u32(size_t p) const { check(p, 4); return ((size_t)d_[p] << 24) | ((size_t)d_[p + 1] << 16) | ((size_t)d_[p + 2] << 8) | d_[p + 3]; }
    std::string ascii(size_t p, size_t n) const { check(p, n); return std::string((const char*)&d_[p], n); }

    size_t skipStream(size_t p) const {
        p += 1 + u8(p);
        p += 1 + u8(p);
        return p;
    }

    void parseStn(size_t p, PlayItem& it) const {
        p += 4;
        int nVideo = u8(p), nAudio = u8(p + 1), nPg = u8(p + 2);
        p += 7 + 5;
        for (int i = 0; i < nVideo + nAudio; i++) p = skipStream(p);
        for (int i = 0; i < nPg; i++) {
            int entryLen = u8(p), entryType = u8(p + 1);
            int pid = 0;
            if (entryType == 1) pid = u16(p + 2);
            else if (entryType == 2) pid = u16(p + 4);
            else if (entryType == 3 || entryType == 4) pid = u16(p + 3);
            p += 1 + entryLen;
            p += 1 + u8(p);                                 // stream attributes
            it.pgPids.push_back(pid);
        }
    }

    const std::vector<uint8_t>& d_;
};

// ------------------------------------------------------------------------------------------------
// loading
// ------------------------------------------------------------------------------------------------

void LoadSup(const std::string& path, PgsBuilder& b) {
    std::vector<uint8_t> d;
    if (!ReadWholeFile(path, d)) throw std::runtime_error("Can't open \"" + path + "\"");
    DsGate gate(b, INT64_MIN, INT64_MAX, 0);
    size_t p = 0;
    while (p + 13 <= d.size()) {
        if (d[p] != 'P' || d[p + 1] != 'G') { p++; continue; }       // resync
        uint32_t pts = ((uint32_t)d[p + 2] << 24) | (d[p + 3] << 16) | (d[p + 4] << 8) | d[p + 5];
        Segment s;
        s.pts = pts;
        s.type = d[p + 10];
        size_t size = ((size_t)d[p + 11] << 8) | d[p + 12];
        if (p + 13 + size > d.size()) break;
        s.data.assign(d.begin() + p + 13, d.begin() + p + 13 + size);
        p += 13 + size;
        gate.Feed(std::move(s));
    }
}

std::vector<EsInfo> PgsStreams(const std::string& path) {
    std::vector<EsInfo> out;
    for (const EsInfo& es : TsDemux::ReadPmt(path))
        if (es.streamType == 0x90) out.push_back(es);
    return out;
}

// first video PTS: the time base of a stand-alone M2TS (same rule as the extractor)
int64_t FirstVideoPts(const std::string& path) {
    std::set<int> video;
    for (const EsInfo& es : TsDemux::ReadPmt(path))
        if (es.streamType == 0x02 || es.streamType == 0x1b || es.streamType == 0xea || es.streamType == 0x24) video.insert(es.pid);
    int64_t first = INT64_MAX;
    TsDemux::Run(path, 0, 8LL << 20, [&](int pid) { return video.count(pid) > 0; },
                 [&](PesPacket& p) {
                     if (p.streamId >= 0xe0 && p.streamId <= 0xef && p.pts >= 0) first = std::min(first, p.pts);
                 });
    return first == INT64_MAX ? 0 : first;
}

void ReadClip(const std::string& file, int pid, PgsBuilder& b, int64_t in90, int64_t out90, int64_t shift90) {
    DsGate gate(b, in90, out90, shift90);
    SegmentParser parser;
    int64_t lastPts = 0;
    b.ResetEpoch();
    TsDemux::Run(file, 0, 0, [&](int p) { return p == pid; },
                 [&](PesPacket& pes) {
                     if (pes.payload.empty()) return;
                     parser.Feed(pes, [&](Segment s) {
                         lastPts = s.pts;
                         gate.Feed(std::move(s));
                     });
                 },
                 [&]() { return out90 != INT64_MAX && lastPts > out90 + 5 * 90000LL; });
}

void LoadTs(const std::string& path, int track, PgsBuilder& b) {
    std::vector<EsInfo> pgs = PgsStreams(path);
    if (pgs.empty()) throw std::runtime_error("\"" + path + "\": no PGS stream found");
    if (track < 0) track = 0;
    if (track >= (int)pgs.size())
        throw std::runtime_error("\"" + path + "\" has only " + std::to_string(pgs.size()) + " PGS stream(s), track " + std::to_string(track) + " requested");
    int64_t base = FirstVideoPts(path);
    ReadClip(path, pgs[track].pid, b, INT64_MIN, INT64_MAX, -base);
}

void LoadMpls(const std::string& path, int track, PgsBuilder& b) {
    std::vector<uint8_t> raw;
    if (!ReadWholeFile(path, raw)) throw std::runtime_error("Can't open \"" + path + "\"");
    Mpls pl = MplsReader::Parse(raw, path);
    if (track < 0) track = 0;

    size_t sep = path.find_last_of("/\\");
    std::string dir = sep == std::string::npos ? std::string(".") : path.substr(0, sep);
    std::string streamDir = dir + "/../STREAM/";

    int64_t offset = 0;
    for (const PlayItem& it : pl.items) {
        if (track >= (int)it.pgPids.size())
            throw std::runtime_error("Playlist has only " + std::to_string(it.pgPids.size()) + " PGS stream(s), track " + std::to_string(track) + " requested");
        std::string file = streamDir + it.clip + ".m2ts";
        ReadClip(file, it.pgPids[track], b, it.in90, it.out90, offset - it.in90);
        offset += std::max<int64_t>(0, it.out90 - it.in90);
    }
}

// ------------------------------------------------------------------------------------------------
// provider
// ------------------------------------------------------------------------------------------------

class PgsProvider : public ISubProvider {
public:
    PgsProvider(const std::string& path, const OpenOptions& opt) {
        PgsBuilder b;
        const std::string ext = LowerExt(path);
        if (ext == ".sup") LoadSup(path, b);
        else if (ext == ".mpls") LoadMpls(path, opt.track, b);
        else LoadTs(path, opt.track, b);

        events_ = std::move(b.events);
        if (events_.empty()) throw std::runtime_error("\"" + path + "\": no PGS subtitle found");

        std::stable_sort(events_.begin(), events_.end(), [](const PgsEvent& a, const PgsEvent& c) { return a.startMs < c.startMs; });
        for (size_t i = 0; i < events_.size(); i++) {
            events_[i].endMs = (i + 1 < events_.size()) ? events_[i + 1].startMs : events_[i].startMs + 5000;
            if (events_[i].screenW > 0) { w_ = events_[i].screenW; h_ = events_[i].screenH; }
        }
    }

    void Render(int64_t ms, int, int, std::vector<SubImage>& out, int& refW, int& refH) override {
        size_t lo = 0, hi = events_.size();
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (events_[mid].startMs <= ms) lo = mid + 1; else hi = mid;
        }
        if (lo == 0) return;
        const size_t idx = lo - 1;
        const PgsEvent& ev = events_[idx];
        if (ms >= ev.endMs || ev.images.empty()) return;

        refW = ev.screenW > 0 ? ev.screenW : w_;
        refH = ev.screenH > 0 ? ev.screenH : h_;

        if (cacheIdx_ != idx) {
            cache_.clear();
            for (const EvImage& im : ev.images) {
                int ox = 0, oy = 0, w = im.obj->w, h = im.obj->h;
                if (im.cropped) {
                    ox = std::clamp(im.cx, 0, im.obj->w); oy = std::clamp(im.cy, 0, im.obj->h);
                    w = std::min(im.cw, im.obj->w - ox); h = std::min(im.ch, im.obj->h - oy);
                }
                if (w <= 0 || h <= 0) continue;
                SubImage s;
                s.x = im.x; s.y = im.y; s.w = w; s.h = h;
                s.argb.resize((size_t)w * h);
                for (int y = 0; y < h; y++) {
                    const uint8_t* src = &im.obj->idx[(size_t)(y + oy) * im.obj->w + ox];
                    uint32_t* dst = &s.argb[(size_t)y * w];
                    for (int x = 0; x < w; x++) dst[x] = ev.palette[src[x]];
                }
                cache_.push_back(std::move(s));
            }
            cacheIdx_ = idx;
        }
        out.insert(out.end(), cache_.begin(), cache_.end());
    }

    bool NativeSize(int& w, int& h) const override { w = w_; h = h_; return w > 0 && h > 0; }
    int64_t DurationMs() const override { return events_.empty() ? 0 : events_.back().endMs; }

private:
    std::vector<PgsEvent> events_;
    int w_ = 0, h_ = 0;
    size_t cacheIdx_ = (size_t)-1;
    std::vector<SubImage> cache_;
};

} // namespace

std::shared_ptr<ISubProvider> OpenPgsSub(const std::string& path, const OpenOptions& opt) {
    return std::make_shared<PgsProvider>(path, opt);
}

} // namespace avssub
