/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "secret_chats/secret_chats_search.h"

#include "base/crc32hash.h"
#include "base/flat_set.h"
#include "base/openssl_help.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"

#include <bit>

namespace SecretChats::Search {
namespace {

[[nodiscard]] bytes::const_span ConstSpan(const QByteArray &value) {
	return bytes::const_span(
		reinterpret_cast<const bytes::type*>(value.constData()),
		value.size());
}

[[nodiscard]] bytes::const_span SlotKeySalt() {
	static const auto salt = QByteArrayLiteral(
		"tprivate-search-sketch-v1");
	return ConstSpan(salt);
}

[[nodiscard]] uint64 TrigramKey(uint16 a, uint16 b, uint16 c) {
	return (uint64(a) << 32) | (uint64(b) << 16) | uint64(c);
}

void FillTrigramBytes(uint64 key, uchar *data, int size) {
	Expects(size == 6 || size == 7);
	const auto a = uint16(key >> 32);
	const auto b = uint16(key >> 16);
	const auto c = uint16(key);
	data[0] = uchar(a >> 8);
	data[1] = uchar(a);
	data[2] = uchar(b >> 8);
	data[3] = uchar(b);
	data[4] = uchar(c >> 8);
	data[5] = uchar(c);
	if (size == 7) {
		data[6] = 0x9E;
	}
}

[[nodiscard]] uint32 TrigramHash(uint64 key) {
	auto data = std::array<uchar, 6>();
	FillTrigramBytes(key, data.data(), 6);
	return uint32(base::crc32(data.data(), int(data.size())));
}

[[nodiscard]] uint32 TrigramSalt(uint64 key) {
	auto data = std::array<uchar, 7>();
	FillTrigramBytes(key, data.data(), 7);
	// An odd step visits four distinct bits in a 1024-bit bloom.
	return uint32(base::crc32(data.data(), int(data.size()))) | 1;
}

void SetBit(std::array<uint32, kBloomWords> &bloom, uint32 bit) {
	bloom[bit >> 5] |= (uint32(1) << (bit & 31));
}

[[nodiscard]] bool TestBit(
		const std::array<uint32, kBloomWords> &bloom,
		uint32 bit) {
	return (bloom[bit >> 5] & (uint32(1) << (bit & 31))) != 0;
}

void InsertTrigram(Slot &slot, uint64 key) {
	const auto first = TrigramHash(key);
	const auto step = TrigramSalt(key);
	for (auto i = 0; i != kBloomHashCount; ++i) {
		SetBit(slot.bloom, (first + uint32(i) * step) % kBloomBits);
	}
}

[[nodiscard]] bool TestTrigram(
		const Slot &slot,
		uint64 key) {
	const auto first = TrigramHash(key);
	const auto step = TrigramSalt(key);
	for (auto i = 0; i != kBloomHashCount; ++i) {
		if (!TestBit(
			slot.bloom,
			(first
				+ uint32(
			i) * step) % kBloomBits)) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] bool BloomFilled(const Slot &slot) {
	auto bits = 0;
	for (const auto word : slot.bloom) {
		bits += std::popcount(word);
	}
	return bits > kOverflowFill;
}

void StoreUint32(QByteArray &to, uint32 value) {
	auto data = std::array<char, 4>();
	data[0] = char(value);
	data[1] = char(value >> 8);
	data[2] = char(value >> 16);
	data[3] = char(value >> 24);
	to.append(data.data(), data.size());
}

[[nodiscard]] uint32 LoadUint32(const char *from) {
	return uint32(uchar(from[0]))
		| (uint32(uchar(from[1])) << 8)
		| (uint32(uchar(from[2])) << 16)
		| (uint32(uchar(from[3])) << 24);
}

} // namespace

QString Fold(const QString &text) {
	auto result = text;
	auto data = result.data();
	const auto count = int(result.size());
	for (auto i = 0; i != count; ) {
		const auto high = data[i].unicode();
		if (QChar::isHighSurrogate(high)
			&& i + 1 < count
			&& QChar::isLowSurrogate(data[i + 1].unicode())) {
			const auto folded = QChar::toCaseFolded(
				QChar::surrogateToUcs4(
					high,
					data[i + 1].unicode()));
			data[i] = QChar::highSurrogate(folded);
			data[i + 1] = QChar::lowSurrogate(folded);
			i += 2;
		} else {
			data[i] = data[i].toCaseFolded();
			++i;
		}
	}
	return result;
}

bool Matches(const QString &text, const QString &query) {
	return text.contains(query, Qt::CaseInsensitive);
}

Slot BuildSlot(const QString &text, bool hasMedia) {
	return BuildSlotFromFolded(Fold(text), hasMedia);
}

Slot BuildSlotFromFolded(const QString &folded, bool hasMedia) {
	auto result = Slot();
	if (folded.isEmpty()) {
		result.flags |= uint8(SlotFlag::Empty);
		if (hasMedia) {
			result.flags |= uint8(SlotFlag::MediaOnly);
		}
		return result;
	}
	const auto size = int(folded.size());
	if (size < 3) {
		return result;
	}
	auto seen = base::flat_set<uint64>();
	seen.reserve(kOverflowUnique + 1);
	const auto data = folded.unicode();
	for (auto i = 0; i != size - 2; ++i) {
		const auto key = TrigramKey(
			data[i].unicode(),
			data[i + 1].unicode(),
			data[i + 2].unicode());
		if (!seen.emplace(key).second) {
			continue;
		}
		if (int(seen.size()) > kOverflowUnique) {
			result.flags |= uint8(SlotFlag::Overflow);
			break;
		}
		InsertTrigram(result, key);
	}
	if (!seen.empty()) {
		result.unique = uint8(std::min(int(seen.size()), kMaxUnique));
	}
	if (!result.overflow() && BloomFilled(result)) {
		result.flags |= uint8(SlotFlag::Overflow);
	}
	return result;
}

bool SlotMayMatch(const Slot &slot, const QString &foldedQuery) {
	if (slot.empty() || slot.mediaOnly()) {
		return false;
	}
	if (slot.overflow()) {
		return true;
	}
	const auto size = int(foldedQuery.size());
	if (size < kShortQueryLimit) {
		return true;
	}
	const auto data = foldedQuery.unicode();
	auto previous = uint64(-1);
	for (auto i = 0; i != size - 2; ++i) {
		const auto key = TrigramKey(
			data[i].unicode(),
			data[i + 1].unicode(),
			data[i + 2].unicode());
		if (key == previous) {
			continue;
		}
		previous = key;
		if (!TestTrigram(slot, key)) {
			return false;
		}
	}
	return true;
}

QByteArray SerializeSlot(const Slot &slot) {
	auto result = QByteArray();
	result.reserve(kSlotSize);
	result.append(char(kSlotVersion));
	result.append(char(slot.flags));
	result.append(char(slot.unique));
	result.append(char(0));
	for (const auto word : slot.bloom) {
		StoreUint32(result, word);
	}
	return result;
}

std::optional<Slot> DeserializeSlot(const QByteArray &serialized) {
	if (serialized.size() != kSlotSize) {
		return std::nullopt;
	}
	const auto version = uint8(serialized[0]);
	const auto flags = uint8(serialized[1]);
	const auto reserved = uint8(serialized[3]);
	if (version != kSlotVersion
		|| (flags & ~kKnownSlotFlags)
		|| reserved != 0) {
		return std::nullopt;
	}
	auto result = Slot();
	result.flags = flags;
	result.unique = uint8(serialized[2]);
	for (auto i = 0; i != kBloomWords; ++i) {
		result.bloom[i] = LoadUint32(
			serialized.constData() + kSlotHeaderSize + i * 4);
	}
	return result;
}

QByteArray SlotKey(const QByteArray &recordKey) {
	if (recordKey.size() != kFileKeySize) {
		return {};
	}
	const auto mac = openssl::HmacSha256(
		ConstSpan(recordKey),
		SlotKeySalt());
	return QByteArray(
		reinterpret_cast<const char*>(mac.data()),
		mac.size());
}

QByteArray SealSlot(
		int64 msgId,
		const QByteArray &recordKey,
		const Slot &slot) {
	return SealSlotPayload(msgId, recordKey, SerializeSlot(slot));
}

std::optional<Slot> OpenSlot(
		int64 msgId,
		const QByteArray &recordKey,
		const QByteArray &sealed) {
	auto plain = OpenSlotPayload(msgId, recordKey, sealed);
	if (!plain) {
		return std::nullopt;
	}
	return DeserializeSlot(*plain);
}

QByteArray SealSlotPayload(
		int64 msgId,
		const QByteArray &recordKey,
		const QByteArray &plain) {
	auto key = SlotKey(recordKey);
	if (key.isEmpty()) {
		return {};
	}
	auto result = SealRecordPayload(msgId, key, plain);
	WipeAndClear(key);
	return result;
}

std::optional<QByteArray> OpenSlotPayload(
		int64 msgId,
		const QByteArray &recordKey,
		const QByteArray &sealed) {
	auto key = SlotKey(recordKey);
	if (key.isEmpty()) {
		return std::nullopt;
	}
	auto plain = OpenRecordPayload(msgId, key, sealed);
	WipeAndClear(key);
	return plain;
}

void WipeSlot(Slot &slot) {
	bytes::set_with_const(
		bytes::make_span(
			reinterpret_cast<gsl::byte*>(slot.bloom.data()),
			sizeof(slot.bloom)),
		gsl::byte());
	slot.flags = 0;
	slot.unique = 0;
}

} // namespace SecretChats::Search
