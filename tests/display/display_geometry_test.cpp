#include "qt_display_geometry.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>

void require(bool condition)
{
    if (!condition)
    {
        throw std::runtime_error("Display geometry mismatch");
    }
}

int main()
{
    try
    {
        auto a = rkrobot::camera_display_geometry({19, 126, 972, 405}, {1280, 720}, 1);
        require(a.pixels == QRect(145, 126, 720, 405));
        auto b = rkrobot::camera_display_geometry({43, 126, 972, 405}, {1280, 720}, 1);
        require(b.pixels == a.pixels.translated(24, 0));
        auto c = rkrobot::camera_display_geometry({19, 63, 486, 202.5}, {640, 360}, 2);
        require(c.pixels == QRect(164, 126, 720, 405));
        require(c.logical == QRectF(82, 63, 360, 202.5));
        auto d = rkrobot::camera_display_geometry({-40, -20, 600, 400}, {640, 360}, 1.5);
        require(d.pixels.x() >= 0 && d.pixels.y() >= 0);
        require(d.pixels.right() < 840 && d.pixels.bottom() < 540);
        require(d.pixels.width() * 9 == d.pixels.height() * 16);
        bool rejected = false;
        try
        {
            rkrobot::camera_display_geometry({0, 0, 500, 300}, {1280, 720}, 0);
        }
        catch (const std::invalid_argument&)
        {
            rejected = true;
        }
        require(rejected);
        std::cout << "PASS: aspect fit, translation, HiDPI, clipping, invalid ratio\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
