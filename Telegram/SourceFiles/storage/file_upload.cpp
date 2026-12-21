/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/file_upload.h"

#include "api/api_editing.h"
#include "api/api_send_progress.h"
#include "apiwrap.h"
#include "boxes/abstract_box.h"
#include "boxes/premium_limits_box.h"
#include "core/application.h"
#include "core/file_location.h"
#include "core/mime_type.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "editor/video/video_editor_common.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/file_download.h"
#include "storage/file_upload_prepare.h"
#include "storage/file_upload_secret.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "storage/storage_folder_archive.h"
#include "ui/image/image_location_factory.h"
#include "ui/text/format_values.h"
#include "ui/toast/toast.h"

#include <QtCore/QFileInfo>

namespace Storage {
namespace {

// max 1mb uploaded at the same time in each session
constexpr auto kMaxUploadPerSession = 1024 * 1024;

constexpr auto kDocumentMaxPartsCountDefault = 4000;

// 32kb for tiny document ( < 1mb )
constexpr auto kDocumentUploadPartSize0 = 32 * 1024;

// 64kb for little document ( <= 32mb )
constexpr auto kDocumentUploadPartSize1 = 64 * 1024;

// 128kb for small document ( <= 375mb )
constexpr auto kDocumentUploadPartSize2 = 128 * 1024;

// 256kb for medium document ( <= 750mb )
constexpr auto kDocumentUploadPartSize3 = 256 * 1024;

// 512kb for large document ( <= 1500mb )
constexpr auto kDocumentUploadPartSize4 = 512 * 1024;

// One part each half second, if not uploaded faster.
constexpr auto kUploadRequestInterval = crl::time(250);

// How much time without upload causes additional session kill.
constexpr auto kKillSessionTimeout = 15 * crl::time(1000);

// How much wait after session kill before killing another one.
constexpr auto kWaitForNormalizeTimeout = 8 * crl::time(1000);

constexpr auto kMaxSessionsCount = 8;
constexpr auto kFastRequestThreshold = 1 * crl::time(1000);
constexpr auto kSlowRequestThreshold = 8 * crl::time(1000);

// Request is 'fast' if it was done in less than 1s and
// (it-s size + queued before size) >= 512kb.
constexpr auto kAcceptAsFastIfTotalAtLeast = 512 * 1024;

[[nodiscard]] const char *ThumbnailFormat(const QString &mime) {
	return Core::IsMimeSticker(mime) ? "WEBP" : "JPG";
}

[[nodiscard]] int64 BigFileThreshold(
		const std::shared_ptr<FilePrepareResult> &file) {
	return file->bigFileThresholdOverride
		? file->bigFileThresholdOverride
		: kUseBigFilesFrom;
}

} // namespace

struct Uploader::Entry {
	Entry(FullMsgId itemId, const std::shared_ptr<FilePrepareResult> &file);

	void setDocSize(int64 size);
	bool setPartSize(int partSize);

	// const, but non-const for the move-assignment in the
	FullMsgId itemId;
	std::shared_ptr<FilePrepareResult> file;
	not_null<std::vector<QByteArray>*> parts;
	uint64 partsOfId = 0;

	int64 sentSize = 0;
	ushort partsSent = 0;
	ushort partsWaiting = 0;

	HashMd5 md5Hash;

	std::unique_ptr<QFile> docFile;
	std::optional<QByteArray> encryptedPart;
	bool readingPart = false;
	int64 docSize = 0;
	int64 docSentSize = 0;
	int docPartSize = 0;
	ushort docPartsSent = 0;
	ushort docPartsCount = 0;
	ushort docPartsWaiting = 0;
	bool preparing = false;
	std::shared_ptr<std::atomic<bool>> cancelPreparing;

};

struct Uploader::Request {
	FullMsgId itemId;
	crl::time sent = 0;
	QByteArray bytes;
	int queued = 0;
	int partIndex = -1;
	uchar dcIndex = 0;
	bool docPart = false;
	bool nonPremiumDelayed = false;
	bool floodDelayed = false;
};

Uploader::Entry::Entry(
	FullMsgId itemId,
	const std::shared_ptr<FilePrepareResult> &file)
: itemId(itemId)
, file(file)
, parts((file->type == SendMediaType::Photo
	|| file->type == SendMediaType::Secure
	|| file->type == SendMediaType::SecondaryFile)
		? &file->fileparts
		: &file->thumbparts)
, partsOfId((file->type == SendMediaType::Photo
	|| file->type == SendMediaType::Secure
	|| file->type == SendMediaType::SecondaryFile)
		? file->id
		: file->thumbId) {
	if (file->type == SendMediaType::File
		|| file->type == SendMediaType::ThemeFile
		|| file->type == SendMediaType::Audio
		|| file->type == SendMediaType::Round) {
		setDocSize(file->filesize);
		if (file->secretUpload) {
			docPartsSent = ushort(
				file->secretUpload->resumedParts(docPartSize, docPartsCount));
			docSentSize = std::min(
				docSize,
				int64(docPartsSent) * docPartSize);
		}
	} else if (file->type == SendMediaType::Photo
		&& file->secretUpload
		&& !parts->empty()) {
		partsSent = ushort(file->secretUpload->resumedParts(
			int(parts->front().size()),
			int(parts->size())));
		sentSize = std::min(
			file->partssize,
			int64(partsSent) * parts->front().size());
	}
}

void Uploader::Entry::setDocSize(int64 size) {
	docSize = size;
	constexpr auto limit0 = 1024 * 1024;
	constexpr auto limit1 = 32 * limit0;
	if (docSize >= limit0 || !setPartSize(kDocumentUploadPartSize0)) {
		if (docSize > limit1 || !setPartSize(kDocumentUploadPartSize1)) {
			if (!setPartSize(kDocumentUploadPartSize2)) {
				if (!setPartSize(kDocumentUploadPartSize3)) {
					setPartSize(kDocumentUploadPartSize4);
				}
			}
		}
	}
}

bool Uploader::Entry::setPartSize(int partSize) {
	docPartSize = partSize;
	docPartsCount = (docSize + docPartSize - 1) / docPartSize;
	return (docPartsCount <= kDocumentMaxPartsCountDefault);
}

Uploader::Uploader(not_null<ApiWrap*> api)
: _api(api)
, _nextTimer([=] { maybeSend(); })
, _stopSessionsTimer([=] { stopSessions(); }) {
	const auto session = &_api->session();
	photoReady(
	) | rpl::on_next([=](UploadedMedia &&data) {
		if (data.edit) {
			const auto item = session->data().message(data.fullId);
			Api::EditMessageWithUploadedPhoto(
				item,
				std::move(data.info),
				data.options);
		} else {
			_api->sendUploadedPhoto(
				data.fullId,
				std::move(data.info),
				data.options);
		}
	}, _lifetime);

	documentReady(
	) | rpl::on_next([=](UploadedMedia &&data) {
		if (data.edit) {
			const auto item = session->data().message(data.fullId);
			Api::EditMessageWithUploadedDocument(
				item,
				std::move(data.info),
				data.options);
		} else {
			_api->sendUploadedDocument(
				data.fullId,
				std::move(data.info),
				data.options);
		}
	}, _lifetime);

	photoProgress(
	) | rpl::on_next([=](const FullMsgId &fullId) {
		processPhotoProgress(fullId);
	}, _lifetime);

	photoFailed(
	) | rpl::on_next([=](const FullMsgId &fullId) {
		processPhotoFailed(fullId);
	}, _lifetime);

	documentProgress(
	) | rpl::on_next([=](const FullMsgId &fullId) {
		processDocumentProgress(fullId);
	}, _lifetime);

	documentFailed(
	) | rpl::on_next([=](const FullMsgId &fullId) {
		processDocumentFailed(fullId);
	}, _lifetime);

	_api->instance().nonPremiumDelayedRequests(
	) | rpl::on_next([=](mtpRequestId id) {
		const auto i = _requests.find(id);
		if (i != end(_requests)) {
			i->second.nonPremiumDelayed = true;
		}
	}, _lifetime);

	_api->instance().floodDelayedRequests(
	) | rpl::on_next([=](mtpRequestId id) {
		const auto i = _requests.find(id);
		if (i != end(_requests)) {
			i->second.floodDelayed = true;
		}
	}, _lifetime);
}

void Uploader::processPhotoProgress(FullMsgId itemId) {
	if (const auto item = session().data().message(itemId)) {
		sendProgressUpdate(item, Api::SendProgressType::UploadPhoto);
	}
}

void Uploader::processDocumentProgress(FullMsgId itemId) {
	if (const auto item = session().data().message(itemId)) {
		const auto media = item->media();
		const auto document = media ? media->document() : nullptr;
		const auto sendAction = (document && document->isVoiceMessage())
			? Api::SendProgressType::UploadVoice
			: (document && document->isVideoMessage())
			? Api::SendProgressType::UploadRound
			: Api::SendProgressType::UploadFile;
		const auto progress = (document && document->uploading())
			? ((document->uploadingData->offset * 100)
				/ document->uploadingData->size)
			: 0;
		sendProgressUpdate(item, sendAction, progress);
	}
}

void Uploader::processPhotoFailed(FullMsgId itemId) {
	if (peerIsSecretChat(itemId.peer)) {
		session().secretChats().uploadFinished(itemId);
		return;
	}
	if (const auto item = session().data().message(itemId)) {
		sendProgressUpdate(item, Api::SendProgressType::UploadPhoto, -1);
	}
}

void Uploader::processDocumentFailed(FullMsgId itemId) {
	if (peerIsSecretChat(itemId.peer)) {
		session().secretChats().uploadFinished(itemId);
		return;
	}
	if (const auto item = session().data().message(itemId)) {
		const auto media = item->media();
		const auto document = media ? media->document() : nullptr;
		const auto sendAction = (document && document->isVoiceMessage())
			? Api::SendProgressType::UploadVoice
			: (document && document->isVideoMessage())
			? Api::SendProgressType::UploadRound
			: Api::SendProgressType::UploadFile;
		sendProgressUpdate(item, sendAction, -1);
	}
}

void Uploader::sendProgressUpdate(
		not_null<HistoryItem*> item,
		Api::SendProgressType type,
		int progress) {
	const auto history = item->history();
	if (!item->isEphemeral()) {
		auto &manager = _api->session().sendProgressManager();
		manager.update(history, type, progress);
		if (const auto replyTo = item->replyToTop()) {
			if (history->peer->isMegagroup()) {
				manager.update(history, replyTo, type, progress);
			}
		} else if (history->isForum()) {
			manager.update(history, item->topicRootId(), type, progress);
		}
	}
	_api->session().data().requestItemRepaint(item);
}

Uploader::~Uploader() {
	clear();
}

Main::Session &Uploader::session() const {
	return _api->session();
}

FullMsgId Uploader::currentUploadId() const {
	return _queue.empty() ? FullMsgId() : _queue.front().itemId;
}

void Uploader::upload(
		FullMsgId itemId,
		const std::shared_ptr<FilePrepareResult> &file) {
	auto preparing = false;
	const auto secret = peerIsSecretChat(itemId.peer);
	const auto secretChatId = secret
		? peerToSecretChat(itemId.peer)
		: SecretChatId();
	if (file->type == SendMediaType::Photo) {
		const auto photo = session().data().processPhoto(
			file->photo,
			file->photoThumbs,
			secretChatId);
		photo->uploadingData = std::make_unique<Data::UploadState>(
			file->partssize);
	} else if (file->type == SendMediaType::File
		|| file->type == SendMediaType::ThemeFile
		|| file->type == SendMediaType::Audio
		|| file->type == SendMediaType::Round) {
		const auto document = file->thumb.isNull()
			? session().data().processDocument(
				file->document,
				nullptr,
				secretChatId)
			: session().data().processDocument(
				file->document,
				Images::FromImageInMemory(
					file->thumb,
					ThumbnailFormat(file->filemime),
					file->thumbbytes),
				secretChatId);
		document->uploadingData = std::make_unique<Data::UploadState>(
			document->size);
		if (secret
			&& file->secretUpload
			&& file->secretUpload->playbackSize()) {
			auto view = document->createMediaView();
			view->setBytes(file->secretUpload->takePlaybackBytes());
			document->uploadingData->playbackPreview = std::move(view);
		}
		preparing = NeedsUploadPreparation(*file);
		if (preparing) {
			document->uploadingData->preparing = true;
		}
		if (const auto active = document->activeMediaView()) {
			if (!file->goodThumbnail.isNull()) {
				active->setGoodThumbnail(std::move(file->goodThumbnail));
			}
			if (!file->thumb.isNull()) {
				active->setThumbnail(file->thumb);
			}
		}
		if (!secret && !file->goodThumbnailBytes.isEmpty()) {
			if (const auto cache = document->owner().cacheFor(
				document)) {
				auto &thumbnail = file->goodThumbnailBytes;
				cache->putIfEmpty(
					document->goodThumbnailCacheKey(),
					Storage::Cache::Database::TaggedValue(
						std::move(thumbnail),
						Data::kImageCacheTag));
			}
		}
		const auto wallpaper = (file->type == SendMediaType::ThemeFile)
			&& document->isImage();
		if (wallpaper) {
			document->forceToCache(true);
			document->setDataAndCache(file->content, Data::kImageCacheTag);
		} else if (!secret && !preparing && !file->content.isEmpty()) {
			document->setDataAndCache(file->content);
		}
		if (!preparing
			&& !file->filepath.isEmpty()
			&& !file->temporaryPath) {
			document->setLocation(Core::FileLocation(file->filepath));
		} else if (!preparing
			&& !secret
			&& !file->content.isEmpty()
			&& !wallpaper
			&& !document->saveToCache()
			&& !document->forbidsFileSave()
			&& !document->useStreamingLoader()
			&& Core::App().canSaveFileWithoutAskingForPath()) {
			const auto path = DocumentFileNameForSave(document);
			if (!path.isEmpty()) {
				auto f = QFile(path);
				if (f.open(QIODevice::WriteOnly)
					&& f.write(file->content) == file->content.size()) {
					f.close();
					document->setLocation(Core::FileLocation(path));
					session().local().writeFileLocation(
						document->mediaKey(),
						Core::FileLocation(path));
				}
			}
		}
		if (file->videoCover) {
			session().data().processPhoto(
				file->videoCover->photo,
				file->videoCover->photoThumbs);
		}
	}
	_queue.push_back({ itemId, file });
	if (const auto &entry = _queue.back(); secret && file->secretUpload) {
		if (entry.sentSize > 0) {
			session().data().secretPhoto(file->id)->uploadingData->offset
				= entry.sentSize;
		} else if (entry.docSentSize > 0) {
			const auto document = session().data().secretDocument(file->id);
			auto &state = *document->uploadingData;
			state.offset = std::min(state.size, entry.docSentSize);
		}
	}
	if (preparing) {
		_queue.back().preparing = true;
		startTranscode(itemId);
	} else if (!_nextTimer.isActive()) {
		maybeSend();
	}
}

void Uploader::startTranscode(FullMsgId itemId) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	Assert(i != end(_queue));
	auto &queue = i->file->archive ? _archiveQueue : _transcodeQueue;
	queue.list.push_back(itemId);
	maybeStartTranscode(queue);
}

void Uploader::maybeStartTranscode() {
	maybeStartTranscode(_transcodeQueue);
	maybeStartTranscode(_archiveQueue);
}

void Uploader::maybeStartTranscode(PrepareQueue &queue) {
	if (queue.running) {
		return;
	}
	while (!queue.list.empty()) {
		const auto itemId = queue.list.front();
		queue.list.pop_front();
		const auto i = ranges::find(_queue, itemId, &Entry::itemId);
		if (i == end(_queue) || !i->preparing) {
			continue;
		}
		queue.running = true;
		runTranscode(itemId);
		return;
	}
}

void Uploader::runTranscode(FullMsgId itemId) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	Assert(i != end(_queue));
	auto &entry = *i;
	const auto file = entry.file;
	const auto archiveWork = (file->archive != nullptr);
	const auto archiveLimit = session().premium()
		? kFileSizePremiumLimit
		: kFileSizeLimit;
	const auto cancel = std::make_shared<std::atomic<bool>>(false);
	entry.cancelPreparing = cancel;
	crl::async([
		=,
		weak = base::make_weak(this)]() mutable {
		auto lastReported = -1.;
		const auto progress = [&](float64 value) {
			if (value - lastReported >= 0.01 || value >= 1.) {
				lastReported = value;
				crl::on_main(weak, [=] {
					updatePrepareProgress(itemId, value);
				});
			}
			return !cancel->load();
		};
		auto prepared = PrepareUploadContent(*file, archiveLimit, progress);
		auto bytes = std::move(prepared.bytes);
		const auto path = std::move(prepared.path);
		const auto archiveStatus = prepared.status;
		const auto archiveSize = prepared.size;
		crl::on_main([=, bytes = std::move(bytes)]() mutable {
			const auto strong = weak.get();
			if (!strong) {
				if (!path.isEmpty()) {
					QFile::remove(path);
				}
				return;
			}
			auto &prepareQueue = archiveWork
				? strong->_archiveQueue
				: strong->_transcodeQueue;
			prepareQueue.running = false;
			using Status = ArchiveWriteResult::Status;
			if (cancel->load() || archiveStatus == Status::Cancelled) {
				if (!path.isEmpty()) {
					QFile::remove(path);
				}
			} else if (archiveStatus != Status::Done) {
				if (archiveStatus == Status::TooLarge) {
					Ui::show(
						Box(
							FileSizeLimitBox,
							&strong->session(),
							uint64(archiveSize),
							nullptr),
						Ui::LayerOption::KeepOther);
				} else {
					Ui::Toast::Show(tr::lng_folder_archive_failed(tr::now));
				}
				strong->failed(itemId);
			} else {
				strong->finishTranscode(itemId, std::move(bytes), path);
			}
			strong->maybeStartTranscode();
		});
	});
}

void Uploader::updatePrepareProgress(FullMsgId itemId, float64 progress) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i == end(_queue) || !i->preparing) {
		return;
	}
	const auto document = session().data().document(i->file->id);
	if (document->uploadingData) {
		document->uploadingData->prepareProgress = progress;
	}
	_documentProgress.fire_copy(itemId);
}

void Uploader::finishTranscode(
		FullMsgId itemId,
		QByteArray bytes,
		const QString &path) {
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i == end(_queue) || !i->preparing) {
		if (!path.isEmpty()) {
			QFile::remove(path);
		}
		return;
	}
	auto &entry = *i;
	const auto file = entry.file;
	const auto document = session().data().document(file->id);
	const auto size = !path.isEmpty()
		? int64(QFileInfo(path).size())
		: int64(bytes.size());
	if (file->videoSource && !path.isEmpty()) {
		if (document->isGifv() && size > Editor::kMaxGifSize) {
			QFile::remove(path);
			const auto text = tr::lng_video_editor_gif_too_large(
				tr::now,
				lt_size,
				Ui::FormatSizeText(Editor::kMaxGifSize));
			Ui::Toast::Show(text);
			failed(itemId);
			return;
		}
		const auto limit = session().premium()
			? kFileSizePremiumLimit
			: kFileSizeLimit;
		if (size > limit) {
			QFile::remove(path);
			Ui::show(
				Box(
					FileSizeLimitBox,
					&session(),
					uint64(size),
					nullptr),
				Ui::LayerOption::KeepOther);
			failed(itemId);
			return;
		}
	}
	if (!path.isEmpty()) {
		file->content = QByteArray();
		file->filepath = path;
		file->transcodedTempPath = path;
		document->setLocation(Core::FileLocation(path));
	} else if (!bytes.isEmpty()) {
		file->content = bytes;
		file->filepath = QString();
		document->setDataAndCache(bytes);
	}
	if (size <= 0) {
		failed(itemId);
		return;
	}
	file->filesize = size;
	document->size = size;
	if (document->uploadingData) {
		document->uploadingData->size = size;
		document->uploadingData->offset = 0;
		document->uploadingData->preparing = false;
		document->uploadingData->prepareProgress = 1.;
	}

	entry.preparing = false;
	entry.cancelPreparing = nullptr;
	entry.setDocSize(size);

	_documentProgress.fire_copy(itemId);
	if (!_nextTimer.isActive()) {
		maybeSend();
	}
}

void Uploader::failed(FullMsgId itemId) {
	_pausedItems.remove(itemId);
	if (_pausedId == itemId) {
		_pausedId = FullMsgId();
	}
	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	if (i != end(_queue)) {
		if (i->cancelPreparing) {
			i->cancelPreparing->store(true);
		}
		if (i->file && i->file->secretUpload) {
			i->file->secretUpload->clearResume();
		}
		const auto entry = std::move(*i);
		_queue.erase(i);
		notifyFailed(entry);
	} else if (const auto coverId = _videoIdToCoverId.take(itemId)) {
		if (const auto video = _videoWaitingCover.take(*coverId)) {
			const auto document = session().data().document(video->id);
			if (document->uploading()) {
				document->uploadingData->preparing = false;
				document->status = FileUploadFailed;
			}
			_documentFailed.fire_copy(video->fullId);
		}
		failed(*coverId);
	} else if (const auto video = _videoWaitingCover.take(itemId)) {
		_videoIdToCoverId.remove(video->fullId);
		const auto document = session().data().document(video->id);
		if (document->uploading()) {
			document->uploadingData->preparing = false;
			document->status = FileUploadFailed;
		}
		_documentFailed.fire_copy(video->fullId);
	}
	cancelRequests(itemId);
	maybeFinishFront();

	crl::on_main(this, [=] {
		maybeSend();
	});
}

void Uploader::notifyFailed(const Entry &entry) {
	const auto type = entry.file->type;
	if (type == SendMediaType::Photo) {
		_photoFailed.fire_copy(entry.itemId);
	} else if (type == SendMediaType::File
		|| type == SendMediaType::ThemeFile
		|| type == SendMediaType::Audio
		|| type == SendMediaType::Round) {
		const auto document = peerIsSecretChat(entry.itemId.peer)
			? session().data().secretDocument(entry.file->id)
			: session().data().document(entry.file->id);
		if (document->uploading()) {
			document->uploadingData->preparing = false;
			document->uploadingData->playbackPreview = nullptr;
			document->status = FileUploadFailed;
		}
		_documentFailed.fire_copy(entry.itemId);
	} else if (type == SendMediaType::SecondaryFile) {
		_secondaryFileFailed.fire_copy(entry.itemId);
	} else if (type == SendMediaType::Secure) {
		_secureFailed.fire_copy(entry.itemId);
	} else {
		Unexpected("Type in Uploader::failed.");
	}
}

void Uploader::stopSessions() {
	if (ranges::any_of(_sentPerDcIndex, rpl::mappers::_1 != 0)) {
		_stopSessionsTimer.callOnce(kKillSessionTimeout);
	} else {
		for (auto i = 0; i != int(_sentPerDcIndex.size()); ++i) {
			_api->instance().killSessionsByShift(MTP::kBaseUploadDcShift + i);
		}
		_sentPerDcIndex.clear();
		_activeDcIndicesCount = 0;
		_dcIndicesWithFastRequests.clear();
	}
}

QByteArray Uploader::readDocPart(not_null<Entry*> entry) {
	const auto checked = [&](QByteArray result) {
		if ((entry->file->type == SendMediaType::File
			|| entry->file->type == SendMediaType::ThemeFile
			|| entry->file->type == SendMediaType::Audio
			|| entry->file->type == SendMediaType::Round)
			&& entry->docSize <= BigFileThreshold(entry->file)) {
			entry->md5Hash.feed(result.data(), result.size());
		}
		if (result.isEmpty()
			|| (result.size() > entry->docPartSize)
			|| ((result.size() < entry->docPartSize
				&& entry->docPartsSent + 1 != entry->docPartsCount))) {
			return QByteArray();
		}
		return result;
	};
	if (entry->encryptedPart) {
		return checked(std::move(*base::take(entry->encryptedPart)));
	}
	const auto &content = entry->file->content;
	if (!content.isEmpty()) {
		const auto offset = entry->docPartsSent * entry->docPartSize;
		return checked(content.mid(offset, entry->docPartSize));
	} else if (peerIsSecretChat(entry->itemId.peer)) {
		return {};
	} else if (!entry->docFile) {
		const auto filepath = entry->file->filepath;
		entry->docFile = std::make_unique<QFile>(filepath);
		if (!entry->docFile->open(QIODevice::ReadOnly)) {
			return QByteArray();
		}
	}
	return checked(entry->docFile->read(entry->docPartSize));
}

bool Uploader::canAddDcIndex() const {
	const auto count = _activeDcIndicesCount;
	return (count < kMaxSessionsCount)
		&& (count == int(_sentPerDcIndex.size()))
		&& (count == int(_dcIndicesWithFastRequests.size()));
}

std::optional<uchar> Uploader::chooseDcIndexForNextRequest(
		const base::flat_set<uchar> &used) {
	for (auto i = 0; i != _activeDcIndicesCount; ++i) {
		if (!_sentPerDcIndex[i] && !used.contains(i)) {
			return i;
		}
	}
	if (canAddDcIndex()) {
		const auto result = _activeDcIndicesCount++;
		_sentPerDcIndex.push_back(0);
		_dcIndicesWithFastRequests.clear();
		_latestDcIndexAdded = crl::now();

		DEBUG_LOG(("Uploader: Added dc index %1.").arg(result));
		return result;
	}
	auto result = std::optional<int>();
	for (auto i = 0; i != _activeDcIndicesCount; ++i) {
		if (!used.contains(i)
			&& (!result.has_value()
				|| _sentPerDcIndex[i] < _sentPerDcIndex[*result])) {
			result = i;
		}
	}
	return result;
}

Uploader::Entry *Uploader::chooseEntryForNextRequest() {
	for (auto i = begin(_queue); i != end(_queue); ++i) {
		if (i->preparing
			|| i->readingPart
			|| _pausedItems.contains(i->itemId)) {
			continue;
		}
		if (i->file->secretUpload
			&& i->file->content.isEmpty()
			&& !i->encryptedPart
			&& i->docPartsSent < i->docPartsCount) {
			readSecretPart(&*i);
			continue;
		}
		if (i->partsSent < i->parts->size()
			|| i->docPartsSent < i->docPartsCount) {
			return &*i;
		}
	}
	return nullptr;
}

void Uploader::readSecretPart(not_null<Entry*> entry) {
	Expects(peerIsSecretChat(entry->itemId.peer));

	const auto id = entry->itemId;
	const auto part = entry->docPartsSent;
	const auto source = entry->file->secretUpload;
	entry->readingPart = true;
	source->readPart(
		int64(part) * entry->docPartSize,
		entry->docPartSize,
		[weak = base::make_weak(this), id, part, source](QByteArray bytes) {
			if (!weak) {
				return;
			}
			const auto i = ranges::find(weak->_queue, id, &Entry::itemId);
			if (i == end(weak->_queue)
				|| i->file->secretUpload != source
				|| !i->readingPart
				|| i->docPartsSent != part) {
				return;
			}
			i->readingPart = false;
			i->encryptedPart = std::move(bytes);
			weak->maybeSend();
		});
}

auto Uploader::sendPart(not_null<Entry*> entry, uchar dcIndex)
-> SendResult {
	return (entry->partsSent < entry->parts->size())
		? sendSlicedPart(entry, dcIndex)
		: sendDocPart(entry, dcIndex);
}

template <typename Prepared>
void Uploader::sendPreparedRequest(Prepared &&prepared, Request &&request) {
	auto &sentInSession = _sentPerDcIndex[request.dcIndex];
	const auto queued = sentInSession;
	sentInSession += int(request.bytes.size());

	const auto requestId = _api->request(
		std::move(prepared)
	).done([=](const MTPBool &result, mtpRequestId requestId) {
		partLoaded(result, requestId);
	}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
		partFailed(error, requestId);
	}).toDC(MTP::uploadDcId(request.dcIndex)).send();

	request.sent = crl::now();
	request.queued = queued;
	_requests.emplace(requestId, std::move(request));
}

auto Uploader::sendDocPart(not_null<Entry*> entry, uchar dcIndex)
-> SendResult {
	const auto itemId = entry->itemId;
	const auto alreadySent = _sentPerDcIndex[dcIndex];
	const auto willProbablyBeSent = entry->docPartSize;
	if (alreadySent + willProbablyBeSent > kMaxUploadPerSession) {
		return SendResult::DcIndexFull;
	}

	Assert(entry->docPartsSent < entry->docPartsCount);

	const auto partBytes = readDocPart(entry);
	if (partBytes.isEmpty()) {
		failed(itemId);
		return SendResult::Failed;
	}
	const auto part = entry->docPartsSent++;
	++entry->docPartsWaiting;

	const auto send = [&](auto &&request) {
		sendPreparedRequest(std::move(request), {
			.itemId = itemId,
			.bytes = partBytes,
			.partIndex = int(part),
			.dcIndex = dcIndex,
			.docPart = true,
		});
	};
	if (entry->docSize > BigFileThreshold(entry->file)) {
		send(MTPupload_SaveBigFilePart(
			MTP_long(entry->file->id),
			MTP_int(part),
			MTP_int(entry->docPartsCount),
			MTP_bytes(partBytes)
		));
	} else {
		send(MTPupload_SaveFilePart(
			MTP_long(entry->file->id),
			MTP_int(part),
			MTP_bytes(partBytes)
		));
	}
	return SendResult::Success;
}

auto Uploader::sendSlicedPart(not_null<Entry*> entry, uchar dcIndex)
-> SendResult {
	const auto itemId = entry->itemId;
	const auto alreadySent = _sentPerDcIndex[dcIndex];
	const auto willBeSent = entry->parts->at(entry->partsSent).size();
	if (alreadySent + willBeSent >= kMaxUploadPerSession) {
		return SendResult::DcIndexFull;
	}

	++entry->partsWaiting;
	const auto index = entry->partsSent++;
	const auto partBytes = entry->parts->at(index);
	sendPreparedRequest(MTPupload_SaveFilePart(
		MTP_long(entry->partsOfId),
		MTP_int(index),
		MTP_bytes(partBytes)
	), {
		.itemId = itemId,
		.bytes = partBytes,
		.partIndex = int(index),
		.dcIndex = dcIndex,
	});
	return SendResult::Success;
}

void Uploader::maybeSend() {
	const auto stopping = _stopSessionsTimer.isActive();
	if (_queue.empty()) {
		if (!stopping) {
			_stopSessionsTimer.callOnce(kKillSessionTimeout);
		}
		_pausedId = FullMsgId();
		_pausedItems.clear();
		return;
	} else if (_pausedId && !peerIsSecretChat(_pausedId.peer)) {
		return;
	} else if (stopping) {
		_stopSessionsTimer.cancel();
	}

	auto usedDcIndices = base::flat_set<uchar>();
	while (true) {
		const auto maybeDcIndex = chooseDcIndexForNextRequest(usedDcIndices);
		if (!maybeDcIndex.has_value()) {
			break;
		}
		const auto dcIndex = *maybeDcIndex;
		while (true) {
			const auto entry = chooseEntryForNextRequest();
			if (!entry) {
				return;
			}
			const auto result = sendPart(entry, dcIndex);
			if (result == SendResult::DcIndexFull) {
				return;
			} else if (result == SendResult::Success) {
				break;
			}
			// If this entry failed, we try the next one.
		}
		if (_sentPerDcIndex[dcIndex] >= kAcceptAsFastIfTotalAtLeast) {
			usedDcIndices.emplace(dcIndex);
		}
	}
	if (usedDcIndices.empty()) {
		_nextTimer.cancel();
	} else {
		_nextTimer.callOnce(kUploadRequestInterval);
	}
}

void Uploader::cancel(FullMsgId itemId) {
	failed(itemId);
}

void Uploader::cancelAll() {
	while (!_queue.empty()) {
		failed(_queue.front().itemId);
	}
	clear();
	_pausedItems.clear();
	unpause();
}

void Uploader::pause(FullMsgId itemId) {
	_pausedId = itemId;
	if (peerIsSecretChat(itemId.peer)) {
		_pausedItems.emplace(itemId);
		const auto i = ranges::find(_queue, itemId, &Entry::itemId);
		if (i != end(_queue) && i->file->secretUpload) {
			i->file->secretUpload->flushResume();
		}
	}
}

void Uploader::unpause(FullMsgId itemId) {
	const auto removed = _pausedItems.remove(itemId);
	if (_pausedId == itemId) {
		_pausedId = FullMsgId();
	}
	if (removed || !_pausedId) {
		maybeSend();
	}
}

bool Uploader::isPaused(FullMsgId itemId) const {
	return _pausedItems.contains(itemId) || (_pausedId == itemId);
}

void Uploader::unpause() {
	if (_pausedId) {
		_pausedItems.remove(_pausedId);
		_pausedId = FullMsgId();
	}
	maybeSend();
}

void Uploader::cancelRequests(FullMsgId itemId) {
	auto cancelled = std::vector<mtpRequestId>();
	for (const auto &[requestId, request] : _requests) {
		if (request.itemId == itemId) {
			cancelled.push_back(requestId);
		}
	}
	for (const auto requestId : cancelled) {
		// cancel before finishRequest() may kill the session
		_api->request(requestId).cancel();
		finishRequest(requestId);
	}
}

void Uploader::cancelAllRequests() {
	for (const auto &[requestId, request] : base::take(_requests)) {
		_api->request(requestId).cancel();
	}
	ranges::fill(_sentPerDcIndex, 0);
}

void Uploader::clear() {
	for (auto &entry : _queue) {
		if (entry.cancelPreparing) {
			entry.cancelPreparing->store(true);
		}
	}
	_transcodeQueue.list.clear();
	_archiveQueue.list.clear();
	_pausedItems.clear();
	_queue.clear();
	cancelAllRequests();
	stopSessions();
	_stopSessionsTimer.cancel();
}

Uploader::Request Uploader::finishRequest(mtpRequestId requestId) {
	const auto taken = _requests.take(requestId);
	Assert(taken.has_value());

	const auto dcIndex = int(taken->dcIndex);
	_sentPerDcIndex[dcIndex] -= int(taken->bytes.size());
	if (dcIndex >= _activeDcIndicesCount && !_sentPerDcIndex[dcIndex]) {
		retireDcIndex(dcIndex);
	}
	return *taken;
}

void Uploader::classifyRequest(const Request &request) {
	if (request.floodDelayed) {
		DEBUG_LOG(("Uploader: Flood-delayed request, no verdict."));
		return;
	} else if (request.dcIndex >= _activeDcIndicesCount) {
		return;
	}
	const auto now = crl::now();
	const auto duration = now - request.sent;
	const auto fast = (duration < kFastRequestThreshold);
	const auto slowish = !fast;
	const auto slow = (duration >= kSlowRequestThreshold);

	if (slowish) {
		_dcIndicesWithFastRequests.clear();
		if (slow) {
			const auto elapsed = (now - _latestDcIndexRemoved);
			const auto remove = (elapsed >= kWaitForNormalizeTimeout);
			if (remove && _activeDcIndicesCount > 1) {
				DEBUG_LOG(("Uploader: Slow request, removing dc index."));
				removeDcIndex();
				_latestDcIndexRemoved = now;
			} else {
				DEBUG_LOG(("Uploader: Slow request, clear fast records."));
			}
		} else {
			DEBUG_LOG(("Uploader: Slow-ish request, clear fast records."));
		}
	} else if (request.sent > _latestDcIndexAdded
		&& (request.queued + int(request.bytes.size())
			>= kAcceptAsFastIfTotalAtLeast)) {
		if (_dcIndicesWithFastRequests.emplace(request.dcIndex).second) {
			DEBUG_LOG(("Uploader: Mark %1 of %2 as fast."
				).arg(request.dcIndex
				).arg(_activeDcIndicesCount));
		}
	}
}

void Uploader::partLoaded(const MTPBool &result, mtpRequestId requestId) {
	const auto request = finishRequest(requestId);

	const auto bytes = int(request.bytes.size());
	const auto itemId = request.itemId;

	if (mtpIsFalse(result)) { // failed to upload current file
		failed(itemId);
		return;
	}

	const auto i = ranges::find(_queue, itemId, &Entry::itemId);
	Assert(i != end(_queue));
	auto &entry = *i;

	classifyRequest(request);

	if (request.docPart) {
		--entry.docPartsWaiting;
		entry.docSentSize += bytes;
	} else {
		--entry.partsWaiting;
		entry.sentSize += bytes;
	}
	if (entry.file->secretUpload && request.partIndex >= 0) {
		const auto partSize = request.docPart
			? entry.docPartSize
			: (entry.parts->empty() ? 0 : int(entry.parts->front().size()));
		const auto totalParts = request.docPart
			? int(entry.docPartsCount)
			: int(entry.parts->size());
		entry.file->secretUpload->recordPartAcknowledged(
			request.partIndex,
			partSize,
			totalParts);
	}

	if (entry.file->type == SendMediaType::Photo) {
		const auto photo = peerIsSecretChat(itemId.peer)
			? session().data().secretPhoto(entry.file->id)
			: session().data().photo(entry.file->id);
		if (photo->uploading()) {
			photo->uploadingData->size = entry.file->partssize;
			photo->uploadingData->offset = entry.sentSize;
		}
		_photoProgress.fire_copy(itemId);
	} else if (entry.file->type == SendMediaType::File
		|| entry.file->type == SendMediaType::ThemeFile
		|| entry.file->type == SendMediaType::Audio
		|| entry.file->type == SendMediaType::Round) {
		const auto document = peerIsSecretChat(entry.itemId.peer)
			? session().data().secretDocument(entry.file->id)
			: session().data().document(entry.file->id);
		if (document->uploading()) {
			document->uploadingData->offset = std::min(
				document->uploadingData->size,
				entry.docSentSize);
		}
		_documentProgress.fire_copy(itemId);
	} else if (entry.file->type == SendMediaType::SecondaryFile) {
		_secondaryFileProgress.fire_copy({
			.fullId = itemId,
			.offset = entry.sentSize,
			.size = entry.file->partssize,
		});
	} else if (entry.file->type == SendMediaType::Secure) {
		_secureProgress.fire_copy({
			.fullId = itemId,
			.offset = entry.sentSize,
			.size = entry.file->partssize,
		});
	}
	if (request.nonPremiumDelayed) {
		_nonPremiumDelays.fire_copy(itemId);
	}

	if (!_queue.empty() && itemId == _queue.front().itemId) {
		maybeFinishFront();
	}
	maybeSend();
}

void Uploader::removeDcIndex() {
	Expects(_activeDcIndicesCount > 1);

	const auto dcIndex = --_activeDcIndicesCount;
	_dcIndicesWithFastRequests.remove(dcIndex);
	DEBUG_LOG(("Uploader: Removed dc index %1.").arg(dcIndex));
	if (!_sentPerDcIndex[dcIndex]) {
		retireDcIndex(dcIndex);
	}
}

void Uploader::retireDcIndex(int dcIndex) {
	Expects(dcIndex >= _activeDcIndicesCount);
	Expects(dcIndex < int(_sentPerDcIndex.size()));
	Expects(!_sentPerDcIndex[dcIndex]);

	_api->instance().killSessionsByShift(MTP::kBaseUploadDcShift + dcIndex);
	DEBUG_LOG(("Uploader: Retired dc index %1.").arg(dcIndex));
	while (int(_sentPerDcIndex.size()) > _activeDcIndicesCount
		&& !_sentPerDcIndex.back()) {
		_sentPerDcIndex.pop_back();
	}
}

void Uploader::maybeFinishFront() {
	while (!_queue.empty()) {
		const auto &entry = _queue.front();
		if (entry.partsSent >= entry.parts->size()
			&& entry.docPartsSent >= entry.docPartsCount
			&& !entry.partsWaiting
			&& !entry.docPartsWaiting) {
			finishFront();
		} else {
			break;
		}
	}
}

void Uploader::finishFront() {
	Expects(!_queue.empty());

	auto entry = std::move(_queue.front());
	_queue.erase(_queue.begin());
	_pausedItems.remove(entry.itemId);
	if (_pausedId == entry.itemId) {
		_pausedId = FullMsgId();
	}
	if (entry.file && entry.file->secretUpload) {
		entry.file->secretUpload->clearResume();
	}

	const auto options = entry.file
		? entry.file->to.options
		: Api::SendOptions();
	const auto edit = entry.file &&
		entry.file->to.replaceMediaOf;
	const auto attachedStickers = entry.file
		? entry.file->attachedStickers
		: std::vector<MTPInputDocument>();
	if (entry.file->type == SendMediaType::Photo) {
		auto photoFilename = entry.file->filename;
		if (!photoFilename.endsWith(u".jpg"_q, Qt::CaseInsensitive)) {
			// Server has some extensions checking for inputMediaUploadedPhoto,
			// so force the extension to be .jpg anyway. It doesn't matter,
			// because the filename from inputFile is not used anywhere.
			photoFilename += u".jpg"_q;
		}
		const auto md5 = entry.file->filemd5;
		const auto file = MTP_inputFile(
			MTP_long(entry.file->id),
			MTP_int(entry.parts->size()),
			MTP_string(photoFilename),
			MTP_bytes(md5));
		auto ready = UploadedMedia{
			.id = entry.file->id,
			.fullId = entry.itemId,
			.info = {
				.file = file,
				.attachedStickers = attachedStickers,
			},
			.options = options,
			.edit = edit,
		};
		const auto i = _videoWaitingCover.find(entry.itemId);
		if (i != end(_videoWaitingCover)) {
			uploadCoverAsPhoto(i->second.fullId, std::move(ready));
		} else {
			_photoReady.fire(std::move(ready));
		}
	} else if (entry.file->type == SendMediaType::SecondaryFile) {
		_secondaryFileReady.fire({
			.id = entry.file->id,
			.fullId = entry.itemId,
			.info = {
				.file = MTP_inputFile(
					MTP_long(entry.file->id),
					MTP_int(entry.parts->size()),
					MTP_string(entry.file->filename),
					MTP_bytes(entry.file->filemd5)),
			},
			.options = options,
		});
	} else if (entry.file->type == SendMediaType::File
		|| entry.file->type == SendMediaType::ThemeFile
		|| entry.file->type == SendMediaType::Audio
		|| entry.file->type == SendMediaType::Round) {
		QByteArray docMd5(32, Qt::Uninitialized);
		hashMd5Hex(entry.md5Hash.result(), docMd5.data());

		const auto file = (entry.docSize > BigFileThreshold(
			entry.file))
			? MTP_inputFileBig(
				MTP_long(entry.file->id),
				MTP_int(entry.docPartsCount),
				MTP_string(entry.file->filename))
			: MTP_inputFile(
				MTP_long(entry.file->id),
				MTP_int(entry.docPartsCount),
				MTP_string(entry.file->filename),
				MTP_bytes(docMd5));
		const auto thumb = [&]() -> std::optional<MTPInputFile> {
			if (entry.parts->empty()) {
				return std::nullopt;
			}
			const auto thumbFilename = entry.file->thumbname;
			const auto thumbMd5 = entry.file->thumbmd5;
			return MTP_inputFile(
				MTP_long(entry.file->thumbId),
				MTP_int(entry.parts->size()),
				MTP_string(thumbFilename),
				MTP_bytes(thumbMd5));
		}();
		auto ready = UploadedMedia{
			.id = entry.file->id,
			.fullId = entry.itemId,
			.info = {
				.file = file,
				.thumb = thumb,
				.attachedStickers = attachedStickers,
				.forceFile = entry.file->forceFile,
			},
			.options = options,
			.edit = edit,
		};
		if (entry.file->videoCover) {
			uploadVideoCover(std::move(ready), entry.file->videoCover);
		} else {
			_documentReady.fire(std::move(ready));
		}
	} else if (entry.file->type == SendMediaType::Secure) {
		_secureReady.fire({
			entry.itemId,
			entry.file->id,
			int(entry.parts->size()),
		});
	}
}

void Uploader::partFailed(const MTP::Error &error, mtpRequestId requestId) {
	const auto request = finishRequest(requestId);
	failed(request.itemId);
}

void Uploader::uploadVideoCover(
		UploadedMedia &&video,
		std::shared_ptr<FilePrepareResult> videoCover) {
	const auto coverId = FullMsgId(
		videoCover->to.peer,
		session().data().nextLocalMessageId());
	_videoIdToCoverId.emplace(video.fullId, coverId);
	_videoWaitingCover.emplace(coverId, std::move(video));

	upload(coverId, videoCover);
}

void Uploader::uploadCoverAsPhoto(
		FullMsgId videoId,
		UploadedMedia &&cover) {
	const auto coverId = cover.fullId;
	const auto refused = [=](const QString &error) {
		failed(coverId);
		_api->sendUploadedFail(videoId, error);
	};
	_api->request(MTPmessages_UploadMedia(
		MTP_flags(0),
		MTPstring(), // business_connection_id
		session().data().peer(videoId.peer)->input(),
		MTP_inputMediaUploadedPhoto(
			MTP_flags(0),
			cover.info.file,
			MTP_vector<MTPInputDocument>(0),
			MTP_int(0),
			MTPInputDocument()) // video
	)).done([=](const MTPMessageMedia &result) {
		result.match([&](const MTPDmessageMediaPhoto &data) {
			const auto photo = data.vphoto();
			if (!photo || photo->type() != mtpc_photo) {
				refused(u"MEDIA_EMPTY"_q);
				return;
			}
			const auto &fields = photo->c_photo();
			if (const auto coverId = _videoIdToCoverId.take(videoId)) {
				if (auto video = _videoWaitingCover.take(*coverId)) {
					video->info.videoCover = MTP_inputPhoto(
						fields.vid(),
						fields.vaccess_hash(),
						fields.vfile_reference());
					_documentReady.fire(std::move(*video));
				}
			}
		}, [&](const auto &) {
			refused(u"MEDIA_EMPTY"_q);
		});
	}).fail([=](const MTP::Error &error) {
		refused(error.type());
	}).send();
}

} // namespace Storage
