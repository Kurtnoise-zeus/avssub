// Minimal MPEG-TS demultiplexer for Blu-ray M2TS (192 byte packets) and plain TS (188 byte packets).
// C++ port of the demuxer used by MeGUI's PgsExtractor.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace avssub {

struct PesPacket {
    int pid = 0;
    int streamId = 0;
    int64_t pts = -1;           // 90 kHz, -1 if absent
    int64_t dts = -1;
    std::vector<uint8_t> payload;
};

struct EsInfo {
    int pid = 0;
    int streamType = 0;
    std::string language;
};

class TsDemux {
public:
    // Elementary streams declared in the PAT/PMT found at the beginning of the file.
    static std::vector<EsInfo> ReadPmt(const std::string& path);

    // Reads [startByte, endByte) (endByte <= 0: until the end) and calls onPes for each complete PES
    // of the wanted PIDs. `cancelled` (optional) is polled between buffers.
    // Throws std::runtime_error on I/O errors, lost synchronisation or encrypted streams.
    static void Run(const std::string& path, int64_t startByte, int64_t endByte,
                    const std::function<bool(int)>& wantPid,
                    const std::function<void(PesPacket&)>& onPes,
                    const std::function<bool()>& cancelled = nullptr);
};

} // namespace avssub
