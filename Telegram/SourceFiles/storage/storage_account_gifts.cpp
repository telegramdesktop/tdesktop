/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_account.h"

#include "data/data_document.h"
#include "data/data_star_gift.h"
#include "main/main_account.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/serialize_common.h"
#include "storage/serialize_document.h"

namespace Storage {
namespace {

using namespace details;

template <typename Attribute>
[[nodiscard]] int GiftAttributeSize(const Attribute &attribute) {
	return Serialize::stringSize(attribute.name)
		+ sizeof(qint32)
		+ 2 * sizeof(quint64)
		+ Serialize::Document::sizeInStream(attribute.document);
}

template <typename Attribute>
void WriteGiftAttribute(QDataStream &stream, const Attribute &attribute) {
	const auto sticker = attribute.document->sticker();
	stream
		<< attribute.name
		<< qint32(attribute.rarityValue)
		<< quint64(sticker ? sticker->set.id : 0)
		<< quint64(sticker ? sticker->set.accessHash : 0);
	Serialize::Document::writeToStream(stream, attribute.document);
}

[[nodiscard]] bool ReadGiftNameAndRarity(
		QDataStream &stream,
		Data::UniqueGiftAttribute &attribute) {
	auto rarity = qint32();
	stream >> attribute.name >> rarity;
	attribute.rarityValue = rarity;
	return CheckStreamStatus(stream)
		&& (rarity >= int(Data::UniqueGiftRarity::Legendary));
}

template <typename Attribute>
[[nodiscard]] std::optional<Attribute> ReadGiftAttribute(
		not_null<Main::Session*> session,
		FileReadDescriptor &file) {
	auto common = Data::UniqueGiftAttribute();
	if (!ReadGiftNameAndRarity(file.stream, common)) {
		return std::nullopt;
	}
	auto setId = quint64();
	auto accessHash = quint64();
	file.stream >> setId >> accessHash;
	const auto document = Serialize::Document::readStickerFromStream(
		session,
		file.version,
		file.stream,
		Serialize::Document::StickerSetInfo(setId, accessHash, QString()));
	if (!document || !CheckStreamStatus(file.stream)) {
		return std::nullopt;
	}
	const auto sticker = document->sticker();
	if (sticker && setId && !sticker->set.id) {
		sticker->set = StickerSetIdentifier{
			.id = setId,
			.accessHash = accessHash,
		};
	}
	auto result = Attribute{ .document = document };
	result.name = common.name;
	result.rarityValue = common.rarityValue;
	return result;
}

[[nodiscard]] std::optional<Data::UniqueGiftBackdrop> ReadGiftBackdrop(
		QDataStream &stream) {
	auto result = Data::UniqueGiftBackdrop();
	if (!ReadGiftNameAndRarity(stream, result)) {
		return std::nullopt;
	}
	auto id = qint32();
	stream >> id;
	result.id = id;
	result.centerColor = Serialize::readColor(stream);
	result.edgeColor = Serialize::readColor(stream);
	result.patternColor = Serialize::readColor(stream);
	result.textColor = Serialize::readColor(stream);
	if (!CheckStreamStatus(stream)) {
		return std::nullopt;
	}
	return result;
}

[[nodiscard]] std::optional<int> ReadGiftsCount(FileReadDescriptor &file) {
	auto count = qint32();
	file.stream >> count;
	const auto limit = file.buffer.bytesAvailable() / qint64(sizeof(quint64));
	if (!CheckStreamStatus(file.stream) || count < 0 || count > limit) {
		return std::nullopt;
	}
	return count;
}

} // namespace

void Account::writeGiftMarketAttributes(
		const Data::ResaleGiftsAttributes &list) {
	auto size = uint32(sizeof(quint64) + 3 * sizeof(qint32));
	for (const auto &entry : list.models) {
		size += GiftAttributeSize(entry.model) + sizeof(qint32);
	}
	for (const auto &entry : list.backdrops) {
		size += Serialize::stringSize(entry.backdrop.name)
			+ 2 * sizeof(qint32)
			+ 4 * Serialize::colorSize();
	}
	for (const auto &entry : list.patterns) {
		size += GiftAttributeSize(entry.pattern);
	}

	if (!_giftMarketAttributesKey) {
		_giftMarketAttributesKey = GenerateKey(_basePath);
		writePref<QByteArray>(
			kGiftMarketAttributesKeyPref,
			QByteArray::number(_giftMarketAttributesKey));
	}
	EncryptedDescriptor data(size);
	data.stream << quint64(list.hash) << qint32(list.models.size());
	for (const auto &entry : list.models) {
		WriteGiftAttribute(data.stream, entry.model);
		data.stream << qint32(entry.crafted ? 1 : 0);
	}
	data.stream << qint32(list.backdrops.size());
	for (const auto &entry : list.backdrops) {
		const auto &backdrop = entry.backdrop;
		data.stream
			<< backdrop.name
			<< qint32(backdrop.rarityValue)
			<< qint32(backdrop.id);
		Serialize::writeColor(data.stream, backdrop.centerColor);
		Serialize::writeColor(data.stream, backdrop.edgeColor);
		Serialize::writeColor(data.stream, backdrop.patternColor);
		Serialize::writeColor(data.stream, backdrop.textColor);
	}
	data.stream << qint32(list.patterns.size());
	for (const auto &entry : list.patterns) {
		WriteGiftAttribute(data.stream, entry.pattern);
	}
	FileWriteDescriptor file(_giftMarketAttributesKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

Data::ResaleGiftsAttributes Account::readGiftMarketAttributes() {
	if (!_giftMarketAttributesKey) {
		return {};
	}
	const auto failed = [&] {
		ClearKey(_giftMarketAttributesKey, _basePath);
		_giftMarketAttributesKey = 0;
		clearPref(kGiftMarketAttributesKeyPref);
		return Data::ResaleGiftsAttributes();
	};
	FileReadDescriptor file;
	if (!ReadEncryptedFile(
			file,
			_giftMarketAttributesKey,
			_basePath,
			_localKey)) {
		return failed();
	}

	const auto session = &_owner->session();
	auto result = Data::ResaleGiftsAttributes();
	auto hash = quint64();
	file.stream >> hash;

	const auto models = ReadGiftsCount(file);
	if (!models) {
		return failed();
	}
	result.models.reserve(*models);
	for (auto i = 0; i != *models; ++i) {
		const auto model = ReadGiftAttribute<Data::UniqueGiftModel>(
			session,
			file);
		if (!model) {
			return failed();
		}
		auto crafted = qint32();
		file.stream >> crafted;
		if (!CheckStreamStatus(file.stream)
			|| (crafted != 0 && crafted != 1)) {
			return failed();
		}
		result.models.push_back({
			.model = *model,
			.crafted = (crafted == 1),
		});
	}

	const auto backdrops = ReadGiftsCount(file);
	if (!backdrops) {
		return failed();
	}
	result.backdrops.reserve(*backdrops);
	for (auto i = 0; i != *backdrops; ++i) {
		const auto backdrop = ReadGiftBackdrop(file.stream);
		if (!backdrop) {
			return failed();
		}
		result.backdrops.push_back({ *backdrop });
	}

	const auto patterns = ReadGiftsCount(file);
	if (!patterns) {
		return failed();
	}
	result.patterns.reserve(*patterns);
	for (auto i = 0; i != *patterns; ++i) {
		const auto pattern = ReadGiftAttribute<Data::UniqueGiftPattern>(
			session,
			file);
		if (!pattern || !pattern->document->sticker()) {
			return failed();
		}
		pattern->document->overrideEmojiUsesTextColor(true);
		result.patterns.push_back({ *pattern });
	}
	if (!CheckStreamStatus(file.stream) || !file.stream.atEnd()) {
		return failed();
	}
	result.hash = hash;
	return result;
}

} // namespace Storage
