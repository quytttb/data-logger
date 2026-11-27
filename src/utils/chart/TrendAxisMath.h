#pragma once

#include <utility>

namespace TrendAxisMath {

// Mở rộng khoảng trục Y [yLo, yHi] thêm lề 10% (hoặc [0, 1] -> [-0.1, 1.1] khi
// chưa có điểm nào) — dùng chung cho realtime trending và history trending.
inline std::pair<double, double> expandYRangeWithMargin(bool anyPoint, double yLo, double yHi)
{
    if (!anyPoint) {
        yLo = 0.0;
        yHi = 1.0;
    } else if (yHi <= yLo) {
        yHi = yLo + 1.0;
    }
    double margin = (yHi - yLo) * 0.1;
    if (margin == 0.0)
        margin = 1.0;
    return {yLo - margin, yHi + margin};
}

} // namespace TrendAxisMath
