// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "input/pad_pipe.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <thread>
#include <utility>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include "common/logging/log.h"
#include "common/thread.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/videoout/driver.h"
#include "core/user_settings.h"
#include "input/controller.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <filesystem>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace Input {

using Libraries::Pad::OrbisPadButtonDataOffset;

namespace {

constexpr std::array<std::pair<std::string_view, OrbisPadButtonDataOffset>, 16> PadButtons{{
    {"cross", OrbisPadButtonDataOffset::Cross},
    {"circle", OrbisPadButtonDataOffset::Circle},
    {"square", OrbisPadButtonDataOffset::Square},
    {"triangle", OrbisPadButtonDataOffset::Triangle},
    {"up", OrbisPadButtonDataOffset::Up},
    {"down", OrbisPadButtonDataOffset::Down},
    {"left", OrbisPadButtonDataOffset::Left},
    {"right", OrbisPadButtonDataOffset::Right},
    {"l1", OrbisPadButtonDataOffset::L1},
    {"r1", OrbisPadButtonDataOffset::R1},
    {"l2", OrbisPadButtonDataOffset::L2},
    {"r2", OrbisPadButtonDataOffset::R2},
    {"l3", OrbisPadButtonDataOffset::L3},
    {"r3", OrbisPadButtonDataOffset::R3},
    {"options", OrbisPadButtonDataOffset::Options},
    {"touchpad", OrbisPadButtonDataOffset::TouchPad},
}};

constexpr std::array<std::pair<std::string_view, SDL_GamepadButton>, 4> SdlButtons{{
    {"cross", SDL_GAMEPAD_BUTTON_SOUTH},
    {"circle", SDL_GAMEPAD_BUTTON_EAST},
    {"square", SDL_GAMEPAD_BUTTON_WEST},
    {"triangle", SDL_GAMEPAD_BUTTON_NORTH},
}};

constexpr std::array<std::pair<std::string_view, SDL_GamepadAxis>, 4> SdlAxes{{
    {"leftx", SDL_GAMEPAD_AXIS_LEFTX},
    {"lefty", SDL_GAMEPAD_AXIS_LEFTY},
    {"rightx", SDL_GAMEPAD_AXIS_RIGHTX},
    {"righty", SDL_GAMEPAD_AXIS_RIGHTY},
}};

// Gamepad events as a real pad's would arrive from SDL, for latency tests of the SDL path:
// "sdlbutton cross 1", and "sdlstick leftx 30000 400 250": the stick held at 30000 for 400 ms,
// sending, like a moving stick, a change of that axis and of the other axis of the stick on
// every report at 250 Hz (swinging through an arc, as when steering), then centred. An arc of 0
// ("sdlstick rightx 30000 300 250 0") is a straight flick, as in a deke.
std::string PushGamepadEvent(GameController* controller, std::istringstream& stream,
                             const std::string& kind) {
    if (!controller->m_sdl_gamepad) {
        return "ERR no SDL gamepad on this controller";
    }
    const SDL_JoystickID id = SDL_GetGamepadID(controller->m_sdl_gamepad);
    std::string target;
    stream >> target;
    if (kind == "sdlbutton") {
        int down = -1;
        stream >> down;
        const auto button = std::ranges::find(SdlButtons, target, &decltype(SdlButtons)::value_type::first);
        if (button == SdlButtons.end() || (down != 0 && down != 1)) {
            return "ERR expected sdlbutton <cross|circle|square|triangle> <0|1>";
        }
        SDL_Event event{};
        event.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
        event.gbutton.timestamp = SDL_GetTicksNS();
        event.gbutton.which = id;
        event.gbutton.button = static_cast<Uint8>(button->second);
        event.gbutton.down = down == 1;
        return SDL_PushEvent(&event) ? "OK" : "ERR event queue";
    }
    int value = 0, duration_ms = 0, rate_hz = 250;
    double arc = 0.5;
    stream >> value >> duration_ms >> rate_hz >> arc;
    const auto axis = std::ranges::find(SdlAxes, target, &decltype(SdlAxes)::value_type::first);
    if (axis == SdlAxes.end() || value < -32768 || value > 32767 || duration_ms <= 0 ||
        rate_hz <= 0 || rate_hz > 2000) {
        return "ERR expected sdlstick <leftx|lefty|rightx|righty> <value> <ms> [hz] [arc rad]";
    }
    const SDL_GamepadAxis main_axis = axis->second;
    const SDL_GamepadAxis other_axis = static_cast<SDL_GamepadAxis>(
        (main_axis == SDL_GAMEPAD_AXIS_LEFTX || main_axis == SDL_GAMEPAD_AXIS_RIGHTX)
            ? main_axis + 1
            : main_axis - 1);
    std::thread([id, main_axis, other_axis, value, duration_ms, rate_hz, arc] {
        const auto push = [id](SDL_GamepadAxis a, int v) {
            SDL_Event event{};
            event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
            event.gaxis.timestamp = SDL_GetTicksNS();
            event.gaxis.which = id;
            event.gaxis.axis = static_cast<Uint8>(a);
            event.gaxis.value = static_cast<Sint16>(std::clamp(v, -32768, 32767));
            SDL_PushEvent(&event);
        };
        const auto period = std::chrono::nanoseconds(1'000'000'000 / rate_hz);
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(duration_ms);
        auto next = std::chrono::steady_clock::now();
        const auto start = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() < end) {
            // Steering: the stick swings through an arc of +-0.5 rad twice a second, so both
            // of its axes change on every report, as when a player turns a skater.
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            const double angle = arc * std::sin(2.0 * 3.14159265358979 * 2.0 * t);
            push(main_axis, static_cast<int>(value * std::cos(angle)));
            push(other_axis, static_cast<int>(value * std::sin(angle)));
            next += period;
            Common::AccurateSleep(next - std::chrono::steady_clock::now(), nullptr, false);
        }
        push(main_axis, 0);
        push(other_axis, 0);
    }).detach();
    return "OK";
}

} // namespace

void PadPipe::Start(GameControllers* controllers) {
#if defined(_WIN32) || defined(__linux__)
    const char* enabled = std::getenv("SHADPS4_PAD_PIPE");
    if (!enabled || std::strcmp(enabled, "true") != 0) {
        return;
    }
    m_controllers = controllers;
    m_thread = std::jthread([this] {
        Common::SetCurrentThreadName("Pad pipe");
        ServeLoop();
    });
#endif
}

// Keyboard and mouse events for overlays (the CrossCrease friends panel), queued like real ones
// so they also work while the window is in the background: "key F3 1", "mouse 640 360 1 1"
// (window coordinates; button 0 = move only, 1 left, 3 right; 1 down, 0 up), "text abc".
std::string PushHostEvent(std::istringstream& stream, const std::string& kind) {
    SDL_Window** windows = SDL_GetWindows(nullptr);
    const SDL_WindowID window = windows && windows[0] ? SDL_GetWindowID(windows[0]) : 0;
    SDL_free(windows);
    SDL_Event event{};
    if (kind == "text") {
        // The event keeps a pointer to its text until it is handled: keep the last texts alive.
        static std::array<std::string, 64> texts;
        static std::size_t next = 0;
        std::string& text = texts[next++ % texts.size()];
        // The rest of the line after one separating space, so "text  " types a space.
        std::getline(stream, text);
        if (!text.empty() && text.front() == ' ') {
            text.erase(0, 1);
        }
        if (text.empty()) {
            return "ERR expected text <characters>";
        }
        event.type = SDL_EVENT_TEXT_INPUT;
        event.text.windowID = window;
        event.text.text = text.c_str();
        return SDL_PushEvent(&event) ? "OK" : "ERR event queue";
    }
    if (kind == "key") {
        std::string key_name;
        int down = -1;
        stream >> key_name >> down;
        const SDL_Keycode key = SDL_GetKeyFromName(key_name.c_str());
        if (key == SDLK_UNKNOWN || (down != 0 && down != 1)) {
            return "ERR expected key <name> <0|1>";
        }
        event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        event.key.windowID = window;
        event.key.key = key;
        event.key.scancode = SDL_GetScancodeFromKey(key, nullptr);
        event.key.down = down == 1;
        return SDL_PushEvent(&event) ? "OK" : "ERR event queue";
    }
    float x = -1, y = -1;
    int button = -1, down = 0;
    stream >> x >> y >> button >> down;
    if (x < 0 || y < 0 || button < 0 || button > 3) {
        return "ERR expected mouse <x> <y> <0-3> <0|1>";
    }
    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.windowID = window;
    event.motion.x = x;
    event.motion.y = y;
    SDL_PushEvent(&event);
    if (button == 0) {
        return "OK";
    }
    event = {};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.windowID = window;
    event.button.button = static_cast<Uint8>(button);
    event.button.down = down == 1;
    event.button.clicks = 1;
    event.button.x = x;
    event.button.y = y;
    return SDL_PushEvent(&event) ? "OK" : "ERR event queue";
}

std::string PadPipe::HandleCommand(const std::string& line) {
    std::istringstream stream(line);
    std::string name;
    stream >> name;
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return std::tolower(c); });
    if (name == "key" || name == "mouse" || name == "text") {
        return PushHostEvent(stream, name);
    }
    if (name == "padqueue") {
        std::string mode;
        stream >> mode;
        if (mode != "flood" && mode != "coalesce") {
            return "ERR expected padqueue <flood|coalesce>";
        }
        SetPadQueueMode(mode == "flood" ? PadQueueMode::Flood : PadQueueMode::Coalesce);
        return "OK";
    }
    // "pad2 <command>" sends the command to player 2's controller (pads 1-4); "pad2 connect"
    // plugs that controller in without a real pad, for local multiplayer tests.
    int pad_index = 0;
    if (name.size() == 4 && name.starts_with("pad") && name[3] >= '1' && name[3] <= '4') {
        pad_index = name[3] - '1';
        stream >> name;
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return std::tolower(c); });
    }
    auto* target = (*m_controllers)[pad_index];
    if (name == "connect") {
        if (target->user_id != Libraries::UserService::ORBIS_USER_SERVICE_USER_ID_INVALID &&
            target->user_id != -1) {
            return "OK already connected";
        }
        auto* user = UserManagement.GetUserByPlayerIndex(pad_index + 1);
        if (!user) {
            return "ERR no user for that player in users.json";
        }
        target->user_id = user->user_id;
        UserManagement.LoginUser(user, pad_index + 1);
        target->ConnectController(nullptr);
        LOG_INFO(Input, "Pad pipe connected player {} ({})", pad_index + 1, user->user_name);
        return "OK";
    }
    if (name == "sdlbutton" || name == "sdlstick") {
        return PushGamepadEvent(target, stream, name);
    }
    if (name == "present") {
        std::string timing_name;
        stream >> timing_name;
        Libraries::VideoOut::PresentTiming timing;
        if (!Libraries::VideoOut::ParsePresentTiming(timing_name, timing)) {
            return "ERR expected present <vblank|ready|paced>";
        }
        Libraries::VideoOut::SetPresentTiming(timing);
        return "OK";
    }
    int pressed = -1;
    stream >> pressed;
    if (name == "l2axis" || name == "r2axis") {
        if (pressed < 0 || pressed > 255) {
            return "ERR expected <l2axis|r2axis> <0-255>";
        }
        target->Axis(name == "l2axis" ? Axis::TriggerLeft : Axis::TriggerRight,
                                  pressed, false);
        return "OK";
    }
    if ((name == "l2button" || name == "r2button") && (pressed == 0 || pressed == 1)) {
        target->Button(name == "l2button" ? OrbisPadButtonDataOffset::L2
                                                       : OrbisPadButtonDataOffset::R2,
                                    pressed == 1);
        return "OK";
    }
    if (pressed != 0 && pressed != 1) {
        return "ERR expected <button> <0|1>";
    }
    u32 mask = ShareButton;
    if (name != "share") {
        const auto button =
            std::ranges::find(PadButtons, name, &decltype(PadButtons)::value_type::first);
        if (button == PadButtons.end()) {
            return "ERR expected <button> <0|1>";
        }
        auto* controller = target;
        if (button->second == OrbisPadButtonDataOffset::L2) {
            controller->Axis(Axis::TriggerLeft, pressed ? 255 : 0, false);
        } else if (button->second == OrbisPadButtonDataOffset::R2) {
            controller->Axis(Axis::TriggerRight, pressed ? 255 : 0, false);
        }
        controller->Button(button->second, pressed == 1);
        mask = static_cast<u32>(button->second);
    }
    if (pad_index != 0) {
        return "OK";
    }
    if (pressed == 1) {
        m_buttons.fetch_or(mask, std::memory_order_relaxed);
    } else {
        m_buttons.fetch_and(~mask, std::memory_order_relaxed);
    }
    return "OK";
}

void PadPipe::ServeLoop() {
#ifdef _WIN32
    const auto pipe_name = "\\\\.\\pipe\\shadps4-pad-" + std::to_string(GetCurrentProcessId());
    LOG_INFO(Input, "Pad pipe listening on {}", pipe_name);
    while (true) {
        HANDLE pipe = CreateNamedPipeA(pipe_name.c_str(), PIPE_ACCESS_DUPLEX,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
                                           PIPE_REJECT_REMOTE_CLIENTS,
                                       1, 4096, 4096, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            LOG_ERROR(Input, "Pad pipe could not be created: {}", GetLastError());
            return;
        }
        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            std::string pending;
            std::array<char, 512> buffer;
            DWORD read = 0;
            while (
                ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) &&
                read > 0) {
                pending.append(buffer.data(), read);
                for (auto end = pending.find('\n'); end != std::string::npos;
                     end = pending.find('\n')) {
                    auto line = pending.substr(0, end);
                    pending.erase(0, end + 1);
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    if (line.empty()) {
                        continue;
                    }
                    const auto reply = HandleCommand(line) + "\n";
                    DWORD written = 0;
                    WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), &written,
                              nullptr);
                }
            }
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
#elif defined(__linux__)
    const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
    const std::filesystem::path socket_path =
        std::filesystem::path(runtime_dir && *runtime_dir ? runtime_dir : "/tmp") /
        ("shadps4-pad-" + std::to_string(getpid()) + ".sock");
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (socket_path.native().size() >= sizeof(address.sun_path)) {
        LOG_ERROR(Input, "Pad pipe path is too long: {}", socket_path.string());
        return;
    }
    std::strncpy(address.sun_path, socket_path.c_str(), sizeof(address.sun_path) - 1);
    const int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    unlink(address.sun_path);
    const mode_t previous_mask = umask(0077);
    const bool bound = listener >= 0 &&
                       bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    umask(previous_mask);
    if (!bound || listen(listener, 1) != 0) {
        LOG_ERROR(Input, "Pad pipe could not be created at {}: {}", socket_path.string(), errno);
        if (listener >= 0) {
            close(listener);
        }
        return;
    }
    LOG_INFO(Input, "Pad pipe listening on {}", socket_path.string());
    while (true) {
        const int client = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (client < 0) {
            continue;
        }
        std::string pending;
        std::array<char, 512> buffer;
        ssize_t read_size;
        while ((read_size = read(client, buffer.data(), buffer.size())) > 0) {
            pending.append(buffer.data(), static_cast<size_t>(read_size));
            for (auto end = pending.find('\n'); end != std::string::npos;
                 end = pending.find('\n')) {
                auto line = pending.substr(0, end);
                pending.erase(0, end + 1);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (line.empty()) {
                    continue;
                }
                const auto reply = HandleCommand(line) + "\n";
                if (send(client, reply.data(), reply.size(), MSG_NOSIGNAL) < 0) {
                    break;
                }
            }
        }
        close(client);
    }
#endif
}

} // namespace Input
