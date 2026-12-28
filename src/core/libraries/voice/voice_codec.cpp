// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <opus.h>

#include "core/libraries/voice/voice_codec.h"

namespace Libraries::Voice {

u32 FrameBytes(u32 bitrate) {
    // The marker is part of the size. NHL 17 takes frames of 1 to 127 bytes only.
    return std::clamp(bitrate / (8 * 50), 24u, 100u);
}

FrameEncoder::FrameEncoder() : encoder(nullptr, opus_encoder_destroy) {
    int error = OPUS_OK;
    encoder.reset(opus_encoder_create(VOICE_RATE, 1, OPUS_APPLICATION_VOIP, &error));
    if (error != OPUS_OK) {
        encoder.reset();
        return;
    }
    // Constant bit rate: all frames have the same size.
    opus_encoder_ctl(encoder.get(), OPUS_SET_VBR(0));
    opus_encoder_ctl(encoder.get(), OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    opus_encoder_ctl(encoder.get(), OPUS_SET_COMPLEXITY(5));
}

std::vector<u8> FrameEncoder::Encode(const Pcm& pcm, u32 bitrate) {
    if (!encoder) {
        return {};
    }
    std::vector<u8> frame(FrameBytes(bitrate));
    frame[0] = FRAME_MARKER;
    const s32 room = static_cast<s32>(frame.size()) - 1;
    opus_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(room * 8 * 50));
    const s32 written = opus_encode(encoder.get(), pcm.data(), static_cast<s32>(pcm.size()),
                                    frame.data() + 1, room);
    if (written <= 0) {
        return {};
    }
    if (written < room && opus_packet_pad(frame.data() + 1, written, room) != OPUS_OK) {
        return {};
    }
    return frame;
}

FrameDecoder::FrameDecoder() : decoder(nullptr, opus_decoder_destroy) {
    int error = OPUS_OK;
    decoder.reset(opus_decoder_create(VOICE_RATE, 1, &error));
    if (error != OPUS_OK) {
        decoder.reset();
    }
}

bool FrameDecoder::Decode(std::span<const u8> frame, Pcm& pcm) {
    if (!decoder || frame.size() < 2 || frame[0] != FRAME_MARKER) {
        return false;
    }
    const s32 samples =
        opus_decode(decoder.get(), frame.data() + 1, static_cast<s32>(frame.size()) - 1, pcm.data(),
                    static_cast<s32>(pcm.size()), 0);
    return samples == static_cast<s32>(pcm.size());
}

s32 Level(const Pcm& pcm) {
    s64 sum = 0;
    for (const s16 sample : pcm) {
        sum += static_cast<s64>(sample) * sample;
    }
    return static_cast<s32>(std::sqrt(static_cast<double>(sum) / static_cast<double>(pcm.size())));
}

std::vector<Pcm> SpeechGate::Push(const Pcm& pcm) {
    std::vector<Pcm> send;
    if (Level(pcm) >= OPEN_LEVEL) {
        if (hold == 0) {
            send.push_back(previous);
        }
        hold = HOLD_FRAMES;
        send.push_back(pcm);
    } else if (hold > 0) {
        --hold;
        send.push_back(pcm);
    }
    previous = pcm;
    return send;
}

} // namespace Libraries::Voice
