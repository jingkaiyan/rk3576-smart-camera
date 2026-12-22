#include "gst_mpp_backend.hpp"
#include <gst/gst.h>
#include <iostream>
#include <stdexcept>

int main(int argc, char** argv)
{
    try
    {
        gst_init(&argc, &argv);
        if (argc == 2 && std::string(argv[1]) == "--preload-system")
        {
            auto* old = gst_element_factory_make("mpph265enc", nullptr);
            if (!old)
            {
                throw std::runtime_error("System MPP preloading failed");
            }
            gst_object_unref(old);
        }
        rkrobot::ensure_mpp_color_backend();
        const auto first = rkrobot::mpp_color_backend_path();
        rkrobot::ensure_mpp_color_backend();
        if (first != rkrobot::mpp_color_backend_path())
        {
            throw std::runtime_error("Backend changed between initialization calls");
        }
        std::cout << first << '\n';
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
