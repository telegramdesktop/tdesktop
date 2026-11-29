/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "calls/broadcast/calls_broadcast_controller.h"

namespace Calls::Broadcast {

[[nodiscard]] AudioPartInfo ReadAudioPartInfo(const QByteArray &bytes);

} // namespace Calls::Broadcast
