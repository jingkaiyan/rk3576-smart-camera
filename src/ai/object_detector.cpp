#include "object_detection.hpp"
#include "rknn_api.h"
#include <dlfcn.h>
#include <cstdio>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace rkrobot
{
namespace
{
void check(int status, const char* action)
{
    if (status < 0)
    {
        throw std::runtime_error(std::string("RKNN ") + action + ": " + std::to_string(status));
    }
}

class Runtime
{
    void* handle_{};

  public:
    Runtime()
        : handle_(dlopen("librknnrt.so", RTLD_NOW | RTLD_LOCAL))
    {
        if (!handle_)
        {
            throw std::runtime_error("NPU runtime unavailable; no CPU fallback");
        }
    }

    ~Runtime()
    {
        dlclose(handle_);
    }

    template <class T> T load(const char* name)
    {
        auto* address = dlsym(handle_, name);
        if (!address)
        {
            throw std::runtime_error(std::string("Missing RKNN API: ") + name);
        }
        return reinterpret_cast<T>(address);
    }
};
} // namespace

struct ObjectDetector::Impl
{
    Runtime runtime;
    decltype(&rknn_init) init = runtime.load<decltype(init)>("rknn_init");
    decltype(&rknn_destroy) destroy = runtime.load<decltype(destroy)>("rknn_destroy");
    decltype(&rknn_query) query = runtime.load<decltype(query)>("rknn_query");
    decltype(&rknn_set_core_mask) cores = runtime.load<decltype(cores)>("rknn_set_core_mask");
    decltype(&rknn_inputs_set) inputs = runtime.load<decltype(inputs)>("rknn_inputs_set");
    decltype(&rknn_run) run = runtime.load<decltype(run)>("rknn_run");
    decltype(&rknn_outputs_get) outputs = runtime.load<decltype(outputs)>("rknn_outputs_get");
    decltype(&rknn_outputs_release) release =
        runtime.load<decltype(release)>("rknn_outputs_release");
    rknn_context context{};
    rknn_tensor_mem* bound{};
    decltype(&rknn_mem_sync) sync{};
    decltype(&rknn_destroy_mem) free_input{};
    int side{640};
    bool native_outputs{true};
    bool native_int8{};
    std::array<std::vector<float>, 2> output_storage;
    std::array<rknn_output, 2> output_buffers{};
    std::array<rknn_tensor_attr, 2> attributes{};

    ~Impl()
    {
        if (context)
        {
            if (bound) free_input(context, bound);
            destroy(context);
        }
    }

    void open(const std::string& path, DetectionCores selection)
    {
        const auto size = std::filesystem::file_size(path);
        if (!size || size > 64 * 1024 * 1024)
        {
            throw std::runtime_error("Detection model exceeds 64 MiB budget");
        }
        std::vector<char> data(size);
        std::ifstream file(path, std::ios::binary);
        if (!file.read(data.data(), data.size()))
        {
            throw std::runtime_error("Cannot read model");
        }
        check(init(&context, data.data(), data.size(), 0, nullptr), "init");
        const auto mask = selection == DetectionCores::Dual    ? RKNN_NPU_CORE_0_1
                          : selection == DetectionCores::Core1 ? RKNN_NPU_CORE_1
                                                               : RKNN_NPU_CORE_0;
        check(cores(context, mask), "core mask");
        rknn_input_output_num count{};
        check(query(context, RKNN_QUERY_IN_OUT_NUM, &count, sizeof(count)), "tensor count");
        if (count.n_input != 1 || count.n_output != 2)
        {
            throw std::runtime_error("Expected one input and two YOLO26 heads");
        }
        rknn_tensor_attr input{};
        check(query(context, RKNN_QUERY_INPUT_ATTR, &input, sizeof(input)), "input shape");
        if (input.n_dims != 4 || input.dims[0] != 1)
        {
            throw std::runtime_error("Expected batch-one square RGB input");
        }
        const bool nchw = input.fmt == RKNN_TENSOR_NCHW && input.dims[1] == 3;
        const bool nhwc = input.fmt == RKNN_TENSOR_NHWC && input.dims[3] == 3;
        if ((!nchw && !nhwc) || (nchw && input.dims[2] != input.dims[3])
            || (nhwc && input.dims[1] != input.dims[2]))
        {
            throw std::runtime_error("Expected square RGB input");
        }
        side = nchw ? input.dims[2] : input.dims[1];
        const auto points = static_cast<unsigned>(detection_point_count(side));
        for (unsigned i = 0; i < attributes.size(); ++i)
        {
            auto& attr = attributes[i];
            attr.index = i;
            check(query(context, RKNN_QUERY_OUTPUT_ATTR, &attr, sizeof(attr)), "output shape");
            const unsigned channels = i == 0 ? 80 : 4;
            if (attr.n_dims != 3 || attr.dims[0] != 1 || attr.dims[1] != channels
                || attr.dims[2] != points || attr.n_elems != channels * points)
            {
                throw std::runtime_error("YOLO26 head shape does not match the model input");
            }
        }
        native_int8 = native_outputs && attributes[0].type == RKNN_TENSOR_INT8
                      && attributes[1].type == RKNN_TENSOR_INT8
                      && attributes[0].qnt_type == RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC
                      && attributes[1].qnt_type == RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC;
        std::size_t total_bytes = 0;
        for (unsigned i = 0; i < output_buffers.size(); ++i)
        {
            const auto bytes = attributes[i].n_elems * (native_int8 ? 1u : sizeof(float));
            // Float storage also provides alignment for the runtime's float conversion.
            output_storage[i].resize((bytes + sizeof(float) - 1) / sizeof(float));
            auto& output = output_buffers[i];
            output.index = i;
            output.want_float = native_int8 ? 0 : 1;
            output.is_prealloc = 1;
            output.buf = output_storage[i].data();
            output.size = bytes;
            total_bytes += bytes;
        }
        std::fprintf(stderr, "event=detection_output_pool buffers=2 bytes=%zu native_int8=%d\n",
                     total_bytes, native_int8);
    }
};

ObjectDetector::ObjectDetector(const std::string& model, DetectionCores cores, bool native_outputs)
    : impl_(std::make_unique<Impl>())
{
    impl_->native_outputs = native_outputs;
    impl_->open(model, cores);
}

ObjectDetector::~ObjectDetector() = default;

int ObjectDetector::input_size() const
{
    return impl_->side;
}

void ObjectDetector::bind_rgb_input()
{
    if (impl_->bound) return;
    rknn_tensor_attr attr{};
    auto& m = *impl_;
    check(m.query(m.context, RKNN_QUERY_NATIVE_INPUT_ATTR, &attr, sizeof(attr)), "native input");
    if (m.side != 384 || attr.fmt != RKNN_TENSOR_NHWC || attr.type != RKNN_TENSOR_INT8
        || attr.zp != -128 || attr.n_elems != 384 * 384 * 3 || attr.w_stride != 384
        || attr.size_with_stride != attr.n_elems || std::abs(attr.scale * 255.f - 1.f) > .00001f)
        throw std::runtime_error("Unsupported RKNN input layout");
    auto create = m.runtime.load<decltype(&rknn_create_mem)>("rknn_create_mem");
    auto bind = m.runtime.load<decltype(&rknn_set_io_mem)>("rknn_set_io_mem");
    m.free_input = m.runtime.load<decltype(m.free_input)>("rknn_destroy_mem");
    m.sync = m.runtime.load<decltype(m.sync)>("rknn_mem_sync");
    m.bound = create(m.context, attr.size_with_stride);
    if (!m.bound || !m.bound->virt_addr || m.bound->size < attr.size_with_stride)
        throw std::runtime_error("RKNN input allocation failed");
    // RGB bytes require runtime quantization. Raw INT8 pass-through differs on this model.
    attr.pass_through = 0;
    attr.type = RKNN_TENSOR_UINT8;
    check(bind(m.context, m.bound, &attr), "bind RGB input");
    std::fprintf(stderr, "event=bound_rgb bytes=%u\n", attr.size_with_stride);
}

int ObjectDetector::bound_fd() const
{
    return impl_->bound && impl_->bound->offset == 0 ? impl_->bound->fd : -1;
}

void ObjectDetector::sync_bound(bool to_device)
{
    if (!impl_->bound) throw std::runtime_error("Missing bound input");
    check(impl_->sync(impl_->context, impl_->bound, to_device ? RKNN_MEMORY_SYNC_TO_DEVICE
        : RKNN_MEMORY_SYNC_FROM_DEVICE), "sync shared RGB");
}

unsigned char* ObjectDetector::bound_rgb_input() const
{
    return impl_->bound ? static_cast<unsigned char*>(impl_->bound->virt_addr) : nullptr;
}

std::vector<Detection>
ObjectDetector::infer(const unsigned char* rgb, std::size_t size, float aspect)
{
    if (!rgb || size != std::size_t(impl_->side * impl_->side * 3))
    {
        throw std::invalid_argument("Invalid RGB tensor");
    }
    rknn_input input{};
    input.buf = const_cast<unsigned char*>(rgb);
    input.size = size;
    input.type = RKNN_TENSOR_UINT8;
    input.fmt = RKNN_TENSOR_NHWC;
    if (impl_->bound)
    {
        if (rgb != bound_rgb_input()) throw std::invalid_argument("Wrong RKNN input slot");
        check(impl_->sync(impl_->context, impl_->bound, RKNN_MEMORY_SYNC_TO_DEVICE), "sync RGB");
    }
    else
        check(impl_->inputs(impl_->context, 1, &input), "set RGB input");
    check(impl_->run(impl_->context, nullptr), "run");
    const bool native_int8 = impl_->native_int8;
    auto& outputs = impl_->output_buffers;
    check(impl_->outputs(impl_->context, outputs.size(), outputs.data(), nullptr), "get outputs");

    // Ensure output buffers are released even when postprocessing rejects malformed data.
    struct Release
    {
        Impl& impl;
        std::array<rknn_output, 2>& outputs;

        ~Release()
        {
            impl.release(impl.context, outputs.size(), outputs.data());
        }
    } guard{*impl_, outputs};

    for (unsigned i = 0; i < outputs.size(); ++i)
    {
        if (outputs[i].size != impl_->attributes[i].n_elems * (native_int8 ? 1 : sizeof(float)))
        {
            throw std::runtime_error("Unexpected RKNN output byte count");
        }
    }
    if (native_int8)
    {
        const auto tensor = [&](unsigned i)
        {
            const auto& attr = impl_->attributes[i];
            return QuantizedDetectionTensor{
                static_cast<const std::int8_t*>(outputs[i].buf), attr.n_elems, attr.scale, attr.zp};
        };
        return decode_yolo26_int8(tensor(0), tensor(1), aspect, .4f, impl_->side);
    }
    return decode_yolo26(static_cast<const float*>(outputs[0].buf),
                         outputs[0].size / sizeof(float),
                         static_cast<const float*>(outputs[1].buf),
                         outputs[1].size / sizeof(float),
                         aspect,
                         .4f,
                         impl_->side);
}
} // namespace rkrobot
