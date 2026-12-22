/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class History;

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Dialogs {

void ArchiveChats(
	std::shared_ptr<ChatHelpers::Show> show,
	const std::vector<not_null<History*>> &histories);

} // namespace Dialogs
