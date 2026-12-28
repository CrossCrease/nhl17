// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include "common/types.h"
#include "core/libraries/np/np_handler/np_handler.h"
#include "imgui/imgui_layer.h"
#include "imgui/invitation_prompt_layer.h"
#include "imgui/renderer/imgui_core.h"
#include "imgui/shadnet_notifications_layer.h"

namespace ImGui::InvitationPrompt {

namespace {

enum class State {
    Waiting,  // shown, awaiting user choice
    InFlight, // Accept/Decline running on a worker thread; buttons disabled
};

struct Prompt {
    s32 user_id;
    std::string invitation_id;
    std::string session_id;
    std::string from_npid;
    bool dressing_room;
    bool otp;
    State state = State::Waiting;
};

constexpr std::size_t kMaxPrompts = 4;    // oldest dropped beyond this
constexpr float kFocusHoldSeconds = 0.6f; // hold Share/Back this long to focus the prompt

std::mutex g_mutex;
std::deque<Prompt> g_prompts;

bool g_focused = false;
bool g_capture_held = false;
float g_back_held_secs = 0.0f;

class InvitationPromptUI final : public ImGui::Layer {
public:
    void Draw() override;
    bool ShouldKeepDrawing() override {
        std::lock_guard lock(g_mutex);
        return !g_prompts.empty() || g_capture_held;
    }
};

InvitationPromptUI g_layer;

void SetState(const std::string& invitation_id, State state) {
    std::lock_guard lock(g_mutex);
    for (auto& p : g_prompts) {
        if (p.invitation_id == invitation_id) {
            p.state = state;
        }
    }
}

void Remove(const std::string& invitation_id) {
    std::lock_guard lock(g_mutex);
    g_prompts.erase(
        std::remove_if(g_prompts.begin(), g_prompts.end(),
                       [&](const Prompt& p) { return p.invitation_id == invitation_id; }),
        g_prompts.end());
}

// Accept/Decline hit the shadNet server (blocking HTTP inside NpHandler), so they run on a
// detached worker thread rather than the render thread. The prompt is marked InFlight until the
// worker finishes, then removed,the outcome is surfaced as a shadNet toast.
void RunAccept(Prompt prompt) {
    SetState(prompt.invitation_id, State::InFlight);
    std::thread([prompt = std::move(prompt)] {
        const bool ok = Libraries::Np::NpHandler::GetInstance().AcceptSessionInvitation(
            prompt.user_id, prompt.invitation_id);
        Remove(prompt.invitation_id);
        if (ok) {
            ImGui::ShadNetNotify::Push(ImGui::ShadNetNotify::Kind::Info,
                                       "Accepted " + prompt.from_npid +
                                           "'s invitation, joining session");
        } else {
            const std::string message =
                prompt.dressing_room ? "Session unavailable. Ask for a new invite."
                                     : "Could not accept " + prompt.from_npid +
                                           "'s invitation (expired or already used)";
            ImGui::ShadNetNotify::Push(ImGui::ShadNetNotify::Kind::Info, message);
        }
    }).detach();
}

void RunDecline(Prompt prompt) {
    SetState(prompt.invitation_id, State::InFlight);
    std::thread([prompt = std::move(prompt)] {
        Libraries::Np::NpHandler::GetInstance().DeclineSessionInvitation(prompt.user_id,
                                                                         prompt.invitation_id);
        Remove(prompt.invitation_id);
    }).detach();
}

void SetFocused(bool focused) {
    if (g_focused == focused) {
        return;
    }
    g_focused = focused;
    if (focused && !g_capture_held) {
        ImGui::Core::AcquireGamepadInputCapture();
        g_capture_held = true;
    }
}

bool AnyButtonDown() {
    for (int key = ImGuiKey_GamepadStart; key <= ImGuiKey_GamepadR3; ++key) {
        if (ImGui::IsKeyDown(static_cast<ImGuiKey>(key))) {
            return true;
        }
    }
    return ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter) ||
           ImGui::IsKeyDown(ImGuiKey_Space) || ImGui::IsKeyDown(ImGuiKey_Escape);
}

// The press that answers or leaves the prompt is still down when the prompt loses focus. Handing
// the controller back at that moment gives the game the same press: accepting an invitation inside
// Hockey Ultimate Team also opened the tile under the cursor, and the join never started. So the
// game gets the controller back only once every button is up.
void ReleaseCaptureWhenIdle() {
    if (!g_focused && g_capture_held && !AnyButtonDown()) {
        ImGui::Core::ReleaseGamepadInputCapture();
        g_capture_held = false;
    }
}

} // namespace

void Push(s32 user_id, std::string invitation_id, std::string session_id, std::string from_npid,
          bool dressing_room, bool otp) {
    std::lock_guard lock(g_mutex);
    // A re-sent invite replaces the older prompt rather than stacking a duplicate.
    g_prompts.erase(
        std::remove_if(g_prompts.begin(), g_prompts.end(),
                       [&](const Prompt& p) {
                           return p.invitation_id == invitation_id ||
                                  (dressing_room && p.user_id == user_id && p.session_id == session_id);
                       }),
        g_prompts.end());
    g_prompts.push_back(
        {user_id, std::move(invitation_id), std::move(session_id), std::move(from_npid), dressing_room, otp});
    while (g_prompts.size() > kMaxPrompts) {
        g_prompts.pop_front();
    }
}

void Dismiss(const std::string& invitation_id) {
    Remove(invitation_id);
}

void Register() {
    ImGui::Layer::AddLayer(&g_layer);
}

void Unregister() {
    SetFocused(false);
    if (g_capture_held) {
        ImGui::Core::ReleaseGamepadInputCapture();
        g_capture_held = false;
    }
    ImGui::Layer::RemoveLayer(&g_layer);
}

void InvitationPromptUI::Draw() {
    ReleaseCaptureWhenIdle();

    std::vector<Prompt> snapshot;
    {
        std::lock_guard lock(g_mutex);
        snapshot.assign(g_prompts.begin(), g_prompts.end());
    }

    if (snapshot.empty()) {
        SetFocused(false);
        return;
    }

    if (!g_focused) {
        if (ImGui::IsKeyDown(ImGuiKey_GamepadBack)) {
            g_back_held_secs += ImGui::GetIO().DeltaTime;
            if (g_back_held_secs >= kFocusHoldSeconds) {
                g_back_held_secs = 0.0f;
                SetFocused(true);
            }
        } else {
            g_back_held_secs = 0.0f;
        }
    } else {
        // Stage 2 -> 1: Circle (nav cancel) or Escape returns control to the game.
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            SetFocused(false);
        }
    }

    auto& io = ImGui::GetIO();
    const float scale = io.DisplaySize.x / 1920.0f;
    const float width = std::min(io.DisplaySize.x, std::max(460.0f, 520.0f * scale));
    const float margin = static_cast<float>(static_cast<int>(20.0f * scale));

    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x / 2.0f, margin), ImGuiCond_Always,
                            ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(g_focused ? 0.97f : 0.85f);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize;
    if (g_focused) {
        ImGui::SetNextWindowFocus();
    } else {
        flags |= ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;
    }

    if (ImGui::Begin("##invitation_prompts", nullptr, flags)) {
        bool first = true;
        for (const auto& p : snapshot) {
            if (!first) {
                ImGui::Separator();
            }
            first = false;

            ImGui::TextColored(ImVec4(0.45f, 0.70f, 1.00f, 1.0f), "%s",
                               p.dressing_room ? "CrossCreaseNet" : "[Invitation]");
            ImGui::SameLine();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::Text("%s invited you to %s", p.from_npid.c_str(),
                        p.otp ? "Online Team Play (unranked)"
                              : (p.dressing_room ? "an EASHL Drop-In dressing room" : "a session"));
            ImGui::PopTextWrapPos();

            const bool busy = p.state == State::InFlight;
            ImGui::BeginDisabled(busy);
            ImGui::PushID(p.invitation_id.c_str());
            if (ImGui::Button(busy ? "Joining..." : "Accept", ImVec2(120.0f * scale, 0.0f))) {
                RunAccept(p);
            }
            if (g_focused && &p == snapshot.data()) {
                ImGui::SetItemDefaultFocus(); // nav lands on Accept of the newest-focused prompt
            }
            ImGui::SameLine();
            if (ImGui::Button("Decline", ImVec2(120.0f * scale, 0.0f))) {
                RunDecline(p);
            }
            ImGui::PopID();
            ImGui::EndDisabled();
        }

        ImGui::Spacing();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled(g_focused ? "D-Pad: select   Cross: confirm   Circle/Esc: back to game"
                                      : "Hold Share/Back to respond, or click");
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

} // namespace ImGui::InvitationPrompt
