#include <xf86drm.h>
#include <xf86drmMode.h>
#include <openssl/sha.h>
#include <fcntl.h>
#include <unistd.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace
{
constexpr const char* small_panel_edid =
    "521b95fe153a71edd7f151b05813c6555c05d2166812b01e45446811b5f0d598";

std::string fingerprint(const drmModePropertyBlobRes& blob)
{
    unsigned char digest[SHA256_DIGEST_LENGTH];
    SHA256(static_cast<const unsigned char*>(blob.data), blob.length, digest);
    std::ostringstream text;
    text << std::hex << std::setfill('0');
    for (auto byte : digest)
    {
        text << std::setw(2) << unsigned(byte);
    }
    return text.str();
}

void set_property(int fd, const drmModeConnector& connector, const char* name, uint64_t value)
{
    for (int index = 0; index < connector.count_props; ++index)
    {
        std::unique_ptr<drmModePropertyRes, decltype(&drmModeFreeProperty)> property(
            drmModeGetProperty(fd, connector.props[index]), drmModeFreeProperty);
        if (property && std::string(property->name) == name)
        {
            if (drmModeConnectorSetProperty(fd, connector.connector_id, property->prop_id, value))
            {
                throw std::runtime_error(std::string("Cannot set HDMI ") + name);
            }
            return;
        }
    }
    throw std::runtime_error(std::string("Missing HDMI property: ") + name);
}

bool known_small_panel(int fd, const drmModeConnector& connector)
{
    for (int index = 0; index < connector.count_props; ++index)
    {
        std::unique_ptr<drmModePropertyRes, decltype(&drmModeFreeProperty)> property(
            drmModeGetProperty(fd, connector.props[index]), drmModeFreeProperty);
        if (!property || std::string(property->name) != "EDID")
        {
            continue;
        }
        std::unique_ptr<drmModePropertyBlobRes, decltype(&drmModeFreePropertyBlob)> blob(
            drmModeGetPropertyBlob(fd, connector.prop_values[index]), drmModeFreePropertyBlob);
        return blob && fingerprint(*blob) == small_panel_edid;
    }
    return false;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc != 3)
    {
        std::cerr << "Usage: display_setup DRM_DEVICE EGLFS_JSON\n";
        return 2;
    }
    const int fd = open(argv[1], O_RDWR | O_CLOEXEC);
    if (fd < 0)
    {
        std::cerr << "Cannot open display DRM device\n";
        return 1;
    }
    try
    {
        std::unique_ptr<drmModeRes, decltype(&drmModeFreeResources)> resources(
            drmModeGetResources(fd), drmModeFreeResources);
        if (!resources)
        {
            throw std::runtime_error("Cannot query DRM connectors");
        }
        for (int index = 0; index < resources->count_connectors; ++index)
        {
            std::unique_ptr<drmModeConnector, decltype(&drmModeFreeConnector)> connector(
                drmModeGetConnector(fd, resources->connectors[index]), drmModeFreeConnector);
            if (!connector || connector->connection != DRM_MODE_CONNECTED
                || connector->connector_type != DRM_MODE_CONNECTOR_HDMIA)
            {
                continue;
            }
            const bool small = known_small_panel(fd, *connector);
            if (small)
            {
                set_property(fd, *connector, "color_format", 0);
                set_property(fd, *connector, "color_depth", 8);
            }
            const std::string mode = small ? "1280x720" : "preferred";
            std::ofstream config(argv[2]);
            // Qt 5 uses HDMI1; the kernel connector is named HDMI-A-1.
            config << "{\"device\":\"" << argv[1] << "\",\"hwcursor\":false,\"outputs\":["
                   << "{\"name\":\"HDMI" << connector->connector_type_id
                   << "\",\"mode\":\"" << mode << "\",\"primary\":true}]}\n";
            config.close();
            if (!config)
            {
                throw std::runtime_error("Cannot write EGLFS configuration");
            }
            std::cout << "HDMI" << connector->connector_type_id << ": " << mode
                      << (small ? " RGB 24-bit compatibility profile\n" : " EDID preferred mode\n");
            close(fd);
            return 0;
        }
        throw std::runtime_error("No connected HDMI output");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        close(fd);
        return 1;
    }
}
