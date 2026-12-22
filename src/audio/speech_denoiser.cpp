#include "speech_denoiser.hpp"
#include <dlfcn.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

struct SpeexPreprocessState_;
struct SpeexEchoState_;

namespace rkrobot
{
namespace
{
// Stable public API constants from xiph/speexdsp include/speex/speex_preprocess.h.
constexpr int set_denoise = 0;
constexpr int set_agc = 2;
constexpr int set_vad = 4;
constexpr int set_dereverb = 8;
constexpr int set_noise_suppression = 18;

// Second-order Butterworth bandpass design: order=2, 100-6500 Hz, fs=48000.
// Two normalized SOS sections, evaluated as transposed direct form II.
class MicConditioner
{
  public:
    std::int16_t process(std::int16_t sample, double gain)
    {
        constexpr std::array<std::array<double, 5>, 2> coefficients{{
            {{0.10844743889022604, 0.21689487778045208, 0.10844743889022604,
              -0.87875644911085349, 0.31686729402388852}},
            {{1.0, -2.0, 1.0, -1.9814993401523324, 0.98167401222812212}},
        }};
        double value = sample;
        for (std::size_t i = 0; i < coefficients.size(); ++i)
        {
            const auto& c = coefficients[i];
            auto& z = state_[i];
            const double output = c[0] * value + z[0];
            z[0] = c[1] * value - c[3] * output + z[1];
            z[1] = c[2] * value - c[4] * output;
            value = output;
        }
        return static_cast<std::int16_t>(std::lround(std::clamp(value * gain, -32768.0, 32767.0)));
    }

  private:
    std::array<std::array<double, 2>, 2> state_{};
};

class SpeexLibrary
{
  public:
    SpeexLibrary()
        : handle_(dlopen("libspeexdsp.so.1", RTLD_NOW | RTLD_LOCAL))
    {
        if (!handle_)
        {
            throw std::runtime_error("SpeexDSP runtime unavailable");
        }
    }

    ~SpeexLibrary()
    {
        dlclose(handle_);
    }

    SpeexLibrary(const SpeexLibrary&) = delete;
    SpeexLibrary& operator=(const SpeexLibrary&) = delete;

    template <typename Function> Function symbol(const char* name)
    {
        auto* address = dlsym(handle_, name);
        if (!address)
        {
            throw std::runtime_error("SpeexDSP public API unavailable");
        }
        return reinterpret_cast<Function>(address);
    }

  private:
    void* handle_;
};
// Only the mono live endpoint uses echo cancellation. Playback leads capture
// slightly, leaving the adaptive filter room for driver and acoustic delays.
class LiveEcho
{
    using State = SpeexEchoState_;
    using Destroy = void (*)(State*);
    using Cancel = void (*)(State*, const short*, const short*, short*);
    using Reset = void (*)(State*);
    std::unique_ptr<State, Destroy> state;
    Cancel cancel;
    Reset reset;
    unsigned tail = 0;
    double before = 0, after = 0;

  public:
    explicit LiveEcho(SpeexLibrary& lib)
        : state(lib.symbol<State* (*)(int, int)>("speex_echo_state_init")(480, 7680),
                lib.symbol<Destroy>("speex_echo_state_destroy"))
        , cancel(lib.symbol<Cancel>("speex_echo_cancellation"))
        , reset(lib.symbol<Reset>("speex_echo_state_reset"))
    {
        int rate = 48000;
        constexpr int set_sampling_rate = 24;
        auto ctl = lib.symbol<int (*)(State*, int, void*)>("speex_echo_ctl");
        if (!state || ctl(state.get(), set_sampling_rate, &rate))
            throw std::runtime_error("Cannot initialize 48 kHz echo cancellation");
    }

    void apply(short* mic, const short* reference)
    {
        if (!reference && !tail) return;
        if (reference) tail = 16;
        std::array<short, 480> clean{};
        static constexpr std::array<short, 480> silence{};
        cancel(state.get(), mic, reference ? reference : silence.data(), clean.data());
        before *= .97;
        after *= .97;
        for (unsigned i = 0; i < clean.size(); ++i)
        {
            before += double(mic[i]) * mic[i];
            after += double(clean[i]) * clean[i];
            mic[i] = clean[i];
        }
        if (!reference && --tail == 0) reset(state.get());
    }

    double reduction_db() const { return 10 * std::log10((before + 1) / (after + 1)); }
};

class SpeechGain
{
    double current = 4.;
    unsigned hold = 0;

  public:
    double value() const { return current; }

    void apply(std::array<short, 480>& frame, bool playing)
    {
        double energy = 0;
        int peak = 0;
        for (int sample : frame)
        {
            energy += double(sample) * sample;
            peak = std::max(peak, std::abs(sample));
        }
        const double rms = std::sqrt(energy / frame.size());
        double target = current;
        // Never chase the noise floor during pauses or amplify an unlearned echo.
        if (rms >= 140)
        {
            hold = 35;
            target = std::clamp(2600. / rms, .25, 8.);
        }
        else if (hold) --hold;
        else target = 1.;
        if (playing) target = std::min(current, target);
        target = std::min(target, 24000. / std::max(1, peak));
        const double speed = target > current ? .035 : rms < 140 ? .02 : .55;
        const double step = (target - current) * speed / frame.size();
        for (auto& sample : frame)
        {
            current += step;
            const double scaled = sample * current;
            const double excess = std::abs(scaled) - 22000;
            const double level = excess > 0
                ? std::copysign(22000 + 10000 * excess / (10000 + excess), scaled)
                : scaled;
            sample = static_cast<short>(std::lround(level));
        }
    }
};
} // namespace

struct SpeechDenoiser::Impl
{
    using State = SpeexPreprocessState_;
    using Init = State* (*)(int, int);
    using Destroy = void (*)(State*);
    using Control = int (*)(State*, int, void*);
    using Process = int (*)(State*, std::int16_t*);

    // Declared before states so the library outlives every state deleter.
    SpeexLibrary library;
    Init init{library.symbol<Init>("speex_preprocess_state_init")};
    Destroy destroy{library.symbol<Destroy>("speex_preprocess_state_destroy")};
    Control control{library.symbol<Control>("speex_preprocess_ctl")};
    Process process{library.symbol<Process>("speex_preprocess_run")};
    std::unique_ptr<LiveEcho> echo;
    SpeechGain gain;
    unsigned channels;
    SpeechInputProfile input;
    std::vector<MicConditioner> conditioners;
    std::vector<std::unique_ptr<State, Destroy>> states;

    Impl(unsigned count, int suppression, SpeechInputProfile profile)
        : channels(count)
        , input(profile)
        , conditioners(count)
    {
        if (input == SpeechInputProfile::k7_live)
        {
            if (channels != 1) throw std::invalid_argument("Live MIC requires mono PCM");
            echo = std::make_unique<LiveEcho>(library);
        }
        for (unsigned channel = 0; channel < channels; ++channel)
        {
            std::unique_ptr<State, Destroy> state(init(frame_samples, sample_rate), destroy);
            if (!state)
            {
                throw std::runtime_error("SpeexDSP state allocation failed");
            }
            configure(state.get(), set_denoise, 1);
            configure(state.get(), set_agc, 0);
            configure(state.get(), set_vad, 0);
            configure(state.get(), set_dereverb, 0);
            configure(state.get(), set_noise_suppression, suppression);
            states.push_back(std::move(state));
        }
    }

    void configure(State* state, int request, int value)
    {
        if (control(state, request, &value) != 0)
        {
            throw std::runtime_error("SpeexDSP setting unsupported");
        }
    }
};

SpeechDenoiser::SpeechDenoiser(unsigned channels, int suppression_db, SpeechInputProfile profile)
{
    if ((channels != 1 && channels != 2) || suppression_db < -30 || suppression_db > -3)
    {
        throw std::invalid_argument("invalid speech denoiser channels or suppression");
    }
    impl_ = std::make_unique<Impl>(channels, suppression_db, profile);
}

SpeechDenoiser::~SpeechDenoiser() = default;

double SpeechDenoiser::gain() const { return impl_->gain.value(); }
double SpeechDenoiser::echo_reduction_db() const
{
    return impl_->echo ? impl_->echo->reduction_db() : 0.;
}

void SpeechDenoiser::process(std::int16_t* samples, std::size_t sample_count,
                             const std::int16_t* reference)
{
    if (!samples || sample_count != frame_samples * impl_->channels)
    {
        throw std::invalid_argument("speech denoiser requires one complete 10ms PCM frame");
    }
    if (impl_->echo) impl_->echo->apply(samples, reference);
    std::array<std::int16_t, frame_samples> frame{};
    for (unsigned channel = 0; channel < impl_->channels; ++channel)
    {
        for (std::size_t index = 0; index < frame_samples; ++index)
        {
            const auto sample = samples[index * impl_->channels + channel];
            frame[index] = impl_->input == SpeechInputProfile::standard
                ? sample
                : impl_->conditioners[channel].process(sample, impl_->input == SpeechInputProfile::k7_live ? 1.0 : 32.0);
        }
        impl_->process(impl_->states[channel].get(), frame.data());
        if (impl_->echo) impl_->gain.apply(frame, reference != nullptr);
        for (std::size_t index = 0; index < frame_samples; ++index)
            samples[index * impl_->channels + channel] = frame[index];
    }
}
} // namespace rkrobot
