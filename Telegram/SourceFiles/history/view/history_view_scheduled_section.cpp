/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_scheduled_section.h"

#include "api/api_editing.h"
#include "api/api_sending.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "boxes/delete_messages_box.h"
#include "boxes/premium_limits_box.h"
#include "boxes/send_files_box.h"
#include "chat_helpers/tabbed_selector.h"
#include "core/application.h"
#include "core/mime_type.h"
#include "data/components/recent_inline_bots.h"
#include "data/components/scheduled_messages.h"
#include "data/data_changes.h"
#include "data/data_chat_participant_status.h"
#include "data/data_document.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_message_reactions.h"
#include "data/data_peer_values.h"
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/view/controls/history_view_compose_controls.h"
#include "history/view/history_view_chat_section.h"
#include "history/view/history_view_empty_list_bubble.h"
#include "history/view/history_view_schedule_box.h"
#include "history/view/history_view_sticker_toast.h"
#include "history/view/history_view_top_bar_widget.h"
#include "history/history.h"
#include "history/history_drag_area.h"
#include "history/history_item_helpers.h" // GetErrorForSending.
#include "history/history_view_swipe_back_session.h"
#include "inline_bots/inline_bot_result.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "menu/menu_send.h" // SendMenu::Type.
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "storage/storage_folder_archive.h"
#include "storage/storage_media_prepare.h"
#include "ui/chat/chat_style.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/shadow.h"
#include "ui/widgets/tooltip.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/screen_reader_mode.h"
#include "ui/ui_utility.h"
#include "window/window_controller.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"

#include <QtGui/QPainter>
#include <QtCore/QMimeData>

namespace HistoryView {
namespace {

constexpr auto kVideoProcessingInfoDuration = 4 * crl::time(1000);

[[nodiscard]] DocumentData *FindVideoFile(not_null<HistoryItem*> item) {
	const auto fromItem = [](not_null<HistoryItem*> item) {
		if (const auto media = item->media()) {
			if (const auto document = media->document()) {
				if (document->isVideoFile()) {
					return document;
				}
			}
		}
		return (DocumentData*)nullptr;
	};
	if (const auto group = item->history()->owner().groups().find(item)) {
		for (const auto &entry : group->items) {
			if (const auto result = fromItem(entry)) {
				return result;
			}
		}
	} else if (const auto result = fromItem(item)) {
		return result;
	}
	return nullptr;
}

} // namespace

ScheduledMemento::ScheduledMemento(
	not_null<History*> history,
	MsgId sentToScheduledId)
: _history(history)
, _forumTopic(nullptr)
, _sentToScheduledId(sentToScheduledId) {
	const auto list = _history->session().scheduledMessages().list(_history);
	if (sentToScheduledId) {
		_list.setScrollTopState({
			.item = { .fullId = { _history->peer->id, sentToScheduledId } },
		});
	} else if (!list.ids.empty()) {
		_list.setScrollTopState({ .item = { .fullId = list.ids.front() } });
	}
}

ScheduledMemento::ScheduledMemento(not_null<Data::ForumTopic*> forumTopic)
: _history(forumTopic->owningHistory())
, _forumTopic(forumTopic) {
	const auto list = _history->session().scheduledMessages().list(
		_forumTopic);
	if (!list.ids.empty()) {
		_list.setScrollTopState({ .item = {.fullId = list.ids.front() } });
	}
}

object_ptr<Window::SectionWidget> ScheduledMemento::createWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	Window::Column column,
	const QRect &geometry) {
	if (column == Window::Column::Third) {
		return nullptr;
	}
	if (_forumTopic
		&& (_forumTopic->dying() || _forumTopic->creating())) {
		// WHY: a back navigation inside a dying topic's destruction must not
		// rebuild it, and a topic being created is discarded, without
		// destroyed(), by the chat this section replaces.
		auto memento = ChatMemento(ChatViewId{ .history = _history });
		return memento.createWidget(parent, controller, column, geometry);
	}
	auto result = object_ptr<ScheduledWidget>(
		parent,
		controller,
		_history,
		_forumTopic);
	result->setInternalState(geometry, this);
	return result;
}

Data::ForumTopic *ScheduledMemento::topicForRemoveRequests() const {
	return _forumTopic;
}

ScheduledWidget::ScheduledWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	not_null<History*> history,
	const Data::ForumTopic *forumTopic)
: Window::SectionWidget(parent, controller, history->peer)
, WindowListDelegate(controller, PlainMode::Supported)
, _show(controller->uiShow())
, _history(history)
, _forumTopic(forumTopic)
, _scroll(
	this,
	controller->chatStyle()->value(lifetime(), st::historyScroll))
, _topBar(this, controller)
, _topBarShadow(this)
, _composeControls(std::make_unique<ComposeControls>(
	this,
	ComposeControlsDescriptor{
		.show = controller->uiShow(),
		.unavailableEmojiPasted = [=](not_null<DocumentData*> emoji) {
			listShowPremiumToast(emoji);
		},
		.mode = ComposeControls::Mode::Scheduled,
		.sendMenuDetails = crl::guard(this, [=] {
			return sendMenuDetails();
		}),
		.regularWindow = controller,
		.stickerOrEmojiChosen = controller->stickerOrEmojiChosen(),
	}))
, _cornerButtons(
	_scroll.data(),
	controller->chatStyle(),
	static_cast<HistoryView::CornerButtonsDelegate*>(this)) {
	controller->chatStyle()->paletteChanged(
	) | rpl::on_next([=] {
		_scroll->updateBars();
	}, _scroll->lifetime());

	rpl::combine(
		Window::ChatThemeValueFromPeer(controller, history->peer),
		listBubblelessIncomingValue()
	) | rpl::on_next([=](std::shared_ptr<Ui::ChatTheme> theme, bool) {
		_theme = std::move(theme);
		refreshChatStyle(_theme);
		refreshBottomShadow();
		update();
	}, lifetime());

	if (_forumTopic) {
		_forumTopic->destroyed(
		) | rpl::on_next([=] {
			topicDestroyed();
		}, lifetime());
	}

	const auto state = Dialogs::EntryState{
		.key = _history,
		.section = Dialogs::EntryState::Section::Scheduled,
	};
	_topBar->setActiveChat(state, nullptr);
	_composeControls->setCurrentDialogsEntryState(state);
	controller->setDialogsEntryState(state);

	_topBar->move(0, 0);
	_topBar->resizeToWidth(width());
	_topBar->show();

	_topBar->sendNowSelectionRequest(
	) | rpl::on_next([=] {
		confirmSendNowSelected();
	}, _topBar->lifetime());
	_topBar->deleteSelectionRequest(
	) | rpl::on_next([=] {
		confirmDeleteSelected();
	}, _topBar->lifetime());
	_topBar->clearSelectionRequest(
	) | rpl::on_next([=] {
		clearSelected();
	}, _topBar->lifetime());

	_topBarShadow->raise();
	controller->adaptive().value(
	) | rpl::on_next([=] {
		updateAdaptiveLayout();
	}, lifetime());

	_scroll->setHandleTouch(false);
	_inner = _scroll->setOwnedWidget(object_ptr<ListWidget>(
		this,
		&controller->session(),
		static_cast<ListDelegate*>(this)));
	_inner->lower();
	_scroll->move(0, _topBar->height());
	_scroll->show();
	_scroll->setOverscrollBg(QColor(0, 0, 0, 0));
	_scroll->setOverscrollEdges([=] {
		return _inner->loadedAtTopKnown() && _inner->loadedAtTop();
	}, [=] {
		return _inner->loadedAtBottomKnown() && _inner->loadedAtBottom();
	});
	_scroll->scrolls(
	) | rpl::on_next([=] {
		onScroll();
	}, lifetime());

	_inner->editMessageRequested(
	) | rpl::on_next([=](auto fullId) {
		if (const auto item = session().data().message(fullId)) {
			const auto media = item->media();
			if (!media || media->webpage() || media->allowsEditCaption()) {
				_composeControls->editMessage(
					fullId,
					_inner->getSelectedTextRange(item));
			} else if (media->todolist()) {
				Window::PeerMenuEditTodoList(controller, item);
			}
		}
	}, _inner->lifetime());

	{
		auto emptyInfo = base::make_unique_q<EmptyListBubbleWidget>(
			_inner,
			controller->chatStyle(),
			st::msgServicePadding);
		const auto emptyText = tr::semibold(
			tr::lng_scheduled_messages_empty(tr::now));
		emptyInfo->setText(emptyText);
		_inner->setEmptyInfoWidget(std::move(emptyInfo));
	}
	setupComposeControls();
	Window::SetupSwipeBackSection(this, _scroll, _inner);
}

ScheduledWidget::~ScheduledWidget() {
	if (const auto box = _sendFilesBox.data()) {
		box->closeBox();
	}
	_composeControls->closeSendAsFileBox();
	_composeControls->cancelSendWithAiStyle();
}

void ScheduledWidget::topicDestroyed() {
	const auto window = &controller()->window();
	const auto id = controller()->windowId();
	if (id.chat() == _forumTopic) {
		Core::App().closeWindow(window);
		return;
	}
	showHistoryAfterThreadDestroyed(_history);
}

void ScheduledWidget::setupComposeControls() {
	auto writeRestriction = _forumTopic
		? [&] {
			auto topicWriteRestrictions = rpl::single(
			) | rpl::then(session().changes().topicUpdates(
				Data::TopicUpdate::Flag::Closed
			) | rpl::filter([=](const Data::TopicUpdate &update) {
				return (update.topic->history() == _history)
					&& (update.topic->rootId() == _forumTopic->rootId());
			}) | rpl::to_empty) | rpl::map([=] {
				return (!_forumTopic
					|| _forumTopic->canToggleClosed()
					|| !_forumTopic->closed())
					? Data::SendError()
					: tr::lng_forum_topic_closed(tr::now);
			});
			return rpl::combine(
				session().frozenValue(),
				session().changes().peerFlagsValue(
					_history->peer,
					Data::PeerUpdate::Flag::Rights),
				Data::CanSendAnythingValue(_history->peer),
				std::move(topicWriteRestrictions)
			) | rpl::map([=](
					const Main::FreezeInfo &info,
					auto,
					auto,
					Data::SendError topicRestriction) {
				if (info) {
					return Controls::WriteRestriction{
						.type = Controls::WriteRestrictionType::Frozen,
					};
				}
				const auto allWithoutPolls = Data::AllSendRestrictions()
					& ~ChatRestriction::SendPolls;
				const auto canSendAnything = Data::CanSendAnyOf(
					_forumTopic,
					allWithoutPolls);
				const auto restriction = Data::RestrictionError(
					_history->peer,
					ChatRestriction::SendOther);
				auto text = !canSendAnything
					? (restriction
						? restriction
						: topicRestriction
						? std::move(topicRestriction)
						: tr::lng_group_not_accessible(tr::now))
					: topicRestriction
					? std::move(topicRestriction)
					: Data::SendError();
				return text ? Controls::WriteRestriction{
					.text = std::move(*text),
					.type = Controls::WriteRestrictionType::Rights,
					.boostsToLift = text.boostsToLift,
				} : Controls::WriteRestriction();
			}) | rpl::type_erased;
		}()
		: [&] {
			return rpl::combine(
				session().frozenValue(),
				session().changes().peerFlagsValue(
					_history->peer,
					Data::PeerUpdate::Flag::Rights),
				Data::CanSendAnythingValue(_history->peer)
			) | rpl::map([=](const Main::FreezeInfo &info, auto, auto) {
				if (info) {
					return Controls::WriteRestriction{
						.type = Controls::WriteRestrictionType::Frozen,
					};
				}
				const auto allWithoutPolls = Data::AllSendRestrictions()
					& ~ChatRestriction::SendPolls;
				const auto canSendAnything = Data::CanSendAnyOf(
					_history->peer,
					allWithoutPolls,
					false);
				const auto restriction = Data::RestrictionError(
					_history->peer,
					ChatRestriction::SendOther);
				auto text = !canSendAnything
					? (restriction
						? restriction
						: tr::lng_group_not_accessible(tr::now))
					: Data::SendError();
				return text ? Controls::WriteRestriction{
					.text = std::move(*text),
					.type = Controls::WriteRestrictionType::Rights,
					.boostsToLift = text.boostsToLift,
				} : Controls::WriteRestriction();
			}) | rpl::type_erased;
		}();
	_composeControls->setHistory({
		.history = _history.get(),
		.lookupView = _inner->viewLookup(),
		.sendActionFactory = [=] { return prepareSendAction({}); },
		.writeRestriction = std::move(writeRestriction),
	});

	_composeControls->height(
	) | rpl::on_next([=] {
		const auto wasMax = (_scroll->scrollTop() >= _scroll->scrollTopMax());
		updateControlsGeometry();
		if (wasMax) {
			listScrollTo(_scroll->scrollTopMax());
		}
	}, lifetime());

	_composeControls->cancelRequests(
	) | rpl::on_next([=] {
		listCancelRequest();
	}, lifetime());

	_composeControls->sendRequests(
	) | rpl::on_next([=](Api::SendOptions options) {
		sendScheduled({ .skipAiRewrite = options.skipAiRewrite });
	}, lifetime());

	_composeControls->sendVoiceRequests(
	) | rpl::on_next([=](ComposeControls::VoiceToSend &&data) {
		sendVoice(std::move(data));
	}, lifetime());

	_composeControls->sendCommandRequests(
	) | rpl::on_next([=](const QString &command) {
		listSendBotCommand(command, FullMsgId());
	}, lifetime());

	const auto saveEditMsgRequestId = lifetime().make_state<mtpRequestId>(0);
	_composeControls->editRequests(
	) | rpl::on_next([=](auto data) {
		if (const auto item = session().data().message(data.fullId)) {
			if (item->isScheduled()) {
				const auto spoiler = data.spoilered;
				auto &options = data.options;
				options.scheduleRepeatPeriod = item->scheduleRepeatPeriod();
				edit(
					item,
					options,
					saveEditMsgRequestId,
					spoiler,
					data.videoCover,
					data.albumOrder);
			}
		}
	}, lifetime());

	_composeControls->attachRequests(
	) | rpl::filter([=] {
		return !_choosingAttach;
	}) | rpl::on_next([=] {
		_choosingAttach = true;
		base::call_delayed(
			st::historyAttach.ripple.hideDuration,
			this,
			[=] { _choosingAttach = false; chooseAttach(); });
	}, lifetime());

	_composeControls->setSendAsFileConfirmed(crl::guard(this, [=](
			std::shared_ptr<Ui::PreparedBundle> bundle,
			Api::SendOptions options) {
		sendingFilesConfirmed(std::move(bundle), options);
	}));

	_composeControls->fileChosen(
	) | rpl::on_next([=](ChatHelpers::FileChosen data) {
		controller()->hideLayer(anim::type::normal);
		const auto document = data.document;
		const auto callback = crl::guard(this, [=](Api::SendOptions options) {
			auto messageToSend = Api::MessageToSend(
				prepareSendAction(options));
			messageToSend.textWithTags = data.caption;
			sendExistingDocument(document, std::move(messageToSend));
		});
		if (data.options.scheduled) {
			callback(data.options);
		} else {
			controller()->show(PrepareScheduleBox(
				this,
				_show,
				sendMenuDetails(),
				callback,
				data.options));
		}
	}, lifetime());

	_composeControls->photoChosen(
	) | rpl::on_next([=](ChatHelpers::PhotoChosen chosen) {
		sendExistingPhoto(chosen.photo);
	}, lifetime());

	_composeControls->inlineResultChosen(
	) | rpl::on_next([=](ChatHelpers::InlineChosen chosen) {
		sendInlineResult(chosen.result, chosen.bot);
	}, lifetime());

	_composeControls->jumpToItemRequests(
	) | rpl::on_next([=](FullReplyTo to) {
		if (const auto item = session().data().message(to.messageId)) {
			if (item->isScheduled() && item->history() == _history) {
				showAtPosition(item->position());
			} else {
				const auto highlight = to.highlight();
				JumpToMessageClickHandler(item, {}, highlight)->onClick({});
			}
		}
	}, lifetime());

	rpl::merge(
		_composeControls->scrollKeyEvents(),
		_inner->scrollKeyEvents()
	) | rpl::on_next([=](not_null<QKeyEvent*> e) {
		Tgw::ListScroll::Input(_inner.data());
		_scroll->keyPressEvent(e);
	}, lifetime());

	_composeControls->editLastMessageRequests(
	) | rpl::on_next([=](not_null<QKeyEvent*> e) {
		if (!_inner->lastMessageEditRequestNotify()) {
			Tgw::ListScroll::Input(_inner.data());
			_scroll->keyPressEvent(e);
		}
	}, lifetime());

	_composeControls->setPasteToastParent(_scroll.data());
	_composeControls->setMimeDataHook([=](
		not_null<const QMimeData*> data,
		Ui::InputField::MimeAction action) {
		if (action == Ui::InputField::MimeAction::Check) {
			return Core::CanSendFiles(data);
		} else if (action == Ui::InputField::MimeAction::Insert) {
			return confirmSendingFiles(
				data,
				std::nullopt,
				Core::ReadMimeText(data));
		}
		Unexpected("action in MimeData hook.");
	});

	_composeControls->lockShowStarts(
	) | rpl::on_next([=] {
		_cornerButtons.updateJumpDownVisibility();
		_cornerButtons.updateUnreadThingsVisibility();
	}, lifetime());

	_composeControls->viewportEvents(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		_scroll->viewportEvent(e);
	}, lifetime());
}

void ScheduledWidget::chooseAttach() {
	if (const auto error = Data::AnyFileRestrictionError(_history->peer)) {
		Data::ShowSendErrorToast(controller(), _history->peer, error);
		return;
	}

	const auto filter = FileDialog::AllOrImagesFilter();
	FileDialog::GetOpenPaths(this, tr::lng_choose_files(tr::now), filter, crl::guard(this, [=](
		FileDialog::OpenResult &&result) {
		if (result.paths.isEmpty() && result.remoteContent.isEmpty()) {
			return;
		}

		if (!result.remoteContent.isEmpty()) {
			auto read = Images::Read({
				.content = result.remoteContent,
				});
			if (!read.image.isNull() && !read.animated) {
				confirmSendingFiles(
					std::move(read.image),
					std::move(result.remoteContent));
			} else {
				uploadFile(result.remoteContent, SendMediaType::File);
			}
		} else {
			const auto premium = controller()->session().user()->isPremium();
			auto list = Storage::PrepareMediaList(
				result.paths,
				st::sendMediaPreviewSize,
				premium);
			confirmSendingFiles(std::move(list));
		}
	}), nullptr);
}

bool ScheduledWidget::confirmSendingFiles(
	not_null<const QMimeData*> data,
	std::optional<bool> overrideSendImagesAsPhotos,
	const QString &insertTextOnCancel) {
	const auto hasImage = data->hasImage();
	const auto premium = controller()->session().user()->isPremium();

	if (const auto urls = Core::ReadMimeUrls(data); !urls.empty()) {
		const auto folder = Storage::SingleFolderPath(urls);
		if (!folder.isEmpty()) {
			if (overrideSendImagesAsPhotos == false
				&& !_composeControls->isEditingMessage()) {
				const auto files = Storage::FolderFilesForSending(folder);
				if (!files.isEmpty()) {
					auto list = Storage::PrepareMediaList(
						files,
						st::sendMediaPreviewSize,
						premium);
					confirmSendingFiles(std::move(list), QString());
				}
			} else {
				auto list = Ui::PreparedList();
				list.files.push_back(Storage::PrepareFolderArchive(folder));
				confirmSendingFiles(std::move(list), QString());
			}
			return true;
		}
		auto list = Storage::PrepareMediaList(
			urls,
			st::sendMediaPreviewSize,
			premium);
		if (list.error != Ui::PreparedList::Error::NonLocalUrl) {
			if (list.error == Ui::PreparedList::Error::None
				|| !hasImage) {
				const auto emptyTextOnCancel = QString();
				list.overrideSendImagesAsPhotos = overrideSendImagesAsPhotos;
				confirmSendingFiles(std::move(list), emptyTextOnCancel);
				return true;
			}
		}
	}

	if (auto read = Core::ReadMimeImage(data)) {
		confirmSendingFiles(
			std::move(read.image),
			std::move(read.content),
			overrideSendImagesAsPhotos,
			insertTextOnCancel);
		return true;
	}
	return false;
}

bool ScheduledWidget::confirmSendingFiles(
	Ui::PreparedList &&list,
	const QString &insertTextOnCancel) {
	if (_composeControls->confirmMediaEdit(list)) {
		return true;
	} else if (showSendingFilesError(list)) {
		return false;
	}

	auto box = Box<SendFilesBox>(
		controller(),
		std::move(list),
		_composeControls->getTextWithAppliedMarkdown(),
		_history->peer,
		(CanScheduleUntilOnline(_history->peer)
			? Api::SendType::ScheduledToUser
			: Api::SendType::Scheduled),
		SendMenu::Details());
	_sendFilesBox = box.data();

	box->setConfirmedCallback(crl::guard(this, [=](
			std::shared_ptr<Ui::PreparedBundle> bundle,
			Api::SendOptions options,
			FullReplyTo) {
		sendingFilesConfirmed(std::move(bundle), options);
	}));
	box->setCancelledCallback(_composeControls->restoreTextCallback(
		insertTextOnCancel));
	box->takeTextWithTagsRequests() | rpl::on_next([=](TextWithTags &&text) {
		_composeControls->setText(std::move(text));
	}, box->lifetime());

	//ActivateWindow(controller());
	controller()->show(std::move(box));

	return true;
}

void ScheduledWidget::sendingFilesConfirmed(
		std::shared_ptr<Ui::PreparedBundle> bundle,
		Api::SendOptions options) {
	if (showSendingFilesError(*bundle)) {
		return;
	}
	if (!options.scheduled) {
		const auto callback = [=](Api::SendOptions chosen) {
			sendingFilesConfirmed(bundle, chosen);
		};
		controller()->show(PrepareScheduleBox(
			this,
			_show,
			sendMenuDetails(),
			callback,
			options));
		return;
	}
	const auto compress = bundle->way.sendImagesAsPhotos();
	const auto type = compress ? SendMediaType::Photo : SendMediaType::File;
	auto action = prepareSendAction(options);
	action.clearDraft = false;
	auto &api = session().api();
	for (auto &group : bundle->groups) {
		const auto album = (group.type != Ui::AlbumType::None)
			? std::make_shared<SendingAlbum>()
			: nullptr;
		api.sendFiles(std::move(group.list), type, album, action);
	}
}

bool ScheduledWidget::confirmSendingFiles(
		QImage &&image,
		QByteArray &&content,
		std::optional<bool> overrideSendImagesAsPhotos,
		const QString &insertTextOnCancel) {
	if (image.isNull()) {
		return false;
	}

	auto list = Storage::PrepareMediaFromImage(
		std::move(image),
		std::move(content),
		st::sendMediaPreviewSize);
	list.overrideSendImagesAsPhotos = overrideSendImagesAsPhotos;
	return confirmSendingFiles(std::move(list), insertTextOnCancel);
}

void ScheduledWidget::pushReplyReturn(not_null<HistoryItem*> item) {
	if (_inner->viewByPosition(item->position())) {
		_cornerButtons.pushReplyReturn(item);
	}
}

void ScheduledWidget::checkReplyReturns() {
	const auto currentTop = _scroll->scrollTop();
	while (const auto replyReturn = _cornerButtons.replyReturn()) {
		const auto position = replyReturn->position();
		const auto scrollTop = _inner->scrollTopForPosition(position);
		const auto below = scrollTop
			? (currentTop >= std::min(*scrollTop, _scroll->scrollTopMax()))
			: _inner->isBelowPosition(position);
		if (below) {
			_cornerButtons.calculateNextReplyReturn();
		} else {
			break;
		}
	}
}

void ScheduledWidget::uploadFile(
		const QByteArray &fileContent,
		SendMediaType type) {
	const auto callback = [=](Api::SendOptions options) {
		session().api().sendFile(
			fileContent,
			type,
			prepareSendAction(options));
	};
	controller()->show(
		PrepareScheduleBox(this, _show, sendMenuDetails(), callback));
}

bool ScheduledWidget::showSendingFilesError(
		const Ui::PreparedList &list) const {
	const auto peer = _history->peer;
	const auto show = controller()->uiShow();
	return Data::ShowSendError(show, peer, list, std::nullopt, true);
}

bool ScheduledWidget::showSendingFilesError(
		const Ui::PreparedBundle &bundle) const {
	const auto show = controller()->uiShow();
	return Data::ShowSendError(show, _history->peer, bundle, true);
}

Api::SendAction ScheduledWidget::prepareSendAction(
		Api::SendOptions options) const {
	auto result = Api::SendAction(_history, options);
	result.options.sendAs = _composeControls->sendAsPeer();
	if (_forumTopic) {
		result.replyTo.topicRootId = _forumTopic->topicRootId();
		result.replyTo.messageId = FullMsgId(
			history()->peer->id,
			_forumTopic->topicRootId());
	}
	return result;
}

bool ScheduledWidget::showSendMessageError(
		const TextWithTags &textWithTags) const {
	if (_composeControls->showEphemeralScheduleError(textWithTags.text)) {
		return true;
	}
	const auto error = GetErrorForSending(
		_history->peer,
		{
			.topicRootId = _forumTopic
				? _forumTopic->topicRootId()
				: history()->isForum()
				? MsgId(1)
				: MsgId(),
			.forward = nullptr,
			.text = &textWithTags,
			.ignoreSlowmodeCountdown = true,
		});
	if (!error) {
		return false;
	}
	Data::ShowSendErrorToast(controller(), _history->peer, error);
	return true;
}

void ScheduledWidget::sendScheduled(Api::SendOptions initialOptions) {
	const auto textWithTags = _composeControls->getTextWithAppliedMarkdown();
	if (textWithTags.text.isEmpty() && !_composeControls->readyToForward()) {
		return;
	} else if (showSendMessageError(textWithTags)) {
		return;
	}
	const auto callback = [=](Api::SendOptions options) { send(options); };
	controller()->show(PrepareScheduleBox(
		this,
		_show,
		sendMenuDetails(),
		callback,
		initialOptions));
}

void ScheduledWidget::send(Api::SendOptions options) {
	options.fromStickerSet = _composeControls->hasEmojiFromPack();
	const auto intercepted = _composeControls->interceptSendWithAiStyle(
		options,
		[=] {
			return showSendMessageError(
				_composeControls->getTextWithAppliedMarkdown());
		},
		[=](TextWithTags result, Api::SendOptions chosen) {
			sendTextWithTags(std::move(result), chosen);
		});
	if (intercepted) {
		return;
	}
	sendTextWithTags(_composeControls->getTextWithAppliedMarkdown(), options);
}

void ScheduledWidget::sendTextWithTags(
		TextWithTags textWithTags,
		Api::SendOptions options) {
	if (showSendMessageError(textWithTags)) {
		return;
	}
	const auto webPageDraft = _composeControls->webPageDraft();

	auto message = Api::MessageToSend(prepareSendAction(options));
	message.textWithTags = std::move(textWithTags);
	message.webPage = webPageDraft;

	session().api().sendMessage(std::move(message));

	_composeControls->cancelForward();
	_composeControls->clear();
	//_saveDraftText = true;
	//_saveDraftStart = crl::now();
	//onDraftSave();

	_composeControls->hidePanelsAnimated();

	//if (_previewData && _previewData->pendingTill) previewCancel();
	_composeControls->focus();
}

void ScheduledWidget::sendVoice(const Controls::VoiceToSend &data) {
	const auto callback = [=](Api::SendOptions options) {
		sendVoice(base::duplicate(data), options);
	};
	controller()->show(
		PrepareScheduleBox(this, _show, sendMenuDetails(), callback));
}

void ScheduledWidget::sendVoice(
		const Controls::VoiceToSend &data,
		Api::SendOptions options) {
	session().api().sendVoiceMessage(
		data.bytes,
		data.waveform,
		data.duration,
		data.video,
		data.videoSource,
		data.transcription,
		prepareSendAction(options));
	_composeControls->clearListenState(data.preview);
}

void ScheduledWidget::edit(
		not_null<HistoryItem*> item,
		Api::SendOptions options,
		mtpRequestId *const saveEditMsgRequestId,
		bool spoilered,
		Api::VideoCoverEdit videoCover,
		std::shared_ptr<Api::AlbumOrder> albumOrder) {
	if (*saveEditMsgRequestId) {
		return;
	}
	const auto webpage = _composeControls->webPageDraft();
	const auto sending = _composeControls->prepareTextForEditMsg();

	const auto hasMediaWithCaption = item
		&& item->media()
		&& item->media()->allowsEditCaption();
	if (sending.text.isEmpty() && !hasMediaWithCaption) {
		if (item) {
			controller()->show(Box<DeleteMessagesBox>(item));
		} else {
			_composeControls->focus();
		}
		return;
	} else {
		const auto limits = Data::PremiumLimits(&session());
		const auto maxTextSize = hasMediaWithCaption
			? limits.captionLengthCurrent()
			: limits.messageLengthCurrent();
		const auto remove = _composeControls->fieldCharacterCount()
			- maxTextSize;
		if (remove > 0) {
			controller()->showToast(
				tr::lng_edit_limit_reached(tr::now, lt_count, remove));
			return;
		}
	}

	lifetime().add([=] {
		if (!*saveEditMsgRequestId) {
			return;
		}
		session().api().request(base::take(*saveEditMsgRequestId)).cancel();
	});

	const auto done = [=](mtpRequestId requestId) {
		if (requestId == *saveEditMsgRequestId) {
			*saveEditMsgRequestId = 0;
			_composeControls->cancelEditMessage();
		}
	};

	const auto fail = [=](const QString &error, mtpRequestId requestId) {
		if (requestId == *saveEditMsgRequestId) {
			*saveEditMsgRequestId = 0;
		}

		if (error == Api::kAlbumOrderFailed) {
			controller()->showToast(
				tr::lng_unconfirmed_auth_review_failed(tr::now));
		} else if (ranges::contains(Api::kDefaultEditMessagesErrors, error)) {
			controller()->showToast(tr::lng_edit_error(tr::now));
		} else if (error == u"MESSAGE_NOT_MODIFIED"_q) {
			_composeControls->cancelEditMessage();
		} else if (error == u"MESSAGE_EMPTY"_q) {
			_composeControls->focus();
		} else {
			controller()->showToast(tr::lng_edit_error(tr::now));
		}
		update();
		return true;
	};

	*saveEditMsgRequestId = Api::EditTextMessage(
		item,
		sending,
		webpage,
		options,
		crl::guard(this, done),
		crl::guard(this, fail),
		spoilered,
		videoCover,
		albumOrder);

	_composeControls->hidePanelsAnimated();
	_composeControls->focus();
}

bool ScheduledWidget::sendExistingDocument(
		not_null<DocumentData*> document,
		Api::MessageToSend messageToSend) {
	const auto error = Data::RestrictionError(
		_history->peer,
		ChatRestriction::SendStickers);
	if (error) {
		Data::ShowSendErrorToast(controller(), _history->peer, error);
		return false;
	} else if (ShowSendPremiumError(controller(), document)) {
		return false;
	}

	Api::SendExistingDocument(std::move(messageToSend), document);

	_composeControls->clearFieldAfterStickerSend();
	_composeControls->hidePanelsAnimated();
	_composeControls->focus();
	return true;
}

void ScheduledWidget::sendExistingPhoto(not_null<PhotoData*> photo) {
	const auto callback = [=](Api::SendOptions options) {
		sendExistingPhoto(photo, options);
	};
	controller()->show(
		PrepareScheduleBox(this, _show, sendMenuDetails(), callback));
}

bool ScheduledWidget::sendExistingPhoto(
		not_null<PhotoData*> photo,
		Api::SendOptions options) {
	const auto error = Data::RestrictionError(
		_history->peer,
		ChatRestriction::SendPhotos);
	if (error) {
		Data::ShowSendErrorToast(controller(), _history->peer, error);
		return false;
	}

	Api::SendExistingPhoto(
		Api::MessageToSend(prepareSendAction(options)),
		photo);

	_composeControls->hidePanelsAnimated();
	_composeControls->focus();
	return true;
}

void ScheduledWidget::sendInlineResult(
		std::shared_ptr<InlineBots::Result> result,
		not_null<UserData*> bot) {
	if (const auto error = result->getErrorOnSend(_history)) {
		Data::ShowSendErrorToast(controller(), _history->peer, error);
		return;
	}
	const auto callback = [=](Api::SendOptions options) {
		sendInlineResult(result, bot, options);
	};
	controller()->show(
		PrepareScheduleBox(this, _show, sendMenuDetails(), callback));
}

void ScheduledWidget::sendInlineResult(
		std::shared_ptr<InlineBots::Result> result,
		not_null<UserData*> bot,
		Api::SendOptions options) {
	auto action = prepareSendAction(options);
	action.generateLocal = true;
	session().api().sendInlineResult(
		bot,
		result.get(),
		action,
		std::nullopt);

	_composeControls->clear();
	//_saveDraftText = true;
	//_saveDraftStart = crl::now();
	//onDraftSave();

	bot->session().recentInlineBots().bump(bot);

	_composeControls->hidePanelsAnimated();
	_composeControls->focus();
}

SendMenu::Details ScheduledWidget::sendMenuDetails() const {
	const auto type = _history->peer->isSelf()
		? SendMenu::Type::Reminder
		: HistoryView::CanScheduleUntilOnline(_history->peer)
		? SendMenu::Type::ScheduledToUser
		: SendMenu::Type::Scheduled;
	const auto effectAllowed = _history->peer->isUser();
	return {
		.type = type,
		.barePeerId = _history->peer->id.value,
		.bareTopicRootId = _forumTopic ? _forumTopic->rootId().bare : 0,
		.effectAllowed = effectAllowed,
	};
}

bool ScheduledWidget::processChosenSticker(ChatHelpers::FileChosen &&chosen) {
	_composeControls->processChosenSticker(std::move(chosen));
	return true;
}

void ScheduledWidget::cornerButtonsShowAtPosition(
		Data::MessagePosition position) {
	showAtPosition(position);
}

Data::Thread *ScheduledWidget::cornerButtonsThread() {
	return _history;
}

FullMsgId ScheduledWidget::cornerButtonsCurrentId() {
	return {};
}

bool ScheduledWidget::cornerButtonsIgnoreVisibility() {
	return animatingShow();
}

std::optional<bool> ScheduledWidget::cornerButtonsDownShown() {
	if (_composeControls->isLockPresent()
		|| _composeControls->isTTLButtonShown()) {
		return false;
	}
	const auto top = _scroll->scrollTop() + st::historyToDownShownAfter;
	if (top < _scroll->scrollTopMax() || _cornerButtons.replyReturn()) {
		return true;
	} else if (_inner->loadedAtBottomKnown()) {
		return !_inner->loadedAtBottom();
	}
	return std::nullopt;
}

bool ScheduledWidget::cornerButtonsUnreadMayBeShown() {
	return _inner->loadedAtBottomKnown()
		&& !_composeControls->isLockPresent()
		&& !_composeControls->isTTLButtonShown();
}

bool ScheduledWidget::cornerButtonsHas(CornerButtonType type) {
	return (type == CornerButtonType::Down);
}

void ScheduledWidget::showAtPosition(
		Data::MessagePosition position,
		FullMsgId originId) {
	_inner->showAtPosition(
		position,
		{},
		_cornerButtons.doneJumpFrom(position.fullId, originId));
}

void ScheduledWidget::updateAdaptiveLayout() {
	_topBarShadow->moveToLeft(
		controller()->adaptive().isOneColumn() ? 0 : st::lineWidth,
		_topBar->height());
	refreshBottomShadow();
}

void ScheduledWidget::refreshBottomShadow() {
	updateBottomShadow(_bottomShadow, this, _scroll->geometry());
	if (_bottomShadow) {
		_bottomShadow->stackUnder(_topBar.data());
	}
}

not_null<History*> ScheduledWidget::history() const {
	return _history;
}

Dialogs::RowDescriptor ScheduledWidget::activeChat() const {
	return {
		_history,
		FullMsgId(_history->peer->id, ShowAtUnreadMsgId)
	};
}

bool ScheduledWidget::preventsClose(Fn<void()> &&continueCallback) const {
	return _composeControls->preventsClose(std::move(continueCallback));
}

QPixmap ScheduledWidget::grabForShowAnimation(const Window::SectionSlideParams &params) {
	_topBar->updateControlsVisibility();
	if (params.withTopBarShadow) _topBarShadow->hide();
	_composeControls->showForGrab();
	auto result = grabWithChatStyle(this, _theme);
	if (params.withTopBarShadow) _topBarShadow->show();
	return result;
}

void ScheduledWidget::checkActivation() {
	_inner->checkActivation();
}

void ScheduledWidget::doSetInnerFocus() {
	_composeControls->focus();
}

bool ScheduledWidget::showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) {
	if (auto logMemento = dynamic_cast<ScheduledMemento*>(memento.get())) {
		if (logMemento->getHistory() == history()) {
			restoreState(logMemento);
			if (params.reapplyLocalDraft) {
				_composeControls->applyDraft(
					ComposeControls::FieldHistoryAction::NewEntry);
			}
			return true;
		}
	}
	return false;
}

void ScheduledWidget::setInternalState(
		const QRect &geometry,
		not_null<ScheduledMemento*> memento) {
	setGeometry(geometry);
	Ui::SendPendingMoveResizeEvents(this);
	restoreState(memento);
}

bool ScheduledWidget::pushTabbedSelectorToThirdSection(
		not_null<Data::Thread*> thread,
		const Window::SectionShow &params) {
	return _composeControls->pushTabbedSelectorToThirdSection(
		thread,
		params);
}

bool ScheduledWidget::returnTabbedSelector() {
	return _composeControls->returnTabbedSelector();
}

std::shared_ptr<Window::SectionMemento> ScheduledWidget::createMemento() {
	auto result = createIdentityMementoTyped();
	saveState(result.get());
	return result;
}

auto ScheduledWidget::createIdentityMemento()
-> std::shared_ptr<Window::SectionMemento> {
	return createIdentityMementoTyped();
}

auto ScheduledWidget::createIdentityMementoTyped()
-> std::shared_ptr<ScheduledMemento> {
	if (_forumTopic) {
		if (const auto forum = history()->asForum()) {
			const auto rootId = _forumTopic->topicRootId();
			if (const auto topic = forum->topicFor(rootId)) {
				return std::make_shared<ScheduledMemento>(topic);
			}
		}
	}
	return std::make_shared<ScheduledMemento>(history());
}

void ScheduledWidget::saveState(not_null<ScheduledMemento*> memento) {
	_inner->saveState(memento->list());
}

void ScheduledWidget::restoreState(not_null<ScheduledMemento*> memento) {
	_inner->restoreState(memento->list());
	if (const auto id = memento->sentToScheduledId()) {
		const auto item = _history->owner().message(_history->peer, id);
		if (item) {
			controller()->showToast({
				.title = tr::lng_scheduled_video_tip_title(tr::now),
				.text = { tr::lng_scheduled_video_tip_text(tr::now) },
				.attach = RectPart::Top,
				.duration = kVideoProcessingInfoDuration,
			});
			clearProcessingVideoTracking(false);
			_processingVideoPosition = item->position();
			_processingVideoTipTimer.setCallback([=] {
				_processingVideoCanShow = true;
				updateInnerVisibleArea();
			});
			_processingVideoTipTimer.callOnce(kVideoProcessingInfoDuration);
		}
	}
}

void ScheduledWidget::resizeEvent(QResizeEvent *e) {
	if (!width() || !height()) {
		return;
	}
	_composeControls->resizeToWidth(width());
	updateControlsGeometry();
}

void ScheduledWidget::updateControlsGeometry() {
	const auto contentWidth = width();

	const auto newScrollTop = _scroll->isHidden()
		? std::nullopt
		: base::make_optional(_scroll->scrollTop() + takeTopDelta());
	_topBar->resizeToWidth(contentWidth);
	_topBarShadow->resize(contentWidth, st::lineWidth);

	const auto bottom = height();
	const auto controlsHeight = _composeControls->heightCurrent();
	const auto scrollHeight = bottom - _topBar->height() - controlsHeight;
	const auto scrollSize = QSize(contentWidth, scrollHeight);
	if (_scroll->size() != scrollSize) {
		_skipScrollEvent = true;
		_scroll->resize(scrollSize);
		_inner->resizeToWidth(scrollSize.width(), _scroll->height());
		_skipScrollEvent = false;
	}
	refreshBottomShadow();
	if (!_scroll->isHidden()) {
		if (newScrollTop) {
			_scroll->scrollToY(*newScrollTop);
		}
		updateInnerVisibleArea();
	}
	_composeControls->move(0, bottom - controlsHeight);
	_composeControls->setAutocompleteBoundingRect(_scroll->geometry());

	_cornerButtons.updatePositions();
}

void ScheduledWidget::paintEvent(QPaintEvent *e) {
	if (animatingShow()) {
		SectionWidget::paintEvent(e);
		return;
	} else if (controller()->contentOverlapped(this, e)) {
		return;
	}
	//if (hasPendingResizedItems()) {
	//	updateListSize();
	//}

	//auto ms = crl::now();
	//_historyDownShown.step(ms);

	paintChatBackground(this, _theme.get(), e->rect());
}

void ScheduledWidget::onScroll() {
	if (_skipScrollEvent) {
		return;
	}
	updateInnerVisibleArea();
}

void ScheduledWidget::updateInnerVisibleArea() {
	if (!_inner->animatedScrolling()) {
		checkReplyReturns();
	}
	const auto scrollTop = _scroll->scrollTop();
	const auto scrollBottom = scrollTop + _scroll->height();
	_inner->setVisibleTopBottom(scrollTop, scrollBottom);
	_cornerButtons.updateJumpDownVisibility();
	_cornerButtons.updateUnreadThingsVisibility();
	if (!_processingVideoLifetime) {
		if (const auto &position = _processingVideoPosition) {
			if (const auto view = _inner->viewByPosition(position)) {
				initProcessingVideoView(view);
			}
		}
	}
	checkProcessingVideoTooltip(scrollTop, scrollBottom);
}

void ScheduledWidget::initProcessingVideoView(not_null<Element*> view) {
	_processingVideoView = view;

	controller()->session().data().sentFromScheduled(
	) | rpl::on_next([=](const Data::SentFromScheduled &value) {
		if (value.item->position() == _processingVideoPosition) {
			controller()->showPeerHistory(
				value.item->history(),
				Window::SectionShow::Way::Backward,
				value.sentId);
		}
	}, _processingVideoLifetime);

	controller()->session().data().viewRemoved(
	) | rpl::on_next([=](not_null<const Element*> view) {
		if (view == _processingVideoView.get()) {
			const auto position = _processingVideoPosition;
			if (const auto now = _inner->viewByPosition(position)) {
				_processingVideoView = now;
				updateProcessingVideoTooltipPosition();
			} else {
				clearProcessingVideoTracking(true);
			}
		}
	}, _processingVideoLifetime);

	controller()->session().data().viewResizeRequest(
	) | rpl::on_next([this](not_null<const Element*> view) {
		if (view->delegate() == _inner.data()) {
			if (!_processingVideoUpdateScheduled) {
				if (const auto tooltip = _processingVideoTooltip.get()) {
					_processingVideoUpdateScheduled = true;
					crl::on_main(tooltip, [=] {
						_processingVideoUpdateScheduled = false;
						updateProcessingVideoTooltipPosition();
					});
				}
			}
		}
	}, _processingVideoLifetime);
}

void ScheduledWidget::clearProcessingVideoTracking(bool fast) {
	if (const auto tooltip = _processingVideoTooltip.release()) {
		tooltip->toggleAnimated(false);
	}
	_processingVideoPosition = {};
	if (const auto tooltip = _processingVideoTooltip.release()) {
		if (fast) {
			tooltip->toggleFast(false);
		} else {
			tooltip->toggleAnimated(false);
		}
	}
	_processingVideoTooltipShown = false;
	_processingVideoCanShow = false;
	_processingVideoView = nullptr;
	_processingVideoTipTimer.cancel();
	_processingVideoLifetime.destroy();
}

void ScheduledWidget::checkProcessingVideoTooltip(
		int visibleTop,
		int visibleBottom) {
	if (_processingVideoTooltip
		|| _processingVideoTooltipShown
		|| !_processingVideoCanShow) {
		return;
	}
	const auto view = _processingVideoView.get();
	if (!view) {
		_processingVideoCanShow = false;
		return;
	}
	const auto rect = view->effectIconGeometry();
	if (rect.top() > visibleTop
		&& rect.top() + rect.height() <= visibleBottom) {
		showProcessingVideoTooltip();
	}
}

void ScheduledWidget::updateProcessingVideoTooltipPosition() {
	const auto tooltip = _processingVideoTooltip.get();
	if (!tooltip) {
		return;
	}
	const auto view = _processingVideoView.get();
	if (!view) {
		clearProcessingVideoTracking(true);
		return;
	}
	const auto shift = view->skipBlockWidth() / 2;
	const auto rect = view->effectIconGeometry().translated(shift, 0);
	const auto countPosition = [=](QSize size) {
		const auto origin = rect.bottomLeft();
		return origin - QPoint(
			size.width() / 2,
			size.height() + st::processingVideoTipShift);
	};
	tooltip->pointAt(rect, RectPart::Top, countPosition);
}

void ScheduledWidget::showProcessingVideoTooltip() {
	_processingVideoTooltipShown = true;
	_processingVideoTooltip = std::make_unique<Ui::ImportantTooltip>(
		_inner.data(),
		Ui::MakeNiceTooltipLabel(
			_inner.data(),
			tr::lng_scheduled_video_tip(tr::marked),
			st::processingVideoTipMaxWidth,
			st::defaultImportantTooltipLabel),
		st::defaultImportantTooltip);
	const auto tooltip = _processingVideoTooltip.get();
	const auto weak = base::make_weak(tooltip);
	const auto destroy = [=] {
		delete weak.get();
	};
	tooltip->setAttribute(Qt::WA_TransparentForMouseEvents);
	tooltip->setHiddenCallback([=] {
		const auto tip = _processingVideoTooltip.get();
		if (tooltip == tip) {
			_processingVideoTooltip.release();
		}
		crl::on_main(tip, [=] {
			delete tip;
		});
	});
	updateProcessingVideoTooltipPosition();
	tooltip->toggleAnimated(true);
	_processingVideoTipTimer.setCallback(crl::guard(tooltip, [=] {
		tooltip->toggleAnimated(false);
	}));
	_processingVideoTipTimer.callOnce(kVideoProcessingInfoDuration);
}

void ScheduledWidget::showAnimatedHook(
		const Window::SectionSlideParams &params) {
	_topBar->setAnimatingMode(true);
	if (params.withTopBarShadow) {
		_topBarShadow->show();
	}
	_composeControls->showStarted();
}

void ScheduledWidget::showFinishedHook() {
	applyChatStyle(_theme);
	_topBar->setAnimatingMode(false);
	_composeControls->showFinished();
	_inner->showFinished();

	// We should setup the drag area only after
	// the section animation is finished,
	// because after that the method showChildren() is called.
	setupDragArea();
}

bool ScheduledWidget::floatPlayerHandleWheelEvent(QEvent *e) {
	return _scroll->viewportEvent(e);
}

QRect ScheduledWidget::floatPlayerAvailableRect() {
	return mapToGlobal(_scroll->geometry());
}

Context ScheduledWidget::listContext() {
	return _forumTopic ? Context::ScheduledTopic : Context::History;
}

bool ScheduledWidget::listScrollTo(int top, bool syntetic) {
	top = std::clamp(top, 0, _scroll->scrollTopMax());
	if (_scroll->scrollTop() == top) {
		updateInnerVisibleArea();
		return false;
	}
	_scroll->scrollToY(top);
	return true;
}

void ScheduledWidget::listCancelRequest() {
	if (_inner && !_inner->getSelectedItems().empty()) {
		clearSelected();
		return;
	} else if (_composeControls->handleCancelRequest()) {
		return;
	}
	controller()->showBackFromStack();
}

void ScheduledWidget::listDeleteRequest() {
	confirmDeleteSelected();
}

void ScheduledWidget::listTryProcessKeyInput(not_null<QKeyEvent*> e) {
	_composeControls->tryProcessKeyInput(e);
}

rpl::producer<Data::MessagesSlice> ScheduledWidget::listSource(
		Data::MessagePosition aroundId,
		int limitBefore,
		int limitAfter) {
	const auto session = &controller()->session();
	return rpl::single(rpl::empty) | rpl::then(
		session->scheduledMessages().updates(_history)
	) | rpl::map([=] {
		return _forumTopic
			? session->scheduledMessages().list(_forumTopic)
			: session->scheduledMessages().list(_history);
	}) | rpl::after_next([=](const Data::MessagesSlice &slice) {
		highlightSingleNewMessage(slice);
	});
}

void ScheduledWidget::highlightSingleNewMessage(
		const Data::MessagesSlice &slice) {
	const auto guard = gsl::finally([&] { _lastSlice = slice; });
	if (_lastSlice.ids.empty()
		|| (slice.ids.size() != _lastSlice.ids.size() + 1)) {
		return;
	}
	auto firstDifferent = 0;
	while (firstDifferent != _lastSlice.ids.size()) {
		if (slice.ids[firstDifferent] != _lastSlice.ids[firstDifferent]) {
			break;
		}
		++firstDifferent;
	}
	auto lastDifferent = slice.ids.size() - 1;
	while (lastDifferent != firstDifferent) {
		if (slice.ids[lastDifferent] != _lastSlice.ids[lastDifferent - 1]) {
			break;
		}
		--lastDifferent;
	}
	if (firstDifferent != lastDifferent) {
		return;
	}
	const auto newId = slice.ids[firstDifferent];
	if (const auto item = session().data().message(newId)) {
		showAtPosition(item->position());
	}
}

bool ScheduledWidget::listAllowsMultiSelect() {
	return true;
}

bool ScheduledWidget::listIsItemGoodForSelection(
		not_null<HistoryItem*> item) {
	return !item->isSending() && !item->hasFailed();
}

bool ScheduledWidget::listIsLessInOrder(
		not_null<HistoryItem*> first,
		not_null<HistoryItem*> second) {
	return first->position() < second->position();
}

void ScheduledWidget::listSelectionChanged(SelectedItems &&items) {
	HistoryView::TopBarWidget::SelectedState state;
	state.count = items.size();
	for (const auto &item : items) {
		if (item.canDelete) {
			++state.canDeleteCount;
		}
		if (item.canSendNow) {
			++state.canSendNowCount;
		}
	}
	_topBar->showSelected(state);
	if (items.empty()
		&& !(_inner->hasFocus() && Ui::ScreenReaderModeActive())) {
		doSetInnerFocus();
	}
}

void ScheduledWidget::listMarkReadTill(not_null<HistoryItem*> item) {
}

void ScheduledWidget::listMarkContentsRead(
	const base::flat_set<not_null<HistoryItem*>> &items) {
}

MessagesBarData ScheduledWidget::listMessagesBar(
		const std::vector<not_null<Element*>> &elements,
		bool markLastAsRead) {
	return {};
}

void ScheduledWidget::listContentRefreshed() {
}

void ScheduledWidget::listUpdateDateLink(
	ClickHandlerPtr &link,
	not_null<Element*> view) {
}

bool ScheduledWidget::listElementHideReply(not_null<const Element*> view) {
	if (const auto root = view->data()->topicRootId()) {
		return root == view->data()->replyTo().messageId.msg;
	}
	return false;
}

bool ScheduledWidget::listElementShownUnread(not_null<const Element*> view) {
	return true;
}

bool ScheduledWidget::listIsGoodForAroundPosition(
		not_null<const Element*> view) {
	return true;
}

bool ScheduledWidget::showMessage(
		PeerId peerId,
		const Window::SectionShow &params,
		MsgId messageId) {
	if (peerId != _history->peer->id) {
		return false;
	}
	const auto id = FullMsgId(_history->peer->id, messageId);
	const auto message = _history->owner().message(id);
	if (!message || !_inner->viewByPosition(message->position())) {
		return false;
	}

	const auto originItem = [&]() -> HistoryItem* {
		using OriginMessage = Window::SectionShow::OriginMessage;
		if (const auto origin = std::get_if<OriginMessage>(&params.origin)) {
			if (const auto returnTo = session().data().message(origin->id)) {
				if (_inner->viewByPosition(returnTo->position())
					&& _cornerButtons.replyReturn() != returnTo) {
					return returnTo;
				}
			}
		}
		return nullptr;
	}();
	const auto position = message->position();
	const auto originId = originItem ? originItem->fullId() : FullMsgId();
	if (params.highlight.richQuote) {
		_inner->showAtPosition(
			position,
			params,
			_cornerButtons.doneJumpFrom(position.fullId, originId));
	} else {
		showAtPosition(position, originId);
	}
	return true;
}

Window::SectionActionResult ScheduledWidget::sendBotCommand(
		Bot::SendCommandRequest request) {
	if (request.peer != _history->peer) {
		return Window::SectionActionResult::Ignore;
	}
	listSendBotCommand(request.command, request.context);
	return Window::SectionActionResult::Handle;
}

void ScheduledWidget::listSendBotCommand(
		const QString &command,
		const FullMsgId &context) {
	const auto wrapped = Bot::WrapCommandInChat(
		_history->peer,
		command,
		context);
	if (_composeControls->showEphemeralScheduleError(wrapped)) {
		return;
	}
	const auto callback = [=](Api::SendOptions options) {
		const auto text = Bot::WrapCommandInChat(
			_history->peer,
			command,
			context);
		auto message = Api::MessageToSend(prepareSendAction(options));
		message.textWithTags = { text };
		session().api().sendMessage(std::move(message));
	};
	controller()->show(
		PrepareScheduleBox(this, _show, sendMenuDetails(), callback));
}

void ScheduledWidget::listSearch(
		const QString &query,
		const FullMsgId &context) {
	const auto inChat = _history->peer->isUser()
		? Dialogs::Key()
		: Dialogs::Key(_history);
	controller()->searchMessages(query, inChat);
}

void ScheduledWidget::listHandleViaClick(not_null<UserData*> bot) {
	_composeControls->setText({ '@' + bot->username() + ' ' });
}

not_null<Ui::ChatTheme*> ScheduledWidget::listChatTheme() {
	return _theme.get();
}

CopyRestrictionType ScheduledWidget::listCopyRestrictionType(
		HistoryItem *item) {
	return CopyRestrictionType::None;
}

CopyRestrictionType ScheduledWidget::listCopyMediaRestrictionType(
		not_null<HistoryItem*> item) {
	if (const auto media = item->media()) {
		if (const auto invoice = media->invoice()) {
			if (HasExtendedMedia(*invoice)) {
				return CopyMediaRestrictionTypeFor(_history->peer, item);
			}
		}
	}
	return CopyRestrictionType::None;
}

CopyRestrictionType ScheduledWidget::listSelectRestrictionType() {
	return CopyRestrictionType::None;
}

auto ScheduledWidget::listAllowedReactionsValue()
-> rpl::producer<Data::AllowedReactions> {
	return rpl::single(Data::AllowedReactions());
}

void ScheduledWidget::listShowPremiumToast(
		not_null<DocumentData*> document) {
	if (!_stickerToast) {
		_stickerToast = std::make_unique<HistoryView::StickerToast>(
			controller(),
			this,
			[=] { _stickerToast = nullptr; });
	}
	_stickerToast->showFor(document);
}

void ScheduledWidget::listOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) {
	const auto draw = _forumTopic
		? Data::CanSendAnyOf(_forumTopic, Data::FilesSendRestrictions())
		: Data::CanSendAnyOf(
			_history->peer,
			Data::FilesSendRestrictions());
	controller()->openPhoto(photo, { .id = context, .showDrawButton = draw });
}

void ScheduledWidget::listOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView) {
	const auto draw = _forumTopic
		? Data::CanSendAnyOf(_forumTopic, Data::FilesSendRestrictions())
		: Data::CanSendAnyOf(
			_history->peer,
			Data::FilesSendRestrictions());
	controller()->openDocument(
		document,
		showInMediaView,
		{ .id = context, .showDrawButton = draw });
}

void ScheduledWidget::listPaintEmpty(
	QPainter &p,
	const Ui::ChatPaintContext &context) {
}

QString ScheduledWidget::listElementAuthorRank(
		not_null<const Element*> view) {
	return {};
}

bool ScheduledWidget::listElementHideTopicButton(
		not_null<const Element*> view) {
	return true;
}

History *ScheduledWidget::listTranslateHistory() {
	return nullptr;
}

void ScheduledWidget::listAddTranslatedItems(
	not_null<TranslateTracker*> tracker) {
}

Ui::ElasticScroll *ScheduledWidget::listScrollArea() const {
	return _scroll.data();
}

bool ScheduledWidget::listThanosEffectEnabled() const {
	return false;
}

void ScheduledWidget::confirmSendNowSelected() {
	ConfirmSendNowSelectedItems(_inner);
}

void ScheduledWidget::confirmDeleteSelected() {
	ConfirmDeleteSelectedItems(_inner);
}

void ScheduledWidget::clearSelected() {
	_inner->cancelSelection();
}

void ScheduledWidget::setupDragArea() {
	const auto areas = DragArea::SetupDragAreaToContainer(
		this,
		[=](auto d) { return _history && !_composeControls->isRecording(); },
		nullptr,
		[=] { updateControlsGeometry(); },
		nullptr,
		[=] { return _composeControls->isEditingMessage(); });

	const auto droppedCallback = [=](bool overrideSendImagesAsPhotos) {
		return [=](const QMimeData *data) {
			confirmSendingFiles(data, overrideSendImagesAsPhotos);
			Window::ActivateWindow(controller());
		};
	};
	areas.document->setDroppedCallback(droppedCallback(false));
	areas.photo->setDroppedCallback(droppedCallback(true));
	areas.photo->setArchiveDroppedCallback([=](const QMimeData *data) {
		const auto urls = Core::ReadMimeUrls(data);
		if (!urls.isEmpty()) {
			auto list = Ui::PreparedList();
			list.files.push_back(Storage::PrepareFilesArchive(urls));
			confirmSendingFiles(std::move(list), QString());
		}
		Window::ActivateWindow(controller());
	});
}

bool ShowScheduledVideoPublished(
		not_null<Window::SessionController*> controller,
		const Data::SentFromScheduled &info,
		Fn<void()> hidden) {
	if (!controller->widget()->isActive()) {
		return false;
	}
	const auto document = FindVideoFile(info.item);
	if (!document) {
		return false;
	}
	const auto history = info.item->history();
	const auto itemId = info.sentId;

	const auto text = tr::lng_scheduled_video_published(
		tr::now,
		tr::bold);
	const auto &st = st::processingVideoToast;
	const auto skip = st::processingVideoPreviewSkip;
	const auto size = st.style.font->height * 2;
	const auto view = tr::lng_scheduled_video_view(tr::now);
	const auto additional = QMargins(
		skip + size,
		0,
		(st::processingVideoView.style.font->width(view)
			- (st::processingVideoView.width / 2)),
		0);

	const auto parent = controller->uiShow()->toastParent();
	const auto weak = Ui::Toast::Show(parent, Ui::Toast::Config{
		.text = text,
		.padding = rpl::single(additional),
		.st = &st,
		.attach = RectPart::Top,
		.acceptinput = true,
		.duration = kVideoProcessingInfoDuration,
	});
	const auto strong = weak.get();
	if (!strong) {
		return false;
	}
	const auto widget = strong->widget();
	const auto hideToast = [weak] {
		if (const auto strong = weak.get()) {
			strong->hideAnimated();
		}
	};

	const auto clickableBackground = Ui::CreateChild<Ui::AbstractButton>(
		widget.get());
	clickableBackground->setPointerCursor(false);
	clickableBackground->setAcceptBoth();
	clickableBackground->show();
	clickableBackground->addClickHandler([=](Qt::MouseButton button) {
		if (button == Qt::RightButton) {
			hideToast();
		}
	});

	const auto button = Ui::CreateChild<Ui::RoundButton>(
		widget.get(),
		rpl::single(view),
		st::processingVideoView);
	button->show();
	rpl::combine(
		widget->sizeValue(),
		button->sizeValue()
	) | rpl::on_next([=](QSize outer, QSize inner) {
		button->moveToRight(
			0,
			(outer.height() - inner.height()) / 2,
			outer.width());
		clickableBackground->resize(outer);
	}, widget->lifetime());
	const auto preview = Ui::CreateChild<Ui::RpWidget>(widget.get());
	preview->moveToLeft(skip, skip);
	preview->resize(size, size);
	preview->show();

	const auto thumbnail = Ui::MakeDocumentThumbnail(document, FullMsgId(
		history->peer->id,
		itemId));
	thumbnail->subscribeToUpdates([=] {
		preview->update();
	});
	preview->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(preview);
		const auto image = Images::Round(
			thumbnail->image(size),
			ImageRoundRadius::Small);
		p.drawImage(QRect(0, 0, size, size), image);
	}, preview->lifetime());

	button->setClickedCallback([=] {
		controller->showPeerHistory(
			history,
			Window::SectionShow::Way::Forward,
			itemId);
		hideToast();
	});

	if (hidden) {
		widget->lifetime().add(std::move(hidden));
	}
	return true;
}

} // namespace HistoryView
