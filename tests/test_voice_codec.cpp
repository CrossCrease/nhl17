// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cmath>
#include <numbers>
#include <gtest/gtest.h>

#include "core/libraries/voice/voice_codec.h"

using namespace Libraries::Voice;

namespace {

Pcm Tone(double hertz, double height, size_t frame) {
    Pcm pcm;
    for (size_t i = 0; i < pcm.size(); ++i) {
        const double time = static_cast<double>(frame * pcm.size() + i) / VOICE_RATE;
        pcm[i] = static_cast<s16>(height * std::sin(2 * std::numbers::pi * hertz * time));
    }
    return pcm;
}

} // namespace

TEST(VoiceCodec, FramesHaveOneSizeThatNhl17Accepts) {
    FrameEncoder encoder;
    for (const u32 bitrate : {3850u, 4650u, 5700u, 7300u, 14400u, 16000u, 22533u}) {
        const u32 size = FrameBytes(bitrate);
        EXPECT_GE(size, 1u);
        EXPECT_LE(size, 127u);
        for (size_t i = 0; i < 20; ++i) {
            // Silence would be shorter without a constant bit rate.
            EXPECT_EQ(encoder.Encode(Tone(300, i % 2 ? 8000 : 0, i), bitrate).size(), size);
        }
    }
}

TEST(VoiceCodec, SoundSurvives) {
    FrameEncoder encoder;
    FrameDecoder decoder;
    Pcm heard{};
    for (size_t i = 0; i < 50; ++i) {
        ASSERT_TRUE(decoder.Decode(encoder.Encode(Tone(300, 8000, i), 16000), heard));
    }
    // A sine of height 8000 has a level of 5657.
    EXPECT_NEAR(Level(heard), 5657, 1000);
}

TEST(VoiceCodec, OtherCodecsAreRefused) {
    FrameDecoder decoder;
    Pcm heard{};
    EXPECT_FALSE(decoder.Decode({}, heard));
    EXPECT_FALSE(decoder.Decode(std::array<u8, 40>{0x12, 0x34}, heard));
    EXPECT_FALSE(decoder.Decode(std::array<u8, 1>{FRAME_MARKER}, heard));
}

TEST(VoiceCodec, GateSendsSpeechOnly) {
    SpeechGate gate;
    for (size_t i = 0; i < 10; ++i) {
        EXPECT_TRUE(gate.Push(Tone(300, 50, i)).empty());
    }
    EXPECT_EQ(gate.Push(Tone(300, 8000, 10)).size(), 2u); // With the frame before.
    size_t tail = 0;
    for (size_t i = 0; i < 100; ++i) {
        tail += gate.Push(Pcm{}).size();
    }
    EXPECT_EQ(tail, 20u);
}
