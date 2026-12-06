#include "timing.h"
#include "common.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace avssub {

FrameTimer::FrameTimer(double fpsNum, double fpsDen) : fps_(fpsDen > 0 ? fpsNum / fpsDen : 25.0) {
    if (fps_ <= 0) fps_ = 25.0;
}

void FrameTimer::SetFps(double fps) {
    if (fps > 0) { fps_ = fps; tc_.clear(); known_ = 0; }
}

int64_t FrameTimer::FrameToMs(int n) const {
    if (n < 0) n = 0;
    if (tc_.empty()) return (int64_t)std::floor(n * 1000.0 / fps_ + 0.5);
    if ((size_t)n < tc_.size()) return (int64_t)std::floor(tc_[n] + 0.5);
    // beyond the table: extrapolate with the last interval
    double last = tc_.back();
    double step = tc_.size() >= 2 ? tc_[tc_.size() - 1] - tc_[tc_.size() - 2] : 1000.0 / fps_;
    return (int64_t)std::floor(last + step * (n - (int)tc_.size() + 1) + 0.5);
}

void FrameTimer::LoadTimecodes(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("Can't open timecode file \"" + path + "\"");

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    if (lines.empty()) throw std::runtime_error("Empty timecode file \"" + path + "\"");

    std::string head = lines[0];
    std::transform(head.begin(), head.end(), head.begin(), [](unsigned char c) { return (char)std::tolower(c); });

    std::vector<double> out;
    if (head.find("v2") != std::string::npos) {
        for (size_t i = 1; i < lines.size(); i++) {
            if (lines[i].empty() || lines[i][0] == '#') continue;
            out.push_back(std::atof(lines[i].c_str()));
        }
    } else if (head.find("v1") != std::string::npos) {
        double assume = fps_;
        struct Range { int a, b; double fps; };
        std::vector<Range> ranges;
        for (size_t i = 1; i < lines.size(); i++) {
            const std::string& l = lines[i];
            if (l.empty() || l[0] == '#') continue;
            if (l.compare(0, 6, "Assume") == 0 || l.compare(0, 6, "assume") == 0) {
                assume = std::atof(l.c_str() + 6);
                continue;
            }
            int a, b; double r;
            if (std::sscanf(l.c_str(), "%d,%d,%lf", &a, &b, &r) == 3) ranges.push_back({ a, b, r });
        }
        if (assume <= 0) assume = fps_;
        int total = 0;
        for (const Range& r : ranges) total = std::max(total, r.b + 1);
        double t = 0;
        size_t ri = 0;
        for (int n = 0; n < total; n++) {
            out.push_back(t);
            double r = assume;
            for (const Range& rg : ranges) if (n >= rg.a && n <= rg.b) { r = rg.fps; break; }
            (void)ri;
            t += 1000.0 / (r > 0 ? r : assume);
        }
        // closing sentinel so that the extrapolation uses the "assume" rate
        out.push_back(t);
    } else {
        throw std::runtime_error("Unsupported timecode format (expected v1 or v2): \"" + path + "\"");
    }
    if (out.empty()) throw std::runtime_error("No timecode in \"" + path + "\"");
    known_ = (int)out.size() - (head.find("v1") != std::string::npos && head.find("v2") == std::string::npos ? 1 : 0);
    tc_ = std::move(out);
}

} // namespace avssub
