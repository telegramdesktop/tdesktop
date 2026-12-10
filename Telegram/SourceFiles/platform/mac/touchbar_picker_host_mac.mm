/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "platform/mac/touchbar_picker_host_mac.h"

#include "api/api_sending.h"
#include "chat_helpers/emoji_list_widget.h"
#include "chat_helpers/stickers_lottie.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/stickers/data_stickers.h"
#include "data/data_chat_participant_status.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_file_origin.h"
#include "data/data_forum_topic.h"
#include "data/data_session.h"
#include "history/view/media/history_view_sticker_player.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "platform/mac/touchbar/mac_touchbar_common.h"
#include "ui/boxes/confirm_box.h"
#include "ui/image/image.h"
#include "ui/style/style_core_scale.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/emoji_config.h"
#include "window/section_widget.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <rpl/filter.h>
#include <rpl/never.h>
#include <rpl/producer.h>
#include <rpl/take.h>
#include <rpl/then.h>
#include <rpl/variable.h>

#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

#include <map>
#include <memory>
#include <utility>
#include <vector>

using TouchBar::kCircleDiameter;

namespace {

constexpr auto kMaxStickerSets = 5;
constexpr auto kMaxThumbnails = std::size_t{ 128 };
constexpr auto kMaxAnimations = std::size_t{ 64 };

auto ActiveChat(not_null<Window::Controller*> controller) {
	if (const auto sessionController = controller->sessionController()) {
		return sessionController->activeChatCurrent();
	}
	return Dialogs::Key();
}

bool CanSendToActiveChat(
		not_null<Window::Controller*> controller,
		ChatRestriction right) {
	if (const auto topic = ActiveChat(controller).topic()) {
		return Data::CanSend(topic, right);
	} else if (const auto history = ActiveChat(controller).history()) {
		return Data::CanSend(history->peer, right);
	}
	return false;
}

std::optional<QString> RestrictionToSend(
		not_null<Window::Controller*> controller,
		ChatRestriction right) {
	if (const auto peer = ActiveChat(controller).peer()) {
		if (const auto error = Data::RestrictionError(peer, right)) {
			return *error;
		}
	}
	return std::nullopt;
}

TouchBar::ScrubberItem MakeTitleItem(QString title) {
	auto item = TouchBar::ScrubberItem();
	item.kind = TouchBar::ScrubberKind::Title;
	item.title = title;
	return item;
}

TouchBar::ScrubberItem MakeStickerItem(DocumentData *document) {
	auto item = TouchBar::ScrubberItem();
	item.kind = TouchBar::ScrubberKind::Sticker;
	if (document) {
		item.documentId = document->id;
		item.stickerSize = ChatHelpers::ComputeStickerSize(
			document,
			QSize(kCircleDiameter, kCircleDiameter));
		if (const auto sticker = document->sticker()) {
			item.animated = sticker->isAnimated();
			item.webm = sticker->isWebm();
		}
	}
	return item;
}

TouchBar::ScrubberItem MakeEmojiItem(EmojiPtr emoji) {
	auto item = TouchBar::ScrubberItem();
	item.kind = TouchBar::ScrubberKind::Emoji;
	if (emoji) {
		item.emojiIndex = emoji->index();
	}
	return item;
}

QString TitleRecentlyUsed(const Data::StickersSets &sets) {
	const auto it = sets.find(Data::Stickers::CloudRecentSetId);
	return (it != sets.cend())
		? it->second->title
		: tr::lng_recent_stickers(tr::now);
}

void AppendStickerSet(
		const Data::StickersSets &sets,
		std::vector<TouchBar::ScrubberItem> &to,
		uint64 setId) {
	const auto it = sets.find(setId);
	if (it == sets.cend() || it->second->stickers.isEmpty()) {
		return;
	}
	const auto set = it->second.get();
	if (set->flags & Data::StickersSetFlag::Archived) {
		return;
	}
	if (!(set->flags & Data::StickersSetFlag::Installed)) {
		return;
	}
	to.push_back(MakeTitleItem(set->title.isEmpty()
		? set->shortName
		: set->title));
	for (const auto sticker : set->stickers) {
		to.push_back(MakeStickerItem(sticker));
	}
}

void AppendRecentStickers(
		const Data::StickersSets &sets,
		RecentStickerPack &recentPack,
		std::vector<TouchBar::ScrubberItem> &to) {
	const auto cloudIt = sets.find(Data::Stickers::CloudRecentSetId);
	const auto cloudCount = (cloudIt != sets.cend())
		? cloudIt->second->stickers.size()
		: 0;
	if (cloudCount > 0) {
		to.push_back(MakeTitleItem(cloudIt->second->title));
		for (const auto document : cloudIt->second->stickers) {
			if (document->owner().stickers().isFaved(document)) {
				continue;
			}
			to.push_back(MakeStickerItem(document));
		}
	}
	for (const auto &recent : recentPack) {
		to.push_back(MakeStickerItem(recent.first));
	}
}

void AppendFavedStickers(
		const Data::StickersSets &sets,
		std::vector<TouchBar::ScrubberItem> &to) {
	const auto it = sets.find(Data::Stickers::FavedSetId);
	const auto count = (it != sets.cend())
		? it->second->stickers.size()
		: 0;
	if (!count) {
		return;
	}
	to.push_back(MakeTitleItem(
		tr::lng_mac_touchbar_favorite_stickers(tr::now)));
	for (const auto document : it->second->stickers) {
		to.push_back(MakeStickerItem(document));
	}
}

[[nodiscard]] EmojiPack RecentEmojiSection() {
	const auto list = Core::App().settings().recentEmoji();
	auto result = EmojiPack();
	result.reserve(list.size());
	for (const auto &emoji : list) {
		if (const auto one = std::get_if<EmojiPtr>(&emoji.id.data)) {
			result.push_back(*one);
		}
	}
	return result;
}

void AppendEmojiPacks(
		const Data::StickersSets &sets,
		std::vector<TouchBar::ScrubberItem> &to,
		std::map<int, EmojiPtr> &byIndex) {
	for (auto i = 0; i != ChatHelpers::kEmojiSectionCount; ++i) {
		const auto section = static_cast<Ui::Emoji::Section>(i);
		const auto list = (section == Ui::Emoji::Section::Recent)
			? RecentEmojiSection()
			: Ui::Emoji::GetSection(section);
		const auto title = (section == Ui::Emoji::Section::Recent)
			? TitleRecentlyUsed(sets)
			: ChatHelpers::EmojiCategoryTitle(i)(tr::now);
		to.push_back(MakeTitleItem(title));
		for (const auto &emoji : list) {
			const auto item = MakeEmojiItem(emoji);
			byIndex[item.emojiIndex] = emoji;
			to.push_back(item);
		}
	}
}

} // namespace

namespace TouchBar::App {

struct PickerHostState::Impl {
	base::weak_ptr<Window::Controller> controller;
	rpl::lifetime lifetime;
	rpl::variable<ScrubberSnapshot> stickersVar;
	rpl::variable<ScrubberSnapshot> emojiVar;
	uint64_t revision = 0;
	Window::SessionController *lastSessionController = nullptr;
	std::map<int, EmojiPtr> emojiByIndex;

	struct ThumbnailState {
		rpl::variable<QImage> image;
		rpl::lifetime lifetime;
	};
	std::map<DocumentId, std::shared_ptr<ThumbnailState>> thumbnails;

	struct AnimationState {
		rpl::variable<QImage> frame;
		std::shared_ptr<Data::DocumentMedia> media;
		std::unique_ptr<HistoryView::StickerPlayer> player;
		int subscribers = 0;
		DocumentData *document = nullptr;
		QSize size;
		rpl::lifetime waiting;
	};
	std::map<DocumentId, std::shared_ptr<AnimationState>> animations;

	[[nodiscard]] Main::Session *sessionPtr() const {
		const auto controllerPtr = controller.get();
		if (!controllerPtr) {
			return nullptr;
		}
		const auto sessionController = controllerPtr->sessionController();
		return sessionController ? &sessionController->session() : nullptr;
	}

	void resetOnSessionChange(Window::SessionController *sessionController) {
		if (sessionController == lastSessionController) {
			return;
		}
		lastSessionController = sessionController;
		thumbnails.clear();
		animations.clear();
		emojiByIndex.clear();
		auto stickers = ScrubberSnapshot();
		stickers.revision = ++revision;
		stickersVar = stickers;
		auto emoji = ScrubberSnapshot();
		emoji.revision = ++revision;
		emojiVar = emoji;
	}

	void refreshStickers() {
		const auto controllerPtr = controller.get();
		const auto session = sessionPtr();
		if (!controllerPtr || !session) {
			return;
		}
		auto snapshot = ScrubberSnapshot();
		const auto kRight = ChatRestriction::SendStickers;
		if (RestrictionToSend(controllerPtr, kRight)) {
			snapshot.error = tr::lng_restricted_send_stickers_all(tr::now);
		} else {
			auto &stickers = session->data().stickers();
			AppendFavedStickers(stickers.sets(), snapshot.items);
			AppendRecentStickers(
				stickers.sets(),
				stickers.getRecentPack(),
				snapshot.items);
			auto count = 0;
			for (const auto setId : stickers.setsOrderRef()) {
				AppendStickerSet(stickers.sets(), snapshot.items, setId);
				if (++count == kMaxStickerSets) {
					break;
				}
			}
			if (snapshot.items.empty()) {
				snapshot.items.push_back(MakeTitleItem(
					tr::lng_stickers_nothing_found(tr::now)));
			}
		}
		snapshot.revision = ++revision;
		stickersVar = snapshot;
	}

	void refreshEmoji() {
		const auto controllerPtr = controller.get();
		const auto session = sessionPtr();
		if (!controllerPtr || !session) {
			return;
		}
		auto snapshot = ScrubberSnapshot();
		const auto kRight = ChatRestriction::SendOther;
		if (RestrictionToSend(controllerPtr, kRight)) {
			snapshot.error = tr::lng_restricted_send_message_all(tr::now);
		} else {
			emojiByIndex.clear();
			AppendEmojiPacks(
				session->data().stickers().sets(),
				snapshot.items,
				emojiByIndex);
		}
		snapshot.revision = ++revision;
		emojiVar = snapshot;
	}

	bool sendSticker(DocumentId documentId) {
		const auto controllerPtr = controller.get();
		if (!controllerPtr || !documentId) {
			return false;
		}
		const auto sessionController = controllerPtr->sessionController();
		if (!sessionController) {
			return false;
		}
		const auto kRight = ChatRestriction::SendStickers;
		if (!CanSendToActiveChat(controllerPtr, kRight)) {
			return false;
		}
		const auto document = sessionController->session()
			.data()
			.document(documentId)
			.get();
		if (const auto error = RestrictionToSend(controllerPtr, kRight)) {
			controllerPtr->show(Ui::MakeInformBox(*error));
			return true;
		} else if (Window::ShowSendPremiumError(
				sessionController,
				document)) {
			return true;
		}
		const auto history = ActiveChat(controllerPtr).history();
		if (!history) {
			return false;
		}
		Api::SendExistingDocument(
			Api::MessageToSend(Api::SendAction(history)),
			document);
		return true;
	}

	bool insertEmoji(int emojiIndex) {
		const auto controllerPtr = controller.get();
		if (!controllerPtr || emojiIndex < 0) {
			return false;
		}
		const auto it = emojiByIndex.find(emojiIndex);
		if (it == emojiByIndex.cend() || !it->second) {
			return false;
		}
		const auto emoji = it->second;
		const auto kRight = ChatRestriction::SendOther;
		if (const auto error = RestrictionToSend(controllerPtr, kRight)) {
			controllerPtr->show(Ui::MakeInformBox(*error));
			return true;
		} else if (const auto inputField = qobject_cast<QTextEdit*>(
				QApplication::focusWidget())) {
			Ui::InsertEmojiAtCursor(inputField->textCursor(), emoji);
			Core::App().settings().incrementRecentEmoji({ emoji });
			return true;
		}
		return false;
	}

	void previewSticker(DocumentId documentId) {
		const auto controllerPtr = controller.get();
		if (!controllerPtr || !controllerPtr->sessionController()) {
			return;
		}
		if (!documentId) {
			controllerPtr->widget()->hideMediaPreview();
			return;
		}
		auto &session = controllerPtr->sessionController()->session();
		controllerPtr->widget()->showMediaPreview(
			Data::FileOrigin(),
			session.data().document(documentId));
	}

	void trimThumbnails() {
		while (thumbnails.size() > kMaxThumbnails) {
			thumbnails.erase(thumbnails.begin());
		}
	}

	void trimAnimations() {
		while (animations.size() > kMaxAnimations) {
			auto it = animations.begin();
			while (it != animations.cend()
				&& it->second->subscribers > 0) {
				++it;
			}
			if (it == animations.cend()) {
				break;
			}
			animations.erase(it);
		}
	}

	static bool ApplyThumbnail(
			const std::shared_ptr<ThumbnailState> &state,
			Image *image) {
		if (!image) {
			return false;
		}
		const auto size = image->size().scaled(
			kCircleDiameter,
			kCircleDiameter,
			Qt::KeepAspectRatio);
		const auto pixmap = image->pixSingle(
			size,
			{ .outer = { kCircleDiameter, kCircleDiameter } });
		state->image = pixmap.toImage();
		return true;
	}

	[[nodiscard]] static rpl::producer<QImage> ThumbnailProducer(
			const std::shared_ptr<ThumbnailState> &state) {
		return rpl::make_producer<QImage>([state](const auto &consumer) {
			auto lifetime = rpl::lifetime();
			lifetime.make_state<std::shared_ptr<ThumbnailState>>(state);
			lifetime.add(state->image.value().start_existing(consumer));
			return lifetime;
		});
	}

	[[nodiscard]] rpl::producer<QImage> stickerThumbnail(
			DocumentId documentId) {
		const auto session = sessionPtr();
		if (!session || !documentId) {
			return rpl::never<QImage>();
		}
		const auto existing = thumbnails.find(documentId);
		if (existing != thumbnails.cend()) {
			trimThumbnails();
			return ThumbnailProducer(existing->second);
		}
		const auto state = std::make_shared<ThumbnailState>();
		const auto document = session->data().document(documentId).get();
		const auto media = document->createMediaView();
		if (!ApplyThumbnail(state, media->getStickerSmallNow())) {
			const std::weak_ptr<ThumbnailState> weakState = state;
			document->session().downloaderTaskFinished()
			| rpl::on_next([weakState, media] {
				if (const auto locked = weakState.lock()) {
					if (ApplyThumbnail(locked, media->getStickerSmall())) {
						locked->lifetime.destroy();
					}
				}
			}, state->lifetime);
		}
		thumbnails[documentId] = state;
		trimThumbnails();
		return ThumbnailProducer(state);
	}

	static void PresentFrame(
			const std::shared_ptr<AnimationState> &state) {
		if (!state->player || !state->player->ready()) {
			return;
		}
		const auto frame = state->player->frame(
			state->size,
			Qt::transparent,
			false,
			crl::now(),
			false);
		if (!frame.image.isNull()) {
			state->frame = frame.image;
		}
		state->player->markFrameShown();
	}

	static void StartPlayer(
			const std::shared_ptr<AnimationState> &state) {
		if (state->subscribers <= 0) {
			return;
		}
		const auto document = state->document;
		if (!document || !state->media) {
			return;
		}
		state->size = ChatHelpers::ComputeStickerSize(
			document,
			QSize(kCircleDiameter, kCircleDiameter));
		if (state->size.isEmpty()) {
			return;
		}
		const auto sticker = document->sticker();
		if (!sticker) {
			return;
		}
		if (sticker->isWebm()) {
			state->player = std::make_unique<HistoryView::WebmPlayer>(
				document->location(),
				state->media->bytes(),
				state->size);
		} else {
			state->player = std::make_unique<HistoryView::LottiePlayer>(
				std::make_unique<Lottie::SinglePlayer>(
					Lottie::ReadContent(
						state->media->bytes(),
						document->filepath()),
					Lottie::FrameRequest{
						state->size * style::DevicePixelRatio() }));
		}
		const std::weak_ptr<AnimationState> weakState = state;
		state->player->setRepaintCallback([weakState] {
			if (const auto locked = weakState.lock()) {
				PresentFrame(locked);
			}
		});
		PresentFrame(state);
	}

	[[nodiscard]] rpl::producer<QImage> stickerFrames(DocumentId documentId) {
		const auto session = sessionPtr();
		if (!session || !documentId) {
			return rpl::never<QImage>();
		}
		const auto existing = animations.find(documentId);
		if (existing != animations.cend()) {
			const auto state = existing->second;
			++state->subscribers;
			if (!state->player
				&& state->media
				&& state->media->loaded()) {
				StartPlayer(state);
			}
			trimAnimations();
			return state->frame.value();
		}
		const auto document = session->data().document(documentId).get();
		const auto sticker = document->sticker();
		if (!sticker || !sticker->isAnimated()) {
			return rpl::never<QImage>();
		}
		const auto state = std::make_shared<AnimationState>();
		state->subscribers = 1;
		state->document = document;
		state->media = document->createMediaView();
		state->media->automaticLoad(document->stickerSetOrigin(), nullptr);
		animations[documentId] = state;
		trimAnimations();
		const std::weak_ptr<AnimationState> weakState = state;
		rpl::single(
			rpl::empty
		) | rpl::then(
			document->session().downloaderTaskFinished()
		) | rpl::filter([weakState] {
			const auto locked = weakState.lock();
			return locked && locked->media && locked->media->loaded();
		}
		) | rpl::take(
			1
		) | rpl::on_next([weakState] {
			if (const auto locked = weakState.lock()) {
				StartPlayer(locked);
			}
		}, state->waiting);
		return state->frame.value();
	}

	void stopStickerFrames(DocumentId documentId) {
		const auto it = animations.find(documentId);
		if (it != animations.cend()) {
			const auto state = it->second;
			if (state->subscribers > 0) {
				--state->subscribers;
			}
			if (state->subscribers == 0) {
				state->player.reset();
			}
		}
	}
};

PickerHostState::PickerHostState(
	base::weak_ptr<Window::Controller> controller)
: _impl(std::make_shared<Impl>()) {
	_impl->controller = controller;
	if (const auto controllerPtr = controller.get()) {
		const std::weak_ptr<Impl> weak = _impl;
		controllerPtr->sessionControllerValue()
		| rpl::on_next([weak](Window::SessionController *sessionController) {
			if (const auto impl = weak.lock()) {
				impl->resetOnSessionChange(sessionController);
			}
		}, _impl->lifetime);
	}
}

PickerHostState::~PickerHostState() = default;

rpl::producer<ScrubberSnapshot> PickerHostState::stickers() const {
	return _impl->stickersVar.value();
}

rpl::producer<ScrubberSnapshot> PickerHostState::emoji() const {
	return _impl->emojiVar.value();
}

HostCommands PickerHostState::pickerCommands() {
	auto commands = HostCommands();
	const std::weak_ptr<Impl> weak = _impl;
	commands.sendSticker = [weak](DocumentId documentId) {
		const auto impl = weak.lock();
		return impl ? impl->sendSticker(documentId) : false;
	};
	commands.insertEmoji = [weak](int emojiIndex) {
		const auto impl = weak.lock();
		return impl ? impl->insertEmoji(emojiIndex) : false;
	};
	commands.previewSticker = [weak](DocumentId documentId) {
		if (const auto impl = weak.lock()) {
			impl->previewSticker(documentId);
		}
	};
	commands.refreshStickers = [weak] {
		if (const auto impl = weak.lock()) {
			impl->refreshStickers();
		}
	};
	commands.refreshEmoji = [weak] {
		if (const auto impl = weak.lock()) {
			impl->refreshEmoji();
		}
	};
	commands.stickerThumbnail = [weak](DocumentId documentId) {
		const auto impl = weak.lock();
		return impl
			? impl->stickerThumbnail(documentId)
			: rpl::never<QImage>();
	};
	commands.stickerFrames = [weak](DocumentId documentId) {
		const auto impl = weak.lock();
		return impl
			? impl->stickerFrames(documentId)
			: rpl::never<QImage>();
	};
	commands.stopStickerFrames = [weak](DocumentId documentId) {
		if (const auto impl = weak.lock()) {
			impl->stopStickerFrames(documentId);
		}
	};
	return commands;
}

} // namespace TouchBar::App
