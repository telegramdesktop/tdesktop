/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/basic_types.h"

#include <optional>
#include <string>

namespace Calls::Broadcast {

constexpr auto kUnifiedSamplesPerMs = int64(48);
constexpr auto kUnifiedPartMs = int64(1000);

struct UnifiedHeader {
	int sliceOffset = 0;
	int rotation = 0;
	std::string endpoint;
};

struct PlacedPart {
	int64 timestamp = 0;
	int64 start = 0;
	int64 audio = 0;
};

[[nodiscard]] std::optional<UnifiedHeader> ParseUnifiedHeader(
	const QByteArray &bytes);

[[nodiscard]] bool ContinuesAudio(
	const PlacedPart *previous,
	int64 timestamp);
[[nodiscard]] int64 PlacedStart(const PlacedPart *previous, int64 timestamp);
[[nodiscard]] int64 PlacedEnd(const PlacedPart &part);
[[nodiscard]] int64 PlacedPosition(const PlacedPart &part, int64 clock);

} // namespace Calls::Broadcast
