#pragma once
// liblumen-core.so has no SDL (the window and audio live in the host). jni/fmod.h and jni/asset_manager.h include
// <SDL3/SDL.h> without using it; fake_audio.cpp uses the SDL3 audio calls declared here, which sdl_audio_host.cpp
// implements on the host audio API so fake_audio.cpp compiles unchanged. Values and signatures are SDL3's.
#include <stdint.h>

#define SDLCALL
#define SDL_INIT_AUDIO 0x00000010u
#define SDL_HINT_AUDIO_DEVICE_APP_ICON_NAME "SDL_AUDIO_DEVICE_APP_ICON_NAME"
#define SDL_HINT_AUDIO_DEVICE_STREAM_NAME "SDL_AUDIO_DEVICE_STREAM_NAME"
#define SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ((SDL_AudioDeviceID)0xFFFFFFFFu)

typedef uint32_t SDL_InitFlags;
typedef uint32_t SDL_AudioDeviceID;
typedef enum SDL_AudioFormat { SDL_AUDIO_UNKNOWN = 0, SDL_AUDIO_S16LE = 0x8010, SDL_AUDIO_S32LE = 0x8020, SDL_AUDIO_F32LE = 0x8120 } SDL_AudioFormat;
typedef struct SDL_AudioSpec { SDL_AudioFormat format; int channels; int freq; } SDL_AudioSpec;
typedef struct SDL_AudioStream SDL_AudioStream;
typedef void (SDLCALL* SDL_AudioStreamCallback)(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount);

bool SDL_Init(SDL_InitFlags flags);
bool SDL_SetHint(const char* name, const char* value);
const char* SDL_GetError(void);
bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID devid, SDL_AudioSpec* spec, int* sample_frames);
// only the callback form: the stream may be filled with SDL_PutAudioStreamData only from inside its callback
SDL_AudioStream* SDL_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec* spec, SDL_AudioStreamCallback callback, void* userdata);
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream* stream);
bool SDL_ResumeAudioDevice(SDL_AudioDeviceID devid);
bool SDL_AudioDevicePaused(SDL_AudioDeviceID devid);
bool SDL_PutAudioStreamData(SDL_AudioStream* stream, const void* buf, int len);
void SDL_DestroyAudioStream(SDL_AudioStream* stream);
