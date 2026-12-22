#include "qt_interaction_controller.hpp"
#include "qt_video_session.hpp"
#include "shared_audio_source.hpp"

#include <QGuiApplication>
#include <QTextStream>
#include <gst/gst.h>
#include <stdexcept>

namespace
{
void require(bool condition, const char* message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}
} // namespace

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    gst_init(nullptr, nullptr);
    try
    {
        rkrobot::QtVideoSession session("test");
        auto* interaction = qobject_cast<rkrobot::QtInteractionController*>(session.interaction());
        require(interaction, "Missing GUI command owner");
        require(interaction->request("RecordingStart", "web") == "UnknownCommand",
                "Web origin gained recording authority");
        require(interaction->request("CameraOpen", "web") == "UnknownCommand",
                "Web origin gained camera authority");
        require(interaction->request("Snapshot", "web") == "UnknownCommand",
                "Stopped preview admitted a Web capture");
        require(interaction->request("Snapshot", "voice") == "UnknownCommand", "obsolete input accepted");
        session.shutdown();
        QTextStream(stdout) << "PASS: retired command sources rejected\n";
    }
    catch (const std::exception& error)
    {
        QTextStream(stderr) << error.what() << '\n';
        return 1;
    }
    gst_deinit();
    return 0;
}
