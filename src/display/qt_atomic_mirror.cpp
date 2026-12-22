#include "qt_atomic_mirror.hpp"
#if RKROBOT_UI_K7
#include <QOpenGLContext>
#include <QOffscreenSurface>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFunctions>
#include <QOpenGLFramebufferObject>
#include <QOpenGLShaderProgram>
#include <QOpenGLBuffer>
#include <QOpenGLVertexArrayObject>
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <libdrm/drm_fourcc.h>
#include <stdexcept>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <future>

namespace rkrobot
{
namespace
{
void require(bool value, const char* text)
{
    if (!value)
    {
        throw std::runtime_error(text);
    }
}

constexpr GLenum externalTexture = 0x8D65;
using ImageTarget = void (*)(GLenum, void*);
constexpr const char* vertex = "attribute vec2 pos; attribute vec2 uv; varying vec2 tex;"
                               "void main(){gl_Position=vec4(pos,0.,1.); tex=uv;}";

void program(QOpenGLShaderProgram& p, bool external)
{
    const char* fragment =
        external ? "#extension GL_OES_EGL_image_external : require\nprecision mediump float;"
                   "uniform samplerExternalOES image; varying vec2 tex; void "
                   "main(){gl_FragColor=texture2D(image,tex);}"
                 : "precision mediump float; uniform sampler2D image; varying vec2 tex;"
                   "void main(){gl_FragColor=texture2D(image,tex);}";
    require(p.addShaderFromSourceCode(QOpenGLShader::Vertex, vertex)
                && p.addShaderFromSourceCode(QOpenGLShader::Fragment, fragment) && p.link(),
            "Atomic mirror shader compilation failed");
}

void draw(QOpenGLFunctions* f,
          QOpenGLShaderProgram& p,
          QOpenGLBuffer& vertices,
          QOpenGLVertexArrayObject& vao,
          bool flip)
{
    // Own the vertex state: Qt may have a scene-graph VAO bound here.
    const GLfloat data[]{-1,
                         -1,
                         0,
                         flip ? 1.f : 0.f,
                         1,
                         -1,
                         1,
                         flip ? 1.f : 0.f,
                         -1,
                         1,
                         0,
                         flip ? 0.f : 1.f,
                         1,
                         1,
                         1,
                         flip ? 0.f : 1.f};
    QOpenGLVertexArrayObject::Binder binding(&vao);
    require(vertices.bind(), "Cannot bind mirror vertices");
    vertices.allocate(data, sizeof(data));
    require(p.bind(), "Atomic mirror shader bind failed");
    const auto a = p.attributeLocation("pos"), b = p.attributeLocation("uv");
    p.enableAttributeArray(a);
    p.enableAttributeArray(b);
    p.setAttributeBuffer(a, GL_FLOAT, 0, 2, 4 * sizeof(GLfloat));
    p.setAttributeBuffer(b, GL_FLOAT, 2 * sizeof(GLfloat), 2, 4 * sizeof(GLfloat));
    p.setUniformValue("image", 0);
    f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    p.disableAttributeArray(a);
    p.disableAttributeArray(b);
    p.release();
    vertices.release();
}
} // namespace

namespace
{
struct MirrorRenderer
{
    QOpenGLShaderProgram external, ui;
    QOpenGLBuffer vertices{QOpenGLBuffer::VertexBuffer};
    QOpenGLVertexArrayObject vao;
    std::unique_ptr<QOpenGLFramebufferObject> composed;
    bool ready{};
};
} // namespace

struct QtAtomicMirror::Impl
{
    std::unique_ptr<QOffscreenSurface> surface;
    std::unique_ptr<QOpenGLFramebufferObject> ui_copy;
    std::unique_ptr<QOpenGLContext> context;
    std::unique_ptr<MirrorRenderer> renderer;
    std::thread worker;
    std::mutex mutex;
    std::condition_variable condition;
    std::function<void()> pending;
    bool stopping{};

    void start()
    {
        worker = std::thread(
            [this]
            {
                for (;;)
                {
                    std::function<void()> task;
                    {
                        std::unique_lock<std::mutex> lock(mutex);
                        condition.wait(lock,
                                       [this]
                                       {
                                           return stopping || bool(pending);
                                       });
                        if (stopping && !pending)
                        {
                            break;
                        }
                        task = std::move(pending);
                        pending = {};
                    }
                    task(); // packaged_task transports exceptions to its caller.
                }
                renderer.reset(); // GL resources die with their context current.
                if (context)
                {
                    context->doneCurrent();
                }
                context.reset();
            });
    }

    ~Impl()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        condition.notify_one();
        if (worker.joinable())
        {
            worker.join();
        }
    }

    std::future<QByteArray> submit(std::function<QByteArray()> action)
    {
        auto task = std::make_shared<std::packaged_task<QByteArray()>>(std::move(action));
        auto result = task->get_future();
        {
            std::lock_guard<std::mutex> lock(mutex);
            require(!stopping && !pending, "Remote GPU queue is busy");
            pending = [task]
            {
                (*task)();
            };
        }
        condition.notify_one();
        return result;
    }
};

QtAtomicMirror::QtAtomicMirror(QSurfaceFormat format)
    : impl_(std::make_unique<Impl>())
{
    // QOffscreenSurface must be created/destroyed on the GUI thread.
    impl_->surface = std::make_unique<QOffscreenSurface>();
    impl_->surface->setFormat(format);
    impl_->surface->create();
    require(impl_->surface->isValid(), "Cannot create remote GL surface");
    impl_->start();
}

QtAtomicMirror::~QtAtomicMirror() = default;

namespace
{
QByteArray compose(GstBuffer* buffer, QSize size, QRect video, GLuint ui_texture, MirrorRenderer& s)
{
    auto* context = QOpenGLContext::currentContext();
    require(context, "No current mirror GL context");
    auto* f = context->functions();
    if (!s.ready)
    {
        require(s.vertices.create(), "Cannot create mirror VBO");
        s.vao.create();
        program(s.external, true);
        program(s.ui, false);
        s.ready = true;
    }
    if (!s.composed || s.composed->size() != size)
    {
        s.composed = std::make_unique<QOpenGLFramebufferObject>(size);
        require(s.composed->isValid(), "Cannot allocate remote framebuffer");
    }
    auto* meta = gst_buffer_get_video_meta(buffer);
    auto* memory = gst_buffer_peek_memory(buffer, 0);
    require(meta && gst_is_dmabuf_memory(memory), "Atomic mirror needs DMA-BUF metadata");
    const auto create =
        reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
    const auto destroy =
        reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
    const auto target =
        reinterpret_cast<ImageTarget>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    require(create && destroy && target, "Missing EGL DMA import API");
    const int fd = gst_dmabuf_memory_get_fd(memory);
    const EGLint attributes[]{EGL_WIDTH,
                              int(meta->width),
                              EGL_HEIGHT,
                              int(meta->height),
                              EGL_LINUX_DRM_FOURCC_EXT,
                              int(DRM_FORMAT_NV12),
                              EGL_DMA_BUF_PLANE0_FD_EXT,
                              fd,
                              EGL_DMA_BUF_PLANE0_OFFSET_EXT,
                              int(meta->offset[0]),
                              EGL_DMA_BUF_PLANE0_PITCH_EXT,
                              meta->stride[0],
                              EGL_DMA_BUF_PLANE1_FD_EXT,
                              fd,
                              EGL_DMA_BUF_PLANE1_OFFSET_EXT,
                              int(meta->offset[1]),
                              EGL_DMA_BUF_PLANE1_PITCH_EXT,
                              meta->stride[1],
                              EGL_YUV_COLOR_SPACE_HINT_EXT,
                              EGL_ITU_REC709_EXT,
                              EGL_SAMPLE_RANGE_HINT_EXT,
                              EGL_YUV_FULL_RANGE_EXT,
                              EGL_NONE};
    const auto display = eglGetCurrentDisplay();
    const auto image = create(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes);
    require(image != EGL_NO_IMAGE_KHR, "NV12 EGL image import failed");
    GLint original = 0;
    f->glGetIntegerv(GL_FRAMEBUFFER_BINDING, &original);
    GLuint texture = 0;
    f->glGenTextures(1, &texture);
    try
    {
        f->glActiveTexture(GL_TEXTURE0);
        s.composed->bind();
        f->glDisable(GL_SCISSOR_TEST);
        f->glDisable(GL_DEPTH_TEST);
        f->glDisable(GL_BLEND);
        f->glViewport(0, 0, size.width(), size.height());
        f->glClearColor(0, 0, 0, 1);
        f->glClear(GL_COLOR_BUFFER_BIT);
        f->glBindTexture(externalTexture, texture);
        f->glTexParameteri(externalTexture, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        f->glTexParameteri(externalTexture, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        f->glTexParameteri(externalTexture, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        f->glTexParameteri(externalTexture, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        target(externalTexture, image);
        f->glViewport(
            video.x(), size.height() - video.y() - video.height(), video.width(), video.height());
        draw(f, s.external, s.vertices, s.vao, true);
        f->glViewport(0, 0, size.width(), size.height());
        f->glBindTexture(GL_TEXTURE_2D, ui_texture);
        f->glEnable(GL_BLEND);
        f->glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        draw(f, s.ui, s.vertices, s.vao, false);
        QByteArray pixels(size.width() * size.height() * 4, Qt::Uninitialized);
        f->glPixelStorei(GL_PACK_ALIGNMENT, 4);
        f->glReadPixels(
            0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        require(f->glGetError() == GL_NO_ERROR, "Atomic mirror GL composition/readback failed");
        f->glBindFramebuffer(GL_FRAMEBUFFER, original);
        f->glDeleteTextures(1, &texture);
        destroy(display, image);
        return pixels;
    }
    catch (...)
    {
        f->glBindFramebuffer(GL_FRAMEBUFFER, original);
        f->glDeleteTextures(1, &texture);
        destroy(display, image);
        throw;
    }
}
} // namespace

std::function<QByteArray()> QtAtomicMirror::prepare(GstBuffer* buffer, QSize size, QRect video)
{
    auto* context = QOpenGLContext::currentContext();
    require(context && context->format().majorVersion() >= 3,
            "Remote async mirror requires OpenGL ES 3 sync objects");
    auto* f = context->extraFunctions();
    auto& s = *impl_;
    if (!s.ui_copy || s.ui_copy->size() != size)
    {
        s.ui_copy = std::make_unique<QOpenGLFramebufferObject>(size);
        require(s.ui_copy->isValid(), "Cannot allocate remote UI texture");
    }
    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D, s.ui_copy->texture());
    f->glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, size.width(), size.height());
    const auto fence = f->glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    require(fence, "Cannot fence remote UI texture copy");
    f->glFlush();
    auto retained = std::shared_ptr<GstBuffer>(gst_buffer_ref(buffer), gst_buffer_unref);
    auto* surface = s.surface.get();
    const auto texture = s.ui_copy->texture();
    auto* state = impl_.get();
    return [context, surface, texture, size, video, fence, retained, state]
    {
        auto result = state->submit(
            [context, surface, texture, size, video, fence, retained, state]
            {
                if (!state->context)
                {
                    auto worker = std::make_unique<QOpenGLContext>();
                    worker->setFormat(context->format());
                    worker->setShareContext(context);
                    require(worker->create(), "Cannot create remote shared GL context");
                    require(worker->makeCurrent(surface), "Cannot activate remote GL surface");
                    state->context = std::move(worker);
                    state->renderer = std::make_unique<MirrorRenderer>();
                }
                auto* functions = state->context->extraFunctions();
                functions->glWaitSync(fence, 0, GL_TIMEOUT_IGNORED);
                functions->glDeleteSync(fence);
                return compose(retained.get(), size, video, texture, *state->renderer);
            });
        return result.get();
    };
}
} // namespace rkrobot
#else
#include <stdexcept>

namespace rkrobot
{
struct QtAtomicMirror::Impl
{
};

QtAtomicMirror::QtAtomicMirror(QSurfaceFormat)
    : impl_(std::make_unique<Impl>())
{
}

QtAtomicMirror::~QtAtomicMirror() = default;

std::function<QByteArray()> QtAtomicMirror::prepare(GstBuffer*, QSize, QRect)
{
    throw std::runtime_error("K7 only");
}
} // namespace rkrobot
#endif
