#include "third_party/qt-qpa-5.15.13/qwindowsysteminterface.h"
#include <QCursor>
#include <QElapsedTimer>
#include "qt_remote_input.hpp"
#include <QQuickWindow>
#include <QCoreApplication>
#include <QSocketNotifier>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QWheelEvent>
#include <QDir>
#include <QFile>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace rkrobot
{
struct QtRemoteInput::Impl
{
    QQuickWindow* window;
    int fd{-1};
    QByteArray path;
    std::unique_ptr<QSocketNotifier> notifier;
    Qt::MouseButtons buttons{};
    QElapsedTimer clock;
    Qt::KeyboardModifiers modifiers{};

    explicit Impl(QQuickWindow* w)
        : window(w)
    {
        clock.start();
        path = QFile::encodeName(
            QDir(qEnvironmentVariable("RKROBOT_DRM_REMOTE_DIR")).filePath("input.sock"));
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        if (path.size() >= int(sizeof(address.sun_path)))
        {
            throw std::runtime_error("Remote input path too long");
        }
        std::memcpy(address.sun_path, path.constData(), path.size() + 1);
        fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0)
        {
            throw std::runtime_error("Remote input socket failed");
        }
        unlink(path.constData());
        if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0)
        {
            close(fd);
            fd = -1;
            throw std::runtime_error("Remote input bind failed");
        }
        chmod(path.constData(), 0600);
        notifier = std::make_unique<QSocketNotifier>(fd, QSocketNotifier::Read);
        QObject::connect(notifier.get(),
                         &QSocketNotifier::activated,
                         window,
                         [this]
                         {
                             receive();
                         });
    }

    ~Impl()
    {
        notifier.reset();
        if (fd >= 0)
        {
            close(fd);
        }
        if (!path.isEmpty())
        {
            unlink(path.constData());
        }
    }

    void receive()
    {
        char line[256];
        ssize_t length;
        // Bound work per event-loop pass; datagrams never execute commands.
        for (int count = 0; count < 128 && (length = recv(fd, line, sizeof(line) - 1, 0)) > 0;
             ++count)
        {
            line[length] = 0;
            int client, x, y, mask, down;
            unsigned symbol;
            if (std::sscanf(line, "Pointer %d %d %d %d", &client, &x, &y, &mask) == 4
                && client >= 0)
            {
                QPointF pos(qBound(0, x, window->width() - 1), qBound(0, y, window->height() - 1));
                Qt::MouseButtons next;
                if (mask & 1)
                {
                    next |= Qt::LeftButton;
                }
                if (mask & 2)
                {
                    next |= Qt::MiddleButton;
                }
                if (mask & 4)
                {
                    next |= Qt::RightButton;
                }
                const QPointF global = window->mapToGlobal(pos.toPoint());
                QCursor::setPos(global.toPoint());
                const auto timestamp = ulong(clock.msecsSinceReference() + clock.elapsed());
                QWindowSystemInterface::handleMouseEvent<
                    QWindowSystemInterface::SynchronousDelivery>(window,
                                                                 timestamp,
                                                                 pos,
                                                                 global,
                                                                 buttons,
                                                                 Qt::NoButton,
                                                                 QEvent::MouseMove,
                                                                 modifiers);
                for (auto b : {Qt::LeftButton, Qt::MiddleButton, Qt::RightButton})
                {
                    if (bool(next & b) != bool(buttons & b))
                    {
                        bool press = next & b;
                        if (press)
                        {
                            buttons |= b;
                        }
                        else
                        {
                            buttons &= ~Qt::MouseButtons(b);
                        }
                        QWindowSystemInterface::handleMouseEvent<
                            QWindowSystemInterface::SynchronousDelivery>(
                            window,
                            timestamp,
                            pos,
                            global,
                            buttons,
                            b,
                            press ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease,
                            modifiers);
                    }
                }
                if (mask & 24)
                {
                    QWindowSystemInterface::handleWheelEvent(window,
                                                             timestamp,
                                                             pos,
                                                             global,
                                                             QPoint(),
                                                             QPoint(0, (mask & 8) ? 120 : -120),
                                                             modifiers);
                }
            }
            else if (std::sscanf(line, "Keysym %d %d %u", &client, &down, &symbol) == 3
                     && client >= 0)
            {
                int key = 0;
                QString text;
                Qt::KeyboardModifier mod = Qt::NoModifier;
                switch (symbol)
                {
                case 0xff1b:
                    key = Qt::Key_Escape;
                    break;
                case 0xff0d:
                    key = Qt::Key_Return;
                    break;
                case 0xff08:
                    key = Qt::Key_Backspace;
                    break;
                case 0xff09:
                    key = Qt::Key_Tab;
                    break;
                case 0xffff:
                    key = Qt::Key_Delete;
                    break;
                case 0xff50:
                    key = Qt::Key_Home;
                    break;
                case 0xff57:
                    key = Qt::Key_End;
                    break;
                case 0xff51:
                    key = Qt::Key_Left;
                    break;
                case 0xff52:
                    key = Qt::Key_Up;
                    break;
                case 0xff53:
                    key = Qt::Key_Right;
                    break;
                case 0xff54:
                    key = Qt::Key_Down;
                    break;
                case 0xffe1:
                case 0xffe2:
                    key = Qt::Key_Shift;
                    mod = Qt::ShiftModifier;
                    break;
                case 0xffe3:
                case 0xffe4:
                    key = Qt::Key_Control;
                    mod = Qt::ControlModifier;
                    break;
                case 0xffe9:
                case 0xffea:
                    key = Qt::Key_Alt;
                    mod = Qt::AltModifier;
                    break;
                default:
                {
                    uint cp = (symbol & 0xff000000) == 0x01000000 ? symbol & 0xffffff : symbol;
                    if ((cp >= 32 && cp <= 255)
                        || ((symbol & 0xff000000) == 0x01000000 && cp <= 0x10ffff))
                    {
                        text = QString::fromUcs4(&cp, 1);
                        key = text.toUpper().at(0).unicode();
                    }
                }
                }
                if (mod != Qt::NoModifier)
                {
                    if (down)
                    {
                        modifiers |= mod;
                    }
                    else
                    {
                        modifiers &= ~Qt::KeyboardModifiers(mod);
                    }
                }
                if (key)
                {
                    QWindowSystemInterface::handleKeyEvent<
                        QWindowSystemInterface::SynchronousDelivery>(
                        window,
                        ulong(clock.msecsSinceReference() + clock.elapsed()),
                        down ? QEvent::KeyPress : QEvent::KeyRelease,
                        key,
                        modifiers,
                        text);
                }
            }
        }
    }
};

QtRemoteInput::QtRemoteInput(QQuickWindow* w)
    : impl_(std::make_unique<Impl>(w))
{
}

QtRemoteInput::~QtRemoteInput() = default;
} // namespace rkrobot
