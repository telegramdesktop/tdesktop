/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/broadcast/calls_broadcast_unified_part.h"

#include <QtCore/QtEndian>

#include <algorithm>
#include <array>
#include <string_view>

namespace Calls::Broadcast {
namespace {

constexpr auto kSignature = uint32(0xa12e810d);
constexpr auto kLongString = uchar(254);
constexpr auto kReservedString = uchar(255);
constexpr auto kRotations = std::array{ 0, 90, 180, 270 };

[[nodiscard]] std::optional<int32> ReadInt32(
		const QByteArray &bytes,
		int &offset) {
	if (bytes.size() - offset < 4) {
		return std::nullopt;
	}
	const auto result = qFromLittleEndian<qint32>(
		bytes.constData() + offset);
	offset += 4;
	return result;
}

[[nodiscard]] std::optional<std::string_view> ReadString(
		const QByteArray &bytes,
		int &offset) {
	if (bytes.size() - offset < 1) {
		return std::nullopt;
	}
	const auto data = reinterpret_cast<const uchar*>(bytes.constData())
		+ offset;
	const auto first = data[0];
	const auto extended = (first == kLongString);
	if (first == kReservedString
		|| (extended && bytes.size() - offset < 4)) {
		return std::nullopt;
	}
	const auto prefix = extended ? 4 : 1;
	const auto length = extended
		? int(qFromLittleEndian<quint32>(data) >> 8)
		: int(first);
	const auto padded = (prefix + length + 3) / 4 * 4;
	if (bytes.size() - offset < padded) {
		return std::nullopt;
	}
	offset += padded;
	return std::string_view(
		reinterpret_cast<const char*>(data + prefix),
		length);
}

} // namespace

std::optional<UnifiedHeader> ParseUnifiedHeader(const QByteArray &bytes) {
	auto offset = 0;
	const auto signature = ReadInt32(bytes, offset);
	if (!signature
		|| uint32(*signature) != kSignature
		|| !ReadString(bytes, offset)
		|| !ReadInt32(bytes, offset)) {
		return std::nullopt;
	}
	const auto count = ReadInt32(bytes, offset);
	if (!count || *count <= 0) {
		return std::nullopt;
	}
	const auto slice = ReadInt32(bytes, offset);
	if (!slice || *slice < 0) {
		return std::nullopt;
	}
	const auto endpoint = ReadString(bytes, offset);
	if (!endpoint) {
		return std::nullopt;
	}
	const auto rotation = ReadInt32(bytes, offset);
	if (!rotation
		|| !ReadInt32(bytes, offset)
		|| bytes.size() - offset <= *slice) {
		return std::nullopt;
	}
	const auto known = std::ranges::find(kRotations, *rotation)
		!= kRotations.end();
	return UnifiedHeader{
		.sliceOffset = offset + *slice,
		.rotation = known ? *rotation : 0,
		.endpoint = std::string(*endpoint),
	};
}

bool ContinuesAudio(const PlacedPart *previous, int64 timestamp) {
	return previous
		&& (previous->audio > 0)
		&& (previous->timestamp + kUnifiedPartMs == timestamp);
}

int64 PlacedStart(const PlacedPart *previous, int64 timestamp) {
	return ContinuesAudio(previous, timestamp)
		? (previous->start + previous->audio)
		: (timestamp * kUnifiedSamplesPerMs);
}

int64 PlacedEnd(const PlacedPart &part) {
	const auto length = (part.audio > 0)
		? part.audio
		: (kUnifiedPartMs * kUnifiedSamplesPerMs);
	return part.start + length;
}

int64 PlacedPosition(const PlacedPart &part, int64 clock) {
	const auto played = (clock - part.start) / kUnifiedSamplesPerMs;
	return part.timestamp + std::clamp(played, int64(0), kUnifiedPartMs);
}

} // namespace Calls::Broadcast
