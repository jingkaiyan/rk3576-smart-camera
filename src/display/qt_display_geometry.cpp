#include "qt_display_geometry.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace rkrobot
{
DisplayGeometry camera_display_geometry(QRectF viewport, QSizeF window, qreal ratio)
{
    for (const auto value : {viewport.x(),
                             viewport.y(),
                             viewport.width(),
                             viewport.height(),
                             window.width(),
                             window.height(),
                             ratio})
    {
        if (!std::isfinite(value))
        {
            throw std::invalid_argument("Non-finite display geometry");
        }
    }
    if (ratio <= 0 || window.width() <= 0 || window.height() <= 0
        || window.width() * ratio > std::numeric_limits<int>::max()
        || window.height() * ratio > std::numeric_limits<int>::max())
    {
        throw std::invalid_argument("Invalid display size or pixel ratio");
    }

    const auto visible = viewport.intersected(QRectF(QPointF(0, 0), window));
    if (visible.isEmpty())
    {
        throw std::invalid_argument("Viewport is outside the display");
    }
    const int left = static_cast<int>(std::ceil(visible.left() * ratio));
    const int top = static_cast<int>(std::ceil(visible.top() * ratio));
    const int right = static_cast<int>(std::floor(visible.right() * ratio));
    const int bottom = static_cast<int>(std::floor(visible.bottom() * ratio));
    const int units = std::min((right - left) / 16, (bottom - top) / 9);
    if (units < 1)
    {
        throw std::invalid_argument("Viewport is too small for camera scanout");
    }
    const int width = units * 16, height = units * 9;
    const QRect pixels(
        left + (right - left - width) / 2, top + (bottom - top - height) / 2, width, height);
    return {pixels,
            QRectF(pixels.x() / ratio,
                   pixels.y() / ratio,
                   pixels.width() / ratio,
                   pixels.height() / ratio)};
}
} // namespace rkrobot
