#include "bluenes/audio_sink.hpp"

#include <cstdio>

namespace bluenes {

namespace {
// Host backlog cap: 50 ms of PCM16 mono at 48000 Hz = 2400 samples.
constexpr std::uint32_t kMaxQueuedBytes = 2400u * 2u;
}

AudioSink::AudioSink() = default;
AudioSink::~AudioSink() { close(); }

bool AudioSink::is_open() const { return opened_; }
const char* AudioSink::last_error() const { return last_error_; }

bool AudioSink::open() {
    if (opened_) return true;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        std::snprintf(last_error_, sizeof(last_error_),
                      "SDL_InitSubSystem(AUDIO): %s", SDL_GetError());
        return false;
    }
    SDL_AudioSpec want;
    SDL_zero(want);
    want.freq = 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 1024;
    want.callback = nullptr;
    SDL_AudioSpec have;
    SDL_zero(have);
    // Ask SDL to convert if the device cannot match the requested format
    // exactly (SDL_AUDIO_ALLOW_FREQUENCY_CHANGE is NOT set: frequency is
    // exact; format/channels conversion is left to SDL when needed via the
    // allow-channels flag only if you want mono-to-stereo; here we accept
    // only exact match, so a device that refuses 48k mono s16 fails to open
    // instead of silently misplaying).
    const SDL_AudioDeviceID dev = SDL_OpenAudioDevice(
        nullptr, 0, &want, &have,
        SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
    if (dev == 0) {
        std::snprintf(last_error_, sizeof(last_error_),
                      "SDL_OpenAudioDevice: %s", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    if (have.freq != want.freq || have.format != want.format ||
        have.channels != want.channels) {
        std::snprintf(last_error_, sizeof(last_error_),
                      "audio device opened with unexpected format "
                      "(freq=%d fmt=0x%X ch=%d)",
                      have.freq, static_cast<unsigned>(have.format),
                      have.channels);
        SDL_CloseAudioDevice(dev);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return false;
    }
    device_ = dev;
    opened_ = true;
    SDL_PauseAudioDevice(device_, 0);
    return true;
}

void AudioSink::close() {
    if (!opened_) return;
    SDL_PauseAudioDevice(device_, 1);
    SDL_CloseAudioDevice(device_);
    device_ = 0;
    opened_ = false;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void AudioSink::set_paused(bool paused) {
    if (!opened_) return;
    SDL_PauseAudioDevice(device_, paused ? 1 : 0);
}

int AudioSink::queue(const std::int16_t* samples, int count) {
    if (!opened_ || samples == nullptr || count <= 0) return 0;
    const std::uint32_t bytes = static_cast<std::uint32_t>(count) * 2u;
    const std::uint32_t already = SDL_GetQueuedAudioSize(device_);
    if (already >= kMaxQueuedBytes) {
        // Host backlog already at cap: reject the new batch so the queue
        // cannot grow unbounded if the audio device is slow or stopped.
        return 0;
    }
    const std::uint32_t room = kMaxQueuedBytes - already;
    int to_queue = count;
    if (bytes > room) {
        to_queue = static_cast<int>(room / 2u);
        if (to_queue <= 0) return 0;
    }
    const std::uint32_t nbytes = static_cast<std::uint32_t>(to_queue) * 2u;
    if (SDL_QueueAudio(device_, samples, nbytes) != 0) {
        std::snprintf(last_error_, sizeof(last_error_),
                      "SDL_QueueAudio: %s", SDL_GetError());
        return 0;
    }
    return to_queue;
}

void AudioSink::clear_queue() {
    if (!opened_) return;
    SDL_ClearQueuedAudio(device_);
}

std::uint32_t AudioSink::queued_bytes() const {
    if (!opened_) return 0;
    return SDL_GetQueuedAudioSize(device_);
}

}  // namespace bluenes
