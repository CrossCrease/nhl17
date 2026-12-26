// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <cstdlib>
#include <string>
#include <string_view>
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_stdinc.h>

#include "common/logging/log.h"
#include "core/emulator_settings.h"
#include "core/libraries/voice/voice_device.h"

namespace Libraries::Voice {

namespace {

constexpr SDL_AudioSpec VOICE_SPEC{SDL_AUDIO_S16, 1, VOICE_RATE};
constexpr int FRAME_SIZE = static_cast<int>(sizeof(Pcm));
/// Sound kept back at the start of speech, and the most that may wait.
constexpr int START_FRAMES = 3;
constexpr int MOST_FRAMES = 12;

SDL_AudioDeviceID FindDevice(const std::string& name, bool recording) {
    const SDL_AudioDeviceID standard =
        recording ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (name.empty() || name == "Default Device") {
        return standard;
    }
    int count = 0;
    SDL_AudioDeviceID* devices =
        recording ? SDL_GetAudioRecordingDevices(&count) : SDL_GetAudioPlaybackDevices(&count);
    SDL_AudioDeviceID found = standard;
    for (int i = 0; devices && i < count; ++i) {
        const char* device = SDL_GetAudioDeviceName(devices[i]);
        if (device && name == device) {
            found = devices[i];
        }
    }
    SDL_free(devices);
    return found;
}

SDL_AudioStream* OpenStream(const std::string& name, bool recording) {
    SDL_AudioStream* stream =
        SDL_OpenAudioDeviceStream(FindDevice(name, recording), &VOICE_SPEC, nullptr, nullptr);
    if (stream && !SDL_ResumeAudioStreamDevice(stream)) {
        SDL_DestroyAudioStream(stream);
        stream = nullptr;
    }
    if (!stream) {
        LOG_WARNING(Lib_Voice, "Voice chat has no {}: {}", recording ? "microphone" : "speaker",
                    SDL_GetError());
    }
    return stream;
}

std::atomic<ChatMode>& Mode() {
    static std::atomic<ChatMode> mode = [] {
        const char* value = std::getenv("CROSSCREASE_VOICE_CHAT");
        const std::string_view text = value ? value : "";
        return text == "on" ? ChatMode::On : text == "off" ? ChatMode::Off : ChatMode::Listen;
    }();
    return mode;
}

bool HasMicrophone() {
    if (EmulatorSettings.GetSDLMicDevice() == "None") {
        return false;
    }
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        return true; // Not known yet.
    }
    int count = 0;
    SDL_free(SDL_GetAudioRecordingDevices(&count));
    return count > 0;
}

} // namespace

ChatMode GetChatMode() {
    return Mode().load();
}

const char* ToggleMicrophone() {
    switch (GetChatMode()) {
    case ChatMode::On:
        Mode() = ChatMode::Listen;
        LOG_INFO(Lib_Voice, "The player turned the microphone off");
        return "Microphone off";
    case ChatMode::Listen:
        if (!HasMicrophone()) {
            LOG_WARNING(Lib_Voice, "The player has no microphone to turn on");
            return "No microphone found";
        }
        Mode() = ChatMode::On;
        LOG_INFO(Lib_Voice, "The player turned the microphone on");
        return "Microphone on";
    default:
        return "Voice chat is turned off";
    }
}

std::unique_ptr<Microphone> Microphone::Open() {
    const std::string name = EmulatorSettings.GetSDLMicDevice();
    if (name == "None") {
        return nullptr;
    }
    SDL_AudioStream* stream = OpenStream(name, true);
    return stream ? std::unique_ptr<Microphone>(new Microphone(stream)) : nullptr;
}

Microphone::~Microphone() {
    SDL_DestroyAudioStream(stream);
}

bool Microphone::Read(Pcm& pcm) {
    // After a pause of the game, old sound would only arrive late.
    while (SDL_GetAudioStreamAvailable(stream) > MOST_FRAMES * FRAME_SIZE) {
        if (SDL_GetAudioStreamData(stream, pcm.data(), FRAME_SIZE) != FRAME_SIZE) {
            return false;
        }
    }
    return SDL_GetAudioStreamAvailable(stream) >= FRAME_SIZE &&
           SDL_GetAudioStreamData(stream, pcm.data(), FRAME_SIZE) == FRAME_SIZE;
}

std::unique_ptr<Speaker> Speaker::Open() {
    SDL_AudioStream* stream = OpenStream(EmulatorSettings.GetSDLMainOutputDevice(), false);
    return stream ? std::unique_ptr<Speaker>(new Speaker(stream)) : nullptr;
}

Speaker::~Speaker() {
    SDL_DestroyAudioStream(stream);
}

void Speaker::Play(const Pcm& pcm, float volume) {
    const int queued = SDL_GetAudioStreamQueued(stream);
    if (queued > MOST_FRAMES * FRAME_SIZE) {
        return;
    }
    if (queued <= 0) {
        static constexpr Pcm SILENCE{};
        for (int i = 0; i < START_FRAMES; ++i) {
            SDL_PutAudioStreamData(stream, SILENCE.data(), FRAME_SIZE);
        }
    }
    SDL_SetAudioStreamGain(stream,
                           volume * static_cast<float>(EmulatorSettings.GetVolumeSlider()) * 0.01f);
    SDL_PutAudioStreamData(stream, pcm.data(), FRAME_SIZE);
}

} // namespace Libraries::Voice
