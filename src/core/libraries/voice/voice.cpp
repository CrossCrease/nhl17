// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cmath>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include "common/logging/log.h"
#include "core/libraries/audio/audioin.h"
#include "core/libraries/error_codes.h"
#include "core/libraries/libs.h"
#include "core/libraries/net/net_log.h"
#include "core/libraries/voice/voice.h"
#include "core/libraries/voice/voice_codec.h"
#include "core/libraries/voice/voice_device.h"
#include "core/libraries/voice/voice_error.h"

namespace Libraries::Voice {

namespace {

/// Opens a sound device in the background, so that the game never waits for it.
template <typename Device>
class Opening {
public:
    /// The open device, or null while it opens and when there is none.
    Device* Get() {
        if (!started) {
            started = true;
            pending = std::async(std::launch::async, [] { return Device::Open(); });
        }
        if (pending.valid() &&
            pending.wait_for(std::chrono::seconds{0}) == std::future_status::ready) {
            device = pending.get();
        }
        return device.get();
    }

private:
    bool started = false;
    std::future<std::unique_ptr<Device>> pending;
    std::unique_ptr<Device> device;
};

/// Records and encodes for an encoded output port.
struct Talk {
    Opening<Microphone> microphone;
    FrameEncoder encoder;
    SpeechGate gate;
    std::deque<std::vector<u8>> frames;
};

/// Decodes and plays an encoded input port.
struct Hear {
    Opening<Speaker> speaker;
    FrameDecoder decoder;
};

struct Port {
    bool allocated = false;
    s32 type = 0;
    bool muted = false;
    bool paused = false;
    float volume = 1.0f;
    u32 bitrate = VOICE_RATE;
    /// The output ports this input port is connected to.
    std::bitset<ORBIS_VOICE_MAX_PORT> outputs;
    std::unique_ptr<Talk> talk;
    std::unique_ptr<Hear> hear;
};

struct VoiceState {
    std::mutex mutex;
    bool initialized = false;
    std::array<Port, ORBIS_VOICE_MAX_PORT> ports{};
    u64 sent = 0;
    u64 received = 0;
    u64 refused = 0;
    s32 loudest = 0;
    std::chrono::steady_clock::time_point next_report{};
};

VoiceState g_state;

/// The most encoded frames that wait for the game.
constexpr size_t MOST_WAITING = 10;

void Report() {
    const auto now = std::chrono::steady_clock::now();
    if (now < g_state.next_report) {
        return;
    }
    if (g_state.sent + g_state.received + g_state.refused != 0) {
        LOG_INFO(Lib_Voice,
                 "Voice chat: {} frames sent, {} received (loudest {}), {} of another codec",
                 g_state.sent, g_state.received, g_state.loudest, g_state.refused);
        g_state.sent = g_state.received = g_state.refused = 0;
        g_state.loudest = 0;
    }
    g_state.next_report = now + std::chrono::seconds{10};
}

/// The microphone opens only when there is another player to talk to. In a match the game opens the
/// player's headset for output, with one encoded input port, and adds one for each other player.
/// It keeps these ports after the match, so the match link must be alive as well.
bool HasListener() {
    s32 voices = 0;
    s32 headsets = 0;
    for (const Port& port : g_state.ports) {
        if (port.allocated) {
            voices += port.type == ORBIS_VOICE_PORTTYPE_IN_VOICE;
            headsets += port.type == ORBIS_VOICE_PORTTYPE_OUT_DEVICE;
        }
    }
    return headsets > 0 && voices > headsets && Net::HasMatchLink();
}

/// Moves recorded speech to an encoded output port.
void Record(u32 port_id) {
    Port& port = g_state.ports[port_id];
    const bool live = std::ranges::any_of(g_state.ports, [&](const Port& input) {
        return input.allocated && input.type == ORBIS_VOICE_PORTTYPE_IN_DEVICE && !input.muted &&
               !input.paused && input.outputs.test(port_id);
    });
    if (GetChatMode() != ChatMode::On || !live || port.muted || port.paused || !HasListener()) {
        if (port.talk) {
            LOG_INFO(Lib_Voice, "The microphone is closed");
            port.talk.reset();
        }
        return;
    }
    if (!port.talk) {
        LOG_INFO(Lib_Voice, "The microphone opens for voice chat");
        port.talk = std::make_unique<Talk>();
    }
    Talk& talk = *port.talk;
    Microphone* const microphone = talk.microphone.Get();
    Pcm pcm;
    while (microphone && microphone->Read(pcm)) {
        for (const Pcm& speech : talk.gate.Push(pcm)) {
            if (auto frame = talk.encoder.Encode(speech, port.bitrate); !frame.empty()) {
                talk.frames.push_back(std::move(frame));
            }
        }
    }
    while (talk.frames.size() > MOST_WAITING) {
        talk.frames.pop_front();
    }
    Report();
}

/// Plays a frame of another player.
void Play(Port& port, std::span<const u8> frame) {
    const bool heard = std::ranges::any_of(g_state.ports, [&](const Port& output) {
        const auto id = static_cast<size_t>(&output - g_state.ports.data());
        return output.allocated && output.type == ORBIS_VOICE_PORTTYPE_OUT_DEVICE &&
               !output.muted && !output.paused && port.outputs.test(id);
    });
    if (GetChatMode() == ChatMode::Off || !heard || port.muted || port.paused) {
        return;
    }
    if (!port.hear) {
        port.hear = std::make_unique<Hear>();
    }
    Pcm pcm;
    if (port.hear->decoder.Decode(frame, pcm)) {
        ++g_state.received;
        g_state.loudest = std::max(g_state.loudest, Level(pcm));
        if (Speaker* const speaker = port.hear->speaker.Get()) {
            speaker->Play(pcm, port.volume);
        }
    } else {
        ++g_state.refused;
    }
    Report();
}

s32 CheckPort(u32 port_id) {
    if (!g_state.initialized) {
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    if (port_id >= ORBIS_VOICE_MAX_PORT) {
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    return ORBIS_OK;
}

Port* FindPort(u32 port_id) {
    Port& port = g_state.ports[port_id];
    return port.allocated ? &port : nullptr;
}

s32 InitInternal(const OrbisVoiceInitParam* param) {
    std::scoped_lock lock{g_state.mutex};
    if (g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is already initialized");
        return ORBIS_VOICE_ERROR_ALREADY_INIT;
    }
    if (param == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: param is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    g_state.ports = {};
    g_state.initialized = true;
    return ORBIS_OK;
}

} // namespace

s32 PS4_SYSV_ABI sceVoiceConnectIPortToOPort(u32 in_port_id, u32 out_port_id) {
    LOG_INFO(Lib_Voice, "in_port_id = {}, out_port_id = {}", in_port_id, out_port_id);
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    if (in_port_id >= ORBIS_VOICE_MAX_PORT || out_port_id >= ORBIS_VOICE_MAX_PORT) {
        LOG_ERROR(Lib_Voice, "Invalid port: in_port_id = {}, out_port_id = {}", in_port_id,
                  out_port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    if (!FindPort(in_port_id) || !FindPort(out_port_id)) {
        LOG_ERROR(Lib_Voice, "Port not allocated: in_port_id = {}, out_port_id = {}", in_port_id,
                  out_port_id);
        return ORBIS_VOICE_ERROR_TOPOLOGY;
    }
    g_state.ports[in_port_id].outputs.set(out_port_id);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceCreatePort(s32* port_id, const OrbisVoicePortParam* param) {
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    if (port_id == nullptr || param == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: port_id is null or param is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    if (param->type < ORBIS_VOICE_PORTTYPE_IN_DEVICE ||
        param->type > ORBIS_VOICE_PORTTYPE_OUT_DEVICE) {
        LOG_ERROR(Lib_Voice, "Invalid port type: {}", param->type);
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    const auto it = std::ranges::find_if(g_state.ports, [](const Port& p) { return !p.allocated; });
    if (it == g_state.ports.end()) {
        LOG_ERROR(Lib_Voice, "No free port available");
        return ORBIS_VOICE_ERROR_RESOURCE_INSUFFICIENT;
    }
    *it = Port{};
    it->allocated = true;
    it->type = param->type;
    it->muted = param->muted != 0;
    it->volume = std::isfinite(param->volume) ? param->volume : 1.0f;
    if (param->type == ORBIS_VOICE_PORTTYPE_IN_VOICE ||
        param->type == ORBIS_VOICE_PORTTYPE_OUT_VOICE) {
        it->bitrate = param->bitrate_or_user;
    }
    *port_id = static_cast<s32>(std::distance(g_state.ports.begin(), it));
    LOG_INFO(Lib_Voice, "port_id = {}, type = {}, volume = {}, bitrate or user = {}", *port_id,
             param->type, param->volume, param->bitrate_or_user);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceDeletePort(u32 port_id) {
    LOG_INFO(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (!FindPort(port_id)) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    g_state.ports[port_id] = Port{};
    for (Port& port : g_state.ports) {
        port.outputs.reset(port_id);
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceDisconnectIPortFromOPort(u32 in_port_id, u32 out_port_id) {
    LOG_INFO(Lib_Voice, "in_port_id = {}, out_port_id = {}", in_port_id, out_port_id);
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    if (in_port_id >= ORBIS_VOICE_MAX_PORT || out_port_id >= ORBIS_VOICE_MAX_PORT) {
        LOG_ERROR(Lib_Voice, "Invalid port: in_port_id = {}, out_port_id = {}", in_port_id,
                  out_port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    if (!FindPort(in_port_id) || !FindPort(out_port_id)) {
        LOG_ERROR(Lib_Voice, "Port not allocated: in_port_id = {}, out_port_id = {}", in_port_id,
                  out_port_id);
        return ORBIS_VOICE_ERROR_TOPOLOGY;
    }
    g_state.ports[in_port_id].outputs.reset(out_port_id);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceEnd() {
    LOG_INFO(Lib_Voice, "called");
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    g_state.initialized = false;
    g_state.ports = {};
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceGetBitRate(u32 port_id, u32* bitrate) {
    LOG_TRACE(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (bitrate == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: bitrate is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    const Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    *bitrate = port->bitrate;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceGetMuteFlag(u32 port_id, bool* mute) {
    LOG_TRACE(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (mute == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: mute is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    const Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    *mute = port->muted;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceGetPortAttr(u32 port_id, s32 attr_id, void* value, u32 size) {
    LOG_TRACE(Lib_Voice, "port_id = {}, attr_id = {}, size = {}", port_id, attr_id, size);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (value == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: value is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    u32 expected_size;
    s32 required_type;
    switch (attr_id) {
    case ORBIS_VOICE_ATTR_1000:
    case ORBIS_VOICE_ATTR_1001:
    case ORBIS_VOICE_ATTR_2000:
    case ORBIS_VOICE_ATTR_2002:
        expected_size = 1;
        required_type = ORBIS_VOICE_PORTTYPE_IN_DEVICE;
        break;
    case ORBIS_VOICE_ATTR_1002:
    case ORBIS_VOICE_ATTR_2001:
        expected_size = 4;
        required_type = ORBIS_VOICE_PORTTYPE_IN_DEVICE;
        break;
    case ORBIS_VOICE_ATTR_1003:
        expected_size = 2;
        required_type = ORBIS_VOICE_PORTTYPE_OUT_DEVICE;
        break;
    default:
        LOG_ERROR(Lib_Voice, "Invalid attr_id: {}", attr_id);
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    if (size != expected_size) {
        LOG_ERROR(Lib_Voice, "Invalid size {} for attr_id {} (expected {})", size, attr_id,
                  expected_size);
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    const Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    if (port->type != required_type) {
        LOG_ERROR(Lib_Voice, "Port {} has the wrong type for attr_id {}", port_id, attr_id);
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    u32 result = 0;
    if (attr_id == ORBIS_VOICE_ATTR_1001) {
        // Whether a headset is connected. NHL 17 only plays other players' voices with one.
        result = GetChatMode() != ChatMode::Off;
    } else if (attr_id == ORBIS_VOICE_ATTR_1002 && GetChatMode() != ChatMode::On) {
        result = AudioIn::ORBIS_AUDIO_IN_SILENT_STATE_DEVICE_NONE;
    }
    switch (expected_size) {
    case 1:
        *static_cast<u8*>(value) = static_cast<u8>(result);
        break;
    case 2:
        *static_cast<u16*>(value) = static_cast<u16>(result);
        break;
    case 4:
        *static_cast<u32*>(value) = result;
        break;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceGetPortInfo(u32 port_id, OrbisVoicePortInfo* info) {
    LOG_TRACE(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (info == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: info is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    const Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_TOPOLOGY;
    }
    info->port_type = port->type;
    info->state = 0;
    info->byte_count = 0;
    info->frame_size = 1;
    if (port->type == ORBIS_VOICE_PORTTYPE_OUT_VOICE) {
        Record(port_id);
        info->frame_size = FrameBytes(port->bitrate);
        info->byte_count =
            port->talk ? static_cast<u32>(port->talk->frames.size()) * info->frame_size : 0;
    }
    info->edge_count = 0;
    info->reserved = 0;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceGetResourceInfo(OrbisVoiceResourceInfo* info) {
    LOG_INFO(Lib_Voice, "called");
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    if (info == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: info is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    // NHL 17 reads the first value only and creates no more input ports than this.
    *info = {
        .most_in_voice = 32,
        .most_out_voice = 8,
        .most_in_device = 8,
        .most_out_device = 8,
    };
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceGetVolume(u32 port_id, float* volume) {
    LOG_TRACE(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (volume == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: volume is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    const Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    *volume = port->volume;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceInit(const OrbisVoiceInitParam* param, s32 container) {
    LOG_INFO(Lib_Voice, "called, container = {}", container);
    return InitInternal(param);
}

s32 PS4_SYSV_ABI sceVoiceInitHQ(const OrbisVoiceInitParam* param, s32 container) {
    LOG_INFO(Lib_Voice, "called, container = {}", container);
    return InitInternal(param);
}

s32 PS4_SYSV_ABI sceVoicePausePort(u32 port_id) {
    LOG_INFO(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (!FindPort(port_id)) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    g_state.ports[port_id].paused = true;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoicePausePortAll() {
    LOG_INFO(Lib_Voice, "called");
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    for (Port& port : g_state.ports) {
        port.paused = true;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceReadFromOPort(u32 port_id, void* data, u32* size) {
    LOG_TRACE(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (data == nullptr || size == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: data is null or size is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    const u32 room = *size;
    *size = 0;
    Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_TOPOLOGY;
    }
    switch (port->type) {
    case ORBIS_VOICE_PORTTYPE_OUT_PCMAUDIO:
        return ORBIS_OK;
    case ORBIS_VOICE_PORTTYPE_OUT_VOICE:
        if (port->talk && !port->talk->frames.empty() &&
            port->talk->frames.front().size() <= room) {
            const auto& frame = port->talk->frames.front();
            std::ranges::copy(frame, static_cast<u8*>(data));
            *size = static_cast<u32>(frame.size());
            port->talk->frames.pop_front();
            ++g_state.sent;
        }
        return ORBIS_OK;
    case ORBIS_VOICE_PORTTYPE_OUT_DEVICE:
        LOG_ERROR(Lib_Voice, "Cannot read from a device output port: port_id = {}", port_id);
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    default:
        LOG_ERROR(Lib_Voice, "Port {} is not an output port (type = {})", port_id, port->type);
        return ORBIS_VOICE_ERROR_TOPOLOGY;
    }
}

s32 PS4_SYSV_ABI sceVoiceResetPort(u32 port_id) {
    LOG_INFO(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    // The settings and connections of the port stay, only its sound is dropped.
    port->talk.reset();
    port->hear.reset();
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceResumePort(u32 port_id) {
    LOG_INFO(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (!FindPort(port_id)) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    g_state.ports[port_id].paused = false;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceResumePortAll() {
    LOG_INFO(Lib_Voice, "called");
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    for (Port& port : g_state.ports) {
        port.paused = false;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceSetBitRate(u32 port_id, u32 bitrate) {
    LOG_INFO(Lib_Voice, "port_id = {}, bitrate = {}", port_id, bitrate);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    port->bitrate = bitrate;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceSetMuteFlag(u32 port_id, bool mute) {
    LOG_INFO(Lib_Voice, "port_id = {}, mute = {}", port_id, mute);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    port->muted = mute;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceSetMuteFlagAll(bool mute) {
    LOG_INFO(Lib_Voice, "mute = {}", mute);
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    for (Port& port : g_state.ports) {
        port.muted = mute;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceSetThreadsParams() {
    LOG_ERROR(Lib_Voice, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceSetVolume(u32 port_id, float volume) {
    LOG_INFO(Lib_Voice, "port_id = {}, volume = {}", port_id, volume);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    port->volume = std::isfinite(volume) ? volume : 0.0f;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceStart(const OrbisVoiceStartParam* param) {
    LOG_INFO(Lib_Voice, "called");
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    if (param == nullptr || param->memory == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: param is null or param->memory is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceStop() {
    LOG_INFO(Lib_Voice, "called");
    std::scoped_lock lock{g_state.mutex};
    if (!g_state.initialized) {
        LOG_ERROR(Lib_Voice, "Voice is not initialized");
        return ORBIS_VOICE_ERROR_NOT_INIT;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceUpdatePort(u32 port_id, const OrbisVoicePortParam* param) {
    LOG_INFO(Lib_Voice, "port_id = {}", port_id);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (param == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: param is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    if (!FindPort(port_id)) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        return ORBIS_VOICE_ERROR_PORT_INVALID;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceVADAdjustment(float param1, float param2) {
    LOG_INFO(Lib_Voice, "param1 = {}, param2 = {}", param1, param2);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceVADSetVersion(s32 version) {
    LOG_INFO(Lib_Voice, "version = {}", version);
    if (version != 0 && version != 1) {
        LOG_ERROR(Lib_Voice, "Invalid version: {}", version);
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceVoiceWriteToIPort(u32 port_id, const void* data, u32* size, s16 unk) {
    LOG_TRACE(Lib_Voice, "port_id = {}, unk = {}", port_id, unk);
    std::scoped_lock lock{g_state.mutex};
    if (const s32 ret = CheckPort(port_id); ret != ORBIS_OK) {
        LOG_ERROR(Lib_Voice, "Port check failed: port_id = {}, error = {:#x}", port_id,
                  static_cast<u32>(ret));
        return ret;
    }
    if (data == nullptr || size == nullptr) {
        LOG_ERROR(Lib_Voice, "Invalid argument: data is null or size is null");
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    Port* port = FindPort(port_id);
    if (!port) {
        LOG_ERROR(Lib_Voice, "Port {} is not allocated", port_id);
        *size = 0;
        return ORBIS_VOICE_ERROR_TOPOLOGY;
    }
    if (port->type != ORBIS_VOICE_PORTTYPE_IN_PCMAUDIO &&
        port->type != ORBIS_VOICE_PORTTYPE_IN_VOICE) {
        LOG_ERROR(Lib_Voice, "Port {} is not an input port (type = {})", port_id, port->type);
        *size = 0;
        return ORBIS_VOICE_ERROR_ARGUMENT_INVALID;
    }
    if (port->type == ORBIS_VOICE_PORTTYPE_IN_VOICE) {
        Play(*port, {static_cast<const u8*>(data), *size});
    }
    return ORBIS_OK;
}

void RegisterLib(Core::Loader::SymbolsResolver* sym) {
    LIB_FUNCTION("oV9GAdJ23Gw", "libSceVoice", 1, "libSceVoice", sceVoiceConnectIPortToOPort);
    LIB_FUNCTION("nXpje5yNpaE", "libSceVoice", 1, "libSceVoice", sceVoiceCreatePort);
    LIB_FUNCTION("b7kJI+nx2hg", "libSceVoice", 1, "libSceVoice", sceVoiceDeletePort);
    LIB_FUNCTION("ajVj3QG2um4", "libSceVoice", 1, "libSceVoice", sceVoiceDisconnectIPortFromOPort);
    LIB_FUNCTION("Oo0S5PH7FIQ", "libSceVoice", 1, "libSceVoice", sceVoiceEnd);
    LIB_FUNCTION("cJLufzou6bc", "libSceVoice", 1, "libSceVoice", sceVoiceGetBitRate);
    LIB_FUNCTION("Pc4z1QjForU", "libSceVoice", 1, "libSceVoice", sceVoiceGetMuteFlag);
    LIB_FUNCTION("elcxZTEfHZM", "libSceVoice", 1, "libSceVoice", sceVoiceGetPortAttr);
    LIB_FUNCTION("CrLqDwWLoXM", "libSceVoice", 1, "libSceVoice", sceVoiceGetPortInfo);
    LIB_FUNCTION("Z6QV6j7igvE", "libSceVoice", 1, "libSceVoice", sceVoiceGetResourceInfo);
    LIB_FUNCTION("jjkCjneOYSs", "libSceVoice", 1, "libSceVoice", sceVoiceGetVolume);
    LIB_FUNCTION("9TrhuGzberQ", "libSceVoice", 1, "libSceVoice", sceVoiceInit);
    LIB_FUNCTION("IPHvnM5+g04", "libSceVoice", 1, "libSceVoice", sceVoiceInitHQ);
    LIB_FUNCTION("x0slGBQW+wY", "libSceVoice", 1, "libSceVoice", sceVoicePausePort);
    LIB_FUNCTION("Dinob0yMRl8", "libSceVoice", 1, "libSceVoice", sceVoicePausePortAll);
    LIB_FUNCTION("cQ6DGsQEjV4", "libSceVoice", 1, "libSceVoice", sceVoiceReadFromOPort);
    LIB_FUNCTION("udAxvCePkUs", "libSceVoice", 1, "libSceVoice", sceVoiceResetPort);
    LIB_FUNCTION("gAgN+HkiEzY", "libSceVoice", 1, "libSceVoice", sceVoiceResumePort);
    LIB_FUNCTION("jbkJFmOZ9U0", "libSceVoice", 1, "libSceVoice", sceVoiceResumePortAll);
    LIB_FUNCTION("TexwmOHQsDg", "libSceVoice", 1, "libSceVoice", sceVoiceSetBitRate);
    LIB_FUNCTION("gwUynkEgNFY", "libSceVoice", 1, "libSceVoice", sceVoiceSetMuteFlag);
    LIB_FUNCTION("oUha0S-Ij9Q", "libSceVoice", 1, "libSceVoice", sceVoiceSetMuteFlagAll);
    LIB_FUNCTION("clyKUyi3RYU", "libSceVoice", 1, "libSceVoice", sceVoiceSetThreadsParams);
    LIB_FUNCTION("QBFoAIjJoXQ", "libSceVoice", 1, "libSceVoice", sceVoiceSetVolume);
    LIB_FUNCTION("54phPH2LZls", "libSceVoice", 1, "libSceVoice", sceVoiceStart);
    LIB_FUNCTION("Ao2YNSA7-Qo", "libSceVoice", 1, "libSceVoice", sceVoiceStop);
    LIB_FUNCTION("jSZNP7xJrcw", "libSceVoice", 1, "libSceVoice", sceVoiceUpdatePort);
    LIB_FUNCTION("hg9T73LlRiU", "libSceVoice", 1, "libSceVoice", sceVoiceVADAdjustment);
    LIB_FUNCTION("wFeAxEeEi-8", "libSceVoice", 1, "libSceVoice", sceVoiceVADSetVersion);
    LIB_FUNCTION("YeJl6yDlhW0", "libSceVoice", 1, "libSceVoice", sceVoiceWriteToIPort);
};

} // namespace Libraries::Voice
