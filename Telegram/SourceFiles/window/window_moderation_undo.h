/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_chat_participant_status.h"

class ChannelData;
class PeerData;

namespace Window {

using ModerationAction = Fn<void(
	not_null<PeerData*>,
	not_null<ChannelData*>)>;

[[nodiscard]] ModerationAction MakeModerationAction(
	not_null<PeerData*> origin,
	std::optional<ChatRestrictions> restrictions,
	Fn<void(bool)> changed = nullptr);

} // namespace Window
