#pragma once
#include <QRect>
#include <QRectF>
#include <QSizeF>

namespace rkrobot
{
struct DisplayGeometry
{
    QRect pixels;
    QRectF logical;
};

// Camera modes are 16:9. Fit the complete frame inside the visible viewport;
// use exactly the same rectangle for KMS scanout and the Qt transparent hole.
DisplayGeometry camera_display_geometry(QRectF viewport, QSizeF window, qreal pixel_ratio);
} // namespace rkrobot
