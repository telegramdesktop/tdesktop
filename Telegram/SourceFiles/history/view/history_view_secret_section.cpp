/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_secret_section.h"

#include "api/api_common.h"
#include "api/api_send_progress.h"
#include "api/api_sending.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/invoke_queued.h"
#include "boxes/moderate_messages_box.h"
#include "boxes/send_files_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/tabbed_selector.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "core/mime_type.h"
#include "core/shortcuts.h"
#include "data/data_changes.h"
#include "data/data_document.h"
#include "data/data_histories.h"
#include "data/data_message_reactions.h"
#include "data/data_peer.h"
#include "data/data_secret_chat.h"
#include "data/data_send_action.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/view/controls/history_view_compose_controls.h"
#include "history/view/controls/history_view_compose_search.h"
#include "history/view/history_view_list_widget.h"
#include "history/view/history_view_service_message.h"
#include "history/view/history_view_top_bar_widget.h"
#include "history/history.h"
#include "history/history_drag_area.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_send.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_forward.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_view_request.h"
#include "storage/localimageloader.h"
#include "storage/storage_media_prepare.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/chat/chat_theme.h"
#include "ui/effects/message_sending_text_flight.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/shadow.h"
#include "ui/ui_utility.h"
#include "window/window_adaptive.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_window.h"

namespace HistoryView {
namespace {

constexpr auto kMediaFlightStartTimeout = crl::time(500);

[[nodiscard]] SecretChats::Task<Data::MessagesSlice> BuildLocalSlice(
		not_null<SecretChatData*> secret,
		not_null<History*> history,
		Data::MessagePosition aroundId,
		int limitBefore,
		int limitAfter,
		Fn<bool()> valid) {
	auto &secretChats = history->owner().session().secretChats();
	const auto endMsg = MsgId(0x7FFFFFFFFFFFFFFF);
	auto aroundMsg = MsgId(1);
	if (aroundId == Data::MaxMessagePosition) {
		aroundMsg = endMsg;
	} else if (aroundId == Data::UnreadMessagePosition) {
		aroundMsg = co_await secretChats.firstUnreadMsgId(secret);
		if (!aroundMsg) {
			aroundMsg = endMsg;
		}
	} else if (aroundId != Data::MinMessagePosition) {
		aroundMsg = aroundId.fullId.msg;
	}
	co_return co_await secretChats.materializeAround(
		secret,
		aroundMsg,
		limitBefore,
		limitAfter,
		std::move(valid));
}

} // namespace

SecretWidget::SecretWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	not_null<History*> history)
: Window::SectionWidget(parent, controller, history->peer)
, WindowListDelegate(controller)
, _history(history)
, _peer(history->peer)
, _topBar(this, controller)
, _topBarShadow(this)
, _composeControls(std::make_unique<ComposeControls>(
	this,
	ComposeControlsDescriptor{
		.show = controller->uiShow(),
		.mode = ComposeControls::Mode::Normal,
		.sendMenuDetails = [] {
			return SendMenu::Details{
				.type = SendMenu::Type::SilentOnly
			};
		},
		.regularWindow = controller,
		.section = this,
		.stickerOrEmojiChosen = controller->stickerOrEmojiChosen(),
		.features = {
			.inlineBots = false,
			.commonTabbedPanel = false,
			.webpagePreview = false,
			.richEditor = false,
		},
	}))
, _scroll(std::make_unique<Ui::ElasticScroll>(
	this,
	controller->chatStyle()->value(lifetime(), st::historyScroll)))
, _cornerButtons(
	_scroll.get(),
	controller->chatStyle(),
	static_cast<HistoryView::CornerButtonsDelegate*>(this)) {

	controller->chatStyle()->paletteChanged(
	) | rpl::on_next([=] { _scroll->updateBars(); }, _scroll->lifetime());

	Window::ChatThemeValueFromPeer(
		controller,
		_peer
	) | rpl::on_next([=](std::shared_ptr<Ui::ChatTheme> &&theme) {
		_theme = std::move(theme);
		controller->setChatStyleTheme(_theme);
	}, lifetime());

	Shortcuts::Requests(
	) | rpl::filter([=] {
		return Ui::AppInFocus()
			&& Ui::InFocusChain(this)
			&& !controller->isLayerShown()
			&& (Core::App().activeWindow() == &controller->window());
	}) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		using Command = Shortcuts::Command;
		request->check(Command::Search, 1) && request->handle([=] {
			searchRequested();
			return true;
		});
		request->check(Command::ShowChatMenu, 1) && request->handle([=] {
			_topBar->showPeerMenu();
			return true;
		});
	}, lifetime());

	refreshTopBarActiveChat();

	_topBar->move(0, 0);
	_topBar->resizeToWidth(width());
	_topBar->show();

	_topBar->deleteSelectionRequest(
	) | rpl::on_next([=] {
		confirmDeleteSelected();
	}, _topBar->lifetime());
	_topBar->clearSelectionRequest(
	) | rpl::on_next([=] { clearSelected(); }, _topBar->lifetime());
	_topBar->searchRequest(
	) | rpl::on_next([=] { searchRequested(); }, _topBar->lifetime());

	controller->adaptive().value(
	) | rpl::on_next([=] { updateAdaptiveLayout(); }, lifetime());

	_inner = _scroll->setOwnedWidget(
		object_ptr<ListWidget>(
			this,
			&controller->session(),
			static_cast<ListDelegate*>(this)));
	_scroll->move(0, _topBar->height());
	_scroll->show();
	_scroll->scrolls(
	) | rpl::on_next([=] { onScroll(); }, lifetime());

	_inner->showMessageRequested(
	) | rpl::on_next([=](auto fullId) {
		if (const auto item = session().data().message(fullId)) {
			showAtPosition(item->position());
		}
	}, _inner->lifetime());

	_inner->replyToMessageRequested(
	) | rpl::on_next([=](ListWidget::ReplyToMessageRequest request) {
		const auto still = session().data().message(
			request.to.messageId);
		if (!still || still->isService()) {
			return;
		}
		replyToMessage(std::move(request.to));
		_composeControls->focus();
		if (_composeSearch) {
			_composeSearch->hideAnimated();
		}
	}, _inner->lifetime());

	session().changes().historyUpdates(
		_history,
		Data::HistoryUpdate::Flag::OutboxRead
	) | rpl::on_next([=] { _inner->update(); }, lifetime());

	rpl::single(rpl::empty) | rpl::then(
		session().changes().historyUpdates(
			_history,
			Data::HistoryUpdate::Flag::UnreadView
		) | rpl::to_empty
	) | rpl::on_next([=] {
		refreshUnreadCountBadge(_history->unreadCount());
	}, lifetime());

	session().changes().peerFlagsValue(
		_peer,
		Data::PeerUpdate::Flag::Rights
	) | rpl::on_next([=] { refreshDeleteChatButton(); }, lifetime());

	setupComposeControls();
	updateControlsGeometry();
	orderWidgets();
}

SecretWidget::~SecretWidget() {
	controller()->sendingAnimation().clear();
}

void SecretWidget::setupComposeControls() {
	auto writeRestriction
		= session().changes().peerFlagsValue(
		_peer,
		Data::PeerUpdate::Flag::Rights
	) | rpl::map(
		[=] {
		const auto secret = _peer->asSecretChat();
		const auto error = [&]() -> Data::SendError {
			if (!secret->valid()) {
				return Data::SendError(
					u"Secret chat is not ready."_q);
			}
			switch (secret->state()) {
			case SecretChatState::Pending:
				return Data::SendError(
					tr::lng_secret_chat_waiting(
						tr::now,
						lt_user,
						secret->user()->shortName()));
			case SecretChatState::Closed:
				return Data::SendError(
					tr::lng_secret_chat_closed(
					tr::now));
			case SecretChatState::Ready:
				return Data::SendError();
			}
			Unexpected("State in secret chat write restriction.");
		}();
		return error
			? Controls::WriteRestriction{
				.text = *error,
				.type = Controls::
					WriteRestrictionType::
					Rights,
			}
			: Controls::WriteRestriction();
	});

	_composeControls->setHistory({
		.history = _history.get(),
		.sendActionFactory = [=] { return prepareSendAction({}); },
		.writeRestriction = std::move(writeRestriction),
	});

	session().changes().localDraftAdditions(
	) | rpl::on_next([=](const Data::LocalDraftAddition &addition) {
		if (addition.thread.get() == _history.get()) {
			_composeControls->applyLocalDraftAddition(addition);
		}
	}, lifetime());

	_composeControls->height(
	) | rpl::on_next(
		[=] {
		const auto wasMax
			= (_scroll->scrollTopMax() == _scroll->scrollTop());
		updateControlsGeometry();
		if (wasMax) {
			listScrollTo(_scroll->scrollTopMax());
		}
	},
		lifetime());

	_composeControls->cancelRequests(
	) | rpl::on_next([=] { listCancelRequest(); }, lifetime());

	_composeControls->sendRequests(
	) | rpl::on_next([=](Api::SendOptions options) {
		send(options);
	}, lifetime());

	_composeControls->sendVoiceRequests(
	) | rpl::on_next([=](const ComposeControls::VoiceToSend &data) {
		sendVoice(data);
	}, lifetime());

	_composeControls->attachRequests(
	) | rpl::filter([=] {
		return !_choosingAttach;
	}) | rpl::on_next([=](std::optional<bool> overrideCompress) {
		_choosingAttach = true;
		base::call_delayed(
			st::historyAttach.ripple.hideDuration,
			this,
			[=] { chooseAttach(overrideCompress); });
	}, lifetime());

	_composeControls->setSendAsFileConfirmed(
		crl::guard(
			this,
			[=](
				std::shared_ptr<Ui::PreparedBundle> bundle,
				Api::SendOptions options) {
			sendingFilesConfirmed(std::move(bundle), options);
		}));

	_composeControls->fileChosen(
	) | rpl::on_next([=](ChatHelpers::FileChosen data) {
		controller()->hideLayer(anim::type::normal);
		sendExistingDocument(std::move(data));
	}, lifetime());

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

	_composeControls->scrollToMaxRequests(
	) | rpl::on_next([=](Api::SendOptions options) {
		if (_composeControls->readyToForward()) {
			send(options);
		} else {
			listScrollTo(_scroll->scrollTopMax());
		}
	}, lifetime());

	_composeControls->jumpToItemRequests(
	) | rpl::on_next([=](FullReplyTo to) {
		if (const auto item = session().data().message(
			to.messageId)) {
			showAtPosition(item->position());
		}
	}, lifetime());

	rpl::merge(
		_composeControls->scrollKeyEvents(),
		_inner->scrollKeyEvents()
	) | rpl::on_next([=](not_null<QKeyEvent*> e) {
		_scroll->keyPressEvent(e);
	}, lifetime());

	_composeControls->replyNextRequests(
	) | rpl::on_next(
		[=](ComposeControls::ReplyNextRequest &&data) {
		using Direction
			= ComposeControls::ReplyNextRequest::Direction;
		_inner->replyNextMessage(
			data.replyId,
			data.direction == Direction::Next);
	},
		lifetime());

	_composeControls->sendActionUpdates(
	) | rpl::on_next(
		[=](ComposeControls::SendActionUpdate &&data) {
		if (!data.cancel) {
			session().sendProgressManager().update(
				_history,
				data.type,
				data.progress);
		} else {
			session().sendProgressManager().cancel(
				_history,
				data.type);
		}
	},
		lifetime());

	_composeControls->viewportEvents(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		_scroll->viewportEvent(e);
	}, lifetime());

	_composeControls->finishAnimating();
}

void SecretWidget::finishSending() {
	_composeControls->hidePanelsAnimated();
	doSetInnerFocus();
	showAtEnd();
	refreshTopBarActiveChat();
}

Api::SendAction SecretWidget::prepareSendAction(
		Api::SendOptions options) const {
	auto result = Api::SendAction(_history, options);
	result.replyTo = _composeControls->replyingToMessage();
	return result;
}

void SecretWidget::replyToMessage(FullReplyTo id) {
	_composeControls->replyToMessage(std::move(id));
	refreshTopBarActiveChat();
}

void SecretWidget::send() {
	if (!_composeControls->readyToForward()
		&& _composeControls->getTextWithAppliedMarkdown().text.isEmpty()) {
		return;
	}
	send({});
}

void SecretWidget::send(Api::SendOptions options) {
	auto message = Api::MessageToSend(prepareSendAction(options));
	message.textWithTags = _composeControls->getTextWithAppliedMarkdown();

	const auto draft = _history->forwardDraft(MsgId(), PeerId());
	const auto forwarding = !draft.ids.empty();
	auto request = SendingErrorRequest{
		.forward = forwarding ? &_composeControls->forwardItems() : nullptr,
		.text = &message.textWithTags,
	};
	request.messagesCount = ComputeSendingMessagesCount(
		_history,
		request);
	if (const auto error = GetErrorForSending(_peer, request)) {
		controller()->showToast(*error);
		return;
	}

	if (_sendingText) {
		return;
	}
	if (forwarding) {
		if (options.scheduled
			|| !_composeControls->readyToForward()
			|| draft.ids != session().data().itemsToIds(
				_composeControls->forwardItems())) {
			_composeControls->updateForwarding();
			controller()->showToast(
				tr::lng_secret_forward_unavailable(tr::now));
			return;
		}
		const auto history = _history.get();
		const auto text = message.textWithTags;
		const auto reply = message.action.replyTo.messageId;
		const auto show = controller()->uiShow();
		history->setForwardDraft({}, {}, {});
		if (!text.empty()) {
			_composeControls->clear();
		}
		finishSending();
		const auto done = [=](SecretChats::ForwardResult result) {
			if (result.complete()) {
				return;
			}
			SecretChats::RestoreForwardDraft(
				history,
				std::move(result),
				text,
				reply);
			if (show->valid()) {
				show->showToast(tr::lng_secret_forward_failed(tr::now));
			}
		};
		SecretChats::Forward(
			_peer->asSecretChat(),
			draft,
			text,
			done,
			reply,
			ShouldSendSilent(_peer, options));
		return;
	}
	_sendingText = true;
	const auto sentText = message.textWithTags;
	const auto reply = message.action.replyTo.messageId;
	const auto done = [=](MsgId id) {
		_sendingText = false;
		if (!id) {
			controller()->showToast(
				tr::lng_secret_message_not_saved(tr::now));
			return;
		}
		if (_composeControls->getTextWithAppliedMarkdown() != sentText
			|| _composeControls->replyingToMessage().messageId != reply) {
			return;
		}

		const auto field = _composeControls->fieldForMention();
		const auto item = pendingFlightItem(id);
		auto from = (field
			&& item
			&& item->originalText().text == sentText.text)
			? Ui::PrepareTextSending(
				field,
				sentText,
				id,
				options.scheduled != 0)
			: std::nullopt;
		const auto atBottom = from
			&& from->fieldText
			&& !_scroll->isHidden()
			&& _inner->loadedAtBottom()
			&& _scroll->scrollTop() >= _scroll->scrollTopMax();
		const auto bottom = _scroll->y() + _scroll->height();
		if (from) {
			controller()->sendingAnimation().appendSending(
				std::move(*from),
				{ _peer->id, id });
		}
		_composeControls->clear();
		session().sendProgressManager().update(
			_history,
			Api::SendProgressType::Typing,
			-1);
		finishSending();
		const auto lift = _scroll->y() + _scroll->height() - bottom;
		if (atBottom && lift > 0) {
			if (const auto target = session().data().message(_peer, id)) {
				_inner->liftItemReveal(target, lift);
			}
		}
	};
	Api::SendSecretTextWithId(message, crl::guard(this, done));
}

void SecretWidget::sendVoice(const Controls::VoiceToSend &data) {
	auto action = prepareSendAction(data.options);
	session().api().sendVoiceMessage(
		data.bytes,
		data.waveform,
		data.duration,
		data.video,
		data.videoSource,
		rpl::producer<HistoryTranscription>(),
		std::move(action));

	_composeControls->cancelReplyMessage();
	_composeControls->clearListenState(data.preview);
	finishSending();
}

HistoryItem *SecretWidget::pendingFlightItem(MsgId id) const {
	const auto item = session().data().message(_peer, id);
	return (item && isVisible() && !_inner->viewByPosition(item->position()))
		? item
		: nullptr;
}

void SecretWidget::sendExistingDocument(ChatHelpers::FileChosen data) {
	auto message = Api::MessageToSend(prepareSendAction(data.options));
	message.textWithTags = std::move(data.caption);
	auto created = Fn<void(MsgId)>();
	if (data.messageSendingFrom.localId && message.textWithTags.empty()) {
		const auto start = mapToGlobal(rect());
		const auto deadline = crl::now() + kMediaFlightStartTimeout;
		const auto generation = _showGeneration;
		created = crl::guard(
			this,
			[
				=,
				from = std::move(data.messageSendingFrom)
			](MsgId id) mutable {
				if (crl::now() <= deadline
					&& generation == _showGeneration
					&& start == mapToGlobal(rect())
					&& pendingFlightItem(id)) {
					controller()->sendingAnimation().appendSending(
						std::move(from),
						{ _peer->id, id });
				}
			});
	}
	Api::SendExistingDocument(
		std::move(message),
		data.document,
		std::nullopt,
		std::move(created));
	_composeControls->cancelReplyMessage();
	finishSending();
}

void SecretWidget::chooseAttach(
		std::optional<bool> overrideSendImagesAsPhotos) {
	_choosingAttach = false;
	if (const auto error = Data::AnyFileRestrictionError(_peer)) {
		controller()->showToast(*error);
		return;
	}

	const auto filter = (overrideSendImagesAsPhotos == true)
		? FileDialog::PhotoVideoFilesFilter()
		: FileDialog::AllOrImagesFilter();
	FileDialog::GetOpenPaths(
		this,
		tr::lng_choose_files(
		tr::now),
		filter,
		crl::guard(
			this,
			[=](FileDialog::OpenResult &&result) {
			if (result.paths.isEmpty()
				&& result.remoteContent.isEmpty()) {
				return;
			}

			if (!result.remoteContent.isEmpty()) {
				auto read = Images::Read({
					.content = result.remoteContent,
				});
				if (!read.image.isNull() && !read.animated) {
					confirmSendingFiles(
						std::move(read.image),
						std::move(
							result.remoteContent),
						overrideSendImagesAsPhotos);
				} else {
					uploadFile(
						result.remoteContent,
						SendMediaType::File);
				}
			} else {
				const auto user
					= controller()->session().user();
				const auto premium = user->isPremium();
				auto list = Storage::PrepareMediaList(
					result.paths,
					st::sendMediaPreviewSize,
					premium);
				list.overrideSendImagesAsPhotos
					= overrideSendImagesAsPhotos;
				confirmSendingFiles(std::move(list));
			}
		}),
		nullptr);
}

void SecretWidget::uploadFile(
		const QByteArray &fileContent,
		SendMediaType type) {
	session().api().sendFile(fileContent, type, prepareSendAction({}));
}

bool SecretWidget::confirmSendingFiles(const QStringList &files) {
	return confirmSendingFiles(files, QString());
}

bool SecretWidget::confirmSendingFiles(not_null<const QMimeData*> data) {
	return confirmSendingFiles(data, std::nullopt);
}

bool SecretWidget::confirmSendingFiles(
		const QStringList &files,
		const QString &insertTextOnCancel) {
	const auto premium = controller()->session().user()->isPremium();
	return confirmSendingFiles(
		Storage::PrepareMediaList(
			files,
			st::sendMediaPreviewSize,
			premium),
		insertTextOnCancel);
}

bool SecretWidget::confirmSendingFiles(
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

bool SecretWidget::confirmSendingFiles(
		not_null<const QMimeData*> data,
		std::optional<bool> overrideSendImagesAsPhotos,
		const QString &insertTextOnCancel) {
	const auto hasImage = data->hasImage();
	const auto premium = controller()->session().user()->isPremium();

	if (const auto urls = Core::ReadMimeUrls(data); !urls.empty()) {
		auto list = Storage::PrepareMediaList(
			urls,
			st::sendMediaPreviewSize,
			premium);
		if (list.error != Ui::PreparedList::Error::NonLocalUrl) {
			if (list.error == Ui::PreparedList::Error::None
				|| !hasImage) {
				const auto emptyTextOnCancel = QString();
				list.overrideSendImagesAsPhotos
					= overrideSendImagesAsPhotos;
				confirmSendingFiles(
					std::move(
					list),
					emptyTextOnCancel);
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

bool SecretWidget::confirmSendingFiles(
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
		_peer,
		Api::SendType::Normal,
		SendMenu::Details{ .type = SendMenu::Type::SilentOnly });
	box->setReplyTo(_composeControls->replyingToMessage());

	const auto confirm = [=](
			std::shared_ptr<Ui::PreparedBundle> bundle,
			Api::SendOptions options,
			FullReplyTo currentReplyTo) {
		if (!currentReplyTo.messageId
			&& _composeControls->replyingToMessage().messageId) {
			_composeControls->cancelReplyMessage();
		}
		sendingFilesConfirmed(std::move(bundle), options);
	};
	box->setConfirmedCallback(crl::guard(this, confirm));
	box->setCancelledCallback(
		_composeControls->restoreTextCallback(
			insertTextOnCancel));
	box->takeTextWithTagsRequests() | rpl::on_next([=](
		TextWithTags &&text) {
		_composeControls->setText(std::move(text));
	}, box->lifetime());

	controller()->show(std::move(box));

	return true;
}

bool SecretWidget::showSendingFilesError(
		const Ui::PreparedList &list) const {
	return Data::ShowSendError(
		controller()->uiShow(),
		_peer,
		list,
		std::nullopt);
}

bool SecretWidget::showSendingFilesError(
		const Ui::PreparedBundle &bundle) const {
	return Data::ShowSendError(controller()->uiShow(), _peer, bundle);
}

void SecretWidget::sendingFilesConfirmed(
		std::shared_ptr<Ui::PreparedBundle> bundle,
		Api::SendOptions options) {
	if (showSendingFilesError(*bundle)) {
		return;
	}

	const auto compress = bundle->way.sendImagesAsPhotos();
	const auto type
		= compress ? SendMediaType::Photo : SendMediaType::File;
	auto action = prepareSendAction(options);
	action.clearDraft = false;
	auto &api = session().api();
	for (auto &group : bundle->groups) {
		const auto album = (group.type != Ui::AlbumType::None)
			? std::make_shared<SendingAlbum>()
			: nullptr;
		api.sendFiles(std::move(group.list), type, album, action);
	}
	if (_composeControls->replyingToMessage().messageId
		== action.replyTo.messageId) {
		_composeControls->cancelReplyMessage();
		refreshTopBarActiveChat();
	}
	finishSending();
}

void SecretWidget::refreshDeleteChatButton() {
	const auto secret = _peer->asSecretChat();
	const auto closed = (secret->state() == SecretChatState::Closed);
	if (!closed) {
		if (_deleteChat) {
			_deleteChat = nullptr;
			_composeControls->show();
			updateControlsGeometry();
		}
		return;
	} else if (_deleteChat) {
		return;
	}
	const auto atMax = (_scroll->scrollTopMax() == _scroll->scrollTop());
	_deleteChat = std::make_unique<Ui::FlatButton>(
		this,
		tr::lng_secret_chat_delete_button(tr::now).toUpper(),
		st::historyUnblock);
	_deleteChat->setClickedCallback([=] { confirmDeleteChat(); });
	if (!animatingShow()) {
		_deleteChat->show();
		_composeControls->hide();
	}
	updateControlsGeometry();
	if (atMax) {
		listScrollTo(_scroll->scrollTopMax());
	}
}

void SecretWidget::confirmDeleteChat() {
	controller()->show(Box(DeleteChatBox, _peer, nullptr));
}

void SecretWidget::setupDragArea() {
	const auto filter = [=](const auto &d) {
		return !_composeControls->isRecording()
			&& Data::CanSendAnyOf(
				_peer,
				Data::FilesSendRestrictions());
	};
	const auto areas = DragArea::SetupDragAreaToContainer(
		this,
		filter,
		nullptr,
		[=] { updateControlsGeometry(); });

	const auto droppedCallback = [=](bool overrideSendImagesAsPhotos) {
		return [=](const QMimeData *data) {
			confirmSendingFiles(data, overrideSendImagesAsPhotos);
			Window::ActivateWindow(controller());
		};
	};
	areas.document->setDroppedCallback(droppedCallback(false));
	areas.photo->setDroppedCallback(droppedCallback(true));
}

void SecretWidget::searchRequested() {
	if (_composeSearch) {
		_composeSearch->setInnerFocus();
	} else {
		createComposeSearch(QString());
	}
}

void SecretWidget::createComposeSearch(const QString &query) {
	const auto update = [=] {
		if (_composeSearch) {
			_composeControls->hide();
		} else if (!_deleteChat) {
			_composeControls->show();
		}
		updateControlsGeometry();
	};
	const auto secret = _peer->asSecretChat();
	const auto jump = std::make_shared<SecretChats::ViewRequest>();
	auto materialize = [=](
			MsgId msgId,
			Fn<bool()> requested,
			Fn<void()> done) {
		const auto chat = session().secretChats().chatByRawId(
			secret->rawId());
		if (!chat) {
			return;
		}
		const auto weak = base::make_weak(this);
		const auto valid = [=, visible = chat->viewGuard()] {
			return weak
				&& requested()
				&& visible()
				&& controller()->activeChatCurrent().history() == _history;
		};
		jump->submit(&session(), [=]() -> SecretChats::Task<> {
			if (!valid()) {
				co_return;
			}
			const auto slice = co_await chat->materializeAround(
				msgId,
				30,
				30,
				valid);
			const auto id = FullMsgId(secret->id, msgId);
			if (valid()
				&& chat->recordAccessible(msgId)
				&& ranges::contains(slice.ids, id)) {
				done();
			}
		});
	};
	_composeSearch = std::make_unique<ComposeSearch>(
		this,
		controller(),
		_history,
		nullptr,
		query,
		std::move(materialize));

	update();
	doSetInnerFocus();

	using Activation = ComposeSearch::Activation;
	_composeSearch->activations(
	) | rpl::on_next([=](Activation activation) {
		showAtPosition(activation.item->position());
	}, _composeSearch->lifetime());

	_composeSearch->destroyRequests(
	) | rpl::take(1) | rpl::on_next([=] {
		_composeSearch = nullptr;

		update();
		doSetInnerFocus();
	}, _composeSearch->lifetime());
}

bool SecretWidget::searchInChatEmbedded(
		QString query,
		Dialogs::Key chat,
		PeerData *searchFrom) {
	const auto history = chat.history();
	if (!history || history != _history) {
		return false;
	} else if (_composeSearch) {
		_composeSearch->setQuery(query);
		_composeSearch->setInnerFocus();
		return true;
	}
	createComposeSearch(query);
	return true;
}

Dialogs::RowDescriptor SecretWidget::activeChat() const {
	const auto messageId = _lastShownAt.peer
		? _lastShownAt
		: FullMsgId(_peer->id, ShowAtUnreadMsgId);
	return { _history, messageId };
}

QPixmap SecretWidget::grabForShowAnimation(
		const Window::SectionSlideParams &params) {
	_topBar->updateControlsVisibility();
	if (params.withTopBarShadow) {
		_topBarShadow->hide();
	}
	if (_deleteChat) {
		_composeControls->hide();
	} else {
		_composeControls->showForGrab();
	}
	auto result = Ui::GrabWidget(this);
	if (params.withTopBarShadow) {
		_topBarShadow->show();
	}
	return result;
}

bool SecretWidget::showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) {
	if (const auto own = dynamic_cast<SecretMemento*>(memento.get())) {
		if (own->history() == _history) {
			restoreState(own);
			return true;
		}
	}
	return false;
}

bool SecretWidget::sameTypeAs(not_null<Window::SectionMemento*> memento) {
	return dynamic_cast<SecretMemento*>(memento.get()) != nullptr;
}

std::shared_ptr<Window::SectionMemento> SecretWidget::createMemento() {
	auto result = std::make_shared<SecretMemento>(_history);
	saveState(result.get());
	return result;
}

bool SecretWidget::showMessage(
		PeerId peerId,
		const Window::SectionShow &params,
		MsgId messageId) {
	if (peerId != _peer->id) {
		return false;
	}
	const auto item = session().data().message(_peer->id, messageId);
	if (!item) {
		return false;
	}
	showAtPosition(item->position());
	return true;
}

void SecretWidget::setInternalState(
		const QRect &geometry,
		not_null<SecretMemento*> memento) {
	setGeometry(geometry);
	Ui::SendPendingMoveResizeEvents(this);
	restoreState(memento);
}

bool SecretWidget::floatPlayerHandleWheelEvent(QEvent *e) {
	return _scroll->viewportEvent(e);
}

QRect SecretWidget::floatPlayerAvailableRect() {
	return mapToGlobal(_scroll->geometry());
}

Context SecretWidget::listContext() {
	return Context::History;
}

bool SecretWidget::listScrollTo(int top, bool syntetic) {
	top = std::clamp(top, 0, _scroll->scrollTopMax());
	const auto scrolled = (_scroll->scrollTop() != top);
	_synteticScrollEvent = syntetic;
	if (scrolled) {
		_scroll->scrollToY(top);
	} else if (syntetic) {
		updateInnerVisibleArea();
	}
	_synteticScrollEvent = false;
	return scrolled;
}

void SecretWidget::listCancelRequest() {
	if (_composeSearch) {
		const auto hasSelection = [&] {
			if (!_inner) {
				return false;
			}
			if (!_inner->getSelectedItems().empty()) {
				return true;
			}
			const auto selectedText = _inner->getSelectedText();
			return !selectedText.rich.text.isEmpty();
		};
		if (hasSelection()) {
			clearSelected();
		} else {
			_composeSearch->hideAnimated();
		}
		return;
	}
	if (_inner
		&& (!_inner->getSelectedItems().empty()
			|| !_inner->getSelectedText().rich.text.isEmpty())) {
		clearSelected();
		return;
	} else if (_composeControls->handleCancelRequest()) {
		refreshTopBarActiveChat();
		return;
	}
	controller()->showBackFromStack();
}

void SecretWidget::listDeleteRequest() {
	confirmDeleteSelected();
}

void SecretWidget::listTryProcessKeyInput(not_null<QKeyEvent*> e) {
	_composeControls->tryProcessKeyInput(e);
}

rpl::producer<Data::MessagesSlice> SecretWidget::listSource(
		Data::MessagePosition aroundId,
		int limitBefore,
		int limitAfter) {
	const auto history = _history;
	const auto secret = _peer->asSecretChat();
	return rpl::make_producer<Data::MessagesSlice>([=](const auto &consumer) {
		auto lifetime = rpl::lifetime();
		const auto request = lifetime.make_state<SecretChats::ViewRequest>();
		const auto generation = std::make_shared<uint64>(0);
		lifetime.add([=] { ++*generation; });
		const auto publish = [=] {
			const auto revision = ++*generation;
			if (Core::App().passcodeLocked()) {
				return;
			}
			const auto valid = [=] {
				return *generation == revision
					&& !Core::App().passcodeLocked();
			};
			request->submit(
				&secret->session(),
				[=]() -> SecretChats::Task<> {
				if (!valid()) {
					co_return;
				}
				auto slice = co_await BuildLocalSlice(
					secret,
					history,
					aroundId,
					limitBefore,
					limitAfter,
					valid);
				if (valid()) {
					consumer.put_next(std::move(slice));
				}
			});
		};
		const auto queued = lifetime.make_state<SingleQueuedInvokation>(
			publish);
		const auto refresh = [=](not_null<const HistoryItem*> item) {
			if (item->history() == history
				&& !session().secretChats().replacingHistoryWindow(secret)) {
				queued->call();
			}
		};
		session().data().newItemAdded() | rpl::on_next(refresh, lifetime);
		session().data().itemRemoved() | rpl::on_next(refresh, lifetime);
		Core::App().passcodeLockChanges() | rpl::on_next([=](bool locked) {
			if (locked) {
				++*generation;
			} else {
				queued->call();
			}
		}, lifetime);
		publish();
		return lifetime;
	});
}

bool SecretWidget::listAllowsMultiSelect() {
	return true;
}

bool SecretWidget::listIsItemGoodForSelection(not_null<HistoryItem*> item) {
	return !item->isService();
}

bool SecretWidget::listIsLessInOrder(
		not_null<HistoryItem*> first,
		not_null<HistoryItem*> second) {
	return first->id < second->id;
}

void SecretWidget::listSelectionChanged(SelectedItems &&items) {
	auto state = HistoryView::TopBarWidget::SelectedState{};
	state.count = items.size();
	for (const auto &item : items) {
		if (item.canDelete) {
			++state.canDeleteCount;
		}
	}
	_topBar->showSelected(state);
	if ((state.count > 0) && _composeSearch) {
		_composeSearch->hideAnimated();
	}
	if (items.empty()) {
		doSetInnerFocus();
	}
}

void SecretWidget::listMarkReadTill(not_null<HistoryItem*> item) {
	if (item->id <= _history->inboxReadTillId()) {
		return;
	}
	const auto secret = _peer->asSecretChat();
	session().secretChats().readHistoryTill(secret, item);
}

void SecretWidget::listMarkContentsRead(
	const base::flat_set<not_null<HistoryItem*>> &items) {
}

MessagesBarData SecretWidget::listMessagesBar(
		const std::vector<not_null<Element*>> &elements,
		bool markLastAsRead) {
	if (elements.empty()) {
		return {};
	}
	const auto till = _history->inboxReadTillId();
	const auto hidden = (till < 2);
	auto readBoundaryLoaded = _inner->loadedAtTop();
	auto readTill = (HistoryItem*)nullptr;
	for (auto i = 0, count = int(elements.size()); i != count; ++i) {
		const auto item = elements[i]->data();
		if (!item->out() && item->id > till) {
			if (markLastAsRead) {
				item->markClientSideAsRead();
				readTill = item;
			} else {
				if (!readBoundaryLoaded) {
					return {};
				}
				return {
					.bar = {
						.element = elements[i],
						.hidden = hidden,
						.focus = true,
					},
					.text = tr::lng_unread_bar_some(),
				};
			}
		} else if (item->id <= till) {
			readBoundaryLoaded = true;
		}
	}
	if (readTill) {
		listMarkReadTill(readTill);
	}
	return {};
}

void SecretWidget::listContentRefreshed() {
}

void SecretWidget::listUpdateDateLink(
		ClickHandlerPtr &link,
		not_null<Element*> view) {
	link = nullptr;
}

bool SecretWidget::listElementHideReply(not_null<const Element*> view) {
	return false;
}

bool SecretWidget::listElementShownUnread(not_null<const Element*> view) {
	const auto item = view->data();
	return item->unread(item->history());
}

bool SecretWidget::listElementCanReadTill(not_null<const Element*> view) {
	return !view->data()->isService();
}

bool SecretWidget::listIsGoodForAroundPosition(
		not_null<const Element*> view) {
	return !view->data()->isService();
}

void SecretWidget::listSendBotCommand(
	const QString &command,
	const FullMsgId &context) {
}

void SecretWidget::listSearch(
	const QString &query,
	const FullMsgId &context) {
}

void SecretWidget::listHandleViaClick(not_null<UserData*> bot) {
}

not_null<Ui::ChatTheme*> SecretWidget::listChatTheme() {
	return _theme.get();
}

CopyRestrictionType SecretWidget::listCopyRestrictionType(
		HistoryItem *item) {
	return CopyRestrictionType::None;
}

CopyRestrictionType SecretWidget::listCopyMediaRestrictionType(
		not_null<HistoryItem*> item) {
	return CopyRestrictionType::None;
}

CopyRestrictionType SecretWidget::listSelectRestrictionType() {
	return CopyRestrictionType::None;
}

auto SecretWidget::listAllowedReactionsValue()
-> rpl::producer<Data::AllowedReactions> {
	return rpl::single(Data::AllowedReactions());
}

void SecretWidget::listShowPremiumToast(not_null<DocumentData*> document) {
}

void SecretWidget::listOpenPhoto(
		not_null<PhotoData*> photo,
		FullMsgId context) {
	controller()->openPhoto(photo, { context });
}

void SecretWidget::listOpenDocument(
		not_null<DocumentData*> document,
		FullMsgId context,
		bool showInMediaView) {
	controller()->openDocument(document, showInMediaView, { context });
}

void SecretWidget::listPaintEmpty(
	QPainter &p,
	const Ui::ChatPaintContext &context) {
	if (!_inner->isEmpty()) {
		_emptyPainter = nullptr;
		return;
	} else if (!_emptyPainter) {
		_emptyPainter = std::make_unique<EmptyPainter>(_history);
	}
	_emptyPainter->paint(p, context.st, width(), _scroll->height());
}

QString SecretWidget::listElementAuthorRank(not_null<const Element*> view) {
	return QString();
}

bool SecretWidget::listElementHideTopicButton(
		not_null<const Element*> view) {
	return true;
}

History *SecretWidget::listTranslateHistory() {
	return nullptr;
}

void SecretWidget::listAddTranslatedItems(
	not_null<TranslateTracker*> tracker) {
}

Ui::ElasticScroll *SecretWidget::listScrollArea() const {
	return _scroll.get();
}

void SecretWidget::cornerButtonsShowAtPosition(
		Data::MessagePosition position) {
	showAtPosition(position);
}

Data::Thread *SecretWidget::cornerButtonsThread() {
	return _history;
}

FullMsgId SecretWidget::cornerButtonsCurrentId() {
	return _lastShownAt;
}

bool SecretWidget::cornerButtonsIgnoreVisibility() {
	return animatingShow();
}

std::optional<bool> SecretWidget::cornerButtonsDownShown() {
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

bool SecretWidget::cornerButtonsUnreadMayBeShown() {
	return !_composeControls->isLockPresent()
		&& !_composeControls->isTTLButtonShown();
}

bool SecretWidget::cornerButtonsHas(CornerButtonType type) {
	return (type == CornerButtonType::Down);
}

void SecretWidget::resizeEvent(QResizeEvent *e) {
	if (!width() || !height()) {
		return;
	}
	_composeControls->resizeToWidth(width());
	recountChatWidth();
	updateControlsGeometry();
}

void SecretWidget::recountChatWidth() {
	auto layout = (width() < st::adaptiveChatWideWidth)
		? Window::Adaptive::ChatLayout::Normal
		: Window::Adaptive::ChatLayout::Wide;
	controller()->adaptive().setChatLayout(layout);
}

void SecretWidget::updateControlsGeometry() {
	const auto contentWidth = width();

	const auto newScrollDelta = _scroll->isHidden()
		? std::nullopt
		: _scroll->scrollTop()
		? base::make_optional(takeTopDelta())
		: 0;
	_topBar->resizeToWidth(contentWidth);
	_topBarShadow->resize(contentWidth, st::lineWidth);

	const auto top = _topBar->height();
	auto bottom = height();
	if (_deleteChat) {
		_deleteChat->resizeToWidth(contentWidth);
		bottom -= _deleteChat->height();
		_deleteChat->move(0, bottom);
	} else {
		bottom -= _composeControls->heightCurrent();
	}
	const auto scrollHeight = bottom - top;
	const auto scrollSize = QSize(contentWidth, scrollHeight);
	if (_scroll->size() != scrollSize) {
		_skipScrollEvent = true;
		_scroll->resize(scrollSize);
		_inner->resizeToWidth(scrollSize.width(), _scroll->height());
		_skipScrollEvent = false;
	}
	_scroll->move(0, top);
	if (!_scroll->isHidden()) {
		const auto newScrollTop
			= (newScrollDelta
			&& _scroll->scrollTop())
			? (_scroll->scrollTop() + *newScrollDelta)
			: std::optional<int>();
		if (newScrollTop) {
			_scroll->scrollToY(*newScrollTop);
		}
		updateInnerVisibleArea();
	}

	_composeControls->move(0, bottom);
	_composeControls->setAutocompleteBoundingRect(_scroll->geometry());

	_cornerButtons.updatePositions();
}

void SecretWidget::paintEvent(QPaintEvent *e) {
	if (animatingShow()) {
		SectionWidget::paintEvent(e);
		return;
	} else if (controller()->contentOverlapped(this, e)) {
		return;
	}

	const auto aboveHeight = _topBar->height();
	const auto bg = e->rect().intersected(
		QRect(0, aboveHeight, width(), height() - aboveHeight));
	SectionWidget::PaintBackground(controller(), _theme.get(), this, bg);
}

void SecretWidget::onScroll() {
	if (_skipScrollEvent) {
		return;
	}
	updateInnerVisibleArea();
}

void SecretWidget::updateInnerVisibleArea() {
	const auto scrollTop = _scroll->scrollTop();
	_inner->setVisibleTopBottom(scrollTop, scrollTop + _scroll->height());
	_cornerButtons.updateJumpDownVisibility();
	_cornerButtons.updateUnreadThingsVisibility();
	_lastScrollTop = scrollTop;
}

void SecretWidget::updateAdaptiveLayout() {
	_topBarShadow->moveToLeft(
		controller()->adaptive().isOneColumn() ? 0 : st::lineWidth,
		_topBar->height());
}

void SecretWidget::orderWidgets() {
	_topBar->raise();
	_topBarShadow->raise();
	_composeControls->raisePanels();
}

void SecretWidget::refreshTopBarActiveChat() {
	using namespace Dialogs;

	const auto state = EntryState{
		.key = Key{ _history },
		.section = EntryState::Section::History,
		.currentReplyTo = _composeControls->replyingToMessage(),
	};
	_topBar->setActiveChat(state, _history->sendActionPainter());
	_composeControls->setCurrentDialogsEntryState(state);
	controller()->setDialogsEntryState(state);
}

void SecretWidget::refreshUnreadCountBadge(std::optional<int> count) {
	if (count.has_value()) {
		_cornerButtons.updateJumpDownVisibility(count);
	}
}

void SecretWidget::confirmDeleteSelected() {
	ConfirmDeleteSelectedItems(_inner);
}

void SecretWidget::clearSelected() {
	_inner->cancelSelection();
}

void SecretWidget::saveState(not_null<SecretMemento*> memento) {
	_inner->saveState(memento->list());
}

void SecretWidget::restoreState(not_null<SecretMemento*> memento) {
	if (_history->unreadMark()) {
		session().data().histories().changeDialogUnreadMark(_history, false);
	}
	if (_composeSearch) {
		_composeSearch->cancelPendingJump();
	}
	_inner->restoreState(memento->list());
	if (const auto highlight = memento->highlightId()) {
		const auto item = session().data().message(
			_peer->id,
			highlight);
		if (item) {
			showAtPosition(item->position());
		}
	}
}

void SecretWidget::showAtEnd() {
	showAtPosition(Data::MaxMessagePosition);
}

void SecretWidget::showAtPosition(
		Data::MessagePosition position,
		FullMsgId originItemId) {
	if (_composeSearch) {
		_composeSearch->cancelPendingJump();
	}
	_lastShownAt = position.fullId;
	controller()->setActiveChatEntry(activeChat());
	_inner->showAtPosition(
		position,
		{},
		_cornerButtons.doneJumpFrom(
			position.fullId,
			originItemId,
			false));
}

void SecretWidget::showAnimatedHook(
		const Window::SectionSlideParams &params) {
	_topBar->setAnimatingMode(true);
	if (params.withTopBarShadow) {
		_topBarShadow->show();
	}
	_composeControls->showStarted();
}

void SecretWidget::showFinishedHook() {
	++_showGeneration;
	_topBar->setAnimatingMode(false);
	if (_deleteChat) {
		if (Ui::InFocusChain(this)) {
			_inner->setFocus();
		}
		_composeControls->hide();
	} else {
		_composeControls->showFinished();
	}
	_inner->showFinished();
	setupDragArea();
}

void SecretWidget::checkActivation() {
	_inner->checkActivation();
}

void SecretWidget::doSetInnerFocus() {
	if (_composeSearch
		&& _inner->getSelectedText().rich.text.isEmpty()
		&& _inner->getSelectedItems().empty()) {
		_composeSearch->setInnerFocus();
	} else if (!_inner->getSelectedText().rich.text.isEmpty()
		|| !_inner->getSelectedItems().empty()
		|| !_composeControls->focus()) {
		_inner->setFocus();
	}
}

SecretMemento::SecretMemento(not_null<History*> history, MsgId highlightId)
: _history(history)
, _highlightId(highlightId) {
}

object_ptr<Window::SectionWidget> SecretMemento::createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) {
	if (column == Window::Column::Third) {
		return nullptr;
	}
	auto result = object_ptr<SecretWidget>(parent, controller, _history);
	result->setInternalState(geometry, this);
	return result;
}

} // namespace HistoryView
