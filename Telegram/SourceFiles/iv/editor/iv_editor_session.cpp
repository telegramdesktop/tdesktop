/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "iv/editor/iv_editor_session.h"

#include <QtCore/QFileInfo>
#include <QtCore/QPointer>
#include <QtGui/QMouseEvent>
#include <QtWidgets/QApplication>
#include <crl/crl_async.h>
#include <crl/crl_on_main.h>
#include <rpl/variable.h>

#include "api/api_common.h"
#include "api/api_editing.h"
#include "api/api_sending.h"
#include "apiwrap.h"
#include "base/flat_map.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "base/weak_qptr.h"
#include "boxes/premium_preview_box.h"
#include "boxes/stacked_box_actions.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/message_field.h"
#include "core/application.h"
#include "core/core_screenshot_protection.h"
#include "core/core_settings.h"
#include "core/shortcuts.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/welcome_messages.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/stickers/data_stickers.h"
#include "data/data_changes.h"
#include "data/data_chat_participant_status.h"
#include "data/data_document.h"
#include "data/data_drafts.h"
#include "data/data_file_origin.h"
#include "data/data_forum_topic.h"
#include "data/data_location.h"
#include "data/data_peer_values.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_premium_limits.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/view/history_view_schedule_box.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h"
#include "iv/editor/iv_editor_box.h"
#include "iv/editor/iv_editor_secret.h"
#include "iv/editor/iv_editor_clipboard_import.h"
#include "iv/editor/iv_editor_page_blocks.h"
#include "iv/editor/iv_editor_session_draft.h"
#include "iv/editor/iv_editor_state.h"
#include "iv/editor/iv_editor_widget.h"
#include "iv/iv_cached_media.h"
#include "iv/iv_instance.h"
#include "iv/iv_rich_message_serializer.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "main/session/send_as_peers.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "menu/menu_send.h"
#include "settings/sections/settings_premium.h"
#include "storage/file_upload.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "storage/storage_media_prepare.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/controls/location_picker.h"
#include "ui/controls/send_button.h"
#include "ui/image/image.h"
#include "ui/layers/generic_box.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/separate_panel.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/vertical_list.h"
#include "window/window_session_controller.h"

#include <algorithm>
#include <deque>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "styles/style_boxes.h"
#include "styles/style_iv.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"

namespace Iv::Editor {
namespace {

using PreparedFile = Ui::PreparedFile;
using PreparedFileType = Ui::PreparedFile::Type;
using PreparedList = Ui::PreparedList;

constexpr auto kRichDraftAutosaveTimeout = crl::time(10 * 1000);

class ArticleSession;

struct ComposeThreadKey {
	uint64 sessionId = 0;
	PeerId peerId = 0;
	::Data::DraftKey draftKey = ::Data::DraftKey::None();

	friend inline auto operator<=>(ComposeThreadKey, ComposeThreadKey) = default;
};

struct ComposeThreadEntry {
	std::weak_ptr<ArticleSession> articleSession;
	rpl::variable<bool> fieldVisible = false;
};

[[nodiscard]] ComposeThreadKey ComposeKey(
		not_null<Main::Session*> session,
		PeerId peerId,
		MsgId topicRootId,
		PeerId monoforumPeerId) {
	return {
		.sessionId = session->uniqueId(),
		.peerId = peerId,
		.draftKey = ::Data::DraftKey::Cloud(topicRootId, monoforumPeerId),
	};
}

[[nodiscard]] ::Data::FileOrigin ComposeDraftOrigin(
		const ComposeThreadKey &key) {
	return ::Data::FileOriginCloudDraft{
		.peerId = key.peerId,
		.topicRootId = key.draftKey.topicRootId(),
		.monoforumPeerId = key.draftKey.monoforumPeerId(),
	};
}

[[nodiscard]] auto &ComposeThreads() {
	static auto result = base::flat_map<ComposeThreadKey, ComposeThreadEntry>();
	return result;
}

[[nodiscard]] ComposeThreadEntry &ComposeThreadEntryFor(
		const ComposeThreadKey &key) {
	auto &threads = ComposeThreads();
	if (const auto i = threads.find(key); i != end(threads)) {
		return i->second;
	}
	for (auto i = begin(threads); i != end(threads);) {
		i = SessionByUniqueId(i->first.sessionId)
			? (i + 1)
			: threads.erase(i);
	}
	return threads[key];
}

[[nodiscard]] ComposeThreadEntry *LookupComposeThreadEntry(
		const ComposeThreadKey &key) {
	auto &threads = ComposeThreads();
	const auto i = threads.find(key);
	return (i != end(threads)) ? &i->second : nullptr;
}

enum class AttachmentState : uchar {
	Uploading,
	Finalizing,
	Ready,
	Failed,
};

enum class AttachmentInsertMode : uchar {
	Normal,
	ClipboardPaste,
	ReplaceBlock,
	Deferred,
};

struct PreparedDocumentInfo {
	QSize dimensions;
	QString title;
	QString performer;
	QString fileName;
	int duration = 0;
	bool audio = false;
	bool animation = false;
	bool video = false;
};

struct AttachmentMeta {
	PreparedFileType type = PreparedFileType::None;
	RichPage::BlockKind blockKind = RichPage::BlockKind::Unsupported;
	QString caption;
	QString displayName;
	QSize dimensions;
	QString audioTitle;
	QString audioPerformer;
	QString audioFileName;
	int audioDuration = 0;
	bool spoiler = false;
	bool autoplay = false;
	bool loop = false;
};

class PrepareAttachmentTask final : public Task {
public:
	PrepareAttachmentTask(
		FileLoadTask::Args &&args,
		Fn<void(std::shared_ptr<FilePrepareResult>)> done)
	: _task(std::move(args))
	, _done(std::move(done)) {
	}

	void process() override {
		_task.process({});
	}

	void finish() override {
		_done(_task.peekResult());
	}

private:
	FileLoadTask _task;
	Fn<void(std::shared_ptr<FilePrepareResult>)> _done;

};

[[nodiscard]] QString PreparedFileName(const PreparedFile &file) {
	return file.displayName.isEmpty()
		? QFileInfo(file.path).fileName()
		: file.displayName;
}

[[nodiscard]] bool AcceptedPreparedFileType(PreparedFileType type) {
	return (type == PreparedFileType::Photo)
		|| (type == PreparedFileType::Video)
		|| (type == PreparedFileType::Music)
		|| (type == PreparedFileType::File);
}

[[nodiscard]] bool IsAnimatedGif(const PreparedFile &file) {
	if (!file.information) {
		return false;
	}
	const auto image = std::get_if<Ui::PreparedFileInformation::Image>(
		&file.information->media);
	return image
		&& image->animated
		&& file.information->filemime == u"image/gif"_q;
}

[[nodiscard]] PreparedFileType NormalizePreparedFileType(
		const PreparedFile &file,
		RequestMediaType requestType,
		bool replacing) {
	const auto type = file.type;
	if (type == PreparedFileType::Music) {
		return type;
	}
	const auto animatedGif = IsAnimatedGif(file);
	switch (requestType) {
	case RequestMediaType::File:
	case RequestMediaType::Audio:
		return PreparedFileType::File;
	case RequestMediaType::PhotoVideo:
		if (animatedGif) {
			return PreparedFileType::Video;
		}
		return (type == PreparedFileType::Photo
			|| type == PreparedFileType::Video)
			? type
			: PreparedFileType::File;
	case RequestMediaType::PhotoVideoAudio:
		if (animatedGif) {
			return PreparedFileType::Video;
		}
		return (!replacing && type == PreparedFileType::None)
			? PreparedFileType::File
			: type;
	}
	Unexpected("Request media type.");
}

[[nodiscard]] bool CanUseRichMessages(not_null<Main::Session*> session) {
	return session->premium();
}

enum class RichMessagePosting {
	Disabled,
	Premium,
	Enabled,
};

[[nodiscard]] RichMessagePosting RichMessagePostingMode(
		not_null<Main::Session*> session) {
	const auto value = session->appConfig().get<QString>(
		u"rich_message_posting"_q,
		u"premium"_q);
	if (value == u"enabled"_q) {
		return RichMessagePosting::Enabled;
	} else if (value == u"premium"_q) {
		return RichMessagePosting::Premium;
	}
	return RichMessagePosting::Disabled;
}

[[nodiscard]] bool IsRichMessageMediaKind(RichPage::BlockKind kind) {
	switch (kind) {
	case RichPage::BlockKind::Photo:
	case RichPage::BlockKind::Video:
	case RichPage::BlockKind::Audio:
	case RichPage::BlockKind::File:
		return true;
	default:
		return false;
	}
}

[[nodiscard]] bool IsPhotoVideoRichMessageKind(RichPage::BlockKind kind) {
	return (kind == RichPage::BlockKind::Photo)
		|| (kind == RichPage::BlockKind::Video);
}

void CountRichPageMedia(
		const std::vector<RichPage::Block> &blocks,
		int *result) {
	for (const auto &block : blocks) {
		if (IsRichMessageMediaKind(block.kind)) {
			++(*result);
		}
		CountRichPageMedia(block.blocks, result);
		for (const auto &item : block.listItems) {
			CountRichPageMedia(item.blocks, result);
		}
		for (const auto &item : block.mediaItems) {
			if (IsRichMessageMediaKind(item.kind)) {
				++(*result);
			}
		}
	}
}

[[nodiscard]] int CountRichPageMedia(const RichPage &page) {
	auto result = 0;
	CountRichPageMedia(page.blocks, &result);
	return result;
}

template <typename Container>
[[nodiscard]] int CountAcceptedPreparedFiles(const Container &files) {
	auto result = 0;
	for (const auto &file : files) {
		if (AcceptedPreparedFileType(file.type) || IsAnimatedGif(file)) {
			++result;
		}
	}
	return result;
}

[[nodiscard]] int CountAcceptedPreparedFiles(const PreparedList &list) {
	return CountAcceptedPreparedFiles(list.files)
		+ int(list.filesToProcess.size());
}

[[nodiscard]] bool IsReplacing(
		AttachmentInsertMode insertMode,
		const std::optional<State::ReplaceTarget> &replaceTarget) {
	return (insertMode == AttachmentInsertMode::ReplaceBlock)
		&& replaceTarget.has_value();
}

[[nodiscard]] RichPage::RichText ToRichText(QString text) {
	auto result = RichPage::RichText();
	result.text.text = std::move(text);
	return result;
}

[[nodiscard]] RichPage::BlockKind BlockKindForPreparedType(
		PreparedFileType type) {
	switch (type) {
	case PreparedFileType::Photo:
		return RichPage::BlockKind::Photo;
	case PreparedFileType::Video:
		return RichPage::BlockKind::Video;
	case PreparedFileType::Music:
		return RichPage::BlockKind::Audio;
	case PreparedFileType::File:
		return RichPage::BlockKind::File;
	default:
		return RichPage::BlockKind::Unsupported;
	}
}

[[nodiscard]] PreparedDocumentInfo DocumentInfoFromPrepared(
		const MTPDocument &document);

[[nodiscard]] RichPage::BlockKind BlockKindForPreparedResult(
		const FilePrepareResult &prepared) {
	if (prepared.type == SendMediaType::Photo) {
		return RichPage::BlockKind::Photo;
	}
	if (prepared.type != SendMediaType::File) {
		return RichPage::BlockKind::Unsupported;
	}
	const auto info = DocumentInfoFromPrepared(prepared.document);
	if (info.audio) {
		return RichPage::BlockKind::Audio;
	}
	if (prepared.forceFile) {
		return RichPage::BlockKind::File;
	}
	if (info.video || info.animation) {
		return RichPage::BlockKind::Video;
	}
	return RichPage::BlockKind::Unsupported;
}

[[nodiscard]] QSize PhotoSizeFromPrepared(const MTPPhoto &photo) {
	auto result = QSize();
	photo.match([](const MTPDphotoEmpty &) {
	}, [&](const MTPDphoto &data) {
		const auto assign = [&](const QString &type, int width, int height) {
			if (result.isEmpty() && (type == u"x"_q || type == u"w"_q)) {
				result = QSize(width, height);
			}
			if (type == u"y"_q) {
				result = QSize(width, height);
			}
		};
		for (const auto &size : data.vsizes().v) {
			size.match([](const MTPDphotoSizeEmpty &) {
			}, [&](const MTPDphotoSize &row) {
				assign(qs(row.vtype()), row.vw().v, row.vh().v);
			}, [&](const MTPDphotoCachedSize &row) {
				assign(qs(row.vtype()), row.vw().v, row.vh().v);
			}, [&](const MTPDphotoStrippedSize &) {
			}, [&](const MTPDphotoSizeProgressive &row) {
				assign(qs(row.vtype()), row.vw().v, row.vh().v);
			}, [&](const MTPDphotoPathSize &) {
			});
		}
	});
	return result;
}

[[nodiscard]] PreparedDocumentInfo DocumentInfoFromPrepared(
		const MTPDocument &document) {
	auto result = PreparedDocumentInfo();
	document.match([](const MTPDdocumentEmpty &) {
	}, [&](const MTPDdocument &data) {
		const auto assign = [&](int width, int height, bool force) {
			if (width <= 0 || height <= 0) {
				return;
			}
			if (force || result.dimensions.isEmpty()) {
				result.dimensions = QSize(width, height);
			}
		};
		for (const auto &attribute : data.vattributes().v) {
			attribute.match([&](const MTPDdocumentAttributeAudio &row) {
				result.audio = true;
				result.duration = row.vduration().v;
				result.title = qs(row.vtitle().value_or_empty());
				result.performer = qs(row.vperformer().value_or_empty());
			}, [&](const MTPDdocumentAttributeFilename &row) {
				result.fileName = qs(row.vfile_name());
			}, [&](const MTPDdocumentAttributeImageSize &row) {
				assign(row.vw().v, row.vh().v, false);
			}, [&](const MTPDdocumentAttributeAnimated &) {
				result.animation = true;
			}, [&](const MTPDdocumentAttributeVideo &row) {
				result.video = true;
				assign(row.vw().v, row.vh().v, true);
			}, [&](const auto &) {
			});
		}
	});
	return result;
}

[[nodiscard]] QVector<MTPDocumentAttribute> DocumentAttributesFromPrepared(
		const FilePrepareResult &prepared) {
	auto result = QVector<MTPDocumentAttribute>();
	prepared.document.match([&](const MTPDdocument &data) {
		result = data.vattributes().v;
	}, [](const auto &) {
	});
	return result;
}

[[nodiscard]] bool HasAnimatedAttribute(
		const QVector<MTPDocumentAttribute> &attributes) {
	return std::any_of(
		attributes.begin(),
		attributes.end(),
		[](const MTPDocumentAttribute &attribute) {
			return attribute.type() == mtpc_documentAttributeAnimated;
		});
}

[[nodiscard]] QVector<MTPInputDocument> ToInputDocumentVector(
		const std::vector<MTPInputDocument> &stickers) {
	auto result = QVector<MTPInputDocument>();
	result.reserve(int(stickers.size()));
	for (const auto &sticker : stickers) {
		result.push_back(sticker);
	}
	return result;
}

[[nodiscard]] AttachmentMeta BuildAttachmentMeta(const PreparedFile &file) {
	auto result = AttachmentMeta{
		.type = file.type,
		.blockKind = BlockKindForPreparedType(file.type),
		.caption = file.caption.text,
		.displayName = PreparedFileName(file),
		.dimensions = !file.shownDimensions.isEmpty()
			? file.shownDimensions
			: file.originalDimensions,
		.spoiler = file.spoiler,
	};
	if (!file.information) {
		result.audioFileName = result.displayName;
		return result;
	}
	if (const auto song = std::get_if<Ui::PreparedFileInformation::Song>(
			&file.information->media)) {
		result.audioTitle = song->title;
		result.audioPerformer = song->performer;
		result.audioDuration = int(song->duration / 1000);
		result.audioFileName = result.displayName;
	} else if (const auto video = std::get_if<Ui::PreparedFileInformation::Video>(
			&file.information->media)) {
		result.autoplay = video->isGifv;
		result.loop = video->isGifv;
	}
	return result;
}

[[nodiscard]] std::unique_ptr<FileLoadTask> BuildVideoCoverTask(
		not_null<Main::Session*> session,
		PeerId peer,
		std::unique_ptr<PreparedFile> file) {
	if (!file) {
		return nullptr;
	}
	return std::make_unique<FileLoadTask>(FileLoadTask::Args{
		.session = session,
		.filepath = file->path,
		.content = std::move(file->content),
		.information = std::move(file->information),
		.videoCover = nullptr,
		.type = SendMediaType::Photo,
		.to = FileLoadTo(
			peer,
			Api::SendOptions(),
			FullReplyTo(),
			MsgId()),
		.caption = TextWithTags(),
		.spoiler = false,
		.album = nullptr,
		.forceFile = false,
		.sendLargePhotos = false,
		.idOverride = 0,
		.displayName = file->displayName,
	});
}

[[nodiscard]] FileLoadTask::Args BuildPrepareTaskArgs(
		not_null<Main::Session*> session,
		PeerId peer,
		PreparedFile file) {
	const auto sendType = (file.type == PreparedFileType::Photo)
		? SendMediaType::Photo
		: SendMediaType::File;
	const auto forceFile = (file.type == PreparedFileType::File);
	const auto sendLargePhotos = (sendType == SendMediaType::Photo)
		|| file.sendLargePhotos;
	return {
		.session = session,
		.filepath = file.path,
		.content = std::move(file.content),
		.information = std::move(file.information),
		.videoCover = BuildVideoCoverTask(
			session,
			peer,
			std::move(file.videoCover)),
		.type = sendType,
		.to = FileLoadTo(
			peer,
			Api::SendOptions(),
			FullReplyTo(),
			MsgId()),
		.caption = TextWithTags(),
		.spoiler = file.spoiler,
		.album = std::make_shared<SendingAlbum>(),
		.forceFile = forceFile,
		.sendLargePhotos = sendLargePhotos,
		.idOverride = 0,
		.displayName = file.displayName,
	};
}

class ArticleSession final
	: public std::enable_shared_from_this<ArticleSession>
	, public base::has_weak_ptr {
public:
	static std::shared_ptr<ChatHelpers::Show> ShowCompose(
		not_null<PeerData*> peer,
		Api::SendAction action,
		SendMenu::Details sendMenuDetails,
		ComposeBoxOptions options,
		base::weak_ptr<Window::SessionController> controller,
		std::shared_ptr<const RichPage> given,
		TextWithTags fieldText = {},
		Fn<void()> onMigrated = nullptr) {
		if (peer->isSecretChat()) {
			options.scope = ComposeBoxOptions::Scope::Detached;
			for (const auto &entry : Live()) {
				const auto opened = entry.lock();
				if (opened && opened->_peer == peer && opened->_windowHost) {
					opened->focusWindow();
					return opened->_editorShow;
				}
			}
		}
		const auto history = action.history;
		const auto session = &history->session();
		auto composeThreadKey = std::optional<ComposeThreadKey>();
		auto page = std::make_shared<RichPage>(given ? *given : RichPage());
		auto hasRichDraft = false;
		if (options.scope == ComposeBoxOptions::Scope::Thread) {
			const auto topicRootId = action.replyTo.topicRootId;
			const auto monoforumPeerId = action.replyTo.monoforumPeerId;
			const auto composeKey = ComposeKey(
				session,
				history->peer->id,
				topicRootId,
				monoforumPeerId);
			if (const auto entry = LookupComposeThreadEntry(composeKey)) {
				if (const auto existing = entry->articleSession.lock()) {
					existing->focusWindow();
					return existing->_editorShow;
				}
			}
			const auto cloudDraft = history->cloudDraft(
				topicRootId,
				monoforumPeerId);
			hasRichDraft = cloudDraft && cloudDraft->hasRichMessage();
			if (hasRichDraft) {
				page = std::make_shared<RichPage>(*cloudDraft->richMessage);
			}
			composeThreadKey = composeKey;
		}
		auto openedWithInput = false;
		if (!fieldText.empty()) {
			auto migrated = SplitTextIntoRichPage(fieldText);
			if (!migrated.blocks.empty()) {
				if (hasRichDraft) {
					page->blocks.insert(
						page->blocks.end(),
						std::make_move_iterator(migrated.blocks.begin()),
						std::make_move_iterator(migrated.blocks.end()));
				} else {
					*page = std::move(migrated);
				}
				openedWithInput = true;
				if (onMigrated) {
					onMigrated();
				}
			}
		}
		auto articleSession = std::shared_ptr<ArticleSession>(new ArticleSession(
			session,
			peer,
			Mode::Compose,
			FullMsgId(peer->id, session->data().nextLocalMessageId()),
			std::move(page),
			action,
			sendMenuDetails,
			options,
			std::nullopt,
			std::move(composeThreadKey),
			controller));
		if (!options.welcomeTemplates && articleSession->detachedCompose()) {
			options.initialPaste = nullptr;
			articleSession->_reopenRefused = [=](const auto &refused) {
				return ShowCompose(
					peer,
					action,
					sendMenuDetails,
					options,
					controller,
					refused);
			};
		}
		articleSession->_openedWithInput = openedWithInput;
		articleSession->showWindow();
		return articleSession->_editorShow;
	}

	static void ShowEdit(
		not_null<HistoryItem*> item,
		std::shared_ptr<const RichPage> richPage,
		base::weak_ptr<Window::SessionController> controller) {
		if (ActivateEditWindow(&item->history()->session(), item->fullId())) {
			return;
		}
		if (!richPage || !CanEditRichPage(richPage)) {
			if (const auto window = item->history()->session().tryResolveWindow(
					item->history()->peer)) {
				window->showToast(tr::lng_edit_error(tr::now));
			}
			return;
		}
		auto articleSession = std::shared_ptr<ArticleSession>(new ArticleSession(
			&item->history()->session(),
			item->history()->peer,
			Mode::Edit,
			item->fullId(),
			std::make_shared<RichPage>(*richPage),
			std::nullopt,
			{},
			{},
			EditedItemSnapshot{
				.inlinePage = item->richPage(),
				.summary = item->originalText(),
				.fullPage = item->fullRichPage(),
			},
			std::nullopt,
			std::move(controller)));
		articleSession->showWindow();
	}

	static void ShowEditFromField(
			not_null<HistoryItem*> item,
			Api::SendAction action,
			std::optional<TextWithTags> fieldTextOverride,
			Fn<void()> fieldMigratedOverride,
			base::weak_ptr<Window::SessionController> controller) {
		const auto session = &item->history()->session();
		if (ActivateEditWindow(session, item->fullId())) {
			return;
		}
		const auto changed = fieldTextOverride
			&& EditTextChanged(item, *fieldTextOverride);
		auto page = std::make_shared<RichPage>();
		if (fieldTextOverride) {
			*page = SplitTextIntoRichPage(*fieldTextOverride);
			if (fieldMigratedOverride) {
				fieldMigratedOverride();
			}
		}
		auto articleSession = std::shared_ptr<ArticleSession>(new ArticleSession(
			session,
			item->history()->peer,
			Mode::Edit,
			item->fullId(),
			std::move(page),
			std::move(action),
			{},
			{},
			EditedItemSnapshot{
				.inlinePage = item->richPage(),
				.summary = item->originalText(),
				.fullPage = item->fullRichPage(),
			},
			std::nullopt,
			std::move(controller)));
		articleSession->showWindow(changed);
	}

	~ArticleSession() {
		_submitDeferred = false;
		auto attachments = base::take(_attachments);
		_mediaBatches.clear();
		for (const auto &attachment : attachments) {
			if (attachment.state != AttachmentState::Ready) {
				_session->uploader().cancel(attachment.uploadId);
			}
			if (attachment.finalizationRequestId) {
				_session->api().request(
					attachment.finalizationRequestId).cancel();
			}
		}
	}

private:
	enum class Mode {
		Compose,
		Edit,
	};

	struct AttachmentRecord {
		FullMsgId uploadId;
		PreparedFileType type = PreparedFileType::None;
		RichPage::BlockKind blockKind = RichPage::BlockKind::Unsupported;
		uint64 localMediaId = 0;
		AttachmentState state = AttachmentState::Uploading;
		mtpRequestId finalizationRequestId = 0;
		QString caption;
		QString filename;
		QString filemime;
		QVector<MTPDocumentAttribute> attributes;
		bool forceFile = false;
		QString audioTitle;
		QString audioPerformer;
		QString audioFileName;
		int audioDuration = 0;
		QSize dimensions;
		bool spoiler = false;
		bool autoplay = false;
		bool loop = false;
		std::vector<State::BlockPath> blockLocators;
		MTPInputPhoto inputPhoto;
		MTPInputDocument inputDocument;
		uint64 serverMediaId = 0;
		uint64 accessHash = 0;
		QByteArray fileReference;
		::Data::FileOrigin origin;
		PhotoData *serverPhoto = nullptr;
		DocumentData *serverDocument = nullptr;
	};

	enum class MediaBatchItemState : uchar {
		Waiting,
		Ready,
		Skipped,
		Inserted,
	};

	struct MediaBatchItem {
		MediaBatchItemState state = MediaBatchItemState::Waiting;
		FullMsgId uploadId = FullMsgId();
		RichPage::BlockKind blockKind = RichPage::BlockKind::Unsupported;
	};

	struct MediaBatch {
		uint64 id = 0;
		QPointer<Widget> editor;
		AttachmentInsertMode insertMode = AttachmentInsertMode::Normal;
		std::optional<PreparedMediaPasteTarget> insertTarget;
		std::vector<MediaBatchItem> items;
		int nextIndex = 0;
		std::optional<State::BlockPath> groupAnchor;
		int insertedTopLevel = 0;
	};

	struct QueuedPrepare {
		QPointer<Widget> editor;
		PreparedFile file;
		uint64 batchId = 0;
		int order = 0;
		AttachmentInsertMode insertMode = AttachmentInsertMode::Normal;
		std::optional<State::ReplaceTarget> replaceTarget;
		RequestMediaType requestType = RequestMediaType::PhotoVideoAudio;
	};

	struct EditedItemSnapshot {
		std::shared_ptr<const RichPage> inlinePage;
		TextWithEntities summary;
		std::shared_ptr<const RichPage> fullPage;
	};

	struct PendingPhotoEditSource {
		std::shared_ptr<::Data::PhotoMedia> media;
		Fn<void(QImage)> done;
	};

	ArticleSession(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		Mode mode,
		FullMsgId articleId,
		std::shared_ptr<RichPage> page,
		std::optional<Api::SendAction> action,
		SendMenu::Details sendMenuDetails,
		ComposeBoxOptions composeOptions,
		std::optional<EditedItemSnapshot> edited,
		std::optional<ComposeThreadKey> composeThreadKey,
		base::weak_ptr<Window::SessionController> controller = {})
	: _session(session)
	, _peer(peer)
	, _controller(std::move(controller))
	, _mode(mode)
	, _submitType((mode == Mode::Compose)
		? ShowWindowDescriptor::SubmitType::Send
		: ShowWindowDescriptor::SubmitType::Save)
	, _articleId(articleId)
	, _composeAction(std::move(action))
	, _sendMenuDetails(std::move(sendMenuDetails))
	, _composeOptions(std::move(composeOptions))
	, _edited(std::move(edited))
	, _composeThreadKey(std::move(composeThreadKey))
	, _page(page ? std::move(page) : std::make_shared<RichPage>())
	, _runtime(peer->isSecretChat() ? nullptr : CreateMessageMediaRuntime(
		_session,
		(_mode == Mode::Compose) ? FullMsgId() : _articleId,
		[](QString) {
		},
		[](QString) {
		},
		composeDraftOrigin(),
		_controller))
	, _limits(ResolveRichMessageLimits(_session))
	, _state(std::make_shared<State>(_page, _runtime, _limits))
	, _submitOptions(_composeAction ? _composeAction->options : Api::SendOptions())
	, _richDraftAutosaveTimer([=] {
		saveRichDraftNow(true);
	}) {
		subscribeToUploader();

		_session->data().sessionDataAboutToBeCleared(
		) | rpl::on_next([=] {
			// Holds a strong reference for the duration of the call, so that
			// dropping the self-hold inside forceClose() doesn't run
			// ~ArticleSession re-entrantly while this handler is on the stack.
			if (const auto strong = weak_from_this().lock()) {
				strong->forceClose(false);
			}
		}, _lifetime);
	}

	void setEditorShow(std::shared_ptr<ChatHelpers::Show> show) {
		_editorShow = std::move(show);
	}

	[[nodiscard]] std::shared_ptr<ChatHelpers::Show> resolveShow() const {
		if (_editorShow && _editorShow->valid()) {
			return _editorShow;
		} else if (Core::App().passcodeLocked()) {
			return nullptr;
		} else if (const auto window = _session->tryResolveWindow(_peer)) {
			return window->uiShow();
		}
		return nullptr;
	}

	void showToast(const QString &text) const {
		if (const auto show = resolveShow()) {
			show->showToast(text);
		}
	}

	void focusWindow() {
		if (const auto show = resolveShow()) {
			show->activate();
		}
		if (_editor && !_editor->isLayerShown()) {
			_editor->setFocus(Qt::OtherFocusReason);
		}
	}

	void trackComposeThreadWindow() {
		if (!_composeThreadKey) {
			return;
		}
		Core::App().materializeLocalDrafts(); // An erased text does not wait.
		auto &entry = ComposeThreadEntryFor(*_composeThreadKey);
		entry.articleSession = weak_from_this();
		entry.fieldVisible.force_assign(true);
	}

	void releaseComposeThreadWindow() {
		if (!_composeThreadKey) {
			return;
		}
		auto &entry = ComposeThreadEntryFor(*_composeThreadKey);
		if (const auto current = entry.articleSession.lock()) {
			if (current.get() != this) {
				return;
			}
		}
		entry.articleSession.reset();
		entry.fieldVisible.force_assign(false);
	}

	[[nodiscard]] ::Data::FileOrigin composeDraftOrigin() const {
		return _composeThreadKey
			? ComposeDraftOrigin(*_composeThreadKey)
			: ::Data::FileOrigin();
	}

	[[nodiscard]] ::Data::FileOrigin photoEditOrigin() const {
		return (_mode == Mode::Edit)
			? ::Data::FileOrigin(_articleId)
			: composeDraftOrigin();
	}

	[[nodiscard]] bool detachedCompose() const {
		return _composeOptions.scope
			== ComposeBoxOptions::Scope::Detached;
	}

	[[nodiscard]] bool welcomeTemplatesCompose() const {
		return (_mode == Mode::Compose)
			&& _composeOptions.welcomeTemplates
			&& _composeAction;
	}

	[[nodiscard]] bool welcomeTemplatesLimitReached() const {
		Expects(_composeAction.has_value());

		const auto history = _composeAction->history;
		return _session->welcomeMessages().count(history)
			>= ::Data::WelcomeMessagesLimit(_session);
	}

	void showWelcomeTemplatesLimitToast() const {
		showToast(tr::lng_business_limit_reached(
			tr::now,
			lt_count,
			::Data::WelcomeMessagesLimit(_session)));
	}

	void dropDetachedReturnText() {
		if (detachedCompose()) {
			_composeOptions.returnText = nullptr;
		}
	}

	bool deliverDetachedReturnText() {
		Expects(detachedCompose());

		if (hasPendingPreparation()) {
			return false;
		}
		auto result = TextWithTags();
		if (!_state->articleEmpty()) {
			const auto simple = SerializeAsSimple(_state->richPage(), _session);
			if (!simple) {
				return false;
			}
			result = {
				simple->text,
				TextUtilities::ConvertEntitiesToTextTags(simple->entities),
			};
		}
		const auto &callback = _composeOptions.returnText;
		if (callback && !result.empty() && !callback(std::move(result))) {
			return false;
		}
		_composeOptions.returnText = nullptr;
		return true;
	}

	[[nodiscard]] bool showDetachedScheduleBox() {
		if (!detachedCompose()
			|| _composeOptions.submitPolicy
				!= ComposeBoxOptions::SubmitPolicy::Schedule
			|| _submitOptions.scheduled) {
			return false;
		} else if (_scheduleBox) {
			return true;
		}
		const auto show = resolveShow();
		if (!show) {
			return true;
		}
		const auto generation = ++_scheduleBoxGeneration;
		const auto weak = base::make_weak(this);
		auto box = HistoryView::PrepareScheduleBox(
			base::make_weak(show->toastParent()),
			show,
			_sendMenuDetails,
			[weak, generation](Api::SendOptions options) {
				if (const auto session = weak.get()) {
					if (session->_scheduleBoxGeneration != generation) {
						return;
					}
					++session->_scheduleBoxGeneration;
					session->_scheduleBox.reset();
					session->requestSubmit(std::move(options));
				}
			},
			_submitOptions);
		_scheduleBox = show->show(std::move(box));
		return true;
	}

	[[nodiscard]] bool submitWouldBeEphemeral(
			const std::optional<TextWithEntities> &simple) const {
		if (!_composeAction) {
			return false;
		} else if (!simple) {
			return _session->ephemeralMessages().isEphemeralBotReply(
				_composeAction->replyTo.messageId);
		}
		auto message = Api::MessageToSend(*_composeAction);
		message.textWithTags = {
			simple->text,
			TextUtilities::ConvertEntitiesToTextTags(simple->entities),
		};
		return _session->ephemeralMessages().wouldSend(message);
	}

	[[nodiscard]] bool submitAllowed(
			const std::optional<TextWithEntities> &simple,
			Fn<void(int)> resend) {
		if (_mode != Mode::Compose
			|| !_composeAction
			|| welcomeTemplatesCompose()) {
			return true;
		} else if (ephemeralReplyRemoved()) {
			showToast(tr::lng_cant_do_this(tr::now));
			return false;
		} else if (_submitOptions.scheduled) {
			if (!submitWouldBeEphemeral(simple
					? simple
					: FlattenRichPageSummary(_submittedPage))) {
				return true;
			}
			_sendPayment.clear();
			_submitOptions = _composeAction->options;
			showToast(tr::lng_ephemeral_cant_schedule(tr::now));
			return false;
		} else if (submitWouldBeEphemeral(simple)) {
			return true;
		}
		if (!simple
			&& _peer->isMegagroup()
			&& _peer->starsPerMessageChecked()
			&& !_submitOptions.starsApproved
			&& _session->ephemeralMessages().hasEphemeralCommand(
				_peer,
				FlattenRichPageSummary(_submittedPage).text)) {
			_sendPayment.clear();
			return true;
		}
		const auto show = resolveShow();
		return !show || _sendPayment.check(
			show,
			_peer,
			_submitOptions,
			1,
			std::move(resend));
	}

	[[nodiscard]] bool submitRequested() {
		if (_submittedPage || _submitApiRequested) {
			return false;
		}
		if (hasPendingPreparation()) {
			// Media is still being prepared/uploaded and is not yet part of
			// the rich page, so SerializeAsSimple() would wrongly treat the
			// page as text-only and drop the in-flight media. Defer until the
			// media block lands, then the submit re-fires.
			_submitDeferred = true;
			return false;
		}
		if (hasVisibleFailedAttachments()) {
			showAttachmentFailedToast();
			return false;
		}
		if (_state->articleEmpty()) {
			showEmptySubmittedPageToast();
			return false;
		}
		if (_composeAction && !welcomeTemplatesCompose()) {
			auto &sendAs = _session->sendAsPeers();
			_submitOptions.sendAs = sendAs.shouldChoose({ _peer })
				? sendAs.resolveChosen(_peer).get()
				: nullptr;
		}
		if (showDetachedScheduleBox()) {
			return false;
		}
		const auto weak = base::make_weak(this);
		if (_peer->isSecretChat()) {
			return SubmitSecretChatArticle(
				_editorShow,
				_state->richPage(),
				[weak](TextWithEntities text) {
					const auto strong = weak.get();
					return strong && strong->_windowHost
						&& strong->submitSimpleText(std::move(text));
				},
				[weak] {
					const auto strong = weak.get();
					if (strong && strong->_windowHost) {
						strong->_windowHost->close();
					}
				});
		}
		auto simple = SerializeAsSimple(_state->richPage(), _session);
		const auto withPaymentApproved = [weak](int approved) {
			if (const auto strong = weak.get()) {
				auto options = strong->_submitOptions;
				options.starsApproved = approved;
				strong->requestSubmit(std::move(options));
			}
		};
		if (simple) {
			if (!submitAllowed(simple, withPaymentApproved)) {
				return false;
			}
			return submitSimpleText(std::move(*simple));
		}
		if (!CanUseRichMessages(_session)) {
			const auto page = _state->richPage();
			if (!RichPageIsFlattenSafe(page)) {
				ShowRichMessagesPremiumToast(resolveShow());
				return false;
			}
			const auto commandDecides = (_mode == Mode::Compose)
				&& !_groupEphemeralReply
				&& !welcomeTemplatesCompose();
			OfferRichMessagePremiumChoice(
				resolveShow(),
				commandDecides ? _peer.get() : nullptr,
				page,
				[=] {
					if (const auto strong = weak.get()) {
						strong->submitWithoutFormatting(page);
					}
				},
				_mode == Mode::Edit);
			return false;
		}
		const auto page = std::make_shared<RichPage>(_state->richPage());
		if (const auto error = ValidateRichMessage(*page, _limits)) {
			showRichMessageLimitToast(*error);
			return false;
		}
		SplitLongParagraphs(*page, _limits);
		if (welcomeTemplatesCompose() && welcomeTemplatesLimitReached()) {
			showWelcomeTemplatesLimitToast();
			return false;
		}
		_submittedPage = page;
		if (submittedAttachmentsReady()
			&& serializeSubmittedPage().status
				== SerializeInputRichMessageStatus::EmptyContent) {
			_submittedPage = nullptr;
			showEmptySubmittedPageToast();
			return false;
		}
		if (!submitAllowed(simple, withPaymentApproved)) {
			_submittedPage = nullptr;
			return false;
		}
		if (!applySubmittedLocalState(page)) {
			_submittedPage = nullptr;
			showToast(tr::lng_edit_error(tr::now));
			return false;
		}
		_submitDeferred = false;
		cancelRichDraftAutosave();
		if (_composeAction) {
			_submittedDraft = SavedDraft(*_composeAction);
		}
		_backgroundHold = shared_from_this();
		maybeContinueSubmittedRequest();
		return true;
	}

	[[nodiscard]] bool submitSimpleText(TextWithEntities text) {
		if (_mode == Mode::Compose) {
			if (!_composeAction) {
				showToast(tr::lng_edit_error(tr::now));
				return false;
			}
			if (welcomeTemplatesCompose()) {
				if (!_composeAction->history->peer
						->canManageWelcomeMessages()) {
					return false;
				} else if (welcomeTemplatesLimitReached()) {
					showWelcomeTemplatesLimitToast();
					return false;
				}
				cancelRichDraftAutosave();
				dropDetachedReturnText();
				_session->welcomeMessages().send(
					_composeAction->history,
					std::move(text));
				return true;
			}
			auto action = *_composeAction;
			action.options = _submitOptions;
			action.clearDraft = !detachedCompose();
			auto message = Api::MessageToSend(action);
			message.textWithTags = {
				text.text,
				TextUtilities::ConvertEntitiesToTextTags(text.entities),
			};
			if (_peer->isSecretChat()) {
				if (const auto error = GetErrorForSending(_peer, {
					.text = &message.textWithTags,
				})) {
					showToast(*error);
					return false;
				} else if (!_secretSending) {
					_secretSending = true;
					const auto page = std::make_shared<const RichPage>(
						_state->richPage());
					Api::SendSecretText(
						message,
						crl::guard(this, [=](bool sent) {
						_secretSending = false;
						if (!sent) {
							showToast(
								tr::lng_secret_message_not_saved(tr::now));
							return;
						}
						if (!_windowHost
							|| hasPendingPreparation()
							|| _state->richPage() != *page) {
							return;
						}
						if (action.clearDraft) {
							action.history->clearCloudDraft(
								action.replyTo.topicRootId,
								action.replyTo.monoforumPeerId);
						}
						cancelRichDraftAutosave();
						dropDetachedReturnText();
						const auto weak = base::make_weak(this);
						if (const auto done = base::take(
							_composeOptions.submitted)) {
							done();
						}
						if (weak && weak->_windowHost) {
							weak->_windowHost->close();
						}
					}));
				}
				return false;
			}
			cancelRichDraftAutosave();
			dropDetachedReturnText();
			const auto send = [&](const Api::SendAction &resolved) {
				message.action = resolved;
				_session->api().sendMessage(std::move(message));
			};
			SendFromEditor(action, std::nullopt, true, send);
			if (const auto submitted = base::take(
					_composeOptions.submitted)) {
				submitted();
			}
			return true;
		}
		const auto item = currentSubmittedItem();
		if (!item) {
			showToast(tr::lng_edit_error(tr::now));
			return false;
		}
		Api::EditTextMessage(
			not_null{ item },
			text,
			::Data::WebPageDraft{ .removed = true },
			editMessageOptions(not_null{ item }),
			[weak = base::make_weak(this)](mtpRequestId) {
			},
			[weak = base::make_weak(this)](
					const QString &error,
					mtpRequestId) {
				if (error == u"MESSAGE_NOT_MODIFIED"_q) {
					return;
				} else if (const auto session = weak.get()) {
					session->showToast(error.isEmpty()
						? tr::lng_edit_error(tr::now)
						: error);
				}
			});
		return true;
	}

	void submitWithoutFormatting(RichPage page) {
		auto plain = FlattenRichPageToSimpleText(page);
		const auto weak = base::make_weak(this);
		const auto withPaymentApproved = [weak, page](int approved) {
			if (const auto strong = weak.get()) {
				strong->_submitOptions.starsApproved = approved;
				strong->submitWithoutFormatting(page);
			}
		};
		if (!submitAllowed(plain, withPaymentApproved)) {
			return;
		}
		if (submitSimpleText(std::move(plain)) && _windowHost) {
			_windowHost->close();
		}
	}

	[[nodiscard]] bool cancelRequested() {
		_submitDeferred = false;
		return detachedCompose()
			? deliverDetachedReturnText()
			: true;
	}

	[[nodiscard]] bool changedCancelRequested() {
		_submitDeferred = false;
		if (detachedCompose()) {
			if (_editor) {
				[[maybe_unused]] const auto committed
					= _editor->commitInlineFieldForClose();
			}
			return deliverDetachedReturnText();
		}
		if (!_closeDraftSaveActive && !hasUnsavedRichDraft()) {
			cancelRichDraftAutosave();
			return true;
		}
		startCloseWithDraftSave();
		return false;
	}

	[[nodiscard]] bool discardRequested() {
		_submitDeferred = false;
		cancelRichDraftAutosave();
		dropDetachedReturnText();
		if (!_composeAction || !_composeThreadKey) {
			return true;
		}
		const auto topicRootId = _composeThreadKey->draftKey.topicRootId();
		const auto monoforumPeerId = _composeThreadKey->draftKey.monoforumPeerId();
		const auto history = _composeAction->history;
		history->clearCloudDraft(topicRootId, monoforumPeerId);
		if (const auto thread = history->threadFor(topicRootId, monoforumPeerId)) {
			const auto cloudDraft = history->createCloudDraft(
				topicRootId,
				monoforumPeerId,
				nullptr);
			if (cloudDraft) {
				_session->api().saveDraftToCloud(not_null{ thread }, *cloudDraft);
			}
		}
		return true;
	}

	[[nodiscard]] HistoryItem *currentSubmittedItem() const {
		return _session->data().message(_articleId);
	}

	[[nodiscard]] Api::SendOptions editMessageOptions(
			not_null<HistoryItem*> item) const {
		auto options = _submitOptions;
		options.scheduled = item->isScheduled() ? item->date() : 0;
		options.scheduleRepeatPeriod = item->scheduleRepeatPeriod();
		options.shortcutId = item->shortcutId();
		return options;
	}

	[[nodiscard]] HistoryItem *ensureComposeLocalItem() {
		if (const auto item = currentSubmittedItem()) {
			return item;
		}
		if (!_composeAction) {
			return nullptr;
		}
		auto action = *_composeAction;
		action.options = _submitOptions;
		const auto history = action.history;
		const auto peer = history->peer;
		auto flags = NewMessageFlags(peer);
		if (action.replyTo) {
			flags |= MessageFlag::HasReplyInfo;
		}
		Api::FillMessagePostFlags(action, peer, flags);
		if (action.options.scheduled) {
			flags |= MessageFlag::IsOrWasScheduled;
		}
		if (action.options.shortcutId) {
			flags |= MessageFlag::ShortcutMessage;
		}
		if (!action.options.scheduled
			&& !action.options.shortcutId
			&& submitWouldBeEphemeral(std::nullopt)) {
			flags |= MessageFlag::Ephemeral;
		}
		const auto starsPaid = std::min(
			peer->starsPerMessageChecked(),
			action.options.starsApproved);
		return history->addNewLocalMessage({
			.id = _articleId.msg,
			.flags = flags,
			.from = NewMessageFromId(action),
			.replyTo = action.replyTo,
			.date = NewMessageDate(action.options),
			.scheduleRepeatPeriod = action.options.scheduleRepeatPeriod,
			.shortcutId = action.options.shortcutId,
			.starsPaid = starsPaid,
			.postAuthor = NewMessagePostAuthor(action),
			.effectId = action.options.effectId,
			.suggest = HistoryMessageSuggestInfo(action.options),
		}, TextWithEntities(), MTP_messageMediaEmpty());
	}

	[[nodiscard]] bool keepsInlineRichPage() const {
		return (_mode == Mode::Edit)
			&& _edited
			&& _edited->inlinePage
			&& _edited->inlinePage->part;
	}

	[[nodiscard]] bool applySubmittedLocalState(
			const std::shared_ptr<const RichPage> &page) {
		if (welcomeTemplatesCompose()) {
			return true;
		}
		const auto item = (_mode == Mode::Compose)
			? ensureComposeLocalItem()
			: currentSubmittedItem();
		if (!item) {
			return false;
		}
		if (keepsInlineRichPage()) {
			item->setFullRichPage(page);
			return true;
		}
		item->applyLocalRichPage(page);
		_submittedCommand = (_mode == Mode::Compose)
			&& !_peer->isUser()
			&& !_groupEphemeralReply
			&& _session->ephemeralMessages().hasEphemeralCommand(
				_peer,
				item->originalText().text);
		return true;
	}

	void restoreEditedItem() {
		if (!_edited) {
			return;
		}
		if (const auto item = currentSubmittedItem()) {
			if (keepsInlineRichPage()) {
				if (_edited->fullPage) {
					item->setFullRichPage(_edited->fullPage);
				} else {
					item->clearFullRichPage();
				}
				return;
			}
			item->applyLocalRichPage(_edited->inlinePage, _edited->summary);
			if (_edited->fullPage) {
				item->setFullRichPage(_edited->fullPage);
			}
		}
	}

	void finishSubmittedWork() {
		_submitApiRequested = false;
		_submittedPage = nullptr;
		_backgroundHold = nullptr;
	}

	void failSubmittedWork(bool showToast) {
		if (showToast) {
			showAttachmentFailedToast();
		}
		if (_mode == Mode::Edit) {
			restoreEditedItem();
		} else if (const auto item = currentSubmittedItem()) {
			item->sendFailed();
		}
		finishSubmittedWork();
	}

	void discardSubmittedLocalItem() {
		if (_mode == Mode::Edit) {
			restoreEditedItem();
		} else if (const auto item = currentSubmittedItem()) {
			item->destroy();
		}
	}

	[[nodiscard]] SerializeInputRichMessageMode submittedSerializeMode() const {
		switch (_submitType) {
		case ShowWindowDescriptor::SubmitType::Send:
		case ShowWindowDescriptor::SubmitType::Save:
			return SerializeInputRichMessageMode::FinalSubmit;
		}
		return SerializeInputRichMessageMode::Draft;
	}

	void showEmptySubmittedPageToast() const {
		showToast(tr::lng_article_submit_empty(tr::now));
	}

	[[nodiscard]] bool pageContainsAttachment(
			const std::vector<RichPage::Block> &blocks,
			const AttachmentRecord &attachment) const {
		for (const auto &block : blocks) {
			if (blockMatchesAttachment(block, attachment)
				|| pageContainsAttachment(block.blocks, attachment)) {
				return true;
			}
			for (const auto &item : block.listItems) {
				if (pageContainsAttachment(item.blocks, attachment)) {
					return true;
				}
			}
		}
		return false;
	}

	[[nodiscard]] bool submittedPageContainsAttachment(
			const AttachmentRecord &attachment) const {
		return _submittedPage
			&& pageContainsAttachment(_submittedPage->blocks, attachment);
	}

	[[nodiscard]] bool hasFailedSubmittedAttachments() const {
		for (const auto &attachment : _attachments) {
			if (attachment.state == AttachmentState::Failed
				&& submittedPageContainsAttachment(attachment)) {
				return true;
			}
		}
		return false;
	}

	[[nodiscard]] bool submittedAttachmentsReady() const {
		for (const auto &attachment : _attachments) {
			if (submittedPageContainsAttachment(attachment)
				&& attachment.state != AttachmentState::Ready) {
				return false;
			}
		}
		return true;
	}

	[[nodiscard]] bool patchReadyAttachmentBlock(
			RichPage::Block &block,
			const AttachmentRecord &attachment) const {
		if (attachment.state != AttachmentState::Ready) {
			return false;
		}
		switch (attachment.blockKind) {
		case RichPage::BlockKind::Photo:
			if (!attachment.serverPhoto || !attachment.serverMediaId) {
				return false;
			}
			block.photoId = attachment.serverMediaId;
			block.photo = attachment.serverPhoto;
			return true;
		case RichPage::BlockKind::Video:
		case RichPage::BlockKind::Audio:
		case RichPage::BlockKind::File:
			if (!attachment.serverDocument || !attachment.serverMediaId) {
				return false;
			}
			block.documentId = attachment.serverMediaId;
			block.document = attachment.serverDocument;
			return true;
		default:
			return false;
		}
	}

	[[nodiscard]] bool patchReadyGroupedMediaItem(
			RichPage::GroupedMediaItem &item,
			const AttachmentRecord &attachment) const {
		if (attachment.state != AttachmentState::Ready
			|| !groupedMediaItemMatchesAttachment(item, attachment)) {
			return false;
		}
		switch (attachment.blockKind) {
		case RichPage::BlockKind::Photo:
			if (!attachment.serverPhoto || !attachment.serverMediaId) {
				return false;
			}
			item.photoId = attachment.serverMediaId;
			item.photo = attachment.serverPhoto;
			return true;
		case RichPage::BlockKind::Video:
			if (!attachment.serverDocument || !attachment.serverMediaId) {
				return false;
			}
			item.documentId = attachment.serverMediaId;
			item.document = attachment.serverDocument;
			return true;
		default:
			return false;
		}
	}

	[[nodiscard]] bool patchReadyAttachmentInBlock(
			RichPage::Block &block,
			const AttachmentRecord &attachment) const {
		if (block.kind == RichPage::BlockKind::GroupedMedia) {
			auto patchedAny = false;
			auto patchedAll = true;
			for (auto &item : block.mediaItems) {
				if (groupedMediaItemMatchesAttachment(item, attachment)) {
					patchedAny = true;
					if (!patchReadyGroupedMediaItem(item, attachment)) {
						patchedAll = false;
					}
				}
			}
			return patchedAny && patchedAll;
		}
		return patchReadyAttachmentBlock(block, attachment);
	}

	[[nodiscard]] bool patchSubmittedBlocks(
			std::vector<RichPage::Block> &blocks) const {
		for (auto &block : blocks) {
			for (const auto &attachment : _attachments) {
				if (blockMatchesAttachment(block, attachment)
					&& !patchReadyAttachmentInBlock(block, attachment)) {
					return false;
				}
			}
			if (!patchSubmittedBlocks(block.blocks)) {
				return false;
			}
			for (auto &item : block.listItems) {
				if (!patchSubmittedBlocks(item.blocks)) {
					return false;
				}
			}
		}
		return true;
	}

	[[nodiscard]] SerializeInputRichMessageResult serializeSubmittedPage() {
		if (!_submittedPage) {
			return {};
		}
		for (auto &attachment : _attachments) {
			if (attachment.origin) {
				refreshAttachmentInput(attachment);
			}
		}
		const auto page = std::make_shared<RichPage>(*_submittedPage);
		_submittedPage = page;
		return patchSubmittedBlocks(page->blocks)
			? SerializeInputRichMessage(
				_session,
				*page,
				submittedSerializeMode())
			: SerializeInputRichMessageResult();
	}

	void maybeContinueSubmittedRequest() {
		if (!_submittedPage
			|| _submitApiRequested
			|| _session->account().loggingOut()
			|| _session->account().destroyingSession()) {
			return;
		}
		if (hasFailedSubmittedAttachments()) {
			failSubmittedWork(false);
			return;
		}
		if (!submittedAttachmentsReady()) {
			return;
		}
		const auto richMessage = serializeSubmittedPage();
		if (richMessage.status == SerializeInputRichMessageStatus::EmptyContent) {
			showEmptySubmittedPageToast();
			discardSubmittedLocalItem();
			restartRichDraftAutosave();
			finishSubmittedWork();
			return;
		} else if (richMessage.status != SerializeInputRichMessageStatus::Success
			|| !richMessage.value) {
			failSubmittedWork(true);
			return;
		}
		if (welcomeTemplatesCompose()) {
			if (!_composeAction->history->peer
					->canManageWelcomeMessages()) {
				finishSubmittedWork();
				return;
			} else if (welcomeTemplatesLimitReached()) {
				showWelcomeTemplatesLimitToast();
				restartRichDraftAutosave();
				finishSubmittedWork();
				return;
			}
			const auto page = std::make_shared<RichPage>(*_submittedPage);
			if (!patchSubmittedBlocks(page->blocks)) {
				failSubmittedWork(true);
				return;
			}
			dropDetachedReturnText();
			const auto session = _session;
			_session->welcomeMessages().sendRich(
				_composeAction->history,
				[session, page] {
					auto serialized = SerializeInputRichMessage(
						session,
						*page,
						SerializeInputRichMessageMode::FinalSubmit);
					const auto success = (serialized.status
						== SerializeInputRichMessageStatus::Success);
					return (success && serialized.value)
						? std::move(serialized.value)
						: std::optional<MTPInputRichMessage>();
				});
			finishSubmittedWork();
			return;
		}
		const auto item = currentSubmittedItem();
		if (!item) {
			finishSubmittedWork();
			return;
		}
		_submitApiRequested = true;
		if (_mode == Mode::Compose) {
			if (_submittedCommand
				&& !_session->ephemeralMessages().hasEphemeralCommand(
					_peer,
					item->originalText().text)) {
				const auto page = std::make_shared<RichPage>(*_submittedPage);
				if (patchSubmittedBlocks(page->blocks)) {
					item->applyLocalRichPage(page);
				}
				failSubmittedWork(false);
				return;
			}
			auto action = *_composeAction;
			action.options = _submitOptions;
			action.clearDraft = !detachedCompose();
			dropDetachedReturnText();
			if (!_attachments.empty()) {
				item->setRichPage(_submittedPage);
			}
			const auto send = [&](const Api::SendAction &resolved) {
				if (ephemeralReplyRemoved()) {
					discardSubmittedLocalItem();
					return;
				}
				_session->api().sendRichMessage(
					item,
					*richMessage.value,
					resolved,
					_reopenRefused);
			};
			SendFromEditor(
				action,
				_submittedDraft,
				_windowHost != nullptr,
				send);
			finishSubmittedWork();
			return;
		}
		Api::EditRichMessage(
			not_null{ item },
			[weak = base::make_weak(this)] {
				if (const auto session = weak.get()) {
					auto richMessage = session->serializeSubmittedPage();
					return (richMessage.status
						== SerializeInputRichMessageStatus::Success)
						? std::move(richMessage.value)
						: std::optional<MTPInputRichMessage>();
				}
				return std::optional<MTPInputRichMessage>();
			},
			editMessageOptions(not_null{ item }),
			[weak = base::make_weak(this)](mtpRequestId) {
				if (const auto session = weak.get()) {
					session->finishSubmittedWork();
				}
			},
			[weak = base::make_weak(this)](const QString &error, mtpRequestId) {
				if (const auto session = weak.get()) {
					session->restoreEditedItem();
					if (error != u"MESSAGE_NOT_MODIFIED"_q) {
						session->showToast(error.isEmpty()
							? tr::lng_edit_error(tr::now)
							: error);
					}
					session->finishSubmittedWork();
				}
			});
	}

	void requestSubmit(Api::SendOptions options) {
		_submitOptions = std::move(options);
		if (hasPendingPreparation()) {
			_submitDeferred = true;
			return;
		}
		if (hasVisibleFailedAttachments()) {
			showAttachmentFailedToast();
			return;
		}
		simulateSubmitClick();
	}

	void setupSubmitButton(not_null<Ui::RpWidget*> button) {
		_submitButton = button;
		if (_mode != Mode::Compose) {
			return;
		}
		const auto show = _editorShow;
		if (!show) {
			return;
		}
		const auto weak = base::make_weak(this);
		const auto submit = [weak](Api::SendOptions options) {
			if (const auto session = weak.get()) {
				session->requestSubmit(std::move(options));
			}
		};
		SendMenu::SetupMenuAndShortcuts(
			button,
			show,
			[details = _sendMenuDetails] { return details; },
			SendMenu::DefaultCallback(show, submit));
	}

	void requestMedia(
			not_null<Widget*> editor,
			QPointer<QWidget> parent,
			std::optional<State::ReplaceTarget> replaceTarget,
			RequestMediaType type) {
		if (!parent) {
			return;
		}
		_editor = editor;
		const auto weak = base::make_weak(this);
		const auto editorPointer = QPointer<Widget>(editor.get());
		const auto replacing = replaceTarget.has_value();
		const auto filter = (type == RequestMediaType::PhotoVideo)
			? FileDialog::PhotoVideoFilesFilter()
			: (type == RequestMediaType::Audio)
			? FileDialog::AudioFilesFilter()
			: (type == RequestMediaType::File)
			? FileDialog::AllFilesFilter()
			: FileDialog::PhotoVideoAudioFilesFilter();
		auto callback = [
			weak,
			editorPointer,
			type,
			replaceTarget = std::move(replaceTarget)
		](FileDialog::OpenResult &&result) mutable {
			if (const auto session = weak.get()) {
				session->handleMediaDialogResult(
					editorPointer,
					std::move(result),
					std::move(replaceTarget),
					type);
			}
		};
		if (replacing) {
			FileDialog::GetOpenPath(
				std::move(parent),
				tr::lng_choose_file(tr::now),
				filter,
				std::move(callback));
		} else {
			FileDialog::GetOpenPaths(
				std::move(parent),
				tr::lng_choose_files(tr::now),
				filter,
				std::move(callback));
		}
	}

	void requestMap(
			not_null<Widget*> editor,
			QPointer<QWidget> parent,
			rpl::producer<> closeRequests) {
		if (!parent) {
			return;
		}
		_editor = editor;
		const auto config = Ui::ResolveMapsConfig(_session);
		if (!Ui::LocationPicker::Available(config)) {
			return;
		}
		const auto weak = base::make_weak(this);
		const auto editorPointer = QPointer<Widget>(editor.get());
		Ui::LocationPicker::Show({
			.parent = static_cast<Ui::RpWidget*>(parent.data()),
			.config = config,
			.chooseLabel = tr::lng_maps_point_send(),
			.callback = [weak, editorPointer](
					::Data::LocationPoint point,
					::Core::GeoAddress address) {
				if (const auto session = weak.get()) {
					session->applyMapSelection(
						editorPointer,
						point,
						std::move(address.name));
				}
			},
			.quit = [] { Shortcuts::Launch(Shortcuts::Command::Quit); },
			.storageId = _session->local().resolveStorageIdBots(),
			.closeRequests = std::move(closeRequests),
		});
	}

	[[nodiscard]] ::Data::Thread *titleThread() const {
		if (_composeAction) {
			return _composeAction->history->threadFor(
				_composeAction->replyTo.topicRootId,
				_composeAction->replyTo.monoforumPeerId);
		} else if (const auto item = currentSubmittedItem()) {
			if (const auto topic = item->topic()) {
				return topic;
			} else if (const auto sublist = item->savedSublist()) {
				return sublist;
			}
			return item->history();
		}
		return nullptr;
	}

	[[nodiscard]] QString windowTitle() const {
		const auto word = (_mode == Mode::Compose)
			? tr::lng_article_editor_title(tr::now)
			: tr::lng_article_editor_title_editing(tr::now);
		const auto settings = Core::App().settings().windowTitleContent();
		const auto thread = settings.hideChatName ? nullptr : titleThread();
		const auto topic = thread ? thread->asTopic() : nullptr;
		const auto name = !thread
			? QString()
			: topic
			? topic->title()
			: thread->owningHistory()->peer->isSelf()
			? tr::lng_saved_messages(tr::now)
			: thread->owningHistory()->peer->name();
		const auto user = (!settings.hideAccountName
			&& Core::App().domain().accountsAuthedCount() > 1)
			? st::wrap_rtl(_session->user()->name())
			: QString();
		return word
			+ (name.isEmpty()
				? QString()
				: u" \u00B7 "_q + st::wrap_rtl(name))
			+ (user.isEmpty() ? QString() : u" @ "_q + user);
	}

	void showWindow(bool changed = false) {
		_backgroundHold = shared_from_this();
		registerLive();
		trackComposeThreadWindow();
		if (_peer->isSecretChat()) {
			const auto self = shared_from_this();
			_windowHost = ShowWindow({
				.session = _session,
				.peer = _peer,
				.state = _state,
				.title = windowTitle(),
				.simpleTextOnly = true,
				.centerOver = _controller
					? _controller->widget()->geometry()
					: QRect(),
				.showCreated = [self](
						std::shared_ptr<ChatHelpers::Show> show) {
					const auto window = show->toastParent()->window();
					Core::App().screenshotProtection().addAmbientReason(
						window,
						rpl::single(true),
						self->_lifetime);
					self->setEditorShow(std::move(show));
				},
				.editorCreated = [self](not_null<Widget*> editor) {
					self->_editor = editor;
				},
				.confirmed = [self] { return self->submitRequested(); },
				.closed = [self] { self->windowClosed(); },
			});
			return;
		}
		auto descriptor = ShowWindowDescriptor{
			.session = _session,
			.peer = _peer,
			.state = _state,
			.title = windowTitle(),
			.submitType = _submitType,
			.changed = changed,
			.centerOver = [&] {
				const auto controller = _controller.get();
				return controller
					? controller->widget()->geometry()
					: QRect();
			}(),
			.discarded = _composeAction
				? Fn<bool()>([session = shared_from_this()] {
					return session->discardRequested();
				})
				: Fn<bool()>(),
			.showCreated = [session = shared_from_this()](
					std::shared_ptr<ChatHelpers::Show> show) {
				session->setEditorShow(std::move(show));
			},
			.editorCreated = [session = shared_from_this()](
					not_null<Widget*> editor) {
				session->editorCreated(editor);
			},
			.cancelled = [session = shared_from_this()] {
				return session->cancelRequested();
			},
			.changedCancelled = (_mode == Mode::Compose)
				? Fn<bool()>([session = shared_from_this()] {
					return session->changedCancelRequested();
				})
				: Fn<bool()>(),
			.confirmed = [session = shared_from_this()] {
				return session->submitRequested();
			},
			.setupSubmitButton = [session = shared_from_this()](
					not_null<Ui::RpWidget*> button) {
				session->setupSubmitButton(button);
			},
			.requestMedia = [session = shared_from_this()](
					not_null<Widget*> editor,
					QPointer<QWidget> parent,
					std::optional<State::ReplaceTarget> replaceTarget,
					RequestMediaType type) {
				session->requestMedia(
					editor,
					std::move(parent),
					std::move(replaceTarget),
					type);
			},
			.applyPreparedMedia = [session = shared_from_this()](
					not_null<Widget*> editor,
					PreparedList list,
					PreparedMediaPasteTarget target) {
				session->applyPreparedMedia(
					QPointer<Widget>(editor.get()),
					std::move(list),
					std::move(target));
			},
			.prepareDeferredMedia = [session = shared_from_this()](
					not_null<Widget*> editor,
					PreparedList list,
					Fn<void(
						std::vector<std::optional<RichPage::Block>>)> done) {
				session->prepareDeferredMedia(
					QPointer<Widget>(editor.get()),
					std::move(list),
					std::move(done));
			},
			.requestPhotoEditSource = [session = shared_from_this()](
					uint64 photoId,
					Fn<void(QImage)> done) {
				session->photoEditSource(photoId, std::move(done));
			},
			.replacePhotoWithList = [session = shared_from_this()](
					not_null<Widget*> editor,
					PreparedList list,
					State::ReplaceTarget replaceTarget) {
				session->replaceMediaWithPreparedList(
					QPointer<Widget>(editor.get()),
					std::move(list),
					std::move(replaceTarget));
			},
			.mediaUploadState = [session = shared_from_this()](
					uint64 mediaId) {
				return session->mediaUploadStateForMedia(mediaId);
			},
			.cancelMediaUpload = [session = shared_from_this()](
					not_null<Widget*> editor,
					uint64 mediaId) {
				session->cancelMediaUploadByMediaId(mediaId);
			},
			.addMediaAndGroupWithBlock = [session = shared_from_this()](
					not_null<Widget*> editor,
					State::BlockPath path,
					QPointer<QWidget> parent) {
				session->addMediaAndGroupWithBlock(
					editor,
					std::move(path),
					std::move(parent));
			},
			.requestMap = [session = shared_from_this()](
					not_null<Widget*> editor,
					QPointer<QWidget> parent,
					rpl::producer<> closeRequests) {
				session->requestMap(
					editor,
					std::move(parent),
					std::move(closeRequests));
			},
			.closed = [weak = weak_from_this()] {
				if (const auto session = weak.lock()) {
					session->windowClosed();
				}
			},
			.showLimitToast = [session = shared_from_this()](
					RichMessageLimitError error) {
				session->showRichMessageLimitToast(error);
			},
		};
		_windowHost = ShowWindow(std::move(descriptor));
		restoreComposeDraftAttachments();
		if (_composeAction && _composeThreadKey && _openedWithInput) {
			restartRichDraftAutosave();
		}
	}

	void releaseWindow() {
		releaseComposeThreadWindow();
		_editor = nullptr;
		_submitButton = nullptr;
		_windowHost = nullptr;
		_editorShow = nullptr;
		_pendingPhotoEditSources.clear();
		_photoEditSourceLifetime.destroy();
	}

	void windowClosed() {
		cancelRichDraftAutosave();
		cancelCloseWithDraftSave(_closeDraftSaveGeneration);
		releaseWindow();
		if (!_submittedPage && !_submitApiRequested) {
			_backgroundHold = nullptr;
			// Sync the local draft and the chat input field with the
			// cloud draft saved on close, like an incoming server draft
			// update: simple-text drafts go back into the message field,
			// rich drafts show the draft preview. Must happen after the
			// compose entry is released above, otherwise the field code
			// still bypasses normal draft handling and skips the update.
			// Skipped when no cloud draft object exists at all: then this
			// editor never wrote one (blank open, blank close) or sent it,
			// and syncing would wipe an unrelated local draft (e.g.
			// reply-only) through the cloud-to-local clear branch. Only a
			// text that waited behind the draft preview is shown then.
			syncFieldWithCloudDraftAfterClose();
			if (_composeThreadKey) {
				ShowWaitingDraft(*_composeAction);
			}
		}
	}

public:
	static void CloseAll() {
		auto live = std::vector<std::weak_ptr<ArticleSession>>();
		std::swap(live, Live());
		for (const auto &weak : live) {
			if (const auto strong = weak.lock()) {
				strong->forceClose(Core::App().passcodeLocked());
			}
		}
	}

	[[nodiscard]] static ArticleSession *FindEditWindow(
		not_null<Main::Session*> session,
		FullMsgId itemId);

	[[nodiscard]] static bool ActivateEditWindow(
		not_null<Main::Session*> session,
		FullMsgId itemId);

	[[nodiscard]] static std::shared_ptr<ChatHelpers::Show> ActiveShow(
		not_null<Main::Session*> session);

private:
	// Registry of all editor sessions that currently own a window, so that
	// they can be force-closed on session clear or application shutdown.
	[[nodiscard]] static std::vector<std::weak_ptr<ArticleSession>> &Live() {
		static auto result = std::vector<std::weak_ptr<ArticleSession>>();
		return result;
	}

	void registerLive() {
		auto &live = Live();
		live.erase(
			std::remove_if(
				live.begin(),
				live.end(),
				[](const std::weak_ptr<ArticleSession> &weak) {
					return weak.expired();
				}),
			live.end());
		live.push_back(weak_from_this());
	}

	// Destroys the editor window synchronously and releases the self-hold,
	// except at a passcode lock: a submitted article keeps sending, and one
	// with no chat draft, not taken back by its composer, reopens on unlock.
	// The caller must hold a strong reference (see CloseAll() and the session
	// clear handler) so that the eventual ~ArticleSession runs after this
	// returns rather than re-entrantly.
	//
	// Runs on passcode lock, account switch and application shutdown, so
	// it must stay synchronous and must not start network requests on
	// logout or shutdown: an unsaved article state is captured into the
	// in-memory cloud draft and its server save is only scheduled (on a
	// passcode lock an unsaved rich edit is saved right away). The cloud
	// draft is mirrored to the local draft / input field either way.
	void forceClose(bool locked) {
		if (!_windowHost && !_backgroundHold) {
			return;
		}
		const auto retry = _richDraftAutosaveRetryPending;
		const auto hadUnsaved = hasUnsavedRichDraft();
		cancelRichDraftAutosave();
		cancelCloseWithDraftSave(_closeDraftSaveGeneration);
		const auto unsaved = hadUnsaved || _richDraftAutosaveRetryPending;
		if (_editor) {
			[[maybe_unused]] const auto committed
				= _editor->commitInlineField();
		}
		const auto submitted = _submittedPage || _submitApiRequested;
		if (!submitted && detachedCompose() && _composeOptions.returnText) {
			deliverDetachedReturnText();
		}
		const auto keep = locked
			&& !submitted
			&& (_mode == Mode::Edit || _composeOptions.returnText);
		const auto sync = !submitted && _composeAction && _composeThreadKey;
		if (sync && unsaved) {
			if (const auto prepared = prepareRichDraftForAutosave(false)) {
				const auto history = _composeAction->history;
				const auto topicRootId = _composeThreadKey->draftKey.topicRootId();
				const auto monoforumPeerId
					= _composeThreadKey->draftKey.monoforumPeerId();
				const auto save = locked
					&& prepared->hasRichMessage()
					&& (retry
						|| !::Data::DraftsAreEqual(
							history->cloudDraft(topicRootId, monoforumPeerId),
							&*prepared));
				const auto cloudDraft = history->createCloudDraft(
					topicRootId,
					monoforumPeerId,
					&*prepared);
				const auto thread = history->threadFor(
					topicRootId,
					monoforumPeerId);
				if (save && cloudDraft && thread) {
					_session->api().saveDraftToCloud(
						not_null{ thread },
						*cloudDraft);
				}
			}
		}
		releaseWindow();
		if (locked && submitted) {
			return;
		}
		if (keep) {
			_submitDeferred = false;
			_sendPayment.clear();
			Core::App().passcodeLockChanges(
			) | rpl::take(1) | rpl::on_next([=] {
				showWindow(true);
			}, _lifetime);
			return;
		}
		_backgroundHold = nullptr;
		if (sync) {
			syncFieldWithCloudDraftAfterClose();
		}
		if (sync && unsaved) {
			const auto history = _composeAction->history;
			if (const auto thread = history->threadFor(
					_composeThreadKey->draftKey.topicRootId(),
					_composeThreadKey->draftKey.monoforumPeerId())) {
				_session->api().saveDraftToCloudDelayed(not_null{ thread });
			}
		}
	}

	void handleMediaDialogResult(
		QPointer<Widget> editor,
		FileDialog::OpenResult &&result,
		std::optional<State::ReplaceTarget> replaceTarget,
		RequestMediaType requestType) {
		auto showError = [=](tr::phrase<> phrase) {
			showToast(phrase(tr::now));
		};
		if (replaceTarget) {
			auto list = Storage::PreparedFileFromFilesDialog(
				std::move(result),
				[](const PreparedList &) {
					return true;
				},
				showError,
				st::sendMediaPreviewSize,
				true);
			if (!list) {
				return;
			}
			if (CountAcceptedPreparedFiles(*list) != 1) {
				showToast(tr::lng_send_media_invalid_files(tr::now));
				return;
			}
			applyPreparedList(
				editor,
				std::move(*list),
				++_prepareBatchId,
				AttachmentInsertMode::ReplaceBlock,
				std::nullopt,
				std::move(replaceTarget),
				std::nullopt,
				requestType);
			return;
		}

		const auto show = resolveShow();
		const auto peer = _peer;
		auto list = result.remoteContent.isEmpty()
			? Storage::PrepareMediaList(
				result.paths,
				st::sendMediaPreviewSize,
				true,
				[show, peer](const PreparedList &rejected) {
					if (show && show->valid()) {
						::Data::ShowSendError(
							show,
							peer,
							rejected,
							std::nullopt,
							true,
							true);
					}
				})
			: Storage::PrepareMediaFromImage(
				QImage(),
				std::move(result.remoteContent),
				st::sendMediaPreviewSize);
		if (list.files.empty() && list.filesToProcess.empty()) {
			return;
		}
		applyPreparedList(
			editor,
			std::move(list),
			++_prepareBatchId,
			AttachmentInsertMode::Normal,
			std::nullopt,
			std::nullopt,
			std::nullopt,
			requestType);
	}

	void applyPreparedMedia(
			QPointer<Widget> editor,
			PreparedList list,
			PreparedMediaPasteTarget target) {
		if (!editor) {
			return;
		}
		if (list.error != PreparedList::Error::None) {
			showToast(tr::lng_send_media_invalid_files(tr::now));
			return;
		}
		applyPreparedList(
			editor,
			std::move(list),
			++_prepareBatchId,
			AttachmentInsertMode::ClipboardPaste,
			std::move(target));
	}

	void replaceMediaWithPreparedList(
			QPointer<Widget> editor,
			PreparedList list,
			State::ReplaceTarget replaceTarget) {
		if (!editor) {
			return;
		}
		if (list.error != PreparedList::Error::None) {
			showToast(tr::lng_send_media_invalid_files(tr::now));
			return;
		}
		if (!list.files.empty()) {
			Storage::UpdateImageDetails(
				list.files.front(),
				st::sendMediaPreviewSize,
				PhotoSideLimit(true));
		}
		applyPreparedList(
			editor,
			std::move(list),
			++_prepareBatchId,
			AttachmentInsertMode::ReplaceBlock,
			std::nullopt,
			std::move(replaceTarget));
	}

	void photoEditSource(uint64 photoId, Fn<void(QImage)> done) {
		if (const auto i = _originalMediaImages.find(photoId);
			i != end(_originalMediaImages)) {
			done(i->second);
			return;
		}
		for (const auto &attachment : _attachments) {
			if ((attachment.blockKind == RichPage::BlockKind::Photo)
				&& mediaIdMatchesAttachment(photoId, attachment)) {
				const auto i = _originalMediaImages.find(
					attachment.localMediaId);
				if (i != end(_originalMediaImages)) {
					done(i->second);
					return;
				}
				break;
			}
		}
		const auto photo = _session->data().photo(PhotoId(photoId));
		const auto media = photo->createMediaView();
		photo->clearFailed(::Data::PhotoSize::Large);
		media->wanted(::Data::PhotoSize::Large, photoEditOrigin());
		if (const auto large = media->image(::Data::PhotoSize::Large)) {
			_pendingPhotoEditSources.remove(photoId);
			done(large->original());
			return;
		}
		const auto i = _pendingPhotoEditSources.find(photoId);
		if (i != end(_pendingPhotoEditSources)) {
			i->second.done = std::move(done);
			return;
		}
		_pendingPhotoEditSources.emplace(photoId, PendingPhotoEditSource{
			.media = media,
			.done = std::move(done),
		});
		if (!_photoEditSourceLifetime) {
			_session->downloaderTaskFinished(
			) | rpl::on_next([=] {
				checkPendingPhotoEditSources();
			}, _photoEditSourceLifetime);
		}
	}

	void checkPendingPhotoEditSources() {
		auto completed = std::vector<std::pair<Fn<void(QImage)>, QImage>>();
		for (auto i = begin(_pendingPhotoEditSources)
			; i != end(_pendingPhotoEditSources);) {
			const auto &media = i->second.media;
			if (const auto large = media->image(::Data::PhotoSize::Large)) {
				completed.emplace_back(
					std::move(i->second.done),
					large->original());
				i = _pendingPhotoEditSources.erase(i);
			} else if (media->owner()->failed(::Data::PhotoSize::Large)) {
				i = _pendingPhotoEditSources.erase(i);
			} else {
				++i;
			}
		}
		for (auto &[done, image] : completed) {
			done(std::move(image));
		}
		if (_pendingPhotoEditSources.empty()) {
			_photoEditSourceLifetime.destroy();
		}
	}

	[[nodiscard]] MediaUploadState mediaUploadStateForMedia(uint64 mediaId) {
		for (const auto &attachment : _attachments) {
			if (mediaIdMatchesAttachment(mediaId, attachment)) {
				const auto uploading
					= (attachment.state == AttachmentState::Uploading)
						|| (attachment.state == AttachmentState::Finalizing);
				return { .uploading = uploading };
			}
		}
		return {};
	}

	void cancelMediaUploadByMediaId(uint64 mediaId) {
		auto uploadId = FullMsgId();
		for (const auto &attachment : _attachments) {
			if (mediaIdMatchesAttachment(mediaId, attachment)) {
				uploadId = attachment.uploadId;
				break;
			}
		}
		if (uploadId) {
			eraseAttachment(uploadId);
		}
	}

	void addMediaAndGroupWithBlock(
			not_null<Widget*> editor,
			State::BlockPath anchor,
			QPointer<QWidget> parent) {
		if (!parent) {
			return;
		}
		_editor = editor;
		const auto weak = base::make_weak(this);
		const auto editorPointer = QPointer<Widget>(editor.get());
		auto callback = [weak, editorPointer, anchor = std::move(anchor)](
				FileDialog::OpenResult &&result) mutable {
			if (const auto session = weak.get()) {
				session->applyAddToCollageList(
					editorPointer,
					std::move(result),
					std::move(anchor));
			}
		};
		FileDialog::GetOpenPaths(
			std::move(parent),
			tr::lng_choose_files(tr::now),
			FileDialog::PhotoVideoFilesFilter(),
			std::move(callback));
	}

	void applyAddToCollageList(
			QPointer<Widget> editor,
			FileDialog::OpenResult &&result,
			State::BlockPath anchor) {
		if (!editor) {
			return;
		}
		auto showError = [=](tr::phrase<> phrase) {
			showToast(phrase(tr::now));
		};
		auto list = Storage::PreparedFileFromFilesDialog(
			std::move(result),
			[](const PreparedList &) {
				return true;
			},
			showError,
			st::sendMediaPreviewSize,
			_session->premium());
		if (!list) {
			return;
		}
		const auto selection = _state->preparedSelectionForBlock(anchor);
		auto target = PreparedMediaPasteTarget{
			.blockDrop = Markdown::PreparedEditBlockDropTarget{
				.container = selection.blocks.container,
				.insertIndex = anchor.index + 1,
			},
		};
		applyPreparedList(
			editor,
			std::move(*list),
			++_prepareBatchId,
			AttachmentInsertMode::ClipboardPaste,
			std::move(target),
			std::nullopt,
			anchor);
	}

	void applyPreparedList(
		QPointer<Widget> editor,
		PreparedList list,
		uint64 batchId,
		AttachmentInsertMode insertMode = AttachmentInsertMode::Normal,
		std::optional<PreparedMediaPasteTarget> insertTarget = std::nullopt,
		std::optional<State::ReplaceTarget> replaceTarget = std::nullopt,
		std::optional<State::BlockPath> groupAnchor = std::nullopt,
		RequestMediaType requestType = RequestMediaType::PhotoVideoAudio) {
		const auto effectiveInsertMode = replaceTarget
			? AttachmentInsertMode::ReplaceBlock
			: insertMode;
		const auto replacing = IsReplacing(effectiveInsertMode, replaceTarget);
		const auto reservesPrefix = !replacing
			&& (requestType != RequestMediaType::PhotoVideoAudio);
		auto totalCount = int(list.files.size() + list.filesToProcess.size());
		if (reservesPrefix) {
			const auto freeSlots = std::max(
				_limits.maxMedia
					- CountRichPageMedia(_state->richPage())
					- pendingAttachmentPlaceholders(),
				0);
			const auto retainedCount = std::min(totalCount, freeSlots);
			if (retainedCount < totalCount) {
				const auto retainedPrepared = std::min(
					retainedCount,
					int(list.files.size()));
				list.files.erase(
					list.files.begin() + retainedPrepared,
					list.files.end());
				list.filesToProcess.erase(
					list.filesToProcess.begin()
						+ (retainedCount - retainedPrepared),
					list.filesToProcess.end());
				totalCount = retainedCount;
				showRichMessageLimitToast(RichMessageLimitError::Media);
			}
		} else {
			auto accepted = replacing
				? CountAcceptedPreparedFiles(list)
				: totalCount;
			if (groupAnchor) {
				accepted = int(list.filesToProcess.size());
				for (const auto &file : list.files) {
					if (file.type == PreparedFileType::Photo
						|| file.type == PreparedFileType::Video
						|| IsAnimatedGif(file)) {
						++accepted;
					}
				}
			}
			if (accepted
				&& exceedsMediaLimitWith(replacing ? 0 : accepted)) {
				showRichMessageLimitToast(RichMessageLimitError::Media);
				return;
			}
		}
		if (replacing) {
			if (!list.files.empty()) {
				applyPreparedFile(
					editor,
					std::move(list.files.front()),
					batchId,
					0,
					effectiveInsertMode,
					std::move(replaceTarget),
					requestType);
			} else if (!list.filesToProcess.empty()) {
				_prepareQueue.push_back({
					.editor = editor,
					.file = std::move(list.filesToProcess.front()),
					.batchId = batchId,
					.order = 0,
					.insertMode = effectiveInsertMode,
					.replaceTarget = std::move(replaceTarget),
					.requestType = requestType,
				});
				enqueueNextPrepare();
			}
			return;
		}
		if (totalCount > 0) {
			_mediaBatches.push_back({
				.id = batchId,
				.editor = editor,
				.insertMode = effectiveInsertMode,
				.insertTarget = insertTarget,
				.items = std::vector<MediaBatchItem>(totalCount),
				.groupAnchor = std::move(groupAnchor),
			});
		}
		auto order = 0;
		for (auto &file : list.files) {
			applyPreparedFile(
				editor,
				std::move(file),
				batchId,
				order++,
				effectiveInsertMode,
				replaceTarget,
				requestType);
		}
		for (auto &file : list.filesToProcess) {
			_prepareQueue.push_back({
				.editor = editor,
				.file = std::move(file),
				.batchId = batchId,
				.order = order++,
				.insertMode = effectiveInsertMode,
				.replaceTarget = replaceTarget,
				.requestType = requestType,
			});
		}
		enqueueNextPrepare();
	}

	void enqueueNextPrepare() {
		if (_preparing) {
			return;
		}
		while (!_prepareQueue.empty()
			&& _prepareQueue.front().file.information) {
			auto queued = std::move(_prepareQueue.front());
			_prepareQueue.pop_front();
			applyPreparedFile(
				queued.editor,
				std::move(queued.file),
				queued.batchId,
				queued.order,
				queued.insertMode,
				std::move(queued.replaceTarget),
				queued.requestType);
		}
		if (_prepareQueue.empty()) {
			maybeContinueDeferredSubmit();
			return;
		}
		auto queued = std::move(_prepareQueue.front());
		_prepareQueue.pop_front();
		const auto weak = base::make_weak(this);
		_preparing = true;
		const auto sideLimit = PhotoSideLimit(true);
		crl::async([weak, queued = std::move(queued), sideLimit]() mutable {
			Storage::PrepareDetails(
				queued.file,
				st::sendMediaPreviewSize,
				sideLimit);
			crl::on_main([weak, queued = std::move(queued)]() mutable {
				if (const auto session = weak.get()) {
					session->preparedAsyncFile(std::move(queued));
				}
			});
		});
	}

	void preparedAsyncFile(QueuedPrepare queued) {
		_preparing = false;
		applyPreparedFile(
			queued.editor,
			std::move(queued.file),
			queued.batchId,
			queued.order,
			queued.insertMode,
			std::move(queued.replaceTarget),
			queued.requestType);
		enqueueNextPrepare();
	}

	void applyPreparedFile(
		QPointer<Widget> editor,
		PreparedFile file,
		uint64 batchId,
		int order,
		AttachmentInsertMode insertMode,
		std::optional<State::ReplaceTarget> replaceTarget,
		RequestMediaType requestType) {
		const auto replacing = IsReplacing(insertMode, replaceTarget);
		file.type = NormalizePreparedFileType(
			file,
			requestType,
			replacing);
		const auto batch = findMediaBatch(batchId);
		if (batch
			&& batch->groupAnchor
			&& file.type != PreparedFileType::Photo
			&& file.type != PreparedFileType::Video) {
			markMediaBatchItemSkipped(batchId, order);
			flushMediaBatch(batchId);
			showUnsupportedMediaToast(batchId);
			return;
		}
		if (!AcceptedPreparedFileType(file.type)) {
			if (!replacing) {
				markMediaBatchItemSkipped(batchId, order);
				flushMediaBatch(batchId);
			}
			showUnsupportedMediaToast(batchId);
			return;
		}
		const auto additionalMedia = replacing ? 0 : 1;
		if (exceedsMediaLimitWith(additionalMedia)) {
			if (!replacing) {
				markMediaBatchItemSkipped(batchId, order);
				flushMediaBatch(batchId);
			}
			showRichMessageLimitToast(RichMessageLimitError::Media);
			return;
		}
		prepareAttachment(
			editor,
			std::move(file),
			batchId,
			order,
			insertMode,
			std::move(replaceTarget));
	}

	void prepareDeferredMedia(
			QPointer<Widget> editor,
			PreparedList list,
			Fn<void(std::vector<std::optional<RichPage::Block>>)> done) {
		const auto count = int(list.files.size());
		if (!count) {
			done({});
			return;
		}
		const auto batchId = ++_prepareBatchId;
		auto &pending = _deferredBatches[batchId];
		pending.results.resize(count);
		pending.left = count;
		pending.done = std::move(done);
		for (auto i = 0; i != count; ++i) {
			auto file = std::move(list.files[i]);
			file.type = NormalizePreparedFileType(
				file,
				RequestMediaType::PhotoVideoAudio,
				false);
			prepareAttachment(
				editor,
				std::move(file),
				batchId,
				i,
				AttachmentInsertMode::Deferred,
				std::nullopt);
		}
	}

	void pendingDeferredUpload(uint64 batchId, FullMsgId uploadId) {
		const auto i = _deferredBatches.find(batchId);
		if (i != end(_deferredBatches)) {
			i->second.uploads.push_back(uploadId);
		}
	}

	void deferredAttachmentReady(
			uint64 batchId,
			int order,
			std::optional<RichPage::Block> block) {
		const auto i = _deferredBatches.find(batchId);
		if (i == end(_deferredBatches)) {
			return;
		}
		auto &pending = i->second;
		if (order >= 0 && order < int(pending.results.size())) {
			pending.results[order] = std::move(block);
		}
		if (--pending.left > 0) {
			return;
		}
		auto callback = std::move(pending.done);
		auto results = std::move(pending.results);
		auto uploads = std::move(pending.uploads);
		_deferredBatches.erase(i);
		if (callback) {
			callback(std::move(results));
		}
		for (const auto &uploadId : uploads) {
			_deferredUploads.remove(uploadId);
		}
	}

	void prepareAttachment(
		QPointer<Widget> editor,
		PreparedFile file,
		uint64 batchId,
		int order,
		AttachmentInsertMode insertMode,
		std::optional<State::ReplaceTarget> replaceTarget) {
		const auto meta = BuildAttachmentMeta(file);
		auto originalImage = QImage();
		if (file.information) {
			using ImageInfo = Ui::PreparedFileInformation::Image;
			if (const auto image = std::get_if<ImageInfo>(
					&file.information->media)) {
				originalImage = image->data;
			}
		}
		const auto weak = base::make_weak(this);
		++_pendingAttachmentPrepareCount;
		_attachmentPrepareQueue.addTask(
			std::make_unique<PrepareAttachmentTask>(
				BuildPrepareTaskArgs(_session, _peer->id, std::move(file)),
				[weak, editor, meta, batchId, order, insertMode, replaceTarget,
						originalImage = std::move(originalImage)](
						std::shared_ptr<FilePrepareResult> prepared) mutable {
					if (const auto session = weak.get()) {
						session->attachmentPrepared(
							editor,
							std::move(meta),
							std::move(prepared),
							batchId,
							order,
							insertMode,
							std::move(replaceTarget),
							std::move(originalImage));
					}
				}));
	}

	void attachmentPrepared(
		QPointer<Widget> editor,
		AttachmentMeta meta,
		std::shared_ptr<FilePrepareResult> prepared,
		uint64 batchId,
		int order,
		AttachmentInsertMode insertMode,
		std::optional<State::ReplaceTarget> replaceTarget,
		QImage originalImage) {
		_pendingAttachmentPrepareCount = std::max(
			_pendingAttachmentPrepareCount - 1,
			0);
		if (insertMode == AttachmentInsertMode::Deferred) {
			auto block = std::optional<RichPage::Block>();
			if (prepared && editor) {
				const auto uploadId = createAttachmentUpload(
					std::move(meta),
					std::move(prepared),
					std::move(originalImage));
				if (uploadId && !_attachments.empty()) {
					block = makeAttachmentBlock(_attachments.back());
					_deferredUploads.emplace(*uploadId);
					pendingDeferredUpload(batchId, *uploadId);
				}
			}
			if (!block) {
				showAttachmentFailedToast();
			}
			deferredAttachmentReady(batchId, order, std::move(block));
			maybeContinueDeferredSubmit();
			return;
		}
		if (!prepared) {
			if (!IsReplacing(insertMode, replaceTarget)) {
				markMediaBatchItemSkipped(batchId, order);
				flushMediaBatch(batchId);
			}
			showAttachmentFailedToast();
			maybeContinueDeferredSubmit();
			return;
		}
		if (!editor) {
			if (!IsReplacing(insertMode, replaceTarget)) {
				markMediaBatchItemSkipped(batchId, order);
				flushMediaBatch(batchId);
			}
			maybeContinueDeferredSubmit();
			return;
		}
		const auto resolved = BlockKindForPreparedResult(*prepared);
		const auto compatible = (meta.blockKind == resolved)
			|| (RichBlockIsDocumentRow(meta.blockKind)
				&& RichBlockIsDocumentRow(resolved));
		if (!compatible) {
			if (!IsReplacing(insertMode, replaceTarget)) {
				markMediaBatchItemSkipped(batchId, order);
				flushMediaBatch(batchId);
			}
			showUnsupportedMediaToast(batchId);
			maybeContinueDeferredSubmit();
			return;
		}
		meta.blockKind = resolved;
		const auto replacing = IsReplacing(insertMode, replaceTarget);
		if (exceedsMediaLimitWith(replacing ? 0 : 1)) {
			if (!replacing) {
				markMediaBatchItemSkipped(batchId, order);
				flushMediaBatch(batchId);
			}
			showRichMessageLimitToast(RichMessageLimitError::Media);
			maybeContinueDeferredSubmit();
			return;
		}
		startAttachmentUpload(
			editor,
			std::move(meta),
			std::move(prepared),
			batchId,
			order,
			insertMode,
			std::move(replaceTarget),
			std::move(originalImage));
		maybeContinueDeferredSubmit();
	}

	void startAttachmentUpload(
		QPointer<Widget> editor,
		AttachmentMeta meta,
		std::shared_ptr<FilePrepareResult> prepared,
		uint64 batchId,
		int order,
		AttachmentInsertMode insertMode,
		std::optional<State::ReplaceTarget> replaceTarget,
		QImage originalImage) {
		const auto replacing = IsReplacing(insertMode, replaceTarget);
		const auto skipBatchItem = [&] {
			if (!replacing) {
				markMediaBatchItemSkipped(batchId, order);
				flushMediaBatch(batchId);
			}
		};
		if (!editor) {
			skipBatchItem();
			return;
		}
		_editor = editor;
		const auto blockKind = meta.blockKind;
		const auto uploadId = createAttachmentUpload(
			std::move(meta),
			std::move(prepared),
			std::move(originalImage));
		if (!uploadId) {
			skipBatchItem();
			return;
		}
		const auto attachment = findAttachment(*uploadId);
		if (!attachment) {
			skipBatchItem();
			return;
		}
		if (!replacing) {
			markMediaBatchItemReady(
				batchId,
				order,
				*uploadId,
				blockKind);
			flushMediaBatch(batchId);
			return;
		}
		auto block = makeAttachmentBlock(*attachment);
		editor->replacePreparedBlock(
			std::move(*replaceTarget),
			std::move(block));
		refreshAttachmentLocatorsAndDropMissing();
		requestEditorUpdate();
	}

	[[nodiscard]] std::optional<FullMsgId> createAttachmentUpload(
		AttachmentMeta meta,
		std::shared_ptr<FilePrepareResult> prepared,
		QImage originalImage) {
		if (!prepared) {
			return std::nullopt;
		}
		const auto uploadId = FullMsgId(
			_peer->id,
			_session->data().nextLocalMessageId());
		auto record = AttachmentRecord{
			.uploadId = uploadId,
			.type = meta.type,
			.blockKind = meta.blockKind,
			.localMediaId = prepared->id,
			.state = AttachmentState::Uploading,
			.caption = meta.caption,
			.filename = prepared->filename,
			.filemime = prepared->filemime,
			.attributes = DocumentAttributesFromPrepared(*prepared),
			.forceFile = prepared->forceFile,
			.audioTitle = meta.audioTitle,
			.audioPerformer = meta.audioPerformer,
			.audioFileName = meta.audioFileName.isEmpty()
				? meta.displayName
				: meta.audioFileName,
			.audioDuration = meta.audioDuration,
			.dimensions = meta.dimensions,
			.spoiler = meta.spoiler,
			.autoplay = meta.autoplay,
			.loop = meta.loop,
		};
		if (record.blockKind == RichPage::BlockKind::Photo) {
			const auto size = PhotoSizeFromPrepared(prepared->photo);
			if (!size.isEmpty()) {
				record.dimensions = size;
			}
		} else {
			const auto info = DocumentInfoFromPrepared(prepared->document);
			if (!info.dimensions.isEmpty()) {
				record.dimensions = info.dimensions;
			}
			if (record.blockKind == RichPage::BlockKind::Audio) {
				if (record.audioTitle.isEmpty()) {
					record.audioTitle = info.title;
				}
				if (record.audioPerformer.isEmpty()) {
					record.audioPerformer = info.performer;
				}
				if (record.audioFileName.isEmpty()) {
					record.audioFileName = !info.fileName.isEmpty()
						? info.fileName
						: prepared->filename;
				}
				if (!record.audioDuration) {
					record.audioDuration = info.duration;
				}
			} else {
				record.autoplay = record.autoplay || info.animation;
				record.loop = record.loop || info.animation;
			}
		}

		if (record.blockKind == RichPage::BlockKind::Photo
			&& !originalImage.isNull()
			&& record.localMediaId) {
			_originalMediaImages[record.localMediaId] = std::move(originalImage);
		}

		_attachments.push_back(std::move(record));
		_session->uploader().upload(uploadId, prepared);
		return uploadId;
	}

	void applyMapSelection(
		QPointer<Widget> editor,
		::Data::LocationPoint point,
		QString address) {
		if (!editor) {
			return;
		}
		_editor = editor;
		editor->insertPreparedBlock(makeMapBlock(point, std::move(address)));
	}

	[[nodiscard]] RichPage::Block makeAttachmentBlock(
			const AttachmentRecord &attachment) const {
		auto block = RichPage::Block();
		block.kind = attachment.blockKind;
		block.caption = ToRichText(attachment.caption);
		if (attachment.blockKind == RichPage::BlockKind::Photo) {
			block.photoId = attachment.localMediaId;
			block.width = attachment.dimensions.width();
			block.height = attachment.dimensions.height();
			block.spoiler = attachment.spoiler;
		} else if (attachment.blockKind == RichPage::BlockKind::Video) {
			block.documentId = attachment.localMediaId;
			block.width = attachment.dimensions.width();
			block.height = attachment.dimensions.height();
			block.spoiler = attachment.spoiler;
			block.autoplay = attachment.autoplay;
			block.loop = attachment.loop;
		} else if (RichBlockIsDocumentRow(attachment.blockKind)) {
			block.documentId = attachment.localMediaId;
			block.audioTitle = attachment.audioTitle;
			block.audioPerformer = attachment.audioPerformer;
			block.audioDuration = attachment.audioDuration;
			block.fileName = attachment.audioFileName.isEmpty()
				? attachment.filename
				: attachment.audioFileName;
		}
		return block;
	}

	[[nodiscard]] auto makeGroupedAttachmentItem(
			const AttachmentRecord &attachment) const
	-> std::optional<RichPage::GroupedMediaItem> {
		auto item = RichPage::GroupedMediaItem();
		item.kind = attachment.blockKind;
		if (attachment.blockKind == RichPage::BlockKind::Photo) {
			item.photoId = attachment.localMediaId;
		} else if (attachment.blockKind == RichPage::BlockKind::Video) {
			item.documentId = attachment.localMediaId;
		} else {
			return std::nullopt;
		}
		item.width = attachment.dimensions.width();
		item.height = attachment.dimensions.height();
		item.autoplay = attachment.autoplay;
		item.loop = attachment.loop;
		item.spoiler = attachment.spoiler;
		return item;
	}

	[[nodiscard]] std::vector<RichPage::Block> makeGroupedAttachmentBlocks(
			const std::vector<FullMsgId> &uploadIds) const {
		auto block = RichPage::Block();
		block.kind = RichPage::BlockKind::GroupedMedia;
		block.mediaIntent = RichPage::GroupedMediaIntent::Collage;
		block.mediaItems.reserve(uploadIds.size());
		auto caption = QString();
		auto captionCount = 0;
		for (const auto &uploadId : uploadIds) {
			const auto attachment = findAttachment(uploadId);
			if (!attachment) {
				continue;
			}
			const auto item = makeGroupedAttachmentItem(*attachment);
			if (!item) {
				continue;
			}
			block.mediaItems.push_back(*item);
			if (caption.isEmpty() && !attachment->caption.isEmpty()) {
				caption = attachment->caption;
			}
			if (!attachment->caption.isEmpty()) {
				++captionCount;
			}
		}
		if (captionCount == 1) {
			block.caption = ToRichText(std::move(caption));
		}
		return SplitGroupedMediaBlock(std::move(block));
	}

	[[nodiscard]] RichPage::Block makeMapBlock(
			const ::Data::LocationPoint &point,
			QString address) const {
		const auto preview = ::Data::ComputeLocation(point);
		auto block = RichPage::Block();
		block.kind = RichPage::BlockKind::Map;
		block.latitude = point.lat();
		block.longitude = point.lon();
		block.accessHash = point.accessHash();
		block.width = preview.width;
		block.height = preview.height;
		block.zoom = preview.zoom;
		block.caption = ToRichText(std::move(address));
		return block;
	}

	void subscribeToUploader() {
		_session->uploader().photoReady(
		) | rpl::on_next([=](const Storage::UploadedMedia &data) {
			if (const auto attachment = findAttachment(data.fullId)) {
				finalizeUploadedPhoto(*attachment, data);
			}
		}, _lifetime);
		_session->uploader().documentReady(
		) | rpl::on_next([=](const Storage::UploadedMedia &data) {
			const auto attachment = findAttachment(data.fullId);
			if (attachment
				&& attachment->state == AttachmentState::Uploading) {
				finalizeUploadedDocument(*attachment, data);
			}
		}, _lifetime);
		_session->uploader().photoProgress(
		) | rpl::on_next([=](const FullMsgId &id) {
			if (findAttachment(id)) {
				requestEditorUpdate();
			}
		}, _lifetime);
		_session->uploader().documentProgress(
		) | rpl::on_next([=](const FullMsgId &id) {
			if (findAttachment(id)) {
				requestEditorUpdate();
			}
		}, _lifetime);
		_session->uploader().photoFailed(
		) | rpl::on_next([=](const FullMsgId &id) {
			markAttachmentFailed(id);
		}, _lifetime);
		_session->uploader().documentFailed(
		) | rpl::on_next([=](const FullMsgId &id) {
			markAttachmentFailed(id);
		}, _lifetime);
	}

	void finalizeUploadedPhoto(
		AttachmentRecord &attachment,
		const Storage::UploadedMedia &data) {
		using Flag = MTPDinputMediaUploadedPhoto::Flag;
		attachment.state = AttachmentState::Finalizing;
		auto flags = MTPDinputMediaUploadedPhoto::Flags();
		const auto stickers = ToInputDocumentVector(data.info.attachedStickers);
		if (attachment.spoiler) {
			flags |= Flag::f_spoiler;
		}
		if (!stickers.isEmpty()) {
			flags |= Flag::f_stickers;
		}
		_session->api().request(MTPmessages_UploadMedia(
			MTP_flags(0),
			MTPstring(),
			_peer->input(),
			MTP_inputMediaUploadedPhoto(
				MTP_flags(flags),
				data.info.file,
				MTP_vector<MTPInputDocument>(std::move(stickers)),
				MTP_int(0),
				MTPInputDocument())
		)).done([weak = base::make_weak(this), uploadId = attachment.uploadId](
				const MTPMessageMedia &result) {
			if (const auto session = weak.get()) {
				session->applyUploadedPhotoResult(uploadId, result);
			}
		}).fail([weak = base::make_weak(this), uploadId = attachment.uploadId](
				const MTP::Error &) {
			if (const auto session = weak.get()) {
				session->markAttachmentFailed(uploadId);
			}
		}).send();
	}

	void finalizeUploadedDocument(
		AttachmentRecord &attachment,
		const Storage::UploadedMedia &data) {
		using Flag = MTPDinputMediaUploadedDocument::Flag;
		attachment.state = AttachmentState::Finalizing;
		auto flags = MTPDinputMediaUploadedDocument::Flags();
		if (attachment.forceFile) {
			flags |= Flag::f_force_file;
		}
		const auto stickers = ToInputDocumentVector(data.info.attachedStickers);
		if (data.info.thumb) {
			flags |= Flag::f_thumb;
		}
		if (attachment.spoiler) {
			flags |= Flag::f_spoiler;
		}
		if (!stickers.isEmpty()) {
			flags |= Flag::f_stickers;
		}
		if (data.info.videoCover) {
			flags |= Flag::f_video_cover;
		}
		if (attachment.blockKind == RichPage::BlockKind::Video
			&& !attachment.forceFile
			&& !HasAnimatedAttribute(attachment.attributes)) {
			flags |= Flag::f_nosound_video;
		}
		auto attributes = !attachment.attributes.isEmpty()
			? attachment.attributes
			: QVector<MTPDocumentAttribute>(
				1,
				MTP_documentAttributeFilename(MTP_string(attachment.filename)));
		attachment.finalizationRequestId = _session->api().request(
			MTPmessages_UploadMedia(
				MTP_flags(0),
				MTPstring(),
				_peer->input(),
				MTP_inputMediaUploadedDocument(
					MTP_flags(flags),
					data.info.file,
					data.info.thumb.value_or(MTPInputFile()),
					MTP_string(attachment.filemime),
					MTP_vector<MTPDocumentAttribute>(std::move(attributes)),
					MTP_vector<MTPInputDocument>(std::move(stickers)),
					data.info.videoCover.value_or(MTPInputPhoto()),
					MTP_int(0),
					MTP_int(0))
			)
		).done([weak = base::make_weak(this), uploadId = attachment.uploadId](
				const MTPMessageMedia &result) {
			if (const auto session = weak.get()) {
				session->applyUploadedDocumentResult(uploadId, result);
			}
		}).fail([weak = base::make_weak(this), uploadId = attachment.uploadId](
				const MTP::Error &) {
			if (const auto session = weak.get()) {
				session->markAttachmentFailed(uploadId);
			}
		}).send();
	}

	void applyUploadedPhotoResult(
		FullMsgId uploadId,
		const MTPMessageMedia &result) {
		const auto attachment = findAttachment(uploadId);
		if (!attachment) {
			return;
		}
		auto ok = false;
		auto failed = false;
		const auto fail = [&] {
			failed = true;
			markAttachmentFailed(uploadId);
		};
		result.match([&](const MTPDmessageMediaPhoto &media) {
			const auto photo = media.vphoto();
			if (!photo || photo->type() != mtpc_photo) {
				fail();
				return;
			}
			const auto localPhoto = _session->data().photo(
				PhotoId(attachment->localMediaId));
			if (!localPhoto.get()) {
				fail();
				return;
			}
			const auto &fields = photo->c_photo();
			_session->data().photoConvert(localPhoto, *photo);
			attachment->state = AttachmentState::Ready;
			attachment->serverMediaId = fields.vid().v;
			attachment->serverPhoto = localPhoto.get();
			attachment->accessHash = fields.vaccess_hash().v;
			attachment->fileReference = fields.vfile_reference().v;
			attachment->inputPhoto = MTP_inputPhoto(
				fields.vid(),
				fields.vaccess_hash(),
				fields.vfile_reference());
			ok = true;
		}, [&](const auto &) {
			fail();
		});
		if (failed) {
			return;
		}
		if (!ok) {
			markAttachmentFailed(uploadId);
			return;
		}
		if (_editor) {
			auto patched = true;
			_editor->applyExternalRichPageMutation([&](RichPage &page) {
				const auto result = patchVisibleAttachmentBlocks(
					page,
					*attachment);
				patched = patched && result;
				return result;
			});
			if (!patched) {
				requestEditorUpdate();
			}
		} else if (!patchVisibleAttachmentBlocks(
			*visibleRichPage(),
			*attachment)) {
			requestEditorUpdate();
		} else {
			_state->resyncAfterExternalRichPageMutation();
			requestEditorUpdate();
		}
		_richDraftAutosaveTimer.cancel();
		saveRichDraftNow(true);
		retryRichDraftCloseSaveIfNeeded();
		maybeContinueSubmittedRequest();
	}

	void applyUploadedDocumentResult(
		FullMsgId uploadId,
		const MTPMessageMedia &result) {
		const auto attachment = findAttachment(uploadId);
		if (!attachment
			|| attachment->state != AttachmentState::Finalizing
			|| !attachment->finalizationRequestId) {
			return;
		}
		base::take(attachment->finalizationRequestId);
		auto ok = false;
		auto failed = false;
		const auto fail = [&] {
			failed = true;
			markAttachmentFailed(uploadId);
		};
		result.match([&](const MTPDmessageMediaDocument &media) {
			const auto document = media.vdocument();
			if (!document || document->type() != mtpc_document) {
				fail();
				return;
			}
			const auto localDocument = _session->data().document(
				DocumentId(attachment->localMediaId));
			if (!localDocument.get()) {
				fail();
				return;
			}
			const auto &fields = document->c_document();
			_session->data().documentConvert(localDocument, *document);
			attachment->state = AttachmentState::Ready;
			attachment->serverMediaId = fields.vid().v;
			attachment->serverDocument = localDocument.get();
			attachment->accessHash = fields.vaccess_hash().v;
			attachment->fileReference = fields.vfile_reference().v;
			attachment->inputDocument = MTP_inputDocument(
				fields.vid(),
				fields.vaccess_hash(),
				fields.vfile_reference());
			ok = true;
		}, [&](const auto &) {
			fail();
		});
		if (failed) {
			return;
		}
		if (!ok) {
			markAttachmentFailed(uploadId);
			return;
		}
		if (_editor) {
			auto patched = true;
			_editor->applyExternalRichPageMutation([&](RichPage &page) {
				const auto result = patchVisibleAttachmentBlocks(
					page,
					*attachment);
				patched = patched && result;
				return result;
			});
			if (!patched) {
				requestEditorUpdate();
			}
		} else if (!patchVisibleAttachmentBlocks(
			*visibleRichPage(),
			*attachment)) {
			requestEditorUpdate();
		} else {
			_state->resyncAfterExternalRichPageMutation();
			requestEditorUpdate();
		}
		_richDraftAutosaveTimer.cancel();
		saveRichDraftNow(true);
		retryRichDraftCloseSaveIfNeeded();
		maybeContinueSubmittedRequest();
	}

	void markAttachmentFailed(FullMsgId uploadId) {
		const auto attachment = findAttachment(uploadId);
		if (!attachment
			|| attachment->state == AttachmentState::Ready
			|| attachment->state == AttachmentState::Failed) {
			return;
		}
		const auto requestId = base::take(
			attachment->finalizationRequestId);
		attachment->state = AttachmentState::Failed;
		if (requestId) {
			_session->api().request(requestId).cancel();
		}
		showAttachmentFailedToast();
		requestEditorUpdate();
		retryRichDraftCloseSaveIfNeeded();
		maybeContinueSubmittedRequest();
	}

	void requestEditorUpdate() {
		if (_editor) {
			_editor->update();
		}
	}

	void restoreComposeDraftAttachments() {
		if (!_composeAction || !_composeThreadKey) {
			return;
		}
		const auto origin = composeDraftOrigin();
		for (const auto &block : _state->richPage().blocks) {
			restoreComposeDraftAttachment(block, origin);
		}
		refreshAttachmentLocatorsAndDropMissing();
	}

	void restoreComposeDraftAttachment(
			const RichPage::Block &block,
			const ::Data::FileOrigin &origin) {
		const auto appendPhoto = [&](not_null<PhotoData*> photo, uint64 id) {
			auto existing = std::find_if(
				_attachments.begin(),
				_attachments.end(),
				[=](const AttachmentRecord &attachment) {
					return (attachment.blockKind == RichPage::BlockKind::Photo)
						&& (attachment.serverMediaId == id);
				});
			if (existing != end(_attachments)) {
				if (!existing->origin) {
					existing->origin = origin;
				}
				refreshAttachmentInput(*existing);
				return;
			}
			auto attachment = AttachmentRecord{
				.type = PreparedFileType::Photo,
				.blockKind = RichPage::BlockKind::Photo,
				.state = AttachmentState::Ready,
				.caption = block.caption.text.text,
				.dimensions = QSize(block.width, block.height),
				.spoiler = block.spoiler,
				.serverMediaId = id,
				.origin = origin,
				.serverPhoto = photo.get(),
			};
			refreshAttachmentInput(attachment);
			_attachments.push_back(std::move(attachment));
		};
		const auto appendDocument = [&](not_null<DocumentData*> document,
				uint64 id,
				RichPage::BlockKind kind) {
			auto existing = std::find_if(
				_attachments.begin(),
				_attachments.end(),
				[=](const AttachmentRecord &attachment) {
					return (attachment.blockKind == kind)
						&& (attachment.serverMediaId == id);
				});
			if (existing != end(_attachments)) {
				if (!existing->origin) {
					existing->origin = origin;
				}
				refreshAttachmentInput(*existing);
				return;
			}
			auto attachment = AttachmentRecord{
				.type = (kind == RichPage::BlockKind::Audio)
					? PreparedFileType::Music
					: (kind == RichPage::BlockKind::File)
					? PreparedFileType::File
					: PreparedFileType::Video,
				.blockKind = kind,
				.state = AttachmentState::Ready,
				.caption = block.caption.text.text,
				.dimensions = QSize(block.width, block.height),
				.spoiler = block.spoiler,
				.autoplay = block.autoplay,
				.loop = block.loop,
				.serverMediaId = id,
				.origin = origin,
				.serverDocument = document.get(),
			};
			if (RichBlockIsDocumentRow(kind)) {
				attachment.audioTitle = block.audioTitle;
				attachment.audioPerformer = block.audioPerformer;
				attachment.audioDuration = block.audioDuration;
				attachment.filename = block.fileName;
			}
			refreshAttachmentInput(attachment);
			_attachments.push_back(std::move(attachment));
		};
		switch (block.kind) {
		case RichPage::BlockKind::Photo: {
			const auto photo = block.photo
				? block.photo
				: _session->data().photo(block.photoId).get();
			if (photo && block.photoId) {
				appendPhoto(not_null{ photo }, block.photoId);
			}
		} break;
		case RichPage::BlockKind::Video:
		case RichPage::BlockKind::Audio:
		case RichPage::BlockKind::File: {
			const auto document = block.document
				? block.document
				: _session->data().document(block.documentId).get();
			if (document && block.documentId) {
				appendDocument(
					not_null{ document },
					block.documentId,
					block.kind);
			}
		} break;
		case RichPage::BlockKind::GroupedMedia:
			for (const auto &item : block.mediaItems) {
				restoreComposeDraftAttachment(item, origin);
			}
			break;
		default:
			break;
		}
		for (const auto &child : block.blocks) {
			restoreComposeDraftAttachment(child, origin);
		}
		for (const auto &item : block.listItems) {
			for (const auto &child : item.blocks) {
				restoreComposeDraftAttachment(child, origin);
			}
		}
	}

	void restoreComposeDraftAttachment(
			const RichPage::GroupedMediaItem &item,
			const ::Data::FileOrigin &origin) {
		if (item.kind == RichPage::BlockKind::Photo) {
			const auto photo = item.photo
				? item.photo
				: _session->data().photo(item.photoId).get();
			if (!photo || !item.photoId) {
				return;
			}
			auto existing = std::find_if(
				_attachments.begin(),
				_attachments.end(),
				[=](const AttachmentRecord &attachment) {
					return (attachment.blockKind == RichPage::BlockKind::Photo)
						&& (attachment.serverMediaId == item.photoId);
				});
			if (existing != end(_attachments)) {
				if (!existing->origin) {
					existing->origin = origin;
				}
				refreshAttachmentInput(*existing);
				return;
			}
			auto attachment = AttachmentRecord{
				.type = PreparedFileType::Photo,
				.blockKind = RichPage::BlockKind::Photo,
				.state = AttachmentState::Ready,
				.dimensions = QSize(item.width, item.height),
				.spoiler = item.spoiler,
				.serverMediaId = item.photoId,
				.origin = origin,
				.serverPhoto = photo,
			};
			refreshAttachmentInput(attachment);
			_attachments.push_back(std::move(attachment));
		} else if (item.kind == RichPage::BlockKind::Video) {
			const auto document = item.document
				? item.document
				: _session->data().document(item.documentId).get();
			if (!document || !item.documentId) {
				return;
			}
			auto existing = std::find_if(
				_attachments.begin(),
				_attachments.end(),
				[=](const AttachmentRecord &attachment) {
					return (attachment.blockKind == RichPage::BlockKind::Video)
						&& (attachment.serverMediaId == item.documentId);
				});
			if (existing != end(_attachments)) {
				if (!existing->origin) {
					existing->origin = origin;
				}
				refreshAttachmentInput(*existing);
				return;
			}
			auto attachment = AttachmentRecord{
				.type = PreparedFileType::Video,
				.blockKind = RichPage::BlockKind::Video,
				.state = AttachmentState::Ready,
				.dimensions = QSize(item.width, item.height),
				.spoiler = item.spoiler,
				.autoplay = item.autoplay,
				.loop = item.loop,
				.serverMediaId = item.documentId,
				.origin = origin,
				.serverDocument = document,
			};
			refreshAttachmentInput(attachment);
			_attachments.push_back(std::move(attachment));
		}
	}

	void refreshAttachmentInput(AttachmentRecord &attachment) {
		if (attachment.serverPhoto) {
			const auto input = attachment.serverPhoto->mtpInput();
			if (input.type() == mtpc_inputPhoto) {
				attachment.inputPhoto = input;
				attachment.accessHash = input.c_inputPhoto().vaccess_hash().v;
				attachment.fileReference = attachment.serverPhoto->fileReference();
			}
		} else if (attachment.serverDocument) {
			const auto input = attachment.serverDocument->mtpInput();
			if (input.type() == mtpc_inputDocument) {
				attachment.inputDocument = input;
				attachment.accessHash = input.c_inputDocument().vaccess_hash().v;
				attachment.fileReference = attachment.serverDocument->fileReference();
			}
		}
	}
	void editorCreated(not_null<Widget*> editor);
	void applyInitialPaste();
	[[nodiscard]] bool hasUnsavedRichDraft();
	void cancelRichDraftAutosave();
	void restartRichDraftAutosave();
	void handleRichDraftAutosave(Widget::AutosaveEvent event);
	[[nodiscard]] std::optional<::Data::Draft> prepareRichDraftForAutosave(
		bool withInlineField) const;
	void saveRichDraftNow(bool withInlineField);
	void startCloseWithDraftSave();
	void saveRichDraftForClose(uint64 generation);
	void retryRichDraftCloseSaveIfNeeded();
	void closeWithDraftSaveDone(uint64 generation);
	void closeWithDraftSaveFailed(uint64 generation, QString error = QString());
	void closeNowWithoutDraftSave(uint64 generation);
	void cancelCloseWithDraftSave(uint64 generation);
	void showCloseDraftSavingBox(uint64 generation);
	void showCloseDraftSaveFailedBox(uint64 generation, const QString &error);
	void syncFieldWithCloudDraftAfterClose();
	[[nodiscard]] bool ephemeralReplyRemoved() const;

	[[nodiscard]] AttachmentRecord *findAttachment(FullMsgId uploadId) {
		for (auto &attachment : _attachments) {
			if (attachment.uploadId == uploadId) {
				return &attachment;
			}
		}
		return nullptr;
	}

	[[nodiscard]] const AttachmentRecord *findAttachment(
			FullMsgId uploadId) const {
		for (const auto &attachment : _attachments) {
			if (attachment.uploadId == uploadId) {
				return &attachment;
			}
		}
		return nullptr;
	}

	[[nodiscard]] MediaBatch *findMediaBatch(uint64 batchId) {
		for (auto &batch : _mediaBatches) {
			if (batch.id == batchId) {
				return &batch;
			}
		}
		return nullptr;
	}

	[[nodiscard]] bool eraseFinishedMediaBatch(uint64 batchId) {
		auto erased = false;
		_mediaBatches.erase(
			std::remove_if(
				_mediaBatches.begin(),
				_mediaBatches.end(),
				[=, &erased](const MediaBatch &batch) {
					const auto done = (batch.id == batchId)
						&& std::all_of(
							batch.items.begin(),
							batch.items.end(),
							[](const MediaBatchItem &item) {
								return (item.state
										== MediaBatchItemState::Inserted)
									|| (item.state
										== MediaBatchItemState::Skipped);
							});
					if (done) {
						erased = true;
					}
					return done;
				}),
			_mediaBatches.end());
		return erased;
	}

	void markMediaBatchItemSkipped(uint64 batchId, int order) {
		const auto batch = findMediaBatch(batchId);
		if (!batch || order < 0 || order >= int(batch->items.size())) {
			return;
		}
		auto &item = batch->items[order];
		if (item.state != MediaBatchItemState::Inserted) {
			item.state = MediaBatchItemState::Skipped;
		}
	}

	void markMediaBatchItemReady(
			uint64 batchId,
			int order,
			FullMsgId uploadId,
			RichPage::BlockKind blockKind) {
		const auto batch = findMediaBatch(batchId);
		if (!batch
			|| order < 0
			|| order >= int(batch->items.size())
			|| !findAttachment(uploadId)) {
			return;
		}
		auto &item = batch->items[order];
		item.state = MediaBatchItemState::Ready;
		item.uploadId = uploadId;
		item.blockKind = blockKind;
	}

	void detachMediaBatchUpload(FullMsgId uploadId) {
		for (auto &batch : _mediaBatches) {
			for (auto &item : batch.items) {
				if (item.uploadId != uploadId) {
					continue;
				}
				item.uploadId = FullMsgId();
				if (item.state == MediaBatchItemState::Ready) {
					item.state = MediaBatchItemState::Skipped;
				}
			}
		}
	}

	void eraseAttachment(FullMsgId uploadId) {
		const auto i = std::find_if(
			_attachments.begin(),
			_attachments.end(),
			[=](const AttachmentRecord &attachment) {
				return attachment.uploadId == uploadId;
			});
		if (i == _attachments.end()) {
			return;
		}
		const auto erasedUploadId = i->uploadId;
		const auto state = i->state;
		const auto finalizationRequestId = i->finalizationRequestId;
		detachMediaBatchUpload(erasedUploadId);
		_attachments.erase(i);
		if (state != AttachmentState::Ready) {
			_session->uploader().cancel(erasedUploadId);
		}
		if (finalizationRequestId) {
			_session->api().request(finalizationRequestId).cancel();
		}
	}

	[[nodiscard]] bool hasUninsertedMediaBatchUpload(
			FullMsgId uploadId) const {
		for (const auto &batch : _mediaBatches) {
			for (const auto &item : batch.items) {
				if (item.state == MediaBatchItemState::Ready
					&& item.uploadId == uploadId) {
					return true;
				}
			}
		}
		return false;
	}

	void abandonMediaBatch(uint64 batchId) {
		const auto i = std::find_if(
			_mediaBatches.begin(),
			_mediaBatches.end(),
			[=](const MediaBatch &batch) {
				return batch.id == batchId;
			});
		if (i == _mediaBatches.end()) {
			return;
		}
		auto uploadIds = std::vector<FullMsgId>();
		for (const auto &item : i->items) {
			if (item.state == MediaBatchItemState::Ready
				&& item.uploadId) {
				uploadIds.push_back(item.uploadId);
			}
		}
		_mediaBatches.erase(i);
		for (const auto &uploadId : uploadIds) {
			eraseAttachment(uploadId);
		}
		maybeContinueDeferredSubmit();
	}

	void flushMediaBatch(uint64 batchId) {
		if (eraseFinishedMediaBatch(batchId)) {
			maybeContinueDeferredSubmit();
			return;
		}
		const auto batch = findMediaBatch(batchId);
		if (!batch) {
			return;
		}
		if (!batch->editor) {
			abandonMediaBatch(batchId);
			return;
		}
		auto blocks = std::vector<RichPage::Block>();
		auto emittedUploadIds = std::vector<FullMsgId>();
		const auto skipFinished = [&] {
			while (batch->nextIndex < int(batch->items.size())) {
				const auto state = batch->items[batch->nextIndex].state;
				if (state != MediaBatchItemState::Skipped
					&& state != MediaBatchItemState::Inserted) {
					return;
				}
				++batch->nextIndex;
			}
		};
		const auto appendSubrun = [&](
				const std::vector<FullMsgId> &uploadIds) {
			if (uploadIds.empty()) {
				return;
			}
			if (batch->groupAnchor || uploadIds.size() == 1) {
				for (const auto &uploadId : uploadIds) {
					if (const auto attachment = findAttachment(uploadId)) {
						blocks.push_back(makeAttachmentBlock(*attachment));
					}
				}
			} else {
				auto grouped = makeGroupedAttachmentBlocks(uploadIds);
				blocks.insert(
					blocks.end(),
					std::make_move_iterator(grouped.begin()),
					std::make_move_iterator(grouped.end()));
			}
			emittedUploadIds.insert(
				emittedUploadIds.end(),
				uploadIds.begin(),
				uploadIds.end());
		};
		const auto appendPhotoVideoRun = [&](
				const std::vector<FullMsgId> &uploadIds) {
			auto subrun = std::vector<FullMsgId>();
			auto hasCaption = false;
			for (const auto &uploadId : uploadIds) {
				const auto attachment = findAttachment(uploadId);
				if (!attachment) {
					continue;
				}
				const auto itemHasCaption = !attachment->caption.isEmpty();
				if (int(subrun.size()) >= Ui::MaxAlbumItems()
					|| (itemHasCaption && hasCaption)) {
					appendSubrun(subrun);
					subrun.clear();
					hasCaption = false;
				}
				subrun.push_back(uploadId);
				hasCaption = hasCaption || itemHasCaption;
			}
			appendSubrun(subrun);
		};

		while (true) {
			skipFinished();
			if (batch->nextIndex >= int(batch->items.size())) {
				break;
			}
			auto &item = batch->items[batch->nextIndex];
			if (item.state == MediaBatchItemState::Waiting) {
				break;
			}
			if (item.state != MediaBatchItemState::Ready) {
				break;
			}
			const auto attachment = findAttachment(item.uploadId);
			if (!attachment) {
				item.state = MediaBatchItemState::Skipped;
				++batch->nextIndex;
				continue;
			}
			if (RichBlockIsDocumentRow(item.blockKind)) {
				blocks.push_back(makeAttachmentBlock(*attachment));
				emittedUploadIds.push_back(item.uploadId);
				item.state = MediaBatchItemState::Inserted;
				++batch->nextIndex;
				continue;
			}
			if (!IsPhotoVideoRichMessageKind(item.blockKind)) {
				item.state = MediaBatchItemState::Skipped;
				++batch->nextIndex;
				continue;
			}
			auto cursor = batch->nextIndex;
			auto waitingBeforeBoundary = false;
			auto runUploadIds = std::vector<FullMsgId>();
			auto runIndexes = std::vector<int>();
			while (cursor < int(batch->items.size())) {
				auto &candidate = batch->items[cursor];
				if (candidate.state == MediaBatchItemState::Skipped
					|| candidate.state == MediaBatchItemState::Inserted) {
					++cursor;
					continue;
				}
				if (candidate.state == MediaBatchItemState::Waiting) {
					waitingBeforeBoundary = true;
					break;
				}
				if (candidate.state != MediaBatchItemState::Ready) {
					waitingBeforeBoundary = true;
					break;
				}
				if (RichBlockIsDocumentRow(candidate.blockKind)) {
					break;
				}
				if (!IsPhotoVideoRichMessageKind(candidate.blockKind)) {
					candidate.state = MediaBatchItemState::Skipped;
					++cursor;
					continue;
				}
				if (findAttachment(candidate.uploadId)) {
					runUploadIds.push_back(candidate.uploadId);
					runIndexes.push_back(cursor);
				} else {
					candidate.state = MediaBatchItemState::Skipped;
				}
				++cursor;
			}
			if (waitingBeforeBoundary) {
				break;
			}
			if (runUploadIds.empty()) {
				batch->nextIndex = cursor;
				continue;
			}
			appendPhotoVideoRun(runUploadIds);
			for (const auto index : runIndexes) {
				batch->items[index].state = MediaBatchItemState::Inserted;
			}
			batch->nextIndex = cursor;
		}
		if (blocks.empty()) {
			groupBatchIntoCollageIfFinished(batchId);
			if (eraseFinishedMediaBatch(batchId)) {
				maybeContinueDeferredSubmit();
			}
			return;
		}
		const auto editor = batch->editor;
		_editor = editor;
		const auto addedTopLevel = int(blocks.size());
		batch->insertedTopLevel += addedTopLevel;
		if (batch->insertMode == AttachmentInsertMode::ClipboardPaste
			&& batch->insertTarget
			&& batch->insertTarget->blockDrop) {
			auto target = *batch->insertTarget;
			editor->pastePreparedBlocks(std::move(blocks), std::move(target));
			// A batch can flush more than once as its items become ready at
			// different times. Keep the drop position and advance it past the
			// blocks we just inserted so later flushes land contiguously here
			// instead of falling back to the current text cursor.
			batch->insertTarget->blockDrop->insertIndex += addedTopLevel;
		} else if (batch->insertMode == AttachmentInsertMode::ClipboardPaste
			&& batch->insertTarget) {
			auto target = std::move(*batch->insertTarget);
			batch->insertTarget = std::nullopt;
			editor->pastePreparedBlocks(std::move(blocks), std::move(target));
		} else {
			editor->insertPreparedBlocks(std::move(blocks));
		}
		refreshAttachmentLocatorsAndDropMissing();
		auto patchedReady = false;
		for (const auto &uploadId : emittedUploadIds) {
			if (const auto attachment = findAttachment(uploadId)) {
				if (attachment->state == AttachmentState::Ready && _editor) {
					auto patched = true;
					_editor->applyExternalRichPageMutation([&](
							RichPage &page) {
						const auto result = patchVisibleAttachmentBlocks(
							page,
							*attachment);
						patched = patched && result;
						return result;
					});
					if (!patched) {
						requestEditorUpdate();
					}
					patchedReady = true;
				}
			}
		}
		if (patchedReady) {
			_richDraftAutosaveTimer.cancel();
			saveRichDraftNow(true);
		}
		requestEditorUpdate();
		groupBatchIntoCollageIfFinished(batchId);
		if (eraseFinishedMediaBatch(batchId)) {
			maybeContinueDeferredSubmit();
		}
	}

	void groupBatchIntoCollageIfFinished(uint64 batchId) {
		const auto batch = findMediaBatch(batchId);
		if (!batch || !batch->groupAnchor || !batch->editor) {
			return;
		}
		const auto finished = std::all_of(
			batch->items.begin(),
			batch->items.end(),
			[](const MediaBatchItem &item) {
				return (item.state == MediaBatchItemState::Inserted)
					|| (item.state == MediaBatchItemState::Skipped);
			});
		if (!finished) {
			return;
		}
		const auto anchor = *batch->groupAnchor;
		const auto insertedCount = batch->insertedTopLevel;
		batch->groupAnchor = std::nullopt;
		batch->editor->groupBlocksIntoGroup(anchor, insertedCount);
	}

	[[nodiscard]] bool mediaIdMatchesAttachment(
			uint64 id,
			const AttachmentRecord &attachment) const {
		return id
			&& ((id == attachment.localMediaId)
				|| (attachment.serverMediaId
					&& (id == attachment.serverMediaId)));
	}

	[[nodiscard]] bool groupedMediaItemMatchesAttachment(
			const RichPage::GroupedMediaItem &item,
			const AttachmentRecord &attachment) const {
		switch (attachment.blockKind) {
		case RichPage::BlockKind::Photo:
			return (item.kind == RichPage::BlockKind::Photo)
				&& mediaIdMatchesAttachment(item.photoId, attachment);
		case RichPage::BlockKind::Video:
			return (item.kind == RichPage::BlockKind::Video)
				&& mediaIdMatchesAttachment(item.documentId, attachment);
		default:
			return false;
		}
	}

	[[nodiscard]] bool groupedMediaBlockMatchesAttachment(
			const RichPage::Block &block,
			const AttachmentRecord &attachment) const {
		return (block.kind == RichPage::BlockKind::GroupedMedia)
			&& std::any_of(
				block.mediaItems.begin(),
				block.mediaItems.end(),
				[&](const RichPage::GroupedMediaItem &item) {
					return groupedMediaItemMatchesAttachment(
						item,
						attachment);
				});
	}

	[[nodiscard]] bool blockMatchesAttachment(
		const RichPage::Block &block,
		const AttachmentRecord &attachment) const {
		switch (attachment.blockKind) {
		case RichPage::BlockKind::Photo:
			return ((block.kind == RichPage::BlockKind::Photo)
					&& mediaIdMatchesAttachment(block.photoId, attachment))
				|| groupedMediaBlockMatchesAttachment(block, attachment);
		case RichPage::BlockKind::Video:
			return ((block.kind == RichPage::BlockKind::Video)
					&& mediaIdMatchesAttachment(block.documentId, attachment))
				|| groupedMediaBlockMatchesAttachment(block, attachment);
		case RichPage::BlockKind::Audio:
		case RichPage::BlockKind::File:
			return RichBlockIsDocumentRow(block.kind)
				&& mediaIdMatchesAttachment(block.documentId, attachment);
		default:
			return false;
		}
	}

	void collectBlockLocators(
		const std::vector<RichPage::Block> &blocks,
		const State::BlockContainerPath &container,
		const AttachmentRecord &attachment,
		std::vector<State::BlockPath> &result) const {
		for (auto i = 0, count = int(blocks.size()); i != count; ++i) {
			const auto path = State::BlockPath{
				.container = container,
				.index = i,
			};
			const auto &block = blocks[i];
			if (blockMatchesAttachment(block, attachment)) {
				result.push_back(path);
			}
			if (!block.blocks.empty()) {
				auto child = container;
				child.steps.push_back({
					.kind = State::BlockContainerKind::BlockChildren,
					.blockIndex = i,
				});
				collectBlockLocators(
					block.blocks,
					child,
					attachment,
					result);
			}
			for (auto itemIndex = 0, items = int(block.listItems.size());
				itemIndex != items;
				++itemIndex) {
				const auto &itemBlocks = block.listItems[itemIndex].blocks;
				if (itemBlocks.empty()) {
					continue;
				}
				auto child = container;
				child.steps.push_back({
					.kind = State::BlockContainerKind::ListItemChildren,
					.blockIndex = i,
					.listItemIndex = itemIndex,
				});
				collectBlockLocators(
					itemBlocks,
					child,
					attachment,
					result);
			}
		}
	}

	void refreshAttachmentLocators(
		const RichPage &page,
		AttachmentRecord &attachment) {
		auto locators = std::vector<State::BlockPath>();
		collectBlockLocators(
			page.blocks,
			State::BlockContainerPath(),
			attachment,
			locators);
		attachment.blockLocators = std::move(locators);
	}

	void refreshAttachmentLocatorsAndDropMissing() {
		const auto &page = _state->richPage();
		for (auto &attachment : _attachments) {
			refreshAttachmentLocators(page, attachment);
		}
		auto uploadIds = std::vector<FullMsgId>();
		for (const auto &attachment : _attachments) {
			if (!attachment.blockLocators.empty()) {
				continue;
			}
			if (hasUninsertedMediaBatchUpload(attachment.uploadId)
				|| _deferredUploads.contains(attachment.uploadId)) {
				continue;
			}
			uploadIds.push_back(attachment.uploadId);
		}
		for (const auto &uploadId : uploadIds) {
			eraseAttachment(uploadId);
		}
	}

	[[nodiscard]] RichPage *visibleRichPage() const {
		return &const_cast<RichPage&>(_state->richPage());
	}

	[[nodiscard]] std::vector<RichPage::Block> *visibleBlockContainer(
		RichPage &page,
		const State::BlockContainerPath &path) const {
		auto result = &page.blocks;
		for (const auto &step : path.steps) {
			switch (step.kind) {
			case State::BlockContainerKind::Root:
				break;
			case State::BlockContainerKind::BlockChildren:
				if (step.blockIndex < 0 || step.blockIndex >= int(result->size())) {
					return nullptr;
				}
				result = &(*result)[step.blockIndex].blocks;
				break;
			case State::BlockContainerKind::ListItemChildren: {
				if (step.blockIndex < 0 || step.blockIndex >= int(result->size())) {
					return nullptr;
				}
				auto &block = (*result)[step.blockIndex];
				if (step.listItemIndex < 0
					|| step.listItemIndex >= int(block.listItems.size())) {
					return nullptr;
				}
				result = &block.listItems[step.listItemIndex].blocks;
			} break;
			}
		}
		return result;
	}

	[[nodiscard]] RichPage::Block *visibleBlock(
		RichPage &page,
		const State::BlockPath &path) const {
		const auto blocks = visibleBlockContainer(page, path.container);
		if (!blocks || path.index < 0 || path.index >= int(blocks->size())) {
			return nullptr;
		}
		return &(*blocks)[path.index];
	}

	[[nodiscard]] bool patchVisibleAttachmentBlocks(
		RichPage &page,
		AttachmentRecord &attachment) {
		refreshAttachmentLocators(page, attachment);
		for (const auto &locator : attachment.blockLocators) {
			const auto block = visibleBlock(page, locator);
			if (!block || !blockMatchesAttachment(*block, attachment)) {
				continue;
			}
			if (!patchReadyAttachmentInBlock(*block, attachment)) {
				return false;
			}
		}
		refreshAttachmentLocators(page, attachment);
		return true;
	}

	[[nodiscard]] int pendingAttachmentPlaceholders() const {
		auto result = _pendingAttachmentPrepareCount;
		if (_preparing) {
			++result;
		}
		for (const auto &queued : _prepareQueue) {
			const auto replacing = IsReplacing(
				queued.insertMode,
				queued.replaceTarget);
			const auto type = NormalizePreparedFileType(
				queued.file,
				queued.requestType,
				replacing);
			if (AcceptedPreparedFileType(type)
				|| !queued.file.information) {
				++result;
			}
		}
		for (const auto &batch : _mediaBatches) {
			for (const auto &item : batch.items) {
				if (item.state == MediaBatchItemState::Ready) {
					++result;
				}
			}
		}
		return result;
	}

	[[nodiscard]] bool exceedsMediaLimitWith(int additionalMedia) const {
		return (CountRichPageMedia(_state->richPage())
			+ pendingAttachmentPlaceholders()
			+ additionalMedia) > _limits.maxMedia;
	}

	[[nodiscard]] bool hasVisibleAttachmentBlock(AttachmentRecord &attachment) {
		refreshAttachmentLocators(_state->richPage(), attachment);
		return !attachment.blockLocators.empty();
	}

	[[nodiscard]] bool hasVisibleFailedAttachments() {
		for (auto &attachment : _attachments) {
			if (attachment.state == AttachmentState::Failed
				&& hasVisibleAttachmentBlock(attachment)) {
				return true;
			}
		}
		return false;
	}

	[[nodiscard]] bool hasVisiblePendingAttachments() {
		for (auto &attachment : _attachments) {
			if (((attachment.state == AttachmentState::Uploading)
					|| (attachment.state == AttachmentState::Finalizing))
				&& hasVisibleAttachmentBlock(attachment)) {
				return true;
			}
		}
		return false;
	}

	void showAttachmentFailedToast() {
		showToast(tr::lng_attach_failed(tr::now));
	}

	void showRichMessageLimitToast(RichMessageLimitError error) const {
		switch (error) {
		case RichMessageLimitError::Length:
			showToast(tr::lng_article_limit_length(tr::now));
			return;
		case RichMessageLimitError::Blocks:
			showToast(tr::lng_article_limit_blocks(tr::now));
			return;
		case RichMessageLimitError::Depth:
			showToast(tr::lng_article_limit_depth(tr::now));
			return;
		case RichMessageLimitError::Media:
			showToast(tr::lng_article_limit_media(tr::now));
			return;
		case RichMessageLimitError::TableColumns:
			showToast(tr::lng_article_limit_columns(tr::now));
			return;
		case RichMessageLimitError::Buttons:
			showToast(tr::lng_article_limit_buttons(tr::now));
			return;
		}
		showToast(tr::lng_edit_error(tr::now));
	}

	void showUnsupportedMediaToast(uint64 batchId) {
		if (_rejectedToastBatchId == batchId) {
			return;
		}
		_rejectedToastBatchId = batchId;
		showToast(tr::lng_iv_editor_media_invalid_file(tr::now));
	}

	[[nodiscard]] bool hasPendingPreparation() const {
		return _preparing
			|| !_prepareQueue.empty()
			|| (_pendingAttachmentPrepareCount > 0)
			|| !_mediaBatches.empty();
	}

	void maybeContinueDeferredSubmit() {
		retryRichDraftCloseSaveIfNeeded();
		if (!_submitDeferred || hasPendingPreparation()) {
			return;
		}
		_submitDeferred = false;
		simulateSubmitClick();
	}

	void simulateSubmitClick() {
		if (!_submitButton) {
			return;
		}
		const auto post = [button = _submitButton](QEvent::Type type) {
			if (!button) {
				return;
			}
			QApplication::removePostedEvents(button, type);
			QApplication::postEvent(
				button,
				new QMouseEvent(
					type,
					QPointF(0, 0),
					Qt::LeftButton,
					Qt::LeftButton,
					Qt::NoModifier));
		};
		post(QEvent::MouseButtonPress);
		post(QEvent::MouseButtonRelease);
	}

	const not_null<Main::Session*> _session;
	const not_null<PeerData*> _peer;
	const base::weak_ptr<Window::SessionController> _controller;
	const Mode _mode;
	const ShowWindowDescriptor::SubmitType _submitType;
	const FullMsgId _articleId;
	std::optional<Api::SendAction> _composeAction;
	const SendMenu::Details _sendMenuDetails;
	ComposeBoxOptions _composeOptions;
	ApiWrap::ReopenRefused _reopenRefused;
	const std::optional<EditedItemSnapshot> _edited;
	const std::optional<ComposeThreadKey> _composeThreadKey;
	const std::shared_ptr<RichPage> _page;
	const std::shared_ptr<Markdown::MediaRuntime> _runtime;
	const RichMessageLimits _limits;
	const std::shared_ptr<State> _state;
	Api::SendOptions _submitOptions;
	SendPaymentHelper _sendPayment;
	std::shared_ptr<ChatHelpers::Show> _editorShow;
	QPointer<Ui::RpWidget> _submitButton;
	QPointer<Widget> _editor;
	std::unique_ptr<WindowHost> _windowHost;
	std::shared_ptr<ArticleSession> _backgroundHold;
	std::shared_ptr<const RichPage> _submittedPage;
	std::optional<::Data::Draft> _submittedDraft;
	std::vector<AttachmentRecord> _attachments;
	base::flat_map<uint64, QImage> _originalMediaImages;
	base::flat_map<uint64, PendingPhotoEditSource> _pendingPhotoEditSources;
	std::deque<QueuedPrepare> _prepareQueue;
	std::vector<MediaBatch> _mediaBatches;
	TaskQueue _attachmentPrepareQueue;
	base::Timer _richDraftAutosaveTimer;
	base::weak_qptr<Ui::GenericBox> _scheduleBox;
	base::weak_qptr<Ui::GenericBox> _closeDraftSaveBox;
	rpl::lifetime _editorAutosaveLifetime;
	rpl::lifetime _photoEditSourceLifetime;
	rpl::lifetime _lifetime;
	struct DeferredMediaBatch {
		std::vector<std::optional<RichPage::Block>> results;
		std::vector<FullMsgId> uploads;
		Fn<void(std::vector<std::optional<RichPage::Block>>)> done;
		int left = 0;
	};
	base::flat_map<uint64, DeferredMediaBatch> _deferredBatches;
	base::flat_set<FullMsgId> _deferredUploads;
	uint64 _prepareBatchId = 0;
	uint64 _rejectedToastBatchId = 0;
	uint64 _scheduleBoxGeneration = 0;
	uint64 _closeDraftSaveGeneration = 0;
	uint64 _richDraftSubmission = 0;
	mtpRequestId _closeDraftSaveRequestId = 0;
	int _pendingAttachmentPrepareCount = 0;
	bool _preparing = false;
	bool _submitDeferred = false;
	bool _submittedCommand = false;
	bool _secretSending = false;
	bool _submitApiRequested = false;
	bool _closeDraftSaveActive = false;
	bool _closeDraftSaveWaiting = false;
	bool _richDraftAutosaveRetryPending = false;
	bool _openedWithInput = false;
	const bool _groupEphemeralReply = (_mode == Mode::Compose)
		&& (_peer->isChat() || _peer->isMegagroup())
		&& submitWouldBeEphemeral(std::nullopt);

};

void ArticleSession::editorCreated(not_null<Widget*> editor) {
	_editor = editor;
	if (_composeOptions.initialPaste
		&& _composeAction
		&& _composeThreadKey
		&& !_openedWithInput) {
		const auto before = _state->richPage();
		applyInitialPaste();
		if (!RichPagesEqual(before, _state->richPage())) {
			_openedWithInput = true;
		}
	} else {
		applyInitialPaste();
	}
	_editorAutosaveLifetime.destroy();
	editor->autosaveEvents(
	) | rpl::on_next([weak = weak_from_this()](Widget::AutosaveEvent event) {
		if (const auto session = weak.lock()) {
			session->handleRichDraftAutosave(event);
		}
	}, _editorAutosaveLifetime);
}

void ArticleSession::applyInitialPaste() {
	const auto data = base::take(_composeOptions.initialPaste);
	if (!data || !_editor) {
		return;
	}
	if (const auto structured = ClipboardDataFromMimeData(
			data.get(),
			_session)) {
		_editor->pasteStructuredClipboardData(*structured);
		return;
	}
	const auto limits = _state->limits();
	const auto used = CountRichPageBlocks(_state->richPage());
	auto imported = BlocksFromMimeData(_session, data.get(), limits, used);
	if (!imported && data->hasText()) {
		imported = BlocksFromMarkdown(data->text(), limits, used);
	}
	if (imported && !imported->blocks.empty()) {
		const auto editor = _editor.data();
		if (imported->localMedia.empty()) {
			editor->pasteImportedBlocks(std::move(*imported));
		} else {
			crl::on_main(editor, [
				editor,
				imported = std::move(*imported)
			]() mutable {
				editor->pasteImportedBlocks(std::move(imported));
			});
		}
		return;
	} else if (!data->hasText()) {
		return;
	}
	auto plain = SplitTextIntoRichPage(TextWithEntities{ data->text() });
	if (!plain.blocks.empty()) {
		_editor->insertPreparedBlocks(std::move(plain.blocks));
	}
}

bool ArticleSession::hasUnsavedRichDraft() {
	return _richDraftAutosaveTimer.isActive()
		|| _richDraftAutosaveRetryPending
		|| hasPendingPreparation()
		|| hasVisiblePendingAttachments()
		|| hasVisibleFailedAttachments();
}

void ArticleSession::cancelRichDraftAutosave() {
	_richDraftAutosaveTimer.cancel();
	_editorAutosaveLifetime.destroy();
	_richDraftAutosaveRetryPending = false;
}

void ArticleSession::restartRichDraftAutosave() {
	_richDraftAutosaveTimer.callOnce(kRichDraftAutosaveTimeout);
}

void ArticleSession::handleRichDraftAutosave(Widget::AutosaveEvent event) {
	using Type = Widget::AutosaveEventType;
	if (event.type != Type::TextIdle) {
		refreshAttachmentLocatorsAndDropMissing();
	}
	if (!_composeAction
		|| !_composeThreadKey
		|| !_windowHost
		|| _submittedPage
		|| _submitApiRequested
		|| _closeDraftSaveActive) {
		return;
	} else if (event.type == Type::TextIdle) {
		restartRichDraftAutosave();
	} else if (event.type != Type::FieldCommit
		|| _richDraftAutosaveTimer.isActive()
		|| _richDraftAutosaveRetryPending) {
		_richDraftAutosaveTimer.cancel();
		saveRichDraftNow(event.type == Type::HistoryRestore);
	}
}

std::optional<::Data::Draft> ArticleSession::prepareRichDraftForAutosave(
		bool withInlineField) const {
	if (!_composeAction || !_composeThreadKey) {
		return std::nullopt;
	}
	const auto topicRootId = _composeThreadKey->draftKey.topicRootId();
	const auto monoforumPeerId = _composeThreadKey->draftKey.monoforumPeerId();
	const auto history = _composeAction->history;
	const auto cloudDraft = history->cloudDraft(topicRootId, monoforumPeerId);
	auto draft = cloudDraft
		? *cloudDraft
		: ::Data::Draft(
			TextWithTags(),
			_composeAction->replyTo,
			SuggestOptions(),
			MessageCursor(),
			::Data::WebPageDraft());
	if (ephemeralReplyRemoved()) {
		draft.reply = FullReplyTo();
	}
	draft.reply.topicRootId = topicRootId;
	draft.reply.monoforumPeerId = monoforumPeerId;
	return PrepareRichDraft(
		_session,
		std::move(draft),
		*_state,
		withInlineField ? _editor.data() : nullptr);
}

void ArticleSession::saveRichDraftNow(bool withInlineField) {
	if (!_composeAction
		|| !_composeThreadKey
		|| !_windowHost
		|| _submittedPage
		|| _submitApiRequested
		|| _closeDraftSaveActive) {
		return;
	}
	const auto prepared = prepareRichDraftForAutosave(withInlineField);
	if (!prepared) {
		_richDraftAutosaveRetryPending = true;
		return;
	}
	const auto topicRootId = _composeThreadKey->draftKey.topicRootId();
	const auto monoforumPeerId = _composeThreadKey->draftKey.monoforumPeerId();
	const auto history = _composeAction->history;
	const auto thread = history->threadFor(topicRootId, monoforumPeerId);
	if (!thread) {
		_richDraftAutosaveRetryPending = true;
		return;
	}
	const auto cloudDraft = history->createCloudDraft(
		topicRootId,
		monoforumPeerId,
		&*prepared);
	if (!cloudDraft) {
		_richDraftAutosaveRetryPending = true;
		return;
	}
	const auto submission = ++_richDraftSubmission;
	_richDraftAutosaveRetryPending = !_session->api().saveDraftToCloud(
		not_null{ thread },
		*cloudDraft,
		nullptr,
		[weak = weak_from_this(), submission](const MTP::Error &) {
			const auto session = weak.lock();
			if (session && session->_richDraftSubmission == submission) {
				session->_richDraftAutosaveRetryPending = true;
			}
		});
}

void ArticleSession::startCloseWithDraftSave() {
	if (_closeDraftSaveActive) {
		return;
	}
	_closeDraftSaveActive = true;
	if (_editor) {
		[[maybe_unused]] const auto committed
			= _editor->commitInlineFieldForClose();
	}
	_closeDraftSaveWaiting = false;
	_closeDraftSaveRequestId = 0;
	_richDraftAutosaveTimer.cancel();
	const auto generation = ++_closeDraftSaveGeneration;
	showCloseDraftSavingBox(generation);
	saveRichDraftForClose(generation);
}

void ArticleSession::saveRichDraftForClose(uint64 generation) {
	if (!_closeDraftSaveActive
		|| generation != _closeDraftSaveGeneration
		|| !_composeAction
		|| !_composeThreadKey
		|| !_windowHost
		|| _submittedPage
		|| _submitApiRequested) {
		return;
	}
	if (hasVisibleFailedAttachments()) {
		closeWithDraftSaveFailed(generation);
		return;
	} else if (hasPendingPreparation() || hasVisiblePendingAttachments()) {
		_closeDraftSaveWaiting = true;
		return;
	}
	const auto prepared = prepareRichDraftForAutosave(false);
	if (!prepared) {
		closeWithDraftSaveFailed(generation);
		return;
	}
	const auto topicRootId = _composeThreadKey->draftKey.topicRootId();
	const auto monoforumPeerId = _composeThreadKey->draftKey.monoforumPeerId();
	const auto history = _composeAction->history;
	const auto thread = history->threadFor(topicRootId, monoforumPeerId);
	if (!thread) {
		closeWithDraftSaveFailed(generation);
		return;
	}
	const auto cloudDraft = history->createCloudDraft(
		topicRootId,
		monoforumPeerId,
		&*prepared);
	if (!cloudDraft) {
		closeWithDraftSaveFailed(generation);
		return;
	}
	_closeDraftSaveWaiting = false;
	_richDraftAutosaveRetryPending = false;
	const auto submission = ++_richDraftSubmission;
	_closeDraftSaveRequestId = _session->api().saveDraftToCloud(
		not_null{ thread },
		*cloudDraft,
		[weak = weak_from_this(), generation] {
			if (const auto session = weak.lock()) {
				session->closeWithDraftSaveDone(generation);
			}
		},
		[weak = weak_from_this(), generation, submission](
				const MTP::Error &error) {
			if (const auto session = weak.lock()) {
				if (session->_richDraftSubmission == submission) {
					session->_richDraftAutosaveRetryPending = true;
				}
				session->closeWithDraftSaveFailed(generation, error.type());
			}
		});
	if (!_closeDraftSaveRequestId) {
		closeWithDraftSaveFailed(generation);
	}
}

void ArticleSession::retryRichDraftCloseSaveIfNeeded() {
	if (_closeDraftSaveActive && _closeDraftSaveWaiting) {
		saveRichDraftForClose(_closeDraftSaveGeneration);
	}
}

void ArticleSession::closeWithDraftSaveDone(uint64 generation) {
	if (!_closeDraftSaveActive || generation != _closeDraftSaveGeneration) {
		return;
	}
	_closeDraftSaveActive = false;
	_closeDraftSaveWaiting = false;
	_closeDraftSaveRequestId = 0;
	++_closeDraftSaveGeneration;
	if (_closeDraftSaveBox) {
		_closeDraftSaveBox->closeBox();
	}
	if (_windowHost) {
		_windowHost->close();
	}
}

void ArticleSession::closeWithDraftSaveFailed(uint64 generation, QString error) {
	if (!_closeDraftSaveActive || generation != _closeDraftSaveGeneration) {
		return;
	}
	_closeDraftSaveWaiting = false;
	_closeDraftSaveRequestId = 0;
	const auto failedGeneration = ++_closeDraftSaveGeneration;
	if (_closeDraftSaveBox) {
		_closeDraftSaveBox->closeBox();
	}
	showCloseDraftSaveFailedBox(failedGeneration, error);
}

void ArticleSession::closeNowWithoutDraftSave(uint64 generation) {
	if (!_closeDraftSaveActive || generation != _closeDraftSaveGeneration) {
		return;
	}
	_closeDraftSaveActive = false;
	_closeDraftSaveWaiting = false;
	_closeDraftSaveRequestId = 0;
	++_closeDraftSaveGeneration;
	if (_windowHost) {
		_windowHost->close();
	}
}

void ArticleSession::cancelCloseWithDraftSave(uint64 generation) {
	if (!_closeDraftSaveActive || generation != _closeDraftSaveGeneration) {
		return;
	} else if (!_closeDraftSaveRequestId) {
		_richDraftAutosaveRetryPending = true;
	}
	_closeDraftSaveActive = false;
	_closeDraftSaveWaiting = false;
	_closeDraftSaveRequestId = 0;
	++_closeDraftSaveGeneration;
	if (_closeDraftSaveBox) {
		_closeDraftSaveBox->closeBox();
	}
}

void ArticleSession::syncFieldWithCloudDraftAfterClose() {
	if (!_composeAction || !_composeThreadKey) {
		return;
	}
	const auto history = _composeAction->history;
	const auto topicRootId = _composeThreadKey->draftKey.topicRootId();
	const auto monoforumPeerId = _composeThreadKey->draftKey.monoforumPeerId();
	if (history->cloudDraft(topicRootId, monoforumPeerId)) {
		history->applyCloudDraft(topicRootId, monoforumPeerId);
	}
}

bool ArticleSession::ephemeralReplyRemoved() const {
	return _groupEphemeralReply && !submitWouldBeEphemeral(std::nullopt);
}

void ArticleSession::showCloseDraftSavingBox(uint64 generation) {
	if (_closeDraftSaveBox) {
		return;
	}
	const auto show = resolveShow();
	if (!show) {
		return;
	}
	_closeDraftSaveBox = show->show(Ui::MakeConfirmBox({
		.text = tr::lng_iv_editor_saving_draft(),
		.confirmed = [weak = weak_from_this(), generation](
				Fn<void()> closeBox) {
			closeBox();
			if (const auto session = weak.lock()) {
				session->closeNowWithoutDraftSave(generation);
			}
		},
		.cancelled = [weak = weak_from_this(), generation](
				Fn<void()> closeBox) {
			closeBox();
			if (const auto session = weak.lock()) {
				session->cancelCloseWithDraftSave(generation);
			}
		},
		.confirmText = tr::lng_iv_editor_close_now(),
		.cancelText = tr::lng_cancel(),
		.confirmStyle = &st::attentionBoxButton,
	}));
}

void ArticleSession::showCloseDraftSaveFailedBox(
		uint64 generation,
		const QString &error) {
	const auto show = resolveShow();
	if (!show) {
		return;
	}
	const auto text = error.isEmpty()
		? tr::lng_iv_editor_save_draft_failed(tr::now)
		: tr::lng_iv_editor_save_draft_failed_error(
			tr::now,
			lt_error,
			error);
	_closeDraftSaveBox = show->show(Ui::MakeConfirmBox({
		.text = text,
		.confirmed = [weak = weak_from_this(), generation](
				Fn<void()> closeBox) {
			closeBox();
			if (const auto session = weak.lock()) {
				session->closeNowWithoutDraftSave(generation);
			}
		},
		.cancelled = [weak = weak_from_this(), generation](
				Fn<void()> closeBox) {
			closeBox();
			if (const auto session = weak.lock()) {
				session->cancelCloseWithDraftSave(generation);
			}
		},
		.confirmText = tr::lng_iv_editor_close_now(),
		.cancelText = tr::lng_cancel(),
		.confirmStyle = &st::attentionBoxButton,
	}));
}

ArticleSession *ArticleSession::FindEditWindow(
		not_null<Main::Session*> session,
		FullMsgId itemId) {
	for (const auto &weak : Live()) {
		const auto strong = weak.lock();
		if (!strong
			|| strong->_mode != Mode::Edit
			|| strong->_session != session
			|| strong->_articleId != itemId
			|| !strong->_windowHost) {
			continue;
		}
		return strong.get();
	}
	return nullptr;
}

bool ArticleSession::ActivateEditWindow(
		not_null<Main::Session*> session,
		FullMsgId itemId) {
	if (const auto found = FindEditWindow(session, itemId)) {
		found->focusWindow();
		return true;
	}
	return false;
}

std::shared_ptr<ChatHelpers::Show> ArticleSession::ActiveShow(
		not_null<Main::Session*> session) {
	const auto active = QApplication::activeWindow();
	if (!active) {
		return nullptr;
	}
	for (const auto &weak : Live()) {
		const auto strong = weak.lock();
		if (!strong
			|| strong->_session != session
			|| !strong->_windowHost) {
			continue;
		}
		const auto show = strong->_editorShow;
		if (show
			&& show->valid()
			&& (show->toastParent()->window() == active)) {
			return show;
		}
	}
	return nullptr;
}

} // namespace

std::shared_ptr<ChatHelpers::Show> ActiveWindowShow(
		not_null<Main::Session*> session) {
	return ArticleSession::ActiveShow(session);
}

void ShowRichMessagesPremiumToast(std::shared_ptr<ChatHelpers::Show> show) {
	if (!show) {
		return;
	}
	const auto session = &show->session();
	show->showToast({
		.text = tr::lng_article_premium_required(
			tr::now,
			lt_link,
			tr::link(tr::bold(
				tr::lng_article_premium_required_link(tr::now))),
			tr::marked),
		.filter = [=](
				const ClickHandlerPtr &handler,
				Qt::MouseButton button) {
			if (button != Qt::LeftButton) {
				return false;
			}
			if (show && show->valid()) {
				ShowPremiumPreviewToBuy(
					show,
					PremiumFeature::RichFormatting);
			} else if (const auto window
					= session->tryResolveWindow(nullptr)) {
				ShowPremiumPreviewToBuy(
					window,
					PremiumFeature::RichFormatting);
			}
			return true;
		},
		.icon = &st::settingsToastStarIcon,
		.adaptive = true,
		.duration = Ui::Toast::kDefaultDuration * 2,
	});
}

void SetupSendLockBadge(
		not_null<Ui::SendButton*> button,
		QPoint position,
		rpl::producer<bool> locked) {
	const auto lockIcon = &st::ivEditorSendLockIcon;
	const auto lockPadding = st::ivEditorSendLockBadgePadding;
	const auto lock = Ui::CreateChild<Ui::RpWidget>(button.get());
	lock->setAttribute(Qt::WA_TransparentForMouseEvents);
	lock->resize(
		lockIcon->width() + 2 * lockPadding,
		lockIcon->height() + 2 * lockPadding);
	lock->move(position);
	lock->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(lock);
		auto hq = PainterHighQualityEnabler(p);
		const auto border = st::ivEditorSendLockBadgeStroke;
		auto pen = QPen(st::windowBg);
		pen.setWidth(border);
		p.setPen(pen);
		p.setBrush(st::windowBgActive);
		const auto half = border / 2.;
		p.drawEllipse(QRectF(lock->rect()).marginsRemoved(
			QMarginsF(half, half, half, half)));
		lockIcon->paint(p, lockPadding, lockPadding, lock->width());
	}, lock->lifetime());
	lock->hide();
	std::move(locked) | rpl::on_next([=](bool shown) {
		lock->setVisible(shown);
		if (shown) {
			lock->raise();
		}
	}, lock->lifetime());
}

void OfferRichMessagePremiumChoice(
		std::shared_ptr<ChatHelpers::Show> show,
		PeerData *commandPeer,
		const RichPage &page,
		Fn<void()> sendWithoutFormatting,
		bool save) {
	if (!show) {
		return;
	}
	const auto session = &show->session();
	const auto text = FlattenRichPageToSimpleText(page).text;
	const auto lengthLimit = ::Data::PremiumLimits(session)
		.messageLengthCurrent();
	const auto sendable = (CountRichPageMedia(page) == 0)
		&& !text.isEmpty()
		&& (int(text.size()) <= lengthLimit);
	if (!sendable) {
		ShowRichMessagesPremiumToast(std::move(show));
		return;
	}
	const auto hasCommand = [=] {
		return commandPeer
			&& !commandPeer->isUser()
			&& session->ephemeralMessages().hasEphemeralCommand(
				commandPeer,
				text);
	};
	const auto wasCommand = hasCommand();
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setWidth(st::boxWidth);
		auto actions = Ui::StackedBoxActions(
			box,
			st::ivEditorPremiumChoiceBox);

		const auto icon = box->addRow(
			object_ptr<Ui::RpWidget>(box),
			st::ivEditorPremiumChoiceIconPadding,
			style::al_top);
		const auto size = st::ivEditorPremiumChoiceIconCircle;
		icon->resize(size, size);
		icon->paintRequest(
		) | rpl::on_next([=] {
			auto p = QPainter(icon);
			auto hq = PainterHighQualityEnabler(p);
			const auto left = (icon->width() - size) / 2;
			p.setPen(Qt::NoPen);
			p.setBrush(st::windowBgActive);
			p.drawEllipse(left, 0, size, size);
			const auto &glyph = st::ivEditorPremiumChoiceIcon;
			glyph.paint(
				p,
				left + (size - glyph.width()) / 2,
				(size - glyph.height()) / 2,
				icon->width());
		}, icon->lifetime());

		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				tr::lng_article_premium_choice_title(),
				st::boxTitle),
			st::boxRowPadding,
			style::al_top);

		Ui::AddSkip(
			box->verticalLayout(),
			st::ivEditorPremiumChoiceAboutSkip);
		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box,
				tr::lng_article_premium_choice_about(
					lt_link,
					tr::lng_article_premium_choice_about_link(tr::bold),
					tr::marked),
				st::boxLabel),
			st::boxRowPadding,
			style::al_top);

		Ui::AddSkip(box->verticalLayout());
		Ui::AddSkip(box->verticalLayout());
		Ui::AddSkip(box->verticalLayout());
		const auto subscribe = actions.add(
			tr::lng_posts_subscribe(),
			st::defaultActiveButton);
		subscribe->setClickedCallback([=] {
			box->closeBox();
			Settings::ShowPremium(session, u"rich_message"_q);
		});
		const auto plain = actions.add(
			(save
				? tr::lng_article_premium_choice_plain_save()
				: tr::lng_article_premium_choice_plain()));
		plain->setClickedCallback([=] {
			box->closeBox();
			if (sendWithoutFormatting && (!wasCommand || hasCommand())) {
				sendWithoutFormatting();
			}
		});
		const auto cancel = actions.add(tr::lng_cancel());
		cancel->setClickedCallback([=] {
			box->closeBox();
		});
		Ui::AddSkip(
			box->verticalLayout(),
			st::defaultVerticalListSkip / 2);
	}));
}

bool CanAuthorRichMessages(not_null<Main::Session*> session) {
	return RichMessagePostingMode(session) != RichMessagePosting::Disabled;
}

bool SessionPremium(not_null<Main::Session*> session) {
	return session->premium();
}

rpl::producer<bool> AmPremiumValue(not_null<Main::Session*> session) {
	return ::Data::AmPremiumValue(session);
}

rpl::producer<int> StarsPerMessageValue(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer) {
	return session->changes().peerFlagsValue(
		peer,
		::Data::PeerUpdate::Flag::StarsPerMessage
	) | rpl::map([=] {
		return peer->starsPerMessageChecked();
	});
}

bool IsEmojiDocument(not_null<DocumentData*> document) {
	const auto info = document->sticker();
	return info && (info->setType == ::Data::StickersType::Emoji);
}

bool PremiumEmojiForbidden(
		not_null<Main::Session*> session,
		not_null<PeerData*> peer,
		not_null<DocumentData*> document) {
	return document->isPremiumEmoji()
		&& !session->premium()
		&& !::Data::AllowEmojiWithoutPremium(peer, document);
}

bool AllowEmojiWithoutPremium(
		not_null<PeerData*> peer,
		DocumentData *exactEmoji) {
	return ::Data::AllowEmojiWithoutPremium(peer, exactEmoji);
}

void InsertCustomEmoji(
		not_null<Ui::InputField*> field,
		not_null<DocumentData*> document) {
	::Data::InsertCustomEmoji(field, document);
}

PhotoData *UsablePhoto(not_null<Main::Session*> session, uint64 id) {
	if (!id) {
		return nullptr;
	}
	const auto photo = session->data().photo(PhotoId(id));
	if (photo->isNull() || photo->fileReference().isEmpty()) {
		return nullptr;
	}
	const auto input = photo->mtpInput();
	return (input.type() == mtpc_inputPhoto
		&& input.c_inputPhoto().vaccess_hash().v)
		? photo.get()
		: nullptr;
}

DocumentData *UsableDocument(not_null<Main::Session*> session, uint64 id) {
	if (!id) {
		return nullptr;
	}
	const auto document = session->data().document(DocumentId(id));
	if (document->isNull()
		|| !document->hasRemoteLocation()
		|| document->fileReference().isEmpty()) {
		return nullptr;
	}
	const auto input = document->mtpInput();
	return (input.type() == mtpc_inputDocument
		&& input.c_inputDocument().vaccess_hash().v)
		? document.get()
		: nullptr;
}

void ShowComposeBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		Api::SendAction action,
		SendMenu::Details sendMenuDetails,
		TextWithTags fieldText,
		Fn<void()> onMigrated,
		ComposeBoxOptions options) {
	ArticleSession::ShowCompose(
		peer,
		std::move(action),
		std::move(sendMenuDetails),
		std::move(options),
		base::make_weak(controller),
		nullptr,
		std::move(fieldText),
		std::move(onMigrated));
}

void ShowEditBox(
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> item) {
	if (item->history()->peer->isSecretChat()
		|| !CanAuthorRichMessages(&controller->session())) {
		return;
	}
	const auto weak = base::make_weak(controller);
	const auto itemId = item->fullId();
	Core::App().iv().resolveRichMessage(&controller->session(), item, [=](
			std::shared_ptr<const RichPage> page) {
		const auto strong = weak.get();
		const auto current = strong
			? strong->session().data().message(itemId)
			: nullptr;
		if (!strong || !current) {
			return;
		}
		if (!page || !CanEditRichPage(page)) {
			strong->showToast(tr::lng_edit_error(tr::now));
			return;
		}
		ArticleSession::ShowEdit(
			not_null{ current },
			std::move(page),
			base::make_weak(strong));
	});
}

void ShowEditFromFieldBox(
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> item,
		Api::SendAction action,
		std::optional<TextWithTags> fieldTextOverride,
		Fn<void()> fieldMigratedOverride) {
	if (item->history()->peer->isSecretChat()) {
		return;
	}
	ArticleSession::ShowEditFromField(
		item,
		std::move(action),
		std::move(fieldTextOverride),
		std::move(fieldMigratedOverride),
		base::make_weak(controller));
}

bool IsComposeBoxOpen(
		not_null<Main::Session*> session,
		PeerId peerId,
		MsgId topicRootId,
		PeerId monoforumPeerId) {
	const auto entry = LookupComposeThreadEntry(
		ComposeKey(session, peerId, topicRootId, monoforumPeerId));
	return entry && !entry->articleSession.expired();
}

bool HasEditWindowFor(
		not_null<Main::Session*> session,
		FullMsgId itemId) {
	return ArticleSession::FindEditWindow(session, itemId) != nullptr;
}

bool ActivateEditWindowFor(
		not_null<Main::Session*> session,
		FullMsgId itemId) {
	return ArticleSession::ActivateEditWindow(session, itemId);
}

rpl::producer<bool> FieldVisibleValue(
		not_null<Main::Session*> session,
		PeerId peerId,
		MsgId topicRootId,
		PeerId monoforumPeerId) {
	return ComposeThreadEntryFor(
		ComposeKey(session, peerId, topicRootId, monoforumPeerId)
	).fieldVisible.value();
}

void CloseAllWindows() {
	ArticleSession::CloseAll();
}

} // namespace Iv::Editor
