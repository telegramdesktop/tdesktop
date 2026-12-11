/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Data {

struct TranscriptionUnit {
	int from = 0;
	int till = 0;
	int startMs = 0;
	int endMs = 0;
};

} // namespace Data
