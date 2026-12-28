/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_account_stickers.h"

#include "data/stickers/data_stickers.h"
#include "data/data_document.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_session.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/serialize_document.h"
#include "storage/serialize_peer.h"

#include <limits>

namespace Storage {
namespace {

constexpr auto kMaxSavedStickerSetsCount = 1000;
constexpr auto kReadBudget = crl::time(1);

} // namespace

void Account::preloadStickerSets(Fn<void()> done) {
	using namespace details;

	_preloadedStickerSets.clear();
	const auto left = std::make_shared<int>(0);
	for (const auto key : {
			_installedStickersKey,
			_installedMasksKey,
			_installedCustomEmojiKey,
			_featuredStickersKey,
			_featuredCustomEmojiKey,
			_recentStickersKey,
			_recentMasksKey,
			_favedStickersKey,
			_savedGifsKey }) {
		if (!key) {
			continue;
		}
		++*left;
		_preloadedStickerSets.emplace(key, nullptr);
		const auto store = [=](QByteArray bytes, int version, qint64 pos) {
			const auto i = _preloadedStickerSets.find(key);
			if (version && i != _preloadedStickerSets.end()) {
				auto file = std::make_unique<FileReadDescriptor>();
				file->version = version;
				file->setData(std::move(bytes), pos);
				i->second = std::move(file);
			}
			if (!--*left) {
				done();
			}
		};
		crl::async([
			key,
			path = _basePath,
			localKey = _localKey,
			ready = crl::guard(&_owner->session(), store)
		]() mutable {
			auto file = FileReadDescriptor();
			const auto ok = ReadEncryptedFile(file, key, path, localKey);
			crl::on_main([
				ready = std::move(ready),
				bytes = file.data,
				version = ok ? file.version : 0,
				position = ok ? file.buffer.pos() : 0
			]() mutable {
				ready(std::move(bytes), version, position);
			});
		});
	}
	if (!*left) {
		done();
	}
}

void Account::readFeaturedSets() {
	DEBUG_LOG(("Init: Read featured sticker sets."));
	const auto data = &_owner->session().data().stickers();
	readStickerSets(
		_featuredStickersKey,
		&data->featuredSetsOrderRef(),
		Data::StickersSetFlag::Featured,
		[=] {
			DEBUG_LOG(("Init: Read featured emoji sets."));
			readStickerSets(
				_featuredCustomEmojiKey,
				&data->featuredEmojiSetsOrderRef(),
				Data::StickersSetFlag::Featured,
				[] {
					DEBUG_LOG(("Init: Account stored data load finished."));
				});
		});
}

void Account::readStickerSets(
		FileKey &stickersKey,
		Data::StickersSetsOrder *outOrder,
		Data::StickersSetFlags readingFlags,
		Fn<void()> done) {
	auto read = std::make_unique<StickerSetsRead>(
		StickerSetsRead{
			.key = stickersKey,
			.order = outOrder,
			.flags = readingFlags,
			.done = std::move(done),
			.file = _preloadedStickerSets.take(stickersKey).value_or(nullptr),
		});
	if (readingFlags == Data::StickersSetFlag::Featured) {
		_readingFeatured = stickersKey;
	}
	readStickerSetsPart(std::move(read));
}

void Account::readStickerSetsPart(std::unique_ptr<StickerSetsRead> read) {
	using namespace details;
	using SetFlag = Data::StickersSetFlag;

	const auto session = &_owner->session();
	const auto finish = gsl::finally([&] {
		if (read && read->done) {
			_readingFeatured = 0;
			crl::on_main(session, std::move(read->done));
		}
	});
	auto &key = read->key;
	const auto outOrder = read->order;
	const auto readingFlags = read->flags;
	const auto featured = (readingFlags == SetFlag::Featured);
	if (!key
		|| (featured && _readingFeatured != key)
		|| (readingFlags && outOrder && !outOrder->empty())) {
		return;
	}
	const auto failed = [&] {
		ClearKey(key, _basePath);
		key = 0;
		writeMapDelayed();
	};
	if (!read->file) {
		if (&key != &_archivedStickersKey && &key != &_archivedMasksKey) {
			return;
		}
		read->file = std::make_unique<FileReadDescriptor>();
		if (!ReadEncryptedFile(*read->file, key, _basePath, _localKey)) {
			return failed();
		}
	}

	auto &stickers = *read->file;
	const auto &buffer = stickers.buffer;
	auto &version = read->version;
	if (!version) {
		if (outOrder) {
			outOrder->clear();
		}
		auto tag = quint32();
		stickers.stream >> tag >> version >> read->remaining;
		if (tag != kStickersVersionTag || version < 2) {
			// Old data, without sticker set thumbnails.
			return failed();
		} else if (!CheckStreamStatus(stickers.stream)
			|| read->remaining < 0
			|| read->remaining > kMaxSavedStickerSetsCount) {
			return failed();
		}
	}

	auto &sets = session->data().stickers().setsRef();
	const auto start = crl::now();
	for (auto i = 0; read->remaining; ++i, --read->remaining) {
		if (featured && i && crl::now() - start >= kReadBudget) {
			crl::on_main(
				session,
				[this, read = std::move(read)]() mutable {
					readStickerSetsPart(std::move(read));
				});
			return;
		}
		auto setId = quint64();
		auto setAccessHash = quint64();
		auto setHash = quint64();
		auto setThumbnailDocumentId = quint64();
		auto setTitle = QString();
		auto setShortName = QString();
		auto scnt = qint32();
		auto setInstallDate = qint32();
		auto setFlagsValue = qint32();
		auto setThumbnailType = qint32(StickerType::Webp);
		auto setThumbnail = ImageLocation();

		stickers.stream
			>> setId
			>> setAccessHash
			>> setHash
			>> setTitle
			>> setShortName
			>> scnt
			>> setFlagsValue
			>> setInstallDate;
		if (version > 2) {
			stickers.stream >> setThumbnailDocumentId;
			if (version > 3) {
				stickers.stream >> setThumbnailType;
			}
		}

		constexpr auto kLegacyFlagWebm = (1 << 8);
		if ((version < 4) && (setFlagsValue & kLegacyFlagWebm)) {
			setThumbnailType = qint32(StickerType::Webm);
		}
		const auto thumbnail = Serialize::readImageLocation(
			stickers.version,
			stickers.stream);
		if (!thumbnail || !CheckStreamStatus(stickers.stream)) {
			return failed();
		} else if (thumbnail->valid() && thumbnail->isLegacy()) {
			// No thumb_version information in legacy location.
			return failed();
		} else {
			setThumbnail = *thumbnail;
		}

		auto setFlags = Data::StickersSetFlags::from_raw(setFlagsValue);
		if (setId == Data::Stickers::DefaultSetId) {
			setTitle = tr::lng_stickers_default_set(tr::now);
			setFlags |= SetFlag::Official | SetFlag::Special;
		} else if (setId == Data::Stickers::CustomSetId) {
			setTitle = u"Custom stickers"_q;
			setFlags |= SetFlag::Special;
		} else if ((setId == Data::Stickers::CloudRecentSetId)
				|| (setId == Data::Stickers::CloudRecentAttachedSetId)) {
			setTitle = tr::lng_recent_stickers(tr::now);
			setFlags |= SetFlag::Special;
		} else if (setId == Data::Stickers::FavedSetId) {
			setTitle = Lang::Hard::FavedSetTitle();
			setFlags |= SetFlag::Special;
		} else if (!setId) {
			continue;
		}

		auto &target = featured ? read->pending : sets;
		auto it = target.find(setId);
		const auto settingSet = (it == target.cend());
		if (settingSet) {
			// Restore these flags from the order lists.
			setFlags &= ~(SetFlag::Installed | SetFlag::Featured);
			auto created = std::make_unique<Data::StickersSet>(
				&session->data(),
				setId,
				setAccessHash,
				setHash,
				setTitle,
				setShortName,
				0,
				setFlags,
				setInstallDate);
			it = target.emplace(setId, std::move(created)).first;
			it->second->thumbnailDocumentId = setThumbnailDocumentId;
		}
		const auto set = it->second.get();
		const auto inputSet = set->identifier();
		const auto fillStickers = set->stickers.isEmpty();

		constexpr auto kIdSize = qint64(sizeof(quint64));
		if (scnt == std::numeric_limits<qint32>::min()
			|| scnt > buffer.bytesAvailable() / kIdSize) {
			return failed();
		} else if (scnt < 0) { // disabled not loaded set
			if (!set->count || fillStickers) {
				set->count = -scnt;
			}
			continue;
		}

		if (fillStickers) {
			set->stickers.reserve(scnt);
			set->count = 0;
		}

		const auto info = Serialize::Document::StickerSetInfo(
			setId,
			setAccessHash,
			setShortName);
		auto seen = base::flat_set<DocumentId>();
		for (auto j = 0; j < scnt; ++j) {
			auto document = Serialize::Document::readStickerFromStream(
				session,
				stickers.version,
				stickers.stream,
				info);
			if (!CheckStreamStatus(stickers.stream)) {
				return failed();
			} else if (!document
				|| !document->sticker()
				|| seen.contains(document->id)) {
				continue;
			}
			seen.emplace(document->id);
			if (fillStickers) {
				set->stickers.push_back(document);
				if (!(set->flags & SetFlag::Special)
					&& !document->sticker()->set.id) {
					document->sticker()->set = inputSet;
				}
				++set->count;
			}
		}

		auto datesCount = qint32();
		stickers.stream >> datesCount;
		if (datesCount > 0) {
			if (datesCount != scnt) {
				return failed();
			}
			const auto fillDates
				= ((set->id == Data::Stickers::CloudRecentSetId)
					|| (set->id == Data::Stickers::CloudRecentAttachedSetId))
				&& (set->stickers.size() == datesCount);
			if (fillDates) {
				set->dates.clear();
				set->dates.reserve(datesCount);
			}
			for (auto i = 0; i != datesCount; ++i) {
				auto date = qint32();
				stickers.stream >> date;
				if (fillDates) {
					set->dates.push_back(TimeId(date));
				}
			}
		}

		auto emojiCount = qint32();
		stickers.stream >> emojiCount;
		if (!CheckStreamStatus(stickers.stream) || emojiCount < 0) {
			return failed();
		}
		for (auto j = 0; j < emojiCount; ++j) {
			auto emojiString = QString();
			auto stickersCount = qint32();
			stickers.stream >> emojiString >> stickersCount;
			if (!CheckStreamStatus(stickers.stream)
				|| stickersCount < 0
				|| stickersCount > buffer.bytesAvailable() / kIdSize) {
				return failed();
			}
			auto pack = Data::StickersPack();
			pack.reserve(stickersCount);
			for (auto k = 0; k < stickersCount; ++k) {
				auto id = quint64();
				stickers.stream >> id;
				const auto doc = session->data().document(id);
				if (!doc->sticker()) continue;

				pack.push_back(doc);
			}
			if (fillStickers) {
				if (auto emoji = Ui::Emoji::Find(emojiString)) {
					emoji = emoji->original();
					set->emoji[emoji] = std::move(pack);
				}
			}
		}

		if (settingSet) {
			if (version < 4
				&& setThumbnailType == qint32(StickerType::Webp)
				&& !set->stickers.empty()
				&& set->stickers.front()->sticker()) {
				const auto first = set->stickers.front();
				setThumbnailType = qint32(first->sticker()->type);
			}
			const auto thumbType = [&] {
				switch (setThumbnailType) {
				case qint32(StickerType::Webp): return StickerType::Webp;
				case qint32(StickerType::Tgs): return StickerType::Tgs;
				case qint32(StickerType::Webm): return StickerType::Webm;
				}
				return StickerType::Webp;
			}();
			set->setThumbnail(
				ImageWithLocation{ .location = setThumbnail },
				thumbType);
		}
	}

	// Read orders of installed and featured stickers.
	if (outOrder) {
		auto outOrderCount = quint32();
		stickers.stream >> outOrderCount;
		if (!CheckStreamStatus(stickers.stream)
			|| outOrderCount > kMaxSavedStickerSetsCount) {
			return failed();
		}
		outOrder->reserve(outOrderCount);
		for (auto i = 0; i != outOrderCount; ++i) {
			auto value = uint64();
			stickers.stream >> value;
			if (!CheckStreamStatus(stickers.stream)) {
				outOrder->clear();
				return failed();
			}
			outOrder->push_back(value);
		}
	}
	if (!CheckStreamStatus(stickers.stream)) {
		return failed();
	}

	for (auto &[id, set] : read->pending) {
		sets.emplace(id, std::move(set));
	}

	// Set flags that we dropped above from the order.
	if (readingFlags && outOrder) {
		for (const auto setId : std::as_const(*outOrder)) {
			auto it = sets.find(setId);
			if (it != sets.cend()) {
				const auto set = it->second.get();
				set->flags |= readingFlags;
				if ((readingFlags == SetFlag::Installed)
					&& !set->installDate) {
					set->installDate = kDefaultStickerInstallDate;
				}
			}
		}
	}
	if (featured && !outOrder->empty()) {
		auto &data = session->data().stickers();
		if (outOrder == &data.featuredSetsOrder()) {
			auto unread = 0;
			for (const auto id : *outOrder) {
				const auto i = sets.find(id);
				if (i != sets.end() && (i->second->flags & SetFlag::Unread)) {
					++unread;
				}
			}
			data.setFeaturedSetsUnreadCount(unread);
			data.notifyUpdated(Data::StickersType::Stickers);
		} else {
			data.notifyUpdated(Data::StickersType::Emoji);
		}
	}
}

} // namespace Storage
