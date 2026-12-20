#pragma once

// The scene of the VR sample clips (tests/data/make_vr_clips.py), as the
// flat VR view must show it: used by tst_player (the filter's view) and
// tst_window_size (the view as the window draws it).

#include "player/VrView.h"

#include <algorithm>
#include <cmath>

// How a picture matches the flat view of the VR sample clips' scene
// (tests/data/make_vr_clips.py), as an ordinary camera 100 degrees across
// sees it, looking `look` (turned right about the up axis, then tilted up:
// v360's yaw and pitch, as checked against FFmpeg): a wall of squares 0.25
// wide at 1 ahead, light and mid-grey, and a disc of radius 0.1 at (0.5,
// 0.25) on it, red for the left eye and blue for the right. `difference`:
// the mean difference of the grey of the picture's pixels from the wall's,
// off the squares' edges and the disc (0 to 255; a picture still bent, of
// the wrong part, or turned the wrong way, is far off); `red` and `blue`:
// the share of the disc's pixels of each colour.
struct VrSceneMatch {
    double difference = 255;
    double red = 0;
    double blue = 0;
};

inline VrSceneMatch matchVrScene(const uchar *bgr0, int width, int height, qsizetype bytesPerLine,
                                 const vrview::Look &look = {})
{
    VrSceneMatch match;
    const double f = width / 2.0 / std::tan(50.0 * M_PI / 180.0);   // pixels per unit at 1 ahead
    const double yaw = look.yaw * M_PI / 180.0, pitch = look.pitch * M_PI / 180.0;
    // Where on the wall a point of the picture is (false: not on it).
    const auto onWall = [&](double x, double y, double &wx, double &wy) {
        const double cx = (x - width / 2.0) / f, cy = (height / 2.0 - y) / f, cz = 1;
        const double py = cy * std::cos(pitch) + cz * std::sin(pitch);
        const double pz = -cy * std::sin(pitch) + cz * std::cos(pitch);
        const double rx = cx * std::cos(yaw) + pz * std::sin(yaw);
        const double rz = -cx * std::sin(yaw) + pz * std::cos(yaw);
        if (rz <= 0.05)
            return false;
        wx = rx / rz;
        wy = py / rz;
        return std::abs(wx) < 2.9 && std::abs(wy) < 2.9;
    };
    qint64 sum = 0;
    int counted = 0, disc = 0, red = 0, blue = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            double wx = 0, wy = 0, ax = 0, ay = 0, bx = 0, by = 0;
            if (!onWall(x + 0.5, y + 0.5, wx, wy) || !onWall(x + 1.5, y + 0.5, ax, ay)
                || !onWall(x + 0.5, y + 1.5, bx, by))
                continue;
            // How far on the wall a pixel goes here.
            const double pixel = std::max(std::hypot(ax - wx, ay - wy), std::hypot(bx - wx, by - wy));
            const uchar *bgr = bgr0 + y * bytesPerLine + qsizetype(x) * 4;
            const double fromDisc = std::hypot(wx - 0.5, wy - 0.25);
            if (fromDisc < 0.1 - 2 * pixel) {
                ++disc;
                red += bgr[2] > 150 && bgr[0] < 110;
                blue += bgr[0] > 150 && bgr[2] < 110;
                continue;
            }
            const double cx = wx / 0.25, cy = wy / 0.25;
            const double toEdge = std::min(std::abs(cx - std::round(cx)), std::abs(cy - std::round(cy))) * 0.25;
            if (fromDisc < 0.1 + 2 * pixel || toEdge < 2 * pixel)
                continue;
            const int cell = ((int(std::floor(cx)) + int(std::floor(cy))) % 2 + 2) % 2;
            const int grey = (bgr[0] + bgr[1] + bgr[2]) / 3;
            sum += std::abs(grey - (cell == 0 ? 235 : 77));
            ++counted;
        }
    }
    if (counted == 0 || disc == 0)
        return match;
    match.difference = double(sum) / counted;
    match.red = double(red) / disc;
    match.blue = double(blue) / disc;
    return match;
}
