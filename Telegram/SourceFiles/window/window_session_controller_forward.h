/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_types.h"

class QMimeData;

namespace Main {
class Session;
} // namespace Main

namespace Window {

struct DroppedPost {
	FullMsgId id;
	QString username;
};

[[nodiscard]] DroppedPost TakeDroppedPost(
	not_null<Main::Session*> session,
	not_null<const QMimeData*> data);

} // namespace Window
