#include "rknn_api.h"
#include <dlfcn.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <sstream>
#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
void check(int result, const char* action)
{
    if (result < 0)
    {
        throw std::runtime_error(std::string(action) + " failed: " + std::to_string(result));
    }
}

struct Library
{
    void* handle = dlopen("librknnrt.so", RTLD_NOW | RTLD_LOCAL);

    Library()
    {
        if (!handle)
        {
            throw std::runtime_error("RKNN runtime unavailable; no CPU fallback");
        }
    }

    ~Library()
    {
        dlclose(handle);
    }

    template <class T> T symbol(const char* name)
    {
        auto* value = dlsym(handle, name);
        if (!value)
        {
            throw std::runtime_error("RKNN API unavailable");
        }
        return reinterpret_cast<T>(value);
    }
};

struct Api
{
    Library library;
    decltype(&rknn_init) init = library.symbol<decltype(init)>("rknn_init");
    decltype(&rknn_destroy) destroy = library.symbol<decltype(destroy)>("rknn_destroy");
    decltype(&rknn_query) query = library.symbol<decltype(query)>("rknn_query");
    decltype(&rknn_set_core_mask) cores = library.symbol<decltype(cores)>("rknn_set_core_mask");
    decltype(&rknn_inputs_set) inputs = library.symbol<decltype(inputs)>("rknn_inputs_set");
    decltype(&rknn_run) run = library.symbol<decltype(run)>("rknn_run");
    decltype(&rknn_outputs_get) outputs = library.symbol<decltype(outputs)>("rknn_outputs_get");
    decltype(&rknn_outputs_release) release =
        library.symbol<decltype(release)>("rknn_outputs_release");
};

struct Context
{
    Api& api;
    rknn_context value{0};

    explicit Context(Api& a)
        : api(a)
    {
    }

    ~Context()
    {
        if (value)
        {
            api.destroy(value);
        }
    }
};

std::vector<char> read(const std::string& path, std::size_t maximum)
{
    const auto size = std::filesystem::file_size(path);
    if (size == 0 || size > maximum)
    {
        throw std::runtime_error("invalid input file size");
    }
    std::vector<char> bytes(size);
    std::ifstream input(path, std::ios::binary);
    if (!input.read(bytes.data(), bytes.size()))
    {
        throw std::runtime_error("file read failed");
    }
    return bytes;
}

void attributes(std::ostream& output, const std::vector<rknn_tensor_attr>& tensors)
{
    output << '[';
    for (std::size_t i = 0; i < tensors.size(); ++i)
    {
        const auto& tensor = tensors[i];
        if (i)
        {
            output << ',';
        }
        output << "{\"name\":" << std::quoted(tensor.name)
               << ",\"type\":" << std::quoted(get_type_string(tensor.type))
               << ",\"bytes\":" << tensor.size << ",\"elements\":" << tensor.n_elems
               << ",\"shape\":[";
        for (unsigned d = 0; d < tensor.n_dims; ++d)
        {
            if (d)
            {
                output << ',';
            }
            output << tensor.dims[d];
        }
        output << "]}";
    }
    output << ']';
}

class Model
{
    Api api_;
    Context context_{api_};

  public:
    std::vector<rknn_tensor_attr> inputs, outputs;

    explicit Model(const std::string& path)
    {
        const auto bytes = read(path, 128 * 1024 * 1024);
        check(api_.init(&context_.value,
                        const_cast<char*>(bytes.data()),
                        bytes.size(),
                        RKNN_FLAG_COLLECT_PERF_MASK,
                        nullptr),
              "init");
        check(api_.cores(context_.value, RKNN_NPU_CORE_0), "core mask");
        rknn_input_output_num counts{};
        check(api_.query(context_.value, RKNN_QUERY_IN_OUT_NUM, &counts, sizeof(counts)), "counts");
        if (counts.n_input > 16 || counts.n_output > 16)
        {
            throw std::runtime_error("tensor count exceeds budget");
        }
        inputs.resize(counts.n_input);
        outputs.resize(counts.n_output);
        for (unsigned i = 0; i < inputs.size(); ++i)
        {
            inputs[i].index = i;
            check(api_.query(context_.value, RKNN_QUERY_INPUT_ATTR, &inputs[i], sizeof(inputs[i])),
                  "input attributes");
        }
        for (unsigned i = 0; i < outputs.size(); ++i)
        {
            outputs[i].index = i;
            check(
                api_.query(context_.value, RKNN_QUERY_OUTPUT_ATTR, &outputs[i], sizeof(outputs[i])),
                "output attributes");
            if (outputs[i].n_elems > 4000000)
            {
                throw std::runtime_error("output exceeds budget");
            }
        }
    }

    void metadata(std::ostream& out) const
    {
        out << "{\"provider\":\"rknn\",\"inputs\":";
        attributes(out, inputs);
        out << ",\"outputs\":";
        attributes(out, outputs);
        out << "}\n";
    }

    double run(const std::string& source, const std::string& destination)
    {
        if (!std::filesystem::create_directory(destination))
        {
            throw std::runtime_error("new output directory required");
        }
        std::vector<std::vector<char>> data;
        std::vector<rknn_input> feeds(inputs.size());
        std::vector<std::vector<int32_t>> integers(inputs.size());
        data.reserve(inputs.size());
        for (unsigned i = 0; i < inputs.size(); ++i)
        {
            data.push_back(read(source + "/" + std::to_string(i) + ".bin", 16 * 1024 * 1024));
            if (data.back().size() != inputs[i].size)
            {
                throw std::runtime_error("input byte size differs from actual model");
            }
            feeds[i].index = i;
            feeds[i].buf = data.back().data();
            feeds[i].size = data.back().size();
            feeds[i].type = inputs[i].type;
            feeds[i].fmt = inputs[i].fmt;
            feeds[i].pass_through = 0;
            if (inputs[i].type == RKNN_TENSOR_INT64)
            {
                integers[i].resize(inputs[i].n_elems);
                for (unsigned n = 0; n < inputs[i].n_elems; ++n)
                {
                    int64_t value;
                    std::memcpy(&value, data.back().data() + n * sizeof(value), sizeof(value));
                    if (value < std::numeric_limits<int32_t>::min()
                        || value > std::numeric_limits<int32_t>::max())
                    {
                        throw std::runtime_error("integer input exceeds RKNN int32 range");
                    }
                    integers[i][n] = static_cast<int32_t>(value);
                }
                feeds[i].buf = integers[i].data();
                feeds[i].size = integers[i].size() * sizeof(int32_t);
                feeds[i].type = RKNN_TENSOR_INT32;
            }
        }
        std::vector<std::vector<float>> result(outputs.size());
        std::vector<rknn_output> fetched(outputs.size());
        for (unsigned i = 0; i < outputs.size(); ++i)
        {
            result[i].resize(outputs[i].n_elems);
            fetched[i].index = i;
            fetched[i].want_float = 1;
            fetched[i].is_prealloc = 1;
            fetched[i].buf = result[i].data();
            fetched[i].size = result[i].size() * sizeof(float);
        }
        const auto start = std::chrono::steady_clock::now();
        check(api_.inputs(context_.value, feeds.size(), feeds.data()), "inputs");
        check(api_.run(context_.value, nullptr), "run");
        check(api_.outputs(context_.value, fetched.size(), fetched.data(), nullptr), "outputs");
        const auto ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
                .count();
        check(api_.release(context_.value, fetched.size(), fetched.data()), "release");
        rknn_perf_detail detail{};
        check(api_.query(context_.value, RKNN_QUERY_PERF_DETAIL, &detail, sizeof(detail)),
              "performance report");
        if (detail.perf_data && detail.data_len < 8 * 1024 * 1024)
        {
            std::ofstream profile(destination + "/npu-profile.txt");
            profile.write(detail.perf_data, detail.data_len);
        }
        for (unsigned i = 0; i < result.size(); ++i)
        {
            std::ofstream out(destination + "/" + std::to_string(i) + ".bin", std::ios::binary);
            out.write(reinterpret_cast<const char*>(result[i].data()),
                      result[i].size() * sizeof(float));
            if (!out)
            {
                throw std::runtime_error("output write failed");
            }
        }
        return ms;
    }
};

int compare_input(const char* path)
{
    Api api;
    Context ctx(api);
    auto model = read(path, 64 * 1024 * 1024);
    check(api.init(&ctx.value, model.data(), model.size(), 0, nullptr), "init");
    check(api.cores(ctx.value, RKNN_NPU_CORE_0), "core");
    rknn_input_output_num count{};
    check(api.query(ctx.value, RKNN_QUERY_IN_OUT_NUM, &count, sizeof(count)), "tensor count");
    if (count.n_input != 1 || count.n_output != 2)
        throw std::runtime_error("Expected one RGB input and two output heads");
    rknn_tensor_attr attr{};
    check(api.query(ctx.value, RKNN_QUERY_NATIVE_INPUT_ATTR, &attr, sizeof(attr)), "native");
    if (attr.n_dims != 4 || attr.dims[0] != 1 || attr.dims[1] != 384
        || attr.dims[2] != 384 || attr.dims[3] != 3
        || attr.fmt != RKNN_TENSOR_NHWC || attr.type != RKNN_TENSOR_INT8 || attr.zp != -128
        || attr.n_elems != 384 * 384 * 3 || attr.size_with_stride != attr.n_elems
        || attr.w_stride != 384 || std::abs(attr.scale * 255.f - 1.f) > .00001f)
        throw std::runtime_error("Unsupported raw RGB mapping");
    auto create = api.library.symbol<decltype(&rknn_create_mem)>("rknn_create_mem");
    auto bind_input = api.library.symbol<decltype(&rknn_set_io_mem)>("rknn_set_io_mem");
    auto sync = api.library.symbol<decltype(&rknn_mem_sync)>("rknn_mem_sync");
    auto release = api.library.symbol<decltype(&rknn_destroy_mem)>("rknn_destroy_mem");
    std::vector<uint8_t> pixels(attr.n_elems);
    std::vector<std::vector<uint8_t>> reference;
    bool equal = true;
    for (int pass = 0; pass < 2; ++pass)
    {
        auto* mem = pass ? create(ctx.value, attr.size_with_stride) : nullptr;
        if (pass)
        {
            if (!mem || !mem->virt_addr || mem->fd < 0 || mem->size < attr.n_elems)
                throw std::runtime_error("DMA allocation");
            attr.pass_through = 0;
            attr.type = RKNN_TENSOR_UINT8;
            check(bind_input(ctx.value, mem, &attr), "bind");
        }
        for (unsigned n = 0; n < 8; ++n)
        {
            for (unsigned i = 0; i < pixels.size(); ++i)
                pixels[i] = n < 2 ? n * 255 : (i * 17 + i / 1152 * 37 + n * 41) & 255;
            if (mem)
            {
                auto* bytes = static_cast<uint8_t*>(mem->virt_addr);
                std::memcpy(bytes, pixels.data(), pixels.size());
                check(sync(ctx.value, mem, RKNN_MEMORY_SYNC_TO_DEVICE), "sync");
            }
            else
            {
                rknn_input in{};
                in.type = RKNN_TENSOR_UINT8;
                in.fmt = RKNN_TENSOR_NHWC;
                in.size = pixels.size();
                in.buf = pixels.data();
                check(api.inputs(ctx.value, 1, &in), "inputs");
            }
            check(api.run(ctx.value, nullptr), "run");
            rknn_output out[2]{};
            out[1].index = 1;
            check(api.outputs(ctx.value, 2, out, nullptr), "outputs");
            std::vector<uint8_t> result;
            for (auto& head : out)
            {
                auto* ptr = static_cast<uint8_t*>(head.buf);
                result.insert(result.end(), ptr, ptr + head.size);
            }
            check(api.release(ctx.value, 2, out), "release");
            if (!pass)
                reference.push_back(result);
            else
            {
                const bool same = result == reference[n] && !result.empty();
                equal &= same;
                std::cout << "input=" << n << " bytes=" << result.size()
                          << " identical=" << same << '\n';
            }
        }
        if (mem) check(release(ctx.value, mem), "destroy");
    }
    return equal && reference[0] != reference[1] ? 0 : 1;
}
} // namespace

int main(int argc, char** argv)
{
    try
    {
        if (argc == 3 && std::string(argv[2]) == "--compare-input")
            return compare_input(argv[1]);
        const bool serve = argc == 3 && std::string(argv[2]) == "--serve";
        if (argc != 2 && argc != 4 && !serve)
        {
            throw std::invalid_argument(
                "rknn_tensor_tool MODEL [--compare-input | --serve | INPUT_DIRECTORY NEW_OUTPUT_DIRECTORY]");
        }
        Model model(argv[1]);
        model.metadata(std::cout);
        std::cout.flush();
        if (serve)
        {
            std::array<char, 2049> line{};
            unsigned requests = 0;
            while (std::cin.getline(line.data(), line.size()))
            {
                if (std::string(line.data()) == "quit")
                {
                    return 0;
                }
                if (++requests > 64)
                {
                    throw std::runtime_error("session request limit exceeded");
                }
                std::istringstream command(line.data());
                std::string input, output, extra;
                if (!(command >> std::quoted(input) >> std::quoted(output)) || (command >> extra))
                {
                    throw std::invalid_argument("expected two quoted directories");
                }
                if (!std::filesystem::path(input).is_absolute()
                    || !std::filesystem::path(output).is_absolute())
                {
                    throw std::invalid_argument("absolute directories required");
                }
                const auto ms = model.run(input, output);
                std::cout << "{\"run_ms\":" << ms << ",\"sequence\":" << requests << "}"
                          << std::endl;
            }
            if (!std::cin.eof())
            {
                throw std::invalid_argument("oversized request");
            }
        }
        if (argc == 4)
        {
            const auto ms = model.run(argv[2], argv[3]);
            std::cout << "{\"run_ms\":" << ms << "}\n";
        }
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "rknn_tensor_tool: " << error.what() << '\n';
        return 1;
    }
}
