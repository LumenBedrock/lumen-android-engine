// The SDL3 audio calls of mcpelauncher-client's fake_audio.cpp (AAudio for the game's FMOD) on the host audio API.
// Each SDL device stream is one host stream; the host calls feed() from its audio thread, feed() runs the SDL-style
// callback and SDL_PutAudioStreamData copies into the host's buffer.
#include <lumen_guest.h>
#include <SDL3/SDL.h>
#include <log.h>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>

struct SDL_AudioStream {
    void* host;
    SDL_AudioStreamCallback cb;
    void* user;
    SDL_AudioDeviceID dev;
    std::atomic<bool> paused{true};
    uint8_t* out = nullptr; // the host buffer while the callback runs
    int left = 0;
};

static const char* error = "";
static std::mutex streamsLock;
static SDL_AudioStream* streams[16]; // device id = index + 1

static bool fail(const char* why) {
    error = why;
    return false;
}

static bool hostHasAudio() {
    return lumen_api->size >= offsetof(LumenHostApi, audio_close) + sizeof(lumen_api->audio_close);
}

static SDL_AudioStream* byDevice(SDL_AudioDeviceID dev) {
    std::lock_guard<std::mutex> l(streamsLock);
    return dev >= 1 && dev <= 16 ? streams[dev - 1] : nullptr;
}

static void feed(void* user, void* data, int bytes) {
    auto s = (SDL_AudioStream*) user;
    s->out = (uint8_t*) data;
    s->left = bytes;
    s->cb(s->user, s, bytes, bytes);
    if(s->left > 0)
        memset(s->out, 0, s->left); // silence for whatever the callback did not give
    s->out = nullptr;
}

bool SDL_Init(SDL_InitFlags) {
    return hostHasAudio() || fail("the host has no audio API");
}

bool SDL_SetHint(const char*, const char*) {
    return true;
}

const char* SDL_GetError() {
    return error;
}

bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID, SDL_AudioSpec* spec, int* frames) {
    int rate = 0, channels = 0, period = 0;
    if(hostHasAudio())
        lumen_api->audio_get_default_format(&rate, &channels, &period);
    // fake_audio.cpp uses these as its defaults even on failure: keep them sane
    spec->format = SDL_AUDIO_S16LE;
    spec->freq = rate > 0 ? rate : 48000;
    spec->channels = channels > 0 ? channels : 2;
    *frames = period > 0 ? period : 512;
    Log::info("Audio", "default output device: %d Hz, %d channels, %d frames per period%s", spec->freq, spec->channels, *frames,
              rate > 0 ? "" : " (assumed: the host gave no format)");
    return rate > 0 || fail("the host has no audio output");
}

SDL_AudioStream* SDL_OpenAudioDeviceStream(SDL_AudioDeviceID, const SDL_AudioSpec* spec, SDL_AudioStreamCallback cb, void* user) {
    int format = spec->format == SDL_AUDIO_S16LE ? LUMEN_AUDIO_S16 : spec->format == SDL_AUDIO_S32LE ? LUMEN_AUDIO_S32 : spec->format == SDL_AUDIO_F32LE ? LUMEN_AUDIO_F32 : 0;
    if(!hostHasAudio() || !cb || !format)
        return fail("only callback streams in S16/S32/F32 on a host with audio"), nullptr;
    auto s = new SDL_AudioStream{nullptr, cb, user};
    {
        std::lock_guard<std::mutex> l(streamsLock);
        for(int i = 0; i < 16 && !s->dev; i++)
            if(!streams[i]) {
                streams[i] = s;
                s->dev = i + 1;
            }
    }
    if(s->dev)
        s->host = lumen_api->audio_open(spec->freq, spec->channels, format, feed, s);
    if(!s->host) {
        SDL_AudioDeviceID dev = s->dev;
        {
            std::lock_guard<std::mutex> l(streamsLock);
            if(dev)
                streams[dev - 1] = nullptr;
        }
        delete s;
        return fail(dev ? "the host could not open the audio stream (see its log)" : "too many audio streams"), nullptr;
    }
    return s;
}

SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream* s) {
    return s ? s->dev : 0;
}

bool SDL_ResumeAudioDevice(SDL_AudioDeviceID dev) {
    auto s = byDevice(dev);
    if(!s)
        return fail("unknown audio device");
    s->paused = false;
    lumen_api->audio_set_paused(s->host, 0);
    return true;
}

bool SDL_AudioDevicePaused(SDL_AudioDeviceID dev) {
    auto s = byDevice(dev);
    return s && s->paused;
}

bool SDL_PutAudioStreamData(SDL_AudioStream* s, const void* buf, int len) {
    if(!s->out || len > s->left)
        return fail("SDL_PutAudioStreamData outside the stream callback or past the requested size");
    memcpy(s->out, buf, len);
    s->out += len;
    s->left -= len;
    return true;
}

void SDL_DestroyAudioStream(SDL_AudioStream* s) {
    if(!s)
        return;
    lumen_api->audio_close(s->host); // returns after a running feed() has finished
    {
        std::lock_guard<std::mutex> l(streamsLock);
        streams[s->dev - 1] = nullptr;
    }
    delete s;
}
