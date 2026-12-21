// app_events.hpp: an event from a front-end application (the sync's "a file is held") to the station's own
// event outputs: --on-event, --mqtt and the station log. signum.cpp sets the hook once those exist; a front end
// calls it from its pump (the audio loop's thread, as the station's own events). Unset: nothing happens.
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Jeff Francis, N0GQ
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace signum {

// event: the --on-event / MQTT event name; args: its arguments; log_json: a station-log line ("" = none)
using AppEventHook = std::function<void(const std::string &event, const std::vector<std::string> &args, const std::string &log_json)>;
inline AppEventHook &app_event_hook() { static AppEventHook h; return h; }
inline void app_event(const std::string &event, const std::vector<std::string> &args, const std::string &log_json)
{
	if (app_event_hook()) app_event_hook()(event, args, log_json);
}

}  // namespace signum
