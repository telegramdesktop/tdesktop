#include "secret_chats/secret_chats_send_file.h"

#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_forward.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_media.h"
#include "secret_chats/secret_chats_send_retry.h"
#include "storage/file_upload.h"
#include "storage/file_upload_prepare.h"
#include "storage/file_upload_secret.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/item_text_options.h"

namespace SecretChats {
namespace {

using Queue = Storage::SecretChatQueue;

constexpr auto kMaxActiveUploads = 32;

struct UploadKey {
	FileSecret secret;

	~UploadKey() {
		WipeAndClear(secret.key);
		WipeAndClear(secret.iv);
	}
};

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
		std::shared_ptr<ForwardStep> forward) {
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
		if (file->secretUpload->cancelled()) {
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
			forward);
		if (!itemId) {
			co_return false;
		}
		if (file->secretUpload->cancelled()) {
			co_await target->failUploadedFile(itemId->msg.bare);
			co_return false;
		}
		target->peer()->session().uploader().upload(*itemId, file);
		co_return true;
	};
	if (!co_await start(chat)
		&& !forward
		&& !file->secretUpload->cancelled()) {
		OfferFileSendRetry(chat, start);
	}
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
	const auto fail = [=] {
		if (forward) {
			return;
		}
		Ui::Toast::Show(tr::lng_secret_message_not_saved(tr::now));
	};
	const auto album = file->album.lock();
	const auto groupedId = forward
		? forward->groupedId
		: album ? album->groupId : uint64(0);
	auto &files = _session->local().secretFileQueue();
	const auto prepare = [
		=,
		&files,
		weak = base::make_weak(chat)
	]() -> Task<> {
		if (!weak || weak->state().state != State::Ready) {
			co_return;
		}
		const auto available = _uploadReady;
		const auto wake = [available] {
			if (auto resume = base::take(*available)) {
				resume();
			}
		};
		while (true) {
			std::erase_if(_uploads, [](const auto &item) {
				return item.expired();
			});
			if (_uploads.size() < kMaxActiveUploads) {
				break;
			}
			auto lifetime = rpl::lifetime();
			weak->peer()->flagsValue(
			) | rpl::skip(1) | rpl::on_next(wake, lifetime);
			co_await files.wait([&](FnMut<void()> done) {
				*available = std::move(done);
			});
			if (!weak || weak->state().state != State::Ready) {
				co_return;
			}
		}
		if (forward && !forward->valid()) {
			co_return;
		}
		const auto source = std::make_shared<Storage::SecretFileUpload>(wake);
		_uploads.push_back(source);
		const auto key = std::make_shared<UploadKey>();
		key->secret = co_await source->prepare(files, *file);
		if (!weak || weak->state().state != State::Ready) {
			co_return;
		}
		file->secretUpload = source;
		auto &queue = _session->local().secretChatQueue();
		const auto submit = [=]() -> Task<> {
			if (weak
				&& !source->cancelled()
				&& weak->state().state == State::Ready
				&& (!forward || forward->valid())) {
				co_await SendPreparedFile(
					weak.get(),
					file,
					groupedId,
					key->secret,
					forward);
			}
		};
		if (!key->secret.valid()
			|| !queue.post(submit, FileBytes(*file), Queue::Kind::File)) {
			fail();
		}
	};
	if (!files.post(
			prepare,
			FileBytes(*file),
			Queue::Kind::FilePreparation)) {
		fail();
	}
}

} // namespace SecretChats
