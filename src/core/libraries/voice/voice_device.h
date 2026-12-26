// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>

#include "core/libraries/voice/voice_codec.h"

struct SDL_AudioStream;

namespace Libraries::Voice {

enum class ChatMode {
    Off,    ///< No voice chat, as if no headset were connected.
    Listen, ///< Hear other players. The microphone stays closed.
    On,     ///< Hear and speak.
};

/// CROSSCREASE_VOICE_CHAT: off, listen (default) or on. The microphone key changes it in the game.
ChatMode GetChatMode();

/// Turns the player's own microphone on or off until the game closes. Returns the message to show.
const char* ToggleMicrophone();

/// The player's microphone. Never waits for the device.
class Microphone {
public:
    /// Null when no microphone can be opened.
    static std::unique_ptr<Microphone> Open();
    ~Microphone();
    /// Takes the next frame of recorded sound, if a whole one is there.
    bool Read(Pcm& pcm);

private:
    explicit Microphone(SDL_AudioStream* stream) : stream{stream} {}
    SDL_AudioStream* stream;
};

/// One other player's voice on the speakers.
class Speaker {
public:
    static std::unique_ptr<Speaker> Open();
    ~Speaker();
    /// Adds a frame. Waits for a few frames after a pause to even out the network.
    void Play(const Pcm& pcm, float volume);

private:
    explicit Speaker(SDL_AudioStream* stream) : stream{stream} {}
    SDL_AudioStream* stream;
};

} // namespace Libraries::Voice
