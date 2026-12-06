// Frame number -> time conversion: constant frame rate, or timecode files (v1 / v2) for VFR clips.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace avssub {

class FrameTimer {
public:
    // fps = fpsNum / fpsDen (must be > 0)
    FrameTimer(double fpsNum, double fpsDen);

    // Loads a timecode file (v1 or v2). Throws std::runtime_error on error.
    void LoadTimecodes(const std::string& path);

    // Overrides the frame rate used to convert frames to time (the "fps" argument of TextSub).
    void SetFps(double fps);

    // Start time of frame n in milliseconds.
    int64_t FrameToMs(int n) const;

    // Number of frames described by the loaded timecode file (0 = none / constant frame rate).
    int KnownFrames() const { return known_; }

private:
    double fps_;
    int known_ = 0;
    std::vector<double> tc_;    // ms of each frame (VFR), empty = constant frame rate
};

} // namespace avssub
