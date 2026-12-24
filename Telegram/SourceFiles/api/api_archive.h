/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class History;

namespace Api {

[[nodiscard]] MTPUpdates FilterArchiveUpdates(
	const MTPUpdates &updates,
	const std::vector<not_null<History*>> &histories,
	bool archived);

} // namespace Api
