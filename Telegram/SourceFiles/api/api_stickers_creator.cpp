/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_stickers_creator.h"

#include "apiwrap.h"
#include "base/flat_set.h"
#include "base/random.h"
#include "chat_helpers/compose/compose_show.h"
#include "data/stickers/data_stickers.h"
#include "data/stickers/data_stickers_set.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_action_with_thumbnail.h"
#include "storage/file_upload.h"
#include "storage/localimageloader.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/popup_menu.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/rect.h"

#include "styles/style_boxes.h"
#include "styles/style_menu_icons.h"

namespace Api {
namespace {

constexpr auto kStickerSide = 512;

[[nodiscard]] int SideForType(Data::StickersType type) {
	return (type == Data::StickersType::Emoji)
		? kEmojiStickerSideMax
		: kStickerSide;
}

[[nodiscard]] QSize DimensionsForType(
		QSize dimensions,
		Data::StickersType type) {
	if (!dimensions.isEmpty()) {
		return dimensions;
	}
	return Size(SideForType(type));
}

[[nodiscard]] std::shared_ptr<FilePrepareResult> PrepareStickerFile(
		const QByteArray &bytes,
		Data::StickersType type,
		crl::time videoDuration) {
	const auto video = (videoDuration > 0);
	const auto filename = (type == Data::StickersType::Emoji)
		? (video ? u"emoji.webm"_q : u"emoji.webp"_q)
		: (video ? u"sticker.webm"_q : u"sticker.webp"_q);
	const auto mime = video ? u"video/webm"_q : u"image/webp"_q;
	auto result = MakePreparedFile({
		.id = base::RandomValue<uint64>(),
		.type = SendMediaType::SecondaryFile,
	});
	result->filename = filename;
	result->filemime = mime;
	result->filesize = bytes.size();
	result->setFileData(bytes);
	return result;
}

void FeedSetIfFull(
		not_null<Main::Session*> session,
		const MTPmessages_StickerSet &result) {
	result.match([&](const MTPDmessages_stickerSet &data) {
		session->data().stickers().feedSetFull(data);
		session->data().stickers().notifyUpdated(
			Data::StickersType::Stickers);
	}, [](const auto &) {
	});
}

template <typename Callback>
void EnumerateOwnedSets(
		not_null<Main::Session*> session,
		Data::StickersType type,
		Callback &&callback) {
	const auto &stickers = session->data().stickers();
	const auto &sets = stickers.sets();
	const auto &order = (type == Data::StickersType::Emoji)
		? stickers.emojiSetsOrder()
		: stickers.setsOrder();
	for (const auto setId : order) {
		const auto it = sets.find(setId);
		if (it == sets.end()) {
			continue;
		}
		const auto set = it->second.get();
		if (!(set->flags & Data::StickersSetFlag::AmCreator)
			|| (set->type() != type)) {
			continue;
		}
		using namespace Data;
		if constexpr (std::is_same_v<
				bool,
				std::invoke_result_t<Callback, not_null<StickersSet*>>>) {
			if (!callback(set)) {
				return;
			}
		} else {
			callback(set);
		}
	}
}

void FillChooseOwnedSetMenu(
		not_null<Ui::PopupMenu*> menu,
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<DocumentData*> document,
		Data::StickersType type) {
	const auto session = &show->session();
	const auto emoji = StickerEmojiOrDefault(document);
	const auto isEmoji = (type == Data::StickersType::Emoji);
	const auto maxCount = isEmoji
		? kEmojiInOwnedSetMax
		: kStickersInOwnedSetMax;
	const auto fullMessage = isEmoji
		? tr::lng_emoji_set_is_full
		: tr::lng_stickers_set_is_full;
	const auto addedMessage = isEmoji
		? tr::lng_emoji_added
		: tr::lng_stickers_create_added;
	const auto alreadyMessage = isEmoji
		? tr::lng_emoji_already_in_set
		: tr::lng_stickers_already_in_set;
	const auto failToast = [=](QString err) {
		show->showToast(err.isEmpty()
			? tr::lng_attach_failed(tr::now)
			: err);
	};
	const auto addSet = [&](not_null<Data::StickersSet*> set) {
		const auto identifier = set->identifier();
		const auto coverDocument = set->lookupThumbnailDocument();
		auto thumbnail = coverDocument
			? Ui::MakeDocumentThumbnailFit(
				coverDocument,
				Data::FileOriginStickerSet(set->id, set->accessHash))
			: nullptr;
		const auto targetSetId = set->id;
		const auto handler = crl::guard(session, [=] {
			const auto &map = session->data().stickers().sets();
			const auto i = map.find(targetSetId);
			if (i != map.end() && i->second->count >= maxCount) {
				show->showToast(fullMessage(tr::now));
				return;
			}
			const auto oldCount = (i != map.end())
				? i->second->count
				: 0;
			AddExistingStickerToSet(
				session,
				identifier,
				document,
				emoji,
				crl::guard(session, [=](MTPmessages_StickerSet) {
					const auto &map = session->data().stickers().sets();
					const auto i = map.find(targetSetId);
					const auto newCount = (i != map.end())
						? i->second->count
						: oldCount;
					show->showToast(newCount > oldCount
						? addedMessage(tr::now)
						: alreadyMessage(tr::now));
				}),
				crl::guard(session, failToast));
		});
		auto item = base::make_unique_q<Menu::ActionWithThumbnail>(
			menu->menu(),
			menu->menu()->st(),
			set->title,
			handler,
			std::move(thumbnail),
			st::menuIconStickerAdd.width());
		menu->addAction(std::move(item));
	};
	EnumerateOwnedSets(session, type, addSet);
}

} // namespace

[[nodiscard]] MTPInputStickerSetItem MakeStickerSetItem(
		const MTPInputDocument &document,
		const QString &emoji) {
	return MTP_inputStickerSetItem(
		MTP_flags(0),
		document,
		MTP_string(emoji),
		MTPMaskCoords(),
		MTPstring());
}

bool RefreshStickerFileReferences(
		const std::vector<not_null<DocumentData*>> &documents,
		Fn<void()> done) {
	auto origins = base::flat_set<Data::FileOrigin>();
	for (const auto &document : documents) {
		if (const auto origin = document->stickerSetOrigin()) {
			origins.insert(origin);
		}
	}
	if (origins.empty()) {
		return false;
	}
	const auto left = std::make_shared<int>(origins.size());
	auto &api = documents.front()->session().api();
	for (const auto &origin : origins) {
		api.refreshFileReference(origin, [=](const auto &) {
			if (!--*left) {
				done();
			}
		});
	}
	return true;
}

void AddExistingStickerToSet(
		not_null<Main::Session*> session,
		const StickerSetIdentifier &set,
		not_null<DocumentData*> document,
		const QString &emoji,
		Fn<void(MTPmessages_StickerSet)> done,
		Fn<void(QString)> fail) {
	session->api().request(MTPstickers_AddStickerToSet(
		Data::InputStickerSet(set),
		MakeStickerSetItem(document->mtpInput(), emoji))
	).done([=](const MTPmessages_StickerSet &result) {
		FeedSetIfFull(session, result);
		if (done) {
			done(result);
		}
	}).fail([=](const MTP::Error &error) {
		if (fail) {
			fail(error.type());
		}
	}).handleFloodErrors().send();
}

QString StickerEmojiOrDefault(not_null<DocumentData*> document) {
	if (const auto sticker = document->sticker()) {
		if (!sticker->alt.isEmpty()) {
			return sticker->alt;
		}
	}
	return QString::fromUtf8("\xF0\x9F\x99\x82");
}

bool HasOwnedStickerSets(not_null<Main::Session*> session) {
	auto found = false;
	EnumerateOwnedSets(
		session,
		Data::StickersType::Stickers,
		[&](not_null<Data::StickersSet*>) {
			found = true;
			return false;
		});
	return found;
}

bool HasOwnedEmojiSets(not_null<Main::Session*> session) {
	auto found = false;
	EnumerateOwnedSets(
		session,
		Data::StickersType::Emoji,
		[&](not_null<Data::StickersSet*>) {
			found = true;
			return false;
		});
	return found;
}

void FillChooseStickerSetMenu(
		not_null<Ui::PopupMenu*> menu,
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<DocumentData*> document) {
	using namespace Data;
	FillChooseOwnedSetMenu(menu, show, document, StickersType::Stickers);
}

void FillChooseEmojiSetMenu(
		not_null<Ui::PopupMenu*> menu,
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<DocumentData*> document) {
	FillChooseOwnedSetMenu(menu, show, document, Data::StickersType::Emoji);
}

void AddAddToStickerSetAction(
		const Ui::Menu::MenuCallback &addAction,
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<DocumentData*> document) {
	const auto session = &show->session();
	if (!HasOwnedStickerSets(session)) {
		return;
	}
	addAction({
		.text = tr::lng_stickers_add_to_set(tr::now),
		.icon = &st::menuIconStickerAdd,
		.fillSubmenu = [show, document](not_null<Ui::PopupMenu*> submenu) {
			FillChooseStickerSetMenu(submenu, show, document);
		},
		.submenuSt = &st::ownedStickerSetsMenu,
	});
}

void AddAddToEmojiSetAction(
		const Ui::Menu::MenuCallback &addAction,
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<DocumentData*> document) {
	const auto session = &show->session();
	if (!HasOwnedEmojiSets(session)) {
		return;
	}
	addAction({
		.text = tr::lng_emoji_add_to_set(tr::now),
		.icon = &st::menuIconEmoji,
		.fillSubmenu = [show, document](not_null<Ui::PopupMenu*> submenu) {
			FillChooseEmojiSetMenu(submenu, show, document);
		},
		.submenuSt = &st::ownedStickerSetsMenu,
	});
}

void AddAddToOwnedSetAction(
		const Ui::Menu::MenuCallback &addAction,
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<DocumentData*> document) {
	const auto sticker = document->sticker();
	const auto isLottie = sticker && sticker->isLottie();
	const auto size = document->dimensions;
	const auto fitsEmoji = !size.isEmpty()
		&& (size.width() <= kEmojiStickerSideMax)
		&& (size.height() <= kEmojiStickerSideMax);
	if (isLottie || !fitsEmoji) {
		AddAddToStickerSetAction(addAction, show, document);
	}
	if (isLottie || fitsEmoji) {
		AddAddToEmojiSetAction(addAction, std::move(show), document);
	}
}

void DeleteStickerSet(
		not_null<Main::Session*> session,
		const StickerSetIdentifier &set,
		Data::StickersType type,
		Fn<void()> done,
		Fn<void(QString)> fail) {
	session->api().request(MTPstickers_DeleteStickerSet(
		Data::InputStickerSet(set))
	).done([=](const MTPBool &result) {
		if (!mtpIsTrue(result)) {
			if (fail) {
				fail(u"STICKERSET_DELETE_FAILED"_q);
			}
			return;
		}
		session->data().stickers().deleteLocally(type, set.id);
		if (done) {
			done();
		}
	}).fail([=](const MTP::Error &error) {
		if (fail) {
			fail(error.type());
		}
	}).send();
}

StickerUpload::StickerUpload(
	not_null<Main::Session*> session,
	StickerSetIdentifier set,
	QByteArray bytes,
	QSize dimensions,
	QString emoji,
	Data::StickersType type,
	crl::time videoDuration,
	QString newSetTitle,
	QString mimeType)
: _session(session)
, _set(std::move(set))
, _newSetTitle(std::move(newSetTitle))
, _bytes(std::move(bytes))
, _dimensions(dimensions)
, _emoji(std::move(emoji))
, _type(type)
, _mimeType(std::move(mimeType))
, _videoDuration(videoDuration)
, _api(&session->mtp()) {
}

StickerUpload::~StickerUpload() {
	cancel();
}

void StickerUpload::start(
		Fn<void(MTPmessages_StickerSet)> done,
		Fn<void(QString)> fail,
		Fn<void(int)> progress) {
	startDocument(
		[=, this](MTPInputDocument document) {
			const auto send = [&](auto request) {
				auto pending = _api.request(std::move(request));
				_requestId = pending.done(
					[=, this](const MTPmessages_StickerSet &result) {
						_requestId = 0;
						FeedSetIfFull(_session, result);
						if (done) {
							done(result);
						}
					}).fail([=, this](const MTP::Error &error) {
					_requestId = 0;
					if (fail) {
						fail(error.type());
					}
				}).handleFloodErrors().send();
			};
			const auto item = MakeStickerSetItem(document, _emoji);
			if (_newSetTitle.isEmpty()) {
				auto request = MTPstickers_AddStickerToSet(
					Data::InputStickerSet(_set),
					item);
				send(std::move(request));
			} else {
				const auto name = u"pack_"_q
					+ QString::number(document.c_inputDocument().vid().v, 16);
				auto request = MTPstickers_CreateStickerSet(
					MTP_flags(0),
					MTP_inputUserSelf(),
					MTP_string(_newSetTitle),
					MTP_string(name),
					MTPInputDocument(),
					MTP_vector<MTPInputStickerSetItem>(1, item),
					MTPstring());
				send(std::move(request));
			}
		},
		fail,
		std::move(progress));
}

void StickerUpload::startDocument(
		Fn<void(MTPInputDocument)> done,
		Fn<void(QString)> fail,
		Fn<void(int)> progress) {
	Expects(!_uploadId && !_requestId);
	_lastReportedPercent = -1;

	_done = std::move(done);
	_fail = std::move(fail);
	_progress = std::move(progress);

	auto ready = PrepareStickerFile(_bytes, _type, _videoDuration);
	_uploadId = FullMsgId(
		_session->userPeerId(),
		_session->data().nextLocalMessageId());

	_session->uploader().secondaryFileReady(
	) | rpl::filter([=](const Storage::UploadedMedia &data) {
		return data.fullId == _uploadId;
	}) | rpl::on_next([=](const Storage::UploadedMedia &data) {
		uploadReady(data.info.file);
	}, _uploadLifetime);

	_session->uploader().secondaryFileFailed(
	) | rpl::filter([=](const FullMsgId &id) {
		return id == _uploadId;
	}) | rpl::on_next([=] {
		uploadFailed();
	}, _uploadLifetime);

	if (_progress) {
		_session->uploader().secondaryFileProgress(
		) | rpl::filter([=](const Storage::UploadFileProgress &data) {
			return data.fullId == _uploadId && data.size > 0;
		}) | rpl::on_next([=](const Storage::UploadFileProgress &data) {
			const auto percent = int(data.offset * 100 / data.size);
			if (percent != _lastReportedPercent) {
				_lastReportedPercent = percent;
				_progress(percent);
			}
		}, _uploadLifetime);
	}

	_session->uploader().upload(_uploadId, ready);
}

void StickerUpload::cancel() {
	_uploadLifetime.destroy();
	_done = nullptr;
	_fail = nullptr;
	_progress = nullptr;
	if (const auto id = base::take(_uploadId)) {
		_session->uploader().cancel(id);
	}
	if (const auto id = base::take(_requestId)) {
		_api.request(id).cancel();
	}
}

void StickerUpload::uploadFailed() {
	const auto fail = std::move(_fail);
	cancel();
	if (fail) {
		fail(QString());
	}
}

void StickerUpload::uploadReady(const MTPInputFile &file) {
	_uploadLifetime.destroy();
	_uploadId = FullMsgId();

	const auto size = DimensionsForType(_dimensions, _type);
	const auto video = (_videoDuration > 0);
	auto attributes = QVector<MTPDocumentAttribute>();
	attributes.push_back(MTP_documentAttributeSticker(
		MTP_flags(0),
		MTP_string(_emoji),
		MTP_inputStickerSetEmpty(),
		MTPMaskCoords()));
	if (video) {
		attributes.push_back(MTP_documentAttributeVideo(
			MTP_flags(MTPDdocumentAttributeVideo::Flag::f_nosound),
			MTP_double(_videoDuration / 1000.),
			MTP_int(size.width()),
			MTP_int(size.height()),
			MTPint(), // preload_prefix_size
			MTPdouble(), // video_start_ts
			MTPstring(), // video_codec
			MTPVideoMessageDisplayMetadata())); // display_metadata
	} else {
		attributes.push_back(MTP_documentAttributeImageSize(
			MTP_int(size.width()),
			MTP_int(size.height())));
	}

	const auto media = MTP_inputMediaUploadedDocument(
		MTP_flags(0),
		file,
		MTPInputFile(),
		MTP_string(_mimeType.isEmpty()
			? (video ? "video/webm" : "image/webp")
			: _mimeType),
		MTP_vector<MTPDocumentAttribute>(std::move(attributes)),
		MTP_vector<MTPInputDocument>(),
		MTPInputPhoto(),
		MTP_int(0),
		MTP_int(0));

	auto request = MTPmessages_UploadMedia(
		MTP_flags(0),
		MTPstring(),
		MTP_inputPeerSelf(),
		media);
	auto pending = _api.request(std::move(request));
	_requestId = pending.done([=, this](const MTPMessageMedia &result) {
		_requestId = 0;
		const auto document = (result.type() == mtpc_messageMediaDocument)
			? result.c_messageMediaDocument().vdocument()
			: nullptr;
		if (document && document->type() == mtpc_document) {
			const auto &data = document->c_document();
			const auto done = std::move(_done);
			cancel();
			const auto input = MTP_inputDocument(
				data.vid(),
				data.vaccess_hash(),
				data.vfile_reference());
			done(input);
		} else {
			uploadFailed();
		}
	}).fail([=, this](const MTP::Error &error) {
		_requestId = 0;
		const auto fail = std::move(_fail);
		const auto type = error.type();
		cancel();
		if (fail) {
			fail(type);
		}
	}).handleFloodErrors().send();
}

} // namespace Api
