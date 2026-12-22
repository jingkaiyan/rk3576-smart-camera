#pragma once
#include <string>

namespace rkrobot
{
inline bool is_recording_artifact(const std::string& name)
{
    if (name.size() < 15 || name.size() > 160 || name.compare(0, 10, "recording-") != 0
        || name.compare(name.size() - 4, 4, ".mp4") != 0)
    {
        return false;
    }
    for (std::size_t i = 10; i < name.size() - 4; ++i)
    {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'
              || c == '_'))
        {
            return false;
        }
    }
    return true;
}

inline bool is_recording_partial(const std::string& name)
{
    return name.size() > 8 && name.compare(name.size() - 8, 8, ".partial") == 0
           && is_recording_artifact(name.substr(0, name.size() - 8));
}

inline std::string recording_delete_marker(const std::string& artifact)
{
    return ".delete-" + artifact + ".pending";
}

inline bool is_recording_delete_marker(const std::string& name)
{
    return name.size() > 16 && name.compare(0, 8, ".delete-") == 0
           && name.compare(name.size() - 8, 8, ".pending") == 0
           && is_recording_artifact(name.substr(8, name.size() - 16));
}
} // namespace rkrobot
