#include "common.h"

#include <algorithm>
#include <cctype>
#include <fstream>

namespace avssub {

std::string LowerExt(const std::string& path) {
    size_t dot = path.find_last_of('.');
    size_t sep = path.find_last_of("/\\");
    if (dot == std::string::npos || (sep != std::string::npos && dot < sep)) return "";
    std::string e = path.substr(dot);
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return e;
}

bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& data) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    std::streamoff len = f.tellg();
    if (len < 0) return false;
    data.resize((size_t)len);
    f.seekg(0);
    if (len > 0) f.read(reinterpret_cast<char*>(data.data()), len);
    return !!f;
}

static bool FileExists(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return !!f;
}

std::shared_ptr<ISubProvider> OpenProvider(const std::string& path, const OpenOptions& opt) {
    const std::string ext = LowerExt(path);

    if (ext == ".idx") return OpenVobSub(path, opt);
    if (ext == ".sub") {
        std::string idx = path.substr(0, path.size() - 4) + ".idx";
        if (FileExists(idx)) return OpenVobSub(idx, opt);
        throw std::runtime_error("\"" + path + "\": a VobSub .sub file needs its .idx file next to it (MicroDVD .sub is not supported)");
    }
    if (ext == ".sup" || ext == ".m2ts" || ext == ".mts" || ext == ".ts" || ext == ".mpls")
        return OpenPgsSub(path, opt);

    // everything else is handled by the text engine (ass, ssa, srt, ...)
    return OpenTextSub(path, opt);
}

} // namespace avssub
