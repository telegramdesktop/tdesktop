/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "scheme.h"

namespace Export {
struct Settings;

namespace Data {

struct MessagePage {
	int total = 0;
	int size = 0;
	int included = 0;
	int offset = -1;
	int newestId = 0;
	TimeId oldest = 0;
	TimeId newest = 0;
	bool exact = true;
	bool ordered = true;
	bool complete = false;
};

struct RangeCount {
	int count = -1;
	bool needsUpper = false;
};

[[nodiscard]] MessagePage InspectMessagePage(
	const MTPmessages_Messages &result,
	const Settings &settings);
[[nodiscard]] RangeCount CountFirstPage(
	const MessagePage &page,
	const Settings &settings,
	bool sender);
[[nodiscard]] int CountToDate(
	const MessagePage &upper,
	const Settings &settings,
	int total,
	int lower,
	int minimum,
	int topMessageId);

} // namespace Data
} // namespace Export
