/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"
#include "media/view/media_view_playback_controls.h"
#include "platform/mac/touchbar/mac_touchbar_host.h"

namespace Window {
class Controller;
} // namespace Window

namespace Ui {
struct MarkdownEnabledState;
} // namespace Ui

namespace Media::Player {
struct TrackState;
} // namespace Media::Player


namespace TouchBar::App {

[[nodiscard]] RootHost MakeRootHost(
	not_null<Window::Controller*> controller,
	rpl::producer<Ui::MarkdownEnabledState> markdownState);

[[nodiscard]] MediaCommands MakeMediaCommands(
	not_null<Media::View::PlaybackControls::Delegate*> delegate);

[[nodiscard]] TrackSnapshot FromPlayerTrackState(
	const Media::Player::TrackState &state);

} // namespace TouchBar::App
