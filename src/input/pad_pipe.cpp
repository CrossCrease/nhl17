// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "input/pad_pipe.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <utility>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_video.h>

#include "common/logging/log.h"
#include "common/thread.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/videoout/driver.h"
#include "input/controller.h"

#ifdef _WIN32
#include <windows.h>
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

} // namespace

void PadPipe::Start(GameControllers* controllers) {
#ifdef _WIN32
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
        (*m_controllers)[0]->Axis(name == "l2axis" ? Axis::TriggerLeft : Axis::TriggerRight,
                                  pressed, false);
        return "OK";
    }
    if ((name == "l2button" || name == "r2button") && (pressed == 0 || pressed == 1)) {
        (*m_controllers)[0]->Button(name == "l2button" ? OrbisPadButtonDataOffset::L2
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
        auto* controller = (*m_controllers)[0];
        if (button->second == OrbisPadButtonDataOffset::L2) {
            controller->Axis(Axis::TriggerLeft, pressed ? 255 : 0, false);
        } else if (button->second == OrbisPadButtonDataOffset::R2) {
            controller->Axis(Axis::TriggerRight, pressed ? 255 : 0, false);
        }
        controller->Button(button->second, pressed == 1);
        mask = static_cast<u32>(button->second);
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
#endif
}

} // namespace Input
