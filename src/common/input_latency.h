// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"

// Input latency probe (CrossCrease).
//
// Follows every pad press through the runtime and logs how long each stage took:
//
//   pad    the pad change reached the runtime (SDL event or pad pipe)
//   read   the game read a pad state that contains it (scePadRead/scePadReadState)
//   frame  the game handed over its next frame after that read (sceVideoOutSubmit[Eop]Flip)
//   ready  the GPU thread reached that frame's flip (EOP) and prepared it for presentation
//   shown  the present thread presented it (vkQueuePresentKHR)
//   screen the image was on the screen (vkWaitForPresentKHR, when the driver supports it)
//
// read->frame is the game's own work; every other stage is the runtime's. Turned on with the
// environment variable SHADPS4_LOG_INPUT_LATENCY=1; costs nothing otherwise.
namespace Common::InputLatency {

bool Enabled();

/// A pad change arrived. Returns its sequence number (0 when the probe is off).
/// `event_delay_ns` is how long the change waited in the SDL event queue, when known.
u32 OnInput(const char* what, u64 event_delay_ns = 0);

/// A pad state was queued for the game (`replaced`: it replaced the newest queued state).
void OnStateQueued(bool replaced);

/// The game read pad states; `newest_seq` is the newest input sequence among them.
/// `newest_age_us` is how old the newest returned state was (its change to this read).
void OnPadRead(u32 newest_seq, int requested, int returned, int left_in_queue, u64 newest_age_us);

/// The game submitted a frame for display (CPU side). Call in submission order.
void OnGuestFlip();

/// The GPU thread reached a submitted flip and queued it for the present thread, in the same
/// order as OnGuestFlip. Returns the frame's serial for OnPresented.
u64 OnFlipQueued(size_t queue_depth);

/// The present thread presented the frame with `serial`. `present_id` is the swapchain present
/// id (0 when present wait is unavailable: the probe then ends at this stage).
void OnPresented(u64 serial, u64 present_id);

/// The swapchain reported `present_id` (and all before it) as on screen.
void OnDisplayed(u64 present_id);

} // namespace Common::InputLatency
