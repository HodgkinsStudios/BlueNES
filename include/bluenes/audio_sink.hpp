#ifndef BLUENES_AUDIO_SINK_HPP
#define BLUENES_AUDIO_SINK_HPP

#include <SDL.h>

#include <cstdint>

namespace bluenes {

// Minimal SDL2 audio sink for the desktop GUI. No guest progression: the
// sink only initializes the SDL audio subsystem and device, accepts PCM
// buffers drained from Core, and queues them. It never calls into Core or
// Apu. RAII: open()/close() pair; close() is idempotent.
//
// The device is opened with 48000 Hz, AUDIO_S16SYS, 1 channel (mono).
// SDL_QueueAudio accepts arbitrary-size buffers; the queued size is bounded
// by SDL_GetQueuedAudioSize and by the caller's drain cadence.
class AudioSink {
public:
    AudioSink();
    ~AudioSink();
    AudioSink(const AudioSink&) = delete;
    AudioSink& operator=(const AudioSink&) = delete;

    // Initialize SDL_INIT_AUDIO if not already initialized by another
    // subsystem (SDL_InitSubSystem is idempotent); open the default
    // playback device. Returns false on failure and stores a short error
    // string in last_error(). No-op and returns true if already open.
    bool open();
    void close();
    bool is_open() const;

    // Pause/resume the device (SDL_PauseAudioDevice). Safe when not open.
    void set_paused(bool paused);

    // Queue PCM16 mono samples. Returns the number of samples actually
    // queued (0 on failure or if the device is not open). No allocation
    // beyond SDL's internal queue. Samples are bytes; SDL copies them into
    // its internal buffer, so the caller's buffer can be reused.
    int queue(const std::int16_t* samples, int count);

    // Clear the queue (used on state load, reset, and modal pause).
    void clear_queue();

    // Bytes currently queued in the device (for diagnostics and pacing).
    std::uint32_t queued_bytes() const;

    const char* last_error() const;

private:
    bool opened_ = false;
    SDL_AudioDeviceID device_ = 0;
    char last_error_[160] = {0};
};

}  // namespace bluenes

#endif  // BLUENES_AUDIO_SINK_HPP
