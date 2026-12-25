// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <memory>
#include <span>
#include <vector>

#include "common/types.h"

struct OpusDecoder;
struct OpusEncoder;

namespace Libraries::Voice {

/// Voice is 16 kHz mono in frames of 20 ms.
constexpr s32 VOICE_RATE = 16000;
constexpr size_t FRAME_SAMPLES = VOICE_RATE / 50;
/// Every frame starts with this byte. A frame without it comes from another voice codec.
constexpr u8 FRAME_MARKER = 0xCC;

using Pcm = std::array<s16, FRAME_SAMPLES>;

/// The size of every frame at a bit rate. A game asks for the size once and expects it to stay.
u32 FrameBytes(u32 bitrate);

class FrameEncoder {
public:
    FrameEncoder();
    /// Encodes one frame of exactly FrameBytes(bitrate) bytes. Empty when it fails.
    std::vector<u8> Encode(const Pcm& pcm, u32 bitrate);

private:
    std::unique_ptr<OpusEncoder, void (*)(OpusEncoder*)> encoder;
};

class FrameDecoder {
public:
    FrameDecoder();
    /// Decodes one frame. False for damaged data and for frames of another codec.
    bool Decode(std::span<const u8> frame, Pcm& pcm);

private:
    std::unique_ptr<OpusDecoder, void (*)(OpusDecoder*)> decoder;
};

/// Lets speech through and holds back silence, so a quiet microphone sends nothing.
class SpeechGate {
public:
    /// The frames to send now: none while silent, the frame before as well when speech starts.
    std::vector<Pcm> Push(const Pcm& pcm);

private:
    static constexpr s32 OPEN_LEVEL = 330; ///< About -40 dB of full scale.
    static constexpr u32 HOLD_FRAMES = 20; ///< 400 ms, so that word ends are not cut off.
    Pcm previous{};
    u32 hold = 0;
};

/// The average level of a frame (root mean square).
s32 Level(const Pcm& pcm);

} // namespace Libraries::Voice
