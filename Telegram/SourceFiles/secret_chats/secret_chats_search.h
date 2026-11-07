/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/bytes.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <array>
#include <optional>
#include <vector>

namespace SecretChats::Search {

inline constexpr auto kSlotVersion = 1;
inline constexpr auto kBloomWords = 32;
inline constexpr auto kBloomBits = kBloomWords * 32;
inline constexpr auto kBloomHashCount = 4;
inline constexpr auto kOverflowUnique = 120;
inline constexpr auto kOverflowFill = kBloomBits / 2;
inline constexpr auto kMaxUnique = 255;
inline constexpr auto kSlotHeaderSize = 4;
inline constexpr auto kSlotSize = kSlotHeaderSize + kBloomWords * 4;
inline constexpr auto kShortQueryLimit = 3;

enum class SlotFlag : uint8 {
	Empty = (1 << 0),
	MediaOnly = (1 << 1),
	Overflow = (1 << 2),
};

inline constexpr auto kKnownSlotFlags = uint8(SlotFlag::Empty)
	| uint8(SlotFlag::MediaOnly)
	| uint8(SlotFlag::Overflow);

struct Slot {
	uint8 flags = 0;
	uint8 unique = 0;
	std::array<uint32, kBloomWords> bloom = {};

	[[nodiscard]] bool empty() const {
		return (flags & uint8(SlotFlag::Empty)) != 0;
	}
	[[nodiscard]] bool mediaOnly() const {
		return (flags & uint8(SlotFlag::MediaOnly)) != 0;
	}
	[[nodiscard]] bool overflow() const {
		return (flags & uint8(SlotFlag::Overflow)) != 0;
	}

	friend bool operator==(const Slot &a, const Slot &b) = default;
};

[[nodiscard]] QString Fold(const QString &text);

[[nodiscard]] bool Matches(const QString &text, const QString &query);

[[nodiscard]] Slot BuildSlot(const QString &text, bool hasMedia = false);
[[nodiscard]] Slot BuildSlotFromFolded(
	const QString &folded,
	bool hasMedia = false);

[[nodiscard]] bool SlotMayMatch(const Slot &slot, const QString &foldedQuery);

[[nodiscard]] QByteArray SerializeSlot(const Slot &slot);
[[nodiscard]] std::optional<Slot> DeserializeSlot(
	const QByteArray &serialized);

[[nodiscard]] QByteArray SlotKey(const QByteArray &recordKey);
[[nodiscard]] QByteArray SealSlot(
	int64 msgId,
	const QByteArray &recordKey,
	const Slot &slot);
[[nodiscard]] std::optional<Slot> OpenSlot(
	int64 msgId,
	const QByteArray &recordKey,
	const QByteArray &sealed);

[[nodiscard]] QByteArray SealSlotPayload(
	int64 msgId,
	const QByteArray &recordKey,
	const QByteArray &plain);
[[nodiscard]] std::optional<QByteArray> OpenSlotPayload(
	int64 msgId,
	const QByteArray &recordKey,
	const QByteArray &sealed);

// Wipes the bloom array in place before the vector entry is dropped.
void WipeSlot(Slot &slot);

} // namespace SecretChats::Search
