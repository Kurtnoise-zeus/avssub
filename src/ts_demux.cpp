#include "ts_demux.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <stdexcept>

namespace avssub {

namespace {

int DetectPacketSize(const uint8_t* head, size_t count) {
    for (int size : { 192, 188 }) {
        int off = size == 192 ? 4 : 0;
        int ok = 0, n = 0;
        for (size_t i = 0; off + i * size < count && n < 8; i++, n++)
            if (head[off + i * size] == 0x47) ok++;
        if (n >= 3 && ok == n) return size;
    }
    throw std::runtime_error("Unrecognized transport stream (no 0x47 sync byte with 188/192 byte packets)");
}

int64_t ReadTs(const uint8_t* d) {
    return ((int64_t)(d[0] & 0x0e) << 29) | ((int64_t)d[1] << 22) | ((int64_t)(d[2] & 0xfe) << 14) |
           ((int64_t)d[3] << 7) | ((int64_t)d[4] >> 1);
}

class PesBuilder {
public:
    explicit PesBuilder(int pid) : pid_(pid) {}

    void Begin(const uint8_t* b, size_t n, bool scrambled) {
        buf_.assign(b, b + n);
        active_ = true;
        scrambled_ = scrambled;
    }
    void Append(const uint8_t* b, size_t n) {
        if (active_) buf_.insert(buf_.end(), b, b + n);
    }

    // returns true and fills `out` if a PES was complete
    bool Finish(PesPacket& out) {
        if (!active_) return false;
        active_ = false;
        const std::vector<uint8_t>& d = buf_;

        if (d.size() < 9 || d[0] != 0 || d[1] != 0 || d[2] != 1) {
            if (scrambled_ || d.size() >= 9) {
                char msg[160];
                std::snprintf(msg, sizeof msg, "Invalid PES header on PID 0x%04X: the stream is probably AACS-encrypted (decrypt the disc first)", pid_);
                throw std::runtime_error(msg);
            }
            return false;
        }
        out.pid = pid_;
        out.streamId = d[3];
        out.pts = out.dts = -1;
        int flags = d[7] >> 6;
        size_t start = 9 + (size_t)d[8];
        if (start > d.size()) return false;
        if ((flags & 2) && d.size() >= 14) out.pts = ReadTs(&d[9]);
        if (flags == 3 && d.size() >= 19) out.dts = ReadTs(&d[14]);

        size_t pesLen = ((size_t)d[4] << 8) | d[5];
        size_t total = pesLen == 0 ? d.size() : std::min(d.size(), 6 + pesLen);
        size_t plen = total > start ? total - start : 0;
        out.payload.assign(d.begin() + start, d.begin() + start + plen);
        return true;
    }

private:
    int pid_;
    std::vector<uint8_t> buf_;
    bool active_ = false;
    bool scrambled_ = false;
};

} // namespace

void TsDemux::Run(const std::string& path, int64_t startByte, int64_t endByte,
                  const std::function<bool(int)>& wantPid,
                  const std::function<void(PesPacket&)>& onPes,
                  const std::function<bool()>& cancelled) {
    std::ifstream fs(path, std::ios::binary);
    if (!fs) throw std::runtime_error("Can't open \"" + path + "\"");
    fs.seekg(0, std::ios::end);
    const int64_t len = (int64_t)fs.tellg();
    fs.seekg(0);

    std::vector<uint8_t> head(192 * 8);
    fs.read(reinterpret_cast<char*>(head.data()), (std::streamsize)head.size());
    const size_t got = (size_t)fs.gcount();
    const int psize = DetectPacketSize(head.data(), got);
    const int off = psize == 192 ? 4 : 0;

    if (endByte <= 0 || endByte > len) endByte = len;
    startByte = startByte / psize * psize;
    fs.clear();
    fs.seekg(startByte);

    std::map<int, PesBuilder> builders;
    std::vector<uint8_t> buf((size_t)psize * 4096);
    int64_t pos = startByte;

    while (pos < endByte) {
        if (cancelled && cancelled()) return;
        size_t want = (size_t)std::min<int64_t>((int64_t)buf.size(), endByte - pos);
        want -= want % psize;
        if (!want) break;
        fs.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)want);
        size_t n = (size_t)fs.gcount();
        n -= n % psize;
        if (!n) break;

        for (size_t o = 0; o < n; o += psize) {
            const uint8_t* b = &buf[o + off];
            if (b[0] != 0x47) throw std::runtime_error("Transport stream sync lost at offset " + std::to_string(pos + (int64_t)o));

            int pid = ((b[1] & 0x1f) << 8) | b[2];
            if (pid == 0x1fff) continue;
            if (wantPid && !wantPid(pid)) continue;
            if (!wantPid && pid == 0) continue;
            if (b[1] & 0x80) continue;                          // transport_error_indicator

            bool pusi = (b[1] & 0x40) != 0;
            int afc = (b[3] >> 4) & 3;
            if (!(afc & 1)) continue;                           // no payload
            size_t p = 4;
            if (afc & 2) p += 1 + b[4];
            if (p >= 188) continue;

            auto it = builders.find(pid);
            if (it == builders.end()) it = builders.emplace(pid, PesBuilder(pid)).first;
            PesBuilder& pb = it->second;

            if (pusi) {
                PesPacket done;
                if (pb.Finish(done)) onPes(done);
                pb.Begin(b + p, 188 - p, ((b[3] >> 6) & 3) != 0);
            } else {
                pb.Append(b + p, 188 - p);
            }
        }
        pos += (int64_t)n;
        if (n < want) break;
    }

    for (auto& kv : builders) {
        PesPacket done;
        if (kv.second.Finish(done)) onPes(done);
    }
}

std::vector<EsInfo> TsDemux::ReadPmt(const std::string& path) {
    std::vector<EsInfo> result;
    std::ifstream fs(path, std::ios::binary);
    if (!fs) throw std::runtime_error("Can't open \"" + path + "\"");
    fs.seekg(0, std::ios::end);
    const int64_t flen = (int64_t)fs.tellg();
    fs.seekg(0);

    std::vector<uint8_t> head(192 * 8);
    fs.read(reinterpret_cast<char*>(head.data()), (std::streamsize)head.size());
    const int psize = DetectPacketSize(head.data(), (size_t)fs.gcount());
    const int off = psize == 192 ? 4 : 0;

    std::vector<int> pmtPids;
    std::vector<uint8_t> pkt((size_t)psize);
    fs.clear();
    fs.seekg(0);
    const int64_t limit = std::min<int64_t>(flen, 4LL << 20);

    while ((int64_t)fs.tellg() + psize <= limit) {
        fs.read(reinterpret_cast<char*>(pkt.data()), psize);
        if (fs.gcount() != psize) break;
        const uint8_t* b = &pkt[off];
        if (b[0] != 0x47) break;
        int pid = ((b[1] & 0x1f) << 8) | b[2];
        bool pusi = (b[1] & 0x40) != 0;
        int afc = (b[3] >> 4) & 3;
        if (!pusi || !(afc & 1)) continue;
        size_t p = 4;
        if (afc & 2) p += 1 + b[4];
        if (p >= 188) continue;
        p += 1 + b[p];                                           // pointer_field
        if (p + 12 > 188) continue;

        int tableId = b[p];
        int secLen = ((b[p + 1] & 0x0f) << 8) | b[p + 2];
        int secEnd = (int)std::min<size_t>(188, p + 3 + secLen) - 4;           // without CRC

        if (pid == 0 && tableId == 0) {
            for (int q = (int)p + 8; q + 4 <= secEnd; q += 4) {
                int prog = (b[q] << 8) | b[q + 1];
                int ppid = ((b[q + 2] & 0x1f) << 8) | b[q + 3];
                if (prog != 0 && std::find(pmtPids.begin(), pmtPids.end(), ppid) == pmtPids.end()) pmtPids.push_back(ppid);
            }
        } else if (tableId == 2 && std::find(pmtPids.begin(), pmtPids.end(), pid) != pmtPids.end()) {
            int progInfoLen = ((b[p + 10] & 0x0f) << 8) | b[p + 11];
            int q = (int)p + 12 + progInfoLen;
            while (q + 5 <= secEnd) {
                EsInfo es;
                es.streamType = b[q];
                es.pid = ((b[q + 1] & 0x1f) << 8) | b[q + 2];
                int esInfoLen = ((b[q + 3] & 0x0f) << 8) | b[q + 4];
                int dq = q + 5, dend = std::min(secEnd, dq + esInfoLen);
                while (dq + 2 <= dend) {
                    int tag = b[dq], dlen = b[dq + 1];
                    if (tag == 0x0a && dlen >= 3 && dq + 5 <= dend) es.language.assign(reinterpret_cast<const char*>(&b[dq + 2]), 3);
                    dq += 2 + dlen;
                }
                result.push_back(es);
                q += 5 + esInfoLen;
            }
            return result;
        }
    }
    return result;
}

} // namespace avssub
