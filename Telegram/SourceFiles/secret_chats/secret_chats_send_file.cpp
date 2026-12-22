#include "secret_chats/secret_chats_send_file.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/history_item_helpers.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_forward.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_media.h"
#include "secret_chats/secret_chats_send_retry.h"
#include "secret_chats/secret_chats_upload_resume.h"
#include "storage/file_upload.h"
#include "storage/file_upload_prepare.h"
#include "storage/file_upload_secret.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "ui/text/text_utilities.h"
#include "ui/item_text_options.h"

#include <QtCore/QFileInfo>

namespace SecretChats {
struct UploadKey {
	FileSecret secret;

	~UploadKey() {
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
	}
};

namespace {

using Queue = Storage::SecretChatQueue;

constexpr auto kMaxActiveUploads = 32;

[[nodiscard]] size_t FileBytes(const FilePrepareResult &file) {
	auto size = size_t(file.content.size())
		+ (file.secretUpload ? file.secretUpload->playbackSize() : 0)
		+ size_t(file.thumbbytes.size())
		+ size_t(file.thumb.sizeInBytes())
		+ size_t(file.goodThumbnail.sizeInBytes())
		+ size_t(file.goodThumbnailBytes.size())
		+ size_t(file.caption.text.size()) * sizeof(QChar);
	for (const auto &part : file.fileparts) {
		size += part.size();
	}
	for (const auto &part : file.thumbparts) {
		size += part.size();
	}
	for (const auto &[id, thumb] : file.photoThumbs) {
		size += thumb.image.sizeInBytes() + thumb.bytes.size();
	}
	return size;
}

} // namespace

Task<> SendPreparedFile(
		not_null<Chat*> chat,
		std::shared_ptr<FilePrepareResult> file,
		uint64 groupedId,
		const FileSecret &secret,
		std::shared_ptr<ForwardStep> forward,
		Fn<bool()> valid,
		Fn<void()> failed) {
	const auto peer = chat->peer();
	const auto session = &peer->session();
	auto caption = TextWithEntities{
		file->caption.text,
		TextUtilities::ConvertTextTagsToEntities(file->caption.tags),
	};
	const auto prepareFlags = Ui::ItemTextOptions(
		session->data().history(peer),
		session->user()).flags;
	if (forward) {
		caption = forward->caption;
	} else {
		TextUtilities::PrepareForSending(caption, prepareFlags);
		TextUtilities::Trim(caption);
	}
	const auto media = BuildOutgoingMedia(*file, secret, caption.text);
	if (!media) {
		LOG(("SecretChats Error: could not build media for chat %1."
			).arg(peer->rawId()));
		co_return;
	}
	auto preview = MaterializedMedia();
	if (file->type == SendMediaType::Photo) {
		preview.photo = session->data().processPhoto(
			file->photo,
			file->photoThumbs,
			chat->id());
	} else {
		preview.document = session->data().processDocument(
			file->document,
			nullptr,
			chat->id());
	}

	file->videoCover.reset();
	const auto replyTo = (file->to.replyTo.messageId.peer == peer->id)
		? file->to.replyTo.messageId.msg
		: MsgId();
	const auto fingerprint = FileFingerprint(secret);
	const auto start = [=](not_null<Chat*> target) -> Task<bool> {
		if (!valid() || file->secretUpload->cancelled()) {
			co_return false;
		}
		const auto itemId = co_await target->sendFile(
			file->id,
			fingerprint,
			*media,
			caption,
			preview,
			groupedId,
			replyTo,
			int32(file->to.options.ttlSeconds),
			file->to.options.sendSilent(),
			forward);
		if (!itemId) {
			co_return false;
		}
		if (!valid() || file->secretUpload->cancelled()) {
			target->markUploadCancelled(itemId->msg.bare);
			co_await target->failUploadedFile(itemId->msg.bare);
			co_return false;
		}
		if (const auto created = base::take(file->messageCreated)) {
			created(itemId->msg);
		}
		auto &owner = target->peer()->session().secretChats();
		if (!owner.queueUpload(target, *itemId, file)) {
			target->markUploadCancelled(itemId->msg.bare);
			co_await target->failUploadedFile(itemId->msg.bare);
			failed();
		}
		co_return true;
	};
	const auto started = co_await start(chat);
	if (!started
		&& !forward
		&& valid()
		&& !file->secretUpload->cancelled()) {
		OfferFileSendRetry(chat, start);
	}
}

bool Instance::queueUpload(
		not_null<Chat*> chat,
		FullMsgId id,
		std::shared_ptr<FilePrepareResult> file) {
	if (!_uploadQueue) {
		_uploadQueue = std::make_unique<Queue>();
	}
	const auto start = [=, weak = base::make_weak(chat)]() -> Task<> {
		const auto available = _uploadReady;
		const auto wake = [available] {
			if (auto resume = base::take(*available)) {
				resume();
			}
		};
		while (weak
			&& weak->state().state == State::Ready
			&& weak->uploadPending(id.msg.bare)) {
			std::erase_if(_uploads, [](const auto &item) {
				return item.expired();
			});
			if (_uploads.size() < kMaxActiveUploads) {
				_uploads.push_back(file->secretUpload);
				_session->uploader().upload(id, file);
				break;
			}
			auto lifetime = rpl::lifetime();
			weak->peer()->flagsValue(
			) | rpl::skip(1) | rpl::on_next(wake, lifetime);
			co_await _uploadQueue->wait([&](FnMut<void()> done) {
				*available = std::move(done);
			});
		}
		_waitingUploads.remove(id);
	};
	if (!_uploadQueue->post(
			start,
			FileBytes(*file),
			Queue::Kind::FilePreparation)) {
		return false;
	}
	_waitingUploads.emplace(id);
	return true;
}

void Instance::postFile(
		not_null<SecretChatData*> peer,
		std::shared_ptr<FilePrepareResult> file,
		std::shared_ptr<ForwardStep> forward) {
	const auto chat = chatByRawId(peer->rawId());
	if (_closing
		|| !chat
		|| chat->state().state != State::Ready
		|| Storage::NeedsUploadPreparation(*file)) {
		return;
	}
	file->to.options.silent = ShouldSendSilent(peer, file->to.options);
	if (file->type == SendMediaType::Photo) {
		const auto full = file->photoThumbs.find('y');
		if (full != end(file->photoThumbs)
			&& !full->second.bytes.isEmpty()
			&& file->photoThumbs.contains('m')) {
			full->second.image = {};
		}
	}
	const auto album = file->album.lock();
	const auto groupedId = forward
		? forward->groupedId
		: album ? album->groupId : uint64(0);
	const auto weak = base::make_weak(chat);
	const auto generation = _uploadGeneration;
	const auto valid = [=] {
		return weak
			&& !_closing
			&& generation == _uploadGeneration
			&& weak->state().state == State::Ready
			&& (!forward || forward->valid());
	};
	const auto retry = [=] {
		if (valid() && !forward) {
			const auto again = [=] {
				if (weak && weak->state().state == State::Ready) {
					postFile(weak->peer(), file);
				}
			};
			showFailedFile(weak.get(), file, again);
		}
	};
	auto initialResume = UploadResumeContext();
	auto resumeSlot = std::shared_ptr<void>();
	if (!file->filepath.isEmpty() && !file->temporaryPath) {
		const auto info = QFileInfo(file->filepath);
		if (info.exists()
			&& info.isFile()
			&& !info.isSymLink()
			&& info.size() > 0) {
			const auto slot = ActiveResumeSlot{
				.chatId = chat->id(),
				.sourcePath = info.absoluteFilePath(),
				.mediaType = int32(file->type),
			};
			if (!_activeResumeSlots) {
				_activeResumeSlots = std::make_shared<
					base::flat_set<ActiveResumeSlot>>();
			}
			if (_activeResumeSlots->emplace(slot).second) {
				auto slots = _activeResumeSlots;
				resumeSlot = std::shared_ptr<void>(
					nullptr,
					[slots = std::move(slots), slot](void*) {
						slots->remove(slot);
					});
				initialResume.cachePath = _session->local()
					.secretChatMediaCachePath(chat->id());
				initialResume.cacheKey = _session->local()
					.secretChatMediaCacheKey(chat->id());
				initialResume.sourcePath = slot.sourcePath;
				initialResume.sourceSize = info.size();
				initialResume.sourceMtimeMs = info.lastModified()
					.toMSecsSinceEpoch();
				initialResume.mediaType = slot.mediaType;
			}
		}
	}
	auto &files = _session->local().secretFileQueue();
	auto prepare = [
		=,
		&files,
		resume = std::move(initialResume),
		resumeSlot = std::move(resumeSlot)
	]() mutable -> Task<> {
		if (!valid()) {
			co_return;
		}
		auto wake = [
			available = _uploadReady,
			hold = std::move(resumeSlot)
		]() mutable {
			hold.reset();
			if (auto done = base::take(*available)) {
				done();
			}
		};
		const auto source = std::make_shared<Storage::SecretFileUpload>(
			std::move(wake));
		const auto key = std::make_shared<UploadKey>();
		key->secret = co_await source->prepare(
			files,
			*file,
			std::move(resume));
		if (!valid()) {
			co_return;
		} else if (!key->secret.valid()) {
			retry();
			co_return;
		}
		file->secretUpload = source;
		postPreparedFile(weak.get(), file, groupedId, key, forward);
	};
	if (!files.post(
			std::move(prepare),
			FileBytes(*file),
			Queue::Kind::FilePreparation)) {
		retry();
	}
}

void Instance::postPreparedFile(
		not_null<Chat*> chat,
		std::shared_ptr<FilePrepareResult> file,
		uint64 groupedId,
		std::shared_ptr<UploadKey> key,
		std::shared_ptr<ForwardStep> forward) {
	const auto weak = base::make_weak(chat);
	const auto generation = _uploadGeneration;
	const auto valid = [=] {
		return weak
			&& !_closing
			&& generation == _uploadGeneration
			&& weak->state().state == State::Ready
			&& (!forward || forward->valid());
	};
	const auto failed = [=] {
		if (valid() && !forward) {
			const auto again = [=] {
				if (weak && weak->state().state == State::Ready) {
					postPreparedFile(
						weak.get(),
						file,
						groupedId,
						key,
						nullptr);
				}
			};
			showFailedFile(weak.get(), file, again);
		}
	};
	const auto submit = [=]() -> Task<> {
		if (!valid()) {
			co_return;
		}
		const auto kind = Queue::Kind::FilePreparation;
		if (_uploadQueue && !_uploadQueue->canPost(FileBytes(*file), kind)) {
			failed();
		} else {
			co_await SendPreparedFile(
				weak.get(),
				file,
				groupedId,
				key->secret,
				forward,
				valid,
				failed);
		}
	};
	auto &queue = _session->local().secretChatQueue();
	if (!queue.post(submit, FileBytes(*file), Queue::Kind::File)) {
		failed();
	}
}

} // namespace SecretChats
