/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "mainwidget.h"

#include "api/api_news_feed.h"
#include "api/api_updates.h"
#include "api/api_views.h"
#include "apiwrap.h"
#include "base/options.h"
#include "boxes/peer_list_controllers.h"
#include "calls/group/calls_group_call.h"
#include "calls/calls_call.h"
#include "calls/calls_instance.h"
#include "calls/calls_top_bar.h"
#include "chat_helpers/bot_command.h"
#include "chat_helpers/message_field.h"
#include "chat_helpers/tabbed_selector.h" // TabbedSelector::refreshStickers
#include "core/application.h"
#include "core/changelogs.h"
#include "core/click_handler_types.h"
#include "core/mime_type.h"
#include "core/shortcuts.h"
#include "core/update_checker.h"
#include "data/components/scheduled_messages.h"
#include "data/stickers/data_stickers.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_document_media.h"
#include "data/data_document_resolver.h"
#include "data/data_file_origin.h"
#include "data/data_folder.h"
#include "data/data_forum_topic.h"
#include "data/data_histories.h"
#include "data/data_peer_values.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "dialogs/dialogs_widget.h"
#include "export/view/export_view_panel_controller.h"
#include "export/view/export_view_top_bar.h"
#include "export/export_manager.h"
#include "history/admin_log/history_admin_log_section.h"
#include "history/view/media/history_view_media.h"
#include "history/view/history_view_chat_section.h"
#include "history/view/history_view_pinned_section.h"
#include "history/view/history_view_scheduled_section.h"
#include "history/view/controls/history_view_compose_search.h"
#include "history/view/history_view_service_message.h"
#include "history/history_drag_area.h"
#include "history/history_item_helpers.h" // GetErrorForSending.
#include "history/history_widget.h"
#include "info/profile/info_profile_bot_widget_page.h"
#include "info/info_memento.h"
#include "inline_bots/inline_bot_layout_item.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "media/player/media_player_panel.h"
#include "media/player/media_player_widget.h"
#include "secret_chats/secret_chats_forward.h"
#include "settings/sections/settings_premium.h"
#include "storage/storage_account.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/chat_theme.h"
#include "ui/toast/toast.h"
#include "ui/widgets/shadow.h"
#include "ui/focus_persister.h"
#include "ui/resize_area.h"
#include "ui/ui_utility.h"
#include "window/themes/window_theme.h"
#include "window/notifications_manager.h"
#include "window/window_columns.h"
#include "window/window_connecting_widget.h"
#include "window/window_controller.h"
#include "window/window_history_hider.h"
#include "window/window_peer_menu.h"
#include "window/window_saved_windows.h"
#include "window/window_separate_id.h"
#include "window/window_session_controller_link_info.h"
#include "window/window_slide_animation.h"
#include "window/window_text_drop.h"
#include "window/window_top_bar_wrap.h"
#include "window/window_undo_toast.h"

#include "styles/style_chat.h"
#include "styles/style_dialogs.h"
#include "styles/style_window.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QMimeData>

namespace {

void ClearBotStartToken(PeerData *peer) {
	if (peer && peer->isUser() && peer->asUser()->isBot()) {
		peer->asUser()->botInfo->startToken = QString();
	}
}

[[nodiscard]] bool EntersOnItsOwn(
		PeerId peerId,
		const Window::SectionShow &params) {
	using Way = Window::SectionShow::Way;
	using OriginMessage = Window::SectionShow::OriginMessage;
	if (params.fromNews || params.way == Way::Backward) {
		return false;
	} else if (const auto origin = std::get_if<OriginMessage>(&params.origin)) {
		return (origin->id.peer != peerId);
	}
	return true;
}

[[nodiscard]] Window::SessionController *LocalDraftWindow(
		not_null<Data::Thread*> thread) {
	const auto session = &thread->session();
	for (const auto &window : session->windows()) {
		if (window->activeChatCurrent().thread() == thread) {
			return window;
		}
	}
	return session->tryResolveWindow();
}

base::options::toggle ForceComposeSearchOneColumn({
	.id = kForceComposeSearchOneColumn,
	.name = "Force embedded search in chats",
	.description = "Force in one-column mode the embedded search in chats.",
});

base::options::toggle OptionUseNewChatView({
	.id = kOptionUseNewChatView,
	.name = "New chat view",
	.description = "Open chats through the new section.",
	.defaultValue = true,
});

} // namespace

const char kForceComposeSearchOneColumn[] = "force-compose-search-one-column";
const char kOptionUseNewChatView[] = "use-modern-chat-view";

enum StackItemType {
	HistoryStackItem,
	SectionStackItem,
};

class StackItem {
public:
	explicit StackItem(PeerData *peer) : _peer(peer) {
	}

	[[nodiscard]] PeerData *peer() const {
		return _peer;
	}

	void setThirdSectionMemento(
		std::shared_ptr<Window::SectionMemento> memento);
	[[nodiscard]] auto takeThirdSectionMemento()
	-> std::shared_ptr<Window::SectionMemento> {
		return std::move(_thirdSectionMemento);
	}

	void setThirdSectionWeak(QPointer<Window::SectionWidget> section) {
		_thirdSectionWeak = section;
	}
	[[nodiscard]] QPointer<Window::SectionWidget> thirdSectionWeak() const {
		return _thirdSectionWeak;
	}

	[[nodiscard]] rpl::lifetime &lifetime() {
		return _lifetime;
	}

	[[nodiscard]] virtual StackItemType type() const = 0;
	[[nodiscard]] rpl::producer<> removeRequests() const {
		return rpl::merge(
			_thirdSectionRemoveRequests.events(),
			sectionRemoveRequests());
	}
	virtual ~StackItem() = default;

private:
	[[nodiscard]] virtual rpl::producer<> sectionRemoveRequests() const = 0;

	PeerData *_peer = nullptr;
	QPointer<Window::SectionWidget> _thirdSectionWeak;
	std::shared_ptr<Window::SectionMemento> _thirdSectionMemento;
	rpl::event_stream<> _thirdSectionRemoveRequests;

	rpl::lifetime _lifetime;

};

class StackItemHistory final : public StackItem {
public:
	StackItemHistory(
		not_null<History*> history,
		MsgId msgId,
		QVector<FullMsgId> replyReturns)
	: StackItem(history->peer)
	, history(history)
	, msgId(msgId)
	, replyReturns(replyReturns) {
	}

	StackItemType type() const override {
		return HistoryStackItem;
	}

	not_null<History*> history;
	MsgId msgId;
	QVector<FullMsgId> replyReturns;

private:
	rpl::producer<> sectionRemoveRequests() const override {
		return rpl::never<>();
	}

};

class StackItemSection : public StackItem {
public:
	StackItemSection(
		std::shared_ptr<Window::SectionMemento> memento);

	StackItemType type() const override {
		return SectionStackItem;
	}
	std::shared_ptr<Window::SectionMemento> takeMemento() {
		return std::move(_memento);
	}
	[[nodiscard]] Window::SectionMemento *memento() const {
		return _memento.get();
	}

private:
	rpl::producer<> sectionRemoveRequests() const override;

	std::shared_ptr<Window::SectionMemento> _memento;

};

void StackItem::setThirdSectionMemento(
		std::shared_ptr<Window::SectionMemento> memento) {
	_thirdSectionMemento = std::move(memento);
	if (const auto memento = _thirdSectionMemento.get()) {
		memento->removeRequests(
		) | rpl::start_to_stream(_thirdSectionRemoveRequests, _lifetime);
	}
}

StackItemSection::StackItemSection(
	std::shared_ptr<Window::SectionMemento> memento)
: StackItem(nullptr)
, _memento(std::move(memento)) {
}

rpl::producer<> StackItemSection::sectionRemoveRequests() const {
	if (const auto topic = _memento->topicForRemoveRequests()) {
		return rpl::merge(_memento->removeRequests(), topic->destroyed());
	} else if (const auto sublist = _memento->sublistForRemoveRequests()) {
		return rpl::merge(_memento->removeRequests(), sublist->destroyed());
	}
	return _memento->removeRequests();
}

namespace {

[[nodiscard]] HistoryView::ChatMemento *OrdinaryChatMemento(
		not_null<StackItem*> item) {
	if (item->type() != SectionStackItem) {
		return nullptr;
	}
	const auto section = static_cast<StackItemSection*>(item.get());
	const auto memento = dynamic_cast<HistoryView::ChatMemento*>(
		section->memento());
	return (memento
		&& !memento->id().repliesRootId
		&& !memento->id().sublist)
		? memento
		: nullptr;
}

} // namespace

struct MainWidget::SettingBackground {
	explicit SettingBackground(const Data::WallPaper &data);

	Data::WallPaper data;
	std::shared_ptr<Data::DocumentMedia> dataMedia;
	base::binary_guard generating;
};

MainWidget::SettingBackground::SettingBackground(
	const Data::WallPaper &data)
: data(data) {
}

MainWidget::MainWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: RpWidget(parent)
, _controller(controller)
, _dialogsWidth(st::columnMinimalWidthLeft)
, _thirdColumnWidth(st::columnMinimalWidthThird)
, _dialogs(windowId().hasChatsList()
	? base::make_unique_q<Dialogs::Widget>(
		this,
		_controller,
		Dialogs::Widget::Layout::Main)
	: nullptr)
, _history(std::in_place, this, _controller)
, _undoToast(std::make_unique<Window::UndoToast>(this, _dialogs.get()))
, _sideShadow(_dialogs
	? base::make_unique_q<Ui::PlainShadow>(this)
	: nullptr)
, _playerPlaylist(this, _controller)
, _changelogs(Core::Changelogs::Create(&controller->session())) {
	if (_dialogs) {
		setupConnectingWidget();
	}

	_history->cancelRequests(
	) | rpl::on_next([=] {
		handleHistoryBack();
	}, lifetime());

	Core::App().calls().currentCallValue(
	) | rpl::on_next([=](Calls::Call *call) {
		setCurrentCall(call);
	}, lifetime());
	Core::App().calls().currentGroupCallValue(
	) | rpl::on_next([=](Calls::GroupCall *call) {
		setCurrentGroupCall(call);
	}, lifetime());
	if (_callTopBar) {
		_callTopBar->finishAnimating();
	}

	controller->window().setDefaultFloatPlayerDelegate(
		floatPlayerDelegate());

	Core::App().floatPlayerClosed(
	) | rpl::on_next([=](FullMsgId itemId) {
		floatPlayerClosed(itemId);
	}, lifetime());

	Core::App().exportManager().currentView(
	) | rpl::on_next([=](Export::View::PanelController *view) {
		setCurrentExportView(view);
	}, lifetime());
	if (_exportTopBar) {
		_exportTopBar->finishAnimating();
	}

	Media::Player::instance()->closePlayerRequests(
	) | rpl::on_next([=] {
		closeBothPlayers();
	}, lifetime());

	Media::Player::instance()->updatedNotifier(
	) | rpl::on_next([=](const Media::Player::TrackState &state) {
		handleAudioUpdate(state);
	}, lifetime());
	handleAudioUpdate(Media::Player::instance()->getState(AudioMsgId::Type::Song));
	handleAudioUpdate(Media::Player::instance()->getState(AudioMsgId::Type::Voice));
	if (_player) {
		_player->finishAnimating();
	}

	_controller->chatsForceDisplayWideChanges(
	) | rpl::on_next([=] {
		crl::on_main(this, [=] {
			updateDialogsWidthAnimated();
		});
	}, lifetime());

	const auto filter = [=](bool mainSectionShown) {
		return rpl::filter([=] {
			return (_controller->mainSectionShown() == mainSectionShown);
		});
	};
	rpl::merge(
		_controller->columns().dialogsWithChatWidthRatioChanges(
		) | filter(true) | rpl::to_empty,
		_controller->columns().dialogsNoChatWidthRatioChanges(
		) | filter(false) | rpl::to_empty,
		_controller->columns().thirdColumnWidthChanges() | rpl::to_empty
	) | rpl::on_next([=] {
		updateControlsGeometry();
	}, lifetime());

	session().changes().historyUpdates(
		Data::HistoryUpdate::Flag::MessageSent
	) | rpl::on_next([=](const Data::HistoryUpdate &update) {
		const auto history = update.history;
		history->forgetScrollState();
		if (const auto from = history->peer->migrateFrom()) {
			auto &owner = history->owner();
			if (const auto migrated = owner.historyLoaded(from)) {
				migrated->forgetScrollState();
			}
		}
	}, lifetime());

	session().changes().entryUpdates(
		Data::EntryUpdate::Flag::LocalDraftSet
	) | rpl::on_next([=](const Data::EntryUpdate &update) {
		const auto thread = update.entry->asThread();
		const auto sublist = thread->asSublist();
		if (thread->asTopic() || (sublist && sublist->parentChat())) {
			if (LocalDraftWindow(thread) != controller.get()) {
				return;
			}
			session().local().unregisterDraftSource(
				thread->owningHistory(),
				Data::DraftKey::Local(
					thread->topicRootId(),
					thread->monoforumPeerId()));
		}
		auto params = Window::SectionShow();
		params.reapplyLocalDraft = true;
		controller->showThread(thread, ShowAtUnreadMsgId, params);
		controller->hideLayer();
	}, lifetime());

	using namespace rpl::mappers;
	_controller->activeChatValue(
	) | rpl::map([](Dialogs::Key key) {
		const auto peer = key.peer();
		const auto topic = key.topic();
		auto canWrite = topic
			? Data::CanSendAnyOfValue(
				topic,
				Data::TabbedPanelSendRestrictions())
			: peer
			? Data::CanSendAnyOfValue(
				peer, Data::TabbedPanelSendRestrictions())
			: rpl::single(false);
		return std::move(canWrite) | rpl::map(tuple(key, _1));
	}) | rpl::flatten_latest(
	) | rpl::on_next([this](Dialogs::Key key, bool canWrite) {
		updateThirdColumnToCurrentChat(key, canWrite);
	}, lifetime());

	QCoreApplication::instance()->installEventFilter(this);

	Media::Player::instance()->tracksFinished(
	) | rpl::on_next([=](AudioMsgId::Type type) {
		if (type == AudioMsgId::Type::Voice) {
			const auto songState = Media::Player::instance()->getState(
				AudioMsgId::Type::Song);
			if (!songState.id || IsStoppedOrStopping(songState.state)) {
				Media::Player::instance()->stopAndClose();
			}
		} else if (type == AudioMsgId::Type::Song) {
			const auto songState = Media::Player::instance()->getState(
				AudioMsgId::Type::Song);
			if (!songState.id) {
				Media::Player::instance()->stopAndClose();
			}
		}
	}, lifetime());

	_controller->adaptive().changes(
	) | rpl::on_next([=] {
		handleAdaptiveLayoutUpdate();
	}, lifetime());

	if (isPrimary()) {
		_controller->setMainWidgetShownValue(shownValue());
	}

	if (_dialogs) {
		_dialogs->show();
	}
	if (_dialogs && isOneColumn()) {
		_history->hide();
	} else {
		_history->show();
	}
	orderWidgets();

	if (!Core::UpdaterDisabled()) {
		Core::UpdateChecker checker;
		checker.start();
	}

	cSetOtherOnline(0);

	session().data().stickers().notifySavedGifsUpdated();

	const auto weak = base::make_weak(controller);
	DragArea::SetupProxyDropArea(this, [=](const QString &localUrl) {
		Core::App().openLocalUrl(
			localUrl,
			QVariant::fromValue(ClickHandlerContext{
				.sessionWindow = weak,
			}));
	});
}

MainWidget::~MainWidget() {
	// ~HistoryWidget may stop a voice, don't handle that in a dying window.
	lifetime().destroy();
	_player.destroy();
	if (_controller->activeChatCurrent()) {
		session().api().saveCurrentDraftToCloud();
	}
}

Main::Session &MainWidget::session() const {
	return _controller->session();
}

not_null<Window::SessionController*> MainWidget::controller() const {
	return _controller;
}

void MainWidget::setupConnectingWidget() {
	using namespace rpl::mappers;
	_connecting = std::make_unique<Window::ConnectionState>(
		this,
		&session().account(),
		_controller->adaptive().oneColumnValue() | rpl::map(!_1));
	_controller->connectingBottomSkipValue(
	) | rpl::on_next([=](int skip) {
		_connecting->setBottomSkip(skip);
	}, lifetime());
}

not_null<Media::Player::FloatDelegate*> MainWidget::floatPlayerDelegate() {
	return static_cast<Media::Player::FloatDelegate*>(this);
}

not_null<Ui::RpWidget*> MainWidget::floatPlayerWidget() {
	return this;
}

void MainWidget::floatPlayerToggleGifsPaused(bool paused) {
	_controller->setRoundPlayingGifsPaused(paused);
}

auto MainWidget::floatPlayerGetSection(Window::Column column)
-> not_null<Media::Player::FloatSectionDelegate*> {
	if (isThreeColumn()) {
		if (_dialogs && column == Window::Column::First) {
			return firstColumn();
		} else if (column == Window::Column::Second
			|| !_dialogs
			|| !_thirdSection) {
			if (_mainSection) {
				return _mainSection;
			}
			return _history;
		}
		return _thirdSection;
	} else if (isNormalColumn()) {
		if (_dialogs && column == Window::Column::First) {
			return firstColumn();
		} else if (_mainSection) {
			return _mainSection;
		}
		return _history;
	} else if (_mainSection) {
		return _mainSection;
	} else if (!isOneColumn() || _history->peer()) {
		return _history;
	}
	Assert(_dialogs != nullptr);
	return firstColumn();
}

void MainWidget::floatPlayerEnumerateSections(Fn<void(
		not_null<Media::Player::FloatSectionDelegate*> widget,
		Window::Column widgetColumn)> callback) {
	if (isThreeColumn()) {
		if (_dialogs) {
			callback(firstColumn(), Window::Column::First);
		}
		if (_mainSection) {
			callback(_mainSection, Window::Column::Second);
		} else {
			callback(_history, Window::Column::Second);
		}
		if (_thirdSection) {
			callback(_thirdSection, Window::Column::Third);
		}
	} else if (isNormalColumn()) {
		if (_dialogs) {
			callback(firstColumn(), Window::Column::First);
		}
		if (_mainSection) {
			callback(_mainSection, Window::Column::Second);
		} else {
			callback(_history, Window::Column::Second);
		}
	} else {
		if (_mainSection) {
			callback(_mainSection, Window::Column::Second);
		} else if (!isOneColumn() || _history->peer()) {
			callback(_history, Window::Column::Second);
		} else {
			Assert(_dialogs != nullptr);
			callback(firstColumn(), Window::Column::First);
		}
	}
}

bool MainWidget::floatPlayerIsVisible(not_null<HistoryItem*> item) {
	return session().data().queryItemVisibility(item);
}

void MainWidget::floatPlayerClosed(FullMsgId itemId) {
	if (_player) {
		const auto voiceData = Media::Player::instance()->current(
			AudioMsgId::Type::Voice);
		if (voiceData.contextId() == itemId) {
			stopAndClosePlayer();
		}
	}
}

void MainWidget::floatPlayerDoubleClickEvent(
		not_null<const HistoryItem*> item) {
	_controller->showMessage(item);
}

bool MainWidget::setForwardDraft(
		not_null<Data::Thread*> thread,
		Data::ForwardDraft &&draft) {
	const auto history = thread->owningHistory();
	const auto items = session().data().idsToItems(draft.ids);
	if (history->peer->isSecretChat()) {
		if (items.size() != draft.ids.size()
				|| !SecretChats::CanForward(history->peer, items)) {
			_controller->showToast(
				tr::lng_secret_forward_unavailable(tr::now));
			return false;
		}
		if (draft.options == Data::ForwardOptions::PreserveInfo) {
			draft.options = Data::ForwardOptions::NoSenderNames;
		}
	}
	const auto topicRootId = thread->topicRootId();
	const auto monoforumPeerId = thread->monoforumPeerId();
	const auto error = GetErrorForSending(
		history->peer,
		{
			.topicRootId = topicRootId,
			.forward = &items,
			.ignoreSlowmodeCountdown = true,
		});
	if (error) {
		Data::ShowSendErrorToast(_controller, history->peer, error);
		return false;
	}

	history->setForwardDraft(topicRootId, monoforumPeerId, std::move(draft));
	_controller->showThread(
		thread,
		ShowAtUnreadMsgId,
		SectionShow::Way::Forward);
	return true;
}

bool MainWidget::shareUrl(
		not_null<Data::Thread*> thread,
		const QString &url,
		const QString &text) const {
	if (!Data::CanSendTexts(thread)) {
		_controller->show(Ui::MakeInformBox(tr::lng_share_cant()));
		return false;
	}
	const auto textWithTags = TextWithTags{
		url + '\n' + text,
		TextWithTags::Tags()
	};
	const auto cursor = MessageCursor{
		int(url.size()) + 1,
		int(url.size()) + 1 + int(text.size()),
		Ui::kQFixedMax
	};
	const auto history = thread->owningHistory();
	const auto topicRootId = thread->topicRootId();
	const auto monoforumPeerId = thread->monoforumPeerId();
	history->setLocalDraft(std::make_unique<Data::Draft>(
		textWithTags,
		FullReplyTo{
			.topicRootId = topicRootId,
			.monoforumPeerId = monoforumPeerId,
		},
		SuggestOptions(),
		cursor,
		Data::WebPageDraft()));
	history->clearLocalEditDraft(topicRootId, monoforumPeerId);
	history->session().changes().entryUpdated(
		thread,
		Data::EntryUpdate::Flag::LocalDraftSet);
	return true;
}

bool MainWidget::sendPaths(
		not_null<Data::Thread*> thread,
		const QStringList &paths) {
	if (!Data::CanSendAnyOf(thread, Data::FilesSendRestrictions())) {
		_controller->showToast(
			tr::lng_forward_send_files_cant(tr::now));
		return false;
	} else if (const auto error = Data::AnyFileRestrictionError(
			thread->peer())) {
		Data::ShowSendErrorToast(controller(), thread->peer(), error);
		return false;
	} else {
		_controller->showThread(
			thread,
			ShowAtTheEndMsgId,
			Window::SectionShow::Way::ClearStack);
	}
	return (_controller->activeChatCurrent().thread() == thread)
		&& (_mainSection
			? _mainSection->confirmSendingFiles(paths)
			: _history->confirmSendingFiles(paths));
}

bool MainWidget::filesOrForwardDrop(
		not_null<Data::Thread*> thread,
		not_null<const QMimeData*> data,
		bool forumResolved) {
	if (!forumResolved) {
		if (const auto forum = thread->asForum()) {
			Window::ShowDropMediaBox(
				_controller,
				Core::ShareMimeMediaData(data),
				forum);
			if (_hider) {
				_hider->startHide();
				clearHider(_hider);
			}
			return true;
		} else if (const auto history = thread->asHistory()
			; history && history->peer->monoforum()) {
			Window::ShowDropMediaBox(
				_controller,
				Core::ShareMimeMediaData(data),
				history->peer->monoforum());
			if (_hider) {
				_hider->startHide();
				clearHider(_hider);
			}
			return true;
		}
	}
	if (data->hasFormat(u"application/x-td-forward"_q)) {
		auto draft = Data::ForwardDraft{
			.ids = session().data().takeMimeForwardIds(data),
		};
		if (draft.ids.empty()) {
			dialogsCancelled();
			return _controller->forwardDroppedPost(thread, data);
		}
		if (setForwardDraft(thread, std::move(draft))) {
			return true;
		}
		// We've already released the mouse button,
		// so the forwarding is cancelled.
		if (_hider) {
			_hider->startHide();
			clearHider(_hider);
		}
		return false;
	} else if (!Data::CanSendAnyOf(thread, Data::FilesSendRestrictions())) {
		_controller->showToast(
			tr::lng_forward_send_files_cant(tr::now));
		return false;
	} else if (const auto error = Data::AnyFileRestrictionError(
			thread->peer())) {
		Data::ShowSendErrorToast(_controller, thread->peer(), error);
		return false;
	} else {
		_controller->showThread(
			thread,
			ShowAtTheEndMsgId,
			Window::SectionShow::Way::ClearStack);
		if (_controller->activeChatCurrent().thread() != thread) {
			return false;
		}
		(_mainSection
			? _mainSection->confirmSendingFiles(data)
			: _history->confirmSendingFiles(data));
		return true;
	}
}

void MainWidget::textDrop(
		not_null<Data::Thread*> thread,
		not_null<const QMimeData*> data) {
	const auto text = data->text();
	if (text.isEmpty()) {
		return;
	}
	Window::DropTextToThread(
		_controller,
		thread,
		text,
		[=](const QString &text) {
			return _mainSection
				? _mainSection->insertTextAtCursor(text)
				: _history->insertTextAtCursor(text);
		});
}

bool MainWidget::notify_switchInlineBotButtonReceived(const QString &query, UserData *samePeerBot, MsgId samePeerReplyTo) {
	if (_mainSection
		&& _mainSection->notify_switchInlineBotButtonReceived(
			query,
			samePeerBot,
			samePeerReplyTo)) {
		return true;
	}
	return _history->notify_switchInlineBotButtonReceived(
		query,
		samePeerBot,
		samePeerReplyTo);
}

void MainWidget::clearHider(not_null<Window::HistoryHider*> instance) {
	if (_hider != instance) {
		return;
	}
	_hider.release();
}

void MainWidget::hiderLayer(base::unique_qptr<Window::HistoryHider> hider) {
	if (!_dialogs || _controller->window().locked()) {
		return;
	}

	_hider = std::move(hider);
	_hider->setParent(this);

	_hider->hidden(
	) | rpl::on_next([=, instance = _hider.get()] {
		clearHider(instance);
		instance->hide();
		instance->deleteLater();
	}, _hider->lifetime());

	_hider->show();
	updateControlsGeometry();
	_dialogs->setInnerFocus();

	floatPlayerCheckVisibility();
}

void MainWidget::showDragForwardInfo() {
	hiderLayer(base::make_unique_q<Window::HistoryHider>(
		this,
		tr::lng_forward_choose(tr::now)));
}

void MainWidget::hideDragForwardInfo() {
	if (_hider) {
		_hider->startHide();
		_hider.release();
	}
}

void MainWidget::sendBotCommand(Bot::SendCommandRequest request) {
	const auto type = _mainSection
		? _mainSection->sendBotCommand(request)
		: Window::SectionActionResult::Fallback;
	if (type == Window::SectionActionResult::Fallback) {
		_controller->showPeerHistory(
			request.peer,
			SectionShow::Way::Forward,
			ShowAtTheEndMsgId);
		if (_mainSection) {
			_mainSection->sendBotCommand(request);
		} else {
			_history->sendBotCommand(request);
		}
	}
}

void MainWidget::hideSingleUseKeyboard(FullMsgId replyToId) {
	const auto type = _mainSection
		? _mainSection->hideSingleUseKeyboard(replyToId)
		: Window::SectionActionResult::Fallback;
	if (type == Window::SectionActionResult::Fallback) {
		_history->hideSingleUseKeyboard(replyToId);
	}
}

void MainWidget::searchMessages(
		const QString &query,
		Dialogs::Key inChat,
		PeerData *searchFrom) {
	if (const auto history = inChat.history(); history
		&& history->peer->isSecretChat()) {
		// Keep local queries out of hashtag resolution and global search.
		auto section = HistoryView::MakeSecretSearch(history, query);
		if (_dialogs && windowId().type != Window::SeparateType::News) {
			showFirstSection(std::move(section), anim::type::instant);
		} else {
			controller()->showSection(std::move(section));
		}
		return;
	}
	const auto complex = Data::HashtagWithUsernameFromQuery(query);
	if (!complex.username.isEmpty()) {
		_controller->showPeerByLink(Window::PeerByLinkInfo{
			.usernameOrId = complex.username,
			.text = complex.hashtag,
			.resolveType = Window::ResolveType::HashtagSearch,
		});
		return;
	}
	auto tags = Data::SearchTagsFromQuery(query);
	const auto key = (tags.empty() || inChat.sublist())
		? inChat
		: session().data().history(session().user());
	const auto id = windowId();
	const auto peer = key.peer();
	const auto forum = peer ? peer->forum() : nullptr;
	const auto matches = forum
		&& (forum == id.forum()
			|| forum == _controller->shownForum().current());
	if (_dialogs
		&& (id.type != Window::SeparateType::News)
		&& (id.type != Window::SeparateType::Archive || key.folder())
		&& (id.type != Window::SeparateType::Forum || matches)
		&& (!ForceComposeSearchOneColumn.value()
			|| !isOneColumn()
			|| (inChat.peer()
				&& inChat.peer()->isChannel()
				&& inChat.peer()->asChannel()->isCommunity()))) {
		auto state = Dialogs::SearchState{
			.inChat = key,
			.fromPeer = inChat ? searchFrom : nullptr,
			.tags = tags,
			.query = tags.empty() ? query : QString(),
		};
		state.tab = state.defaultTabForMe();
		closeFirstSection(anim::type::instant);
		_dialogs->searchMessages(std::move(state));
		if (isOneColumn()) {
			_controller->clearSectionStack();
		}
	} else {
		if (const auto sublist = key.sublist()) {
			using namespace HistoryView;
			controller()->showSection(
				std::make_shared<ChatMemento>(ChatViewId{
					.history = sublist->owningHistory(),
					.sublist = sublist,
				}));
		}
		if ((!_mainSection
			|| !_mainSection->searchInChatEmbedded(query, key, searchFrom))
			&& !_history->searchInChatEmbedded(query, key, searchFrom)
			&& !isPrimary()) {
			const auto account = &session().account();
			const auto primary = Window::EnsurePrimaryWindowFor(account);
			primary->hideSettingsAndLayer();
			const auto target = primary->sessionController();
			if (!key) {
				target->closeForum();
				target->closeFolder();
				target->closeCommunity();
			}
			target->searchMessages(query, key, searchFrom);
		}
	}
}

void MainWidget::handleAudioUpdate(const Media::Player::TrackState &state) {
	using State = Media::Player::State;
	const auto document = state.id.audio();
	const auto item = session().data().message(state.id.contextId());
	if (!Media::Player::IsStoppedOrStopping(state.state)) {
		const auto ttlSeconds = item
			&& item->media()
			&& item->media()->ttlSeconds();
		if (!ttlSeconds) {
			createPlayer();
		}
	} else if (state.state == State::StoppedAtStart) {
		Media::Player::instance()->stopAndClose();
	}

	if (item) {
		session().data().requestItemRepaint(item);
	}
	if (document) {
		if (const auto items = InlineBots::Layout::documentItems()) {
			if (const auto i = items->find(document); i != items->end()) {
				for (const auto &item : i->second) {
					item->update();
				}
			}
		}
	}
}

void MainWidget::closeBothPlayers() {
	if (_player) {
		_player->hide(anim::type::normal);
	}
	_playerPlaylist->hideIgnoringEnterEvents();
}

void MainWidget::stopAndClosePlayer() {
	if (_player) {
		_player->entity()->stopAndClose();
	}
}

void MainWidget::createPlayer() {
	if (!_player) {
		_player.create(
			this,
			object_ptr<Media::Player::Widget>(this, this, _controller),
			_controller->adaptive().oneColumnValue());
		rpl::merge(
			_player->heightValue() | rpl::map_to(true),
			_player->shownValue()
		) | rpl::on_next(
			[this] { playerHeightUpdated(); },
			_player->lifetime());
		_player->entity()->setCloseCallback([=] {
			Media::Player::instance()->stopAndClose();
		});
		_player->entity()->setShowItemCallback([=](
				not_null<const HistoryItem*> item) {
			const auto peer = item->history()->peer;
			if (const auto window = Core::App().windowFor(peer)) {
				if (const auto controller = window->sessionController()) {
					controller->showMessage(item);
					return;
				}
			}
			_controller->showMessage(item);
		});

		_player->entity()->togglePlaylistRequests(
		) | rpl::on_next([=](bool shown) {
			if (!shown) {
				_playerPlaylist->hideFromOther();
				return;
			} else if (_playerPlaylist->isHidden()) {
				auto position = mapFromGlobal(QCursor::pos()).x();
				auto bestPosition = _playerPlaylist->bestPositionFor(position);
				if (rtl()) bestPosition = position + 2 * (position - bestPosition) - _playerPlaylist->width();
				updateMediaPlaylistPosition(bestPosition);
			}
			_playerPlaylist->showFromOther();
		}, _player->lifetime());

		orderWidgets();
		if (_showAnimation) {
			_player->show(anim::type::instant);
			_player->setVisible(false);
			Shortcuts::ToggleMediaShortcuts(true);
		} else {
			_player->hide(anim::type::instant);
		}
	}
	if (_player && !_player->toggled()) {
		if (!_showAnimation) {
			_player->show(anim::type::normal);
			_playerHeight = _contentScrollAddToY = _player->contentHeight();
			updateControlsGeometry();
			Shortcuts::ToggleMediaShortcuts(true);
		}
	}
}

void MainWidget::playerHeightUpdated() {
	if (!_player) {
		// Player could be already "destroyDelayed", but still handle events.
		return;
	}
	auto playerHeight = _player->contentHeight();
	if (playerHeight != _playerHeight) {
		_contentScrollAddToY += playerHeight - _playerHeight;
		_playerHeight = playerHeight;
		updateControlsGeometry();
	}
	if (!_playerHeight && _player->isHidden()) {
		const auto state = Media::Player::instance()->getState(Media::Player::instance()->getActiveType());
		if (!state.id || Media::Player::IsStoppedOrStopping(state.state)) {
			_player->lifetime().destroy();
			_player.destroyDelayed();
		}
	}
}

void MainWidget::setCurrentCall(Calls::Call *call) {
	if (!call && _currentGroupCall) {
		return;
	}
	_currentCallLifetime.destroy();
	_currentCall = call;
	if (call) {
		_callTopBar.destroy();
		call->stateValue(
		) | rpl::on_next([=](Calls::Call::State state) {
			using State = Calls::Call::State;
			if (state != State::Established) {
				destroyCallTopBar();
			} else if (!_callTopBar) {
				createCallTopBar(call, nullptr);
			}
		}, _currentCallLifetime);
	} else {
		destroyCallTopBar();
	}
}

void MainWidget::setCurrentGroupCall(Calls::GroupCall *call) {
	if (!call && _currentCall) {
		return;
	}
	_currentCallLifetime.destroy();
	_currentGroupCall = call;
	if (call) {
		_callTopBar.destroy();
		_currentGroupCall->stateValue(
		) | rpl::on_next([=](Calls::GroupCall::State state) {
			using State = Calls::GroupCall::State;
			if (state != State::Creating
				&& state != State::Waiting
				&& state != State::Joining
				&& state != State::Joined
				&& state != State::Connecting) {
				destroyCallTopBar();
			} else if (!_callTopBar) {
				createCallTopBar(nullptr, call);
			}
		}, _currentCallLifetime);
	} else {
		destroyCallTopBar();
	}
}

void MainWidget::createCallTopBar(
		Calls::Call *call,
		Calls::GroupCall *group) {
	Expects(call || group);

	const auto show = controller()->uiShow();
	_callTopBar.create(
		this,
		(call
			? object_ptr<Calls::TopBar>(this, call, show)
			: object_ptr<Calls::TopBar>(this, group, show)));
	_callTopBar->entity()->initBlobsUnder(this, _callTopBar->geometryValue());
	_callTopBar->heightValue(
	) | rpl::on_next([this](int value) {
		callTopBarHeightUpdated(value);
	}, lifetime());
	orderWidgets();
	if (_showAnimation) {
		_callTopBar->show(anim::type::instant);
		_callTopBar->setVisible(false);
	} else {
		_callTopBar->hide(anim::type::instant);
		_callTopBar->show(anim::type::normal);
		_callTopBarHeight = _contentScrollAddToY = _callTopBar->height();
		updateControlsGeometry();
	}
}

void MainWidget::destroyCallTopBar() {
	if (_callTopBar) {
		_callTopBar->hide(anim::type::normal);
	}
}

void MainWidget::callTopBarHeightUpdated(int callTopBarHeight) {
	if (!callTopBarHeight && !_currentCall && !_currentGroupCall) {
		_callTopBar.destroyDelayed();
	}
	if (callTopBarHeight != _callTopBarHeight) {
		_contentScrollAddToY += callTopBarHeight - _callTopBarHeight;
		_callTopBarHeight = callTopBarHeight;
		updateControlsGeometry();
	}
}

void MainWidget::setCurrentExportView(Export::View::PanelController *view) {
	_currentExportView = view;
	if (_currentExportView) {
		_currentExportView->progressState(
		) | rpl::on_next([=](Export::View::Content &&data) {
			if (!data.rows.empty()
				&& data.rows[0].id == Export::View::Content::kDoneId) {
				LOG(("Export Info: Destroy top bar by Done."));
				destroyExportTopBar();
			} else if (!_exportTopBar) {
				LOG(("Export Info: Create top bar by State."));
				createExportTopBar(std::move(data));
			} else {
				_exportTopBar->entity()->updateData(std::move(data));
			}
		}, _exportViewLifetime);
	} else {
		_exportViewLifetime.destroy();

		LOG(("Export Info: Destroy top bar by controller removal."));
		destroyExportTopBar();
	}
}

void MainWidget::createExportTopBar(Export::View::Content &&data) {
	_exportTopBar.create(
		this,
		object_ptr<Export::View::TopBar>(this, std::move(data)),
		_controller->adaptive().oneColumnValue());
	_exportTopBar->entity()->clicks(
	) | rpl::on_next([=] {
		if (_currentExportView) {
			_currentExportView->activatePanel();
		}
	}, _exportTopBar->lifetime());
	orderWidgets();
	if (_showAnimation) {
		_exportTopBar->show(anim::type::instant);
		_exportTopBar->setVisible(false);
	} else {
		_exportTopBar->hide(anim::type::instant);
		_exportTopBar->show(anim::type::normal);
		_exportTopBarHeight = _contentScrollAddToY = _exportTopBar->contentHeight();
		updateControlsGeometry();
	}
	rpl::merge(
		_exportTopBar->heightValue() | rpl::map_to(true),
		_exportTopBar->shownValue()
	) | rpl::on_next([=] {
		exportTopBarHeightUpdated();
	}, _exportTopBar->lifetime());
}

void MainWidget::destroyExportTopBar() {
	if (_exportTopBar) {
		_exportTopBar->hide(anim::type::normal);
	}
}

void MainWidget::exportTopBarHeightUpdated() {
	if (!_exportTopBar) {
		// Player could be already "destroyDelayed", but still handle events.
		return;
	}
	const auto exportTopBarHeight = _exportTopBar->contentHeight();
	if (exportTopBarHeight != _exportTopBarHeight) {
		_contentScrollAddToY += exportTopBarHeight - _exportTopBarHeight;
		_exportTopBarHeight = exportTopBarHeight;
		updateControlsGeometry();
	}
	if (!_exportTopBarHeight && _exportTopBar->isHidden()) {
		_exportTopBar.destroyDelayed();
	}
}

SendMenu::Details MainWidget::sendMenuDetails() const {
	return _mainSection
		? _mainSection->sendMenuDetails()
		: _history->sendMenuDetails();
}

bool MainWidget::processChosenSticker(ChatHelpers::FileChosen &&chosen) {
	return _mainSection
		? _mainSection->processChosenSticker(std::move(chosen))
		: _history->processChosenSticker(std::move(chosen));
}

void MainWidget::dialogsCancelled() {
	if (_hider) {
		_hider->startHide();
		clearHider(_hider);
	}
	_history->activate();
}

void MainWidget::toggleFiltersMenu(bool value) const {
	if (_dialogs) {
		_dialogs->toggleFiltersMenu(value);
	}
}

void MainWidget::setChatBackground(
		const Data::WallPaper &background,
		QImage &&image) {
	using namespace Window::Theme;

	if (isReadyChatBackground(background, image)) {
		setReadyChatBackground(background, std::move(image));
		return;
	}

	_background = std::make_unique<SettingBackground>(background);
	if (const auto document = _background->data.document()) {
		_background->dataMedia = document->createMediaView();
		_background->dataMedia->thumbnailWanted(
			_background->data.fileOrigin());
	}
	_background->data.loadDocument();
	checkChatBackground();

	const auto tile = Data::IsLegacy1DefaultWallPaper(background);
	Window::Theme::Background()->downloadingStarted(tile);
}

bool MainWidget::isReadyChatBackground(
		const Data::WallPaper &background,
		const QImage &image) const {
	return !image.isNull() || !background.document();
}

void MainWidget::setReadyChatBackground(
		const Data::WallPaper &background,
		QImage &&image) {
	using namespace Window::Theme;

	if (image.isNull()
		&& !background.document()
		&& background.localThumbnail()) {
		image = background.localThumbnail()->original();
	}

	const auto resetToDefault = image.isNull()
		&& !background.document()
		&& background.backgroundColors().empty()
		&& !Data::IsLegacy1DefaultWallPaper(background);
	const auto ready = resetToDefault
		? Data::DefaultWallPaper()
		: background;

	Background()->set(ready, std::move(image));
	const auto tile = Data::IsLegacy1DefaultWallPaper(ready);
	Background()->setTile(tile);
	Ui::ForceFullRepaint(this);
}

bool MainWidget::chatBackgroundLoading() {
	return (_background != nullptr);
}

float64 MainWidget::chatBackgroundProgress() const {
	if (_background) {
		if (_background->generating) {
			return 1.;
		} else if (_background->data.document()) {
			return _background->dataMedia->progress();
		}
	}
	return 1.;
}

void MainWidget::checkChatBackground() {
	if (!_background || _background->generating) {
		return;
	}
	const auto &media = _background->dataMedia;
	Assert(media != nullptr);
	if (!media->loaded()) {
		return;
	}

	const auto document = _background->data.document();
	Assert(document != nullptr);

	const auto generateCallback = [=](QImage &&image) {
		const auto background = base::take(_background);
		const auto ready = image.isNull()
			? Data::DefaultWallPaper()
			: background->data;
		setReadyChatBackground(ready, std::move(image));
	};
	_background->generating = Data::ReadBackgroundImageAsync(
		media.get(),
		Ui::PreprocessBackgroundImage,
		generateCallback);
}

Image *MainWidget::newBackgroundThumb() {
	return !_background
		? nullptr
		: _background->data.localThumbnail()
		? _background->data.localThumbnail()
		: _background->dataMedia
		? _background->dataMedia->thumbnail()
		: nullptr;
}

void MainWidget::setInnerFocus() {
	const auto setTo = [&](auto &&widget) {
		if (widget->isHidden()) {
			// If we try setting focus inside a hidden widget, we may
			// end up focusing search field in dialogs on window activation.
			setFocus();
		} else {
			widget->setInnerFocus();
		}
	};
	if (_firstSection && Ui::InFocusChain(_firstSection.data())) {
		setTo(_firstSection);
	} else if (_dialogs
		&& !_dialogs->isHidden()
		&& _dialogs->searchHasFocus()) {
		setTo(_dialogs);
	} else if (_hider || !_history->peer()) {
		if (!_hider && _mainSection) {
			setTo(_mainSection);
		} else if (!_hider && _thirdSection) {
			setTo(_thirdSection);
		} else if (_firstSection) {
			setTo(_firstSection);
		} else if (_dialogs) {
			setTo(_dialogs);
		} else {
			// Maybe we're just closing a child window, content is destroyed.
			_history->setFocus();
		}
	} else if (_mainSection) {
		setTo(_mainSection);
	} else {
		setTo(_history);
	}
}

void MainWidget::showChooseReportMessages(
		not_null<PeerData*> peer,
		Data::ReportInput reportInput,
		Fn<void(std::vector<MsgId>)> done) {
	_controller->window().hideSettingsAndLayer();
	const auto attempt = [&] {
		auto inputCopy = reportInput;
		auto doneCopy = done;
		return _mainSection
			&& _mainSection->showChooseReportMessages(
				peer,
				std::move(inputCopy),
				std::move(doneCopy));
	};
	if (!attempt()) {
		_history->setChooseReportMessagesDetails(reportInput, done);
		_controller->showPeerHistory(
			peer,
			SectionShow::Way::Forward,
			ShowForChooseMessagesMsgId);
		if (attempt()) {
			_history->setChooseReportMessagesDetails({}, nullptr);
		}
	}
	controller()->showToast(tr::lng_report_please_select_messages(tr::now));
}

void MainWidget::clearChooseReportMessages() {
	if (!_mainSection || !_mainSection->clearChooseReportMessages()) {
		_history->setChooseReportMessagesDetails({}, nullptr);
	}
}

void MainWidget::toggleChooseChatTheme(
		not_null<PeerData*> peer,
		std::optional<bool> show) {
	if (!_mainSection || !_mainSection->toggleChooseChatTheme(peer, show)) {
		_history->toggleChooseChatTheme(peer, show);
	}
}

bool MainWidget::showHistoryInDifferentWindow(
		PeerId peerId,
		const SectionShow &params,
		MsgId showAtMsgId) {
	if (!peerId) {
		// In case we don't have dialogs, we can't clear section stack.
		return !_dialogs;
	}
	const auto peer = session().data().peer(peerId);
	if (const auto separateChat = _controller->windowId().chat()) {
		if (const auto history = separateChat->asHistory()) {
			if (history->peer == peer) {
				return false;
			}
		}
	}
	const auto window = Core::App().windowForShowingHistory(peer);
	if (window == &_controller->window()) {
		return false;
	} else if (window) {
		window->sessionController()->showPeerHistory(
			peerId,
			params,
			showAtMsgId);
		window->activate();
		return true;
	} else if (windowId().hasChatsList()) {
		return false;
	} else if (params.preferCurrentWindow) {
		return false;
	}
	const auto account = &session().account();
	const auto primary = Window::EnsurePrimaryWindowFor(account);
	primary->sessionController()->showPeerHistory(
		peerId,
		params,
		showAtMsgId);
	return true;
}

void MainWidget::showHistory(
		PeerId peerId,
		const SectionShow &params,
		MsgId showAtMsgId) {
	if (peerId && _controller->window().locked()) {
		if (params.activation != anim::activation::background) {
			_controller->window().activate();
		}
		return;
	} else if (auto peer = session().data().peerLoaded(peerId)) {
		if (peer->migrateTo()) {
			peer = peer->migrateTo();
			peerId = peer->id;
			if (showAtMsgId > 0) {
				showAtMsgId = -showAtMsgId;
			}
		}
		const auto unavailable = peer->computeUnavailableReason();
		if (!unavailable.isEmpty()) {
			if (!isPrimary()
				&& (windowId().type != Window::SeparateType::News)) {
				_controller->window().close();
			} else if (params.activation != anim::activation::background) {
				_controller->show(Ui::MakeInformBox(unavailable));
				_controller->window().activate();
			}
			return;
		}
	}
	if (peerId && EntersOnItsOwn(peerId, params)) {
		session().api().newsVisit().channelEntered(
			session().data().peer(peerId));
		if (const auto history = session().data().historyLoaded(peerId)) {
			history->finishNewsTranslation();
		}
	}
	if ((IsServerMsgId(showAtMsgId) || Data::IsScheduledMsgId(showAtMsgId))
		&& !params.fromNews
		&& _mainSection
		&& _mainSection->showMessage(peerId, params, showAtMsgId)) {
		session().data().hideShownSpoilers();
		if (params.activation != anim::activation::background) {
			_controller->window().activate();
			_controller->window().hideSettingsAndLayer();
		}
		return;
	} else if (showHistoryInDifferentWindow(peerId, params, showAtMsgId)) {
		return;
	}

	if (peerId) {
		if (const auto peer = session().data().peerLoaded(peerId)) {
			if (peer->isSecretChat()) {
				_controller->showSecretChat(
					session().data().history(peer),
					(showAtMsgId > 0)
						? showAtMsgId
						: MsgId(),
					params);
				return;
			}
		}
	}

	if (peerId && params.activation != anim::activation::background) {
		Core::App().hideMediaView();
		// firstShow() lays out the new chat window before the message jump.
		const auto jumpOnFirstShow = !_controller->widget()->positionInited()
			&& windowId().chat()
			&& OptionUseNewChatView.value()
			&& (IsServerMsgId(showAtMsgId) || IsServerMsgId(-showAtMsgId));
		if (!jumpOnFirstShow) {
			_controller->window().activate();
		}
	}

	if (peerId && (OptionUseNewChatView.value() || params.fromNews)) {
		const auto history = session().data().history(peerId);
		if (showAtMsgId == ShowAndStartBotMsgId) {
			if (const auto user = history->peer->asUser()) {
				if (const auto &info = user->botInfo) {
					const auto wasState
						= _controller->dialogsEntryStateCurrent();
					if (wasState.key) {
						info->setInlineReturnTo(wasState);
					}
				}
			}
		}
		using namespace HistoryView;
		using Way = SectionShow::Way;
		auto way = params.way;
		auto replyReturns = QVector<FullMsgId>();
		if (way == Way::ClearStack) {
			for (const auto &item : _stack) {
				ClearBotStartToken(item->peer());
			}
			_stack.clear();
		} else if (way == Way::Forward && !params.allowDuplicateInStack) {
			const auto sameHistoryChat = [&](StackItem *item) {
				if (item->type() == HistoryStackItem) {
					return (item->peer()->id == peerId);
				}
				const auto memento = OrdinaryChatMemento(item);
				return memento
					&& (memento->id().history->peer->id == peerId);
			};
			for (auto i = 0, s = int(_stack.size()); i != s; ++i) {
				if (sameHistoryChat(_stack.at(i).get())) {
					if (const auto memento = OrdinaryChatMemento(
							_stack.at(i).get())) {
						replyReturns = memento->replyReturns();
					}
					while (int(_stack.size()) > i) {
						ClearBotStartToken(_stack.back()->peer());
						_stack.pop_back();
					}
					way = Way::Backward;
					break;
				}
			}
		}
		const auto wasActivePeer = _controller->activeChatCurrent().peer();
		if (wasActivePeer
			&& (wasActivePeer != history->peer)
			&& (way != Way::Forward)) {
			ClearBotStartToken(wasActivePeer);
		}
		if (wasActivePeer != history->peer) {
			session().api().views().removeIncremented(history->peer);
		}
		auto memento = std::make_shared<ChatMemento>(
			ChatViewId{ .history = history },
			showAtMsgId,
			params.highlight);
		memento->setSilentMissingMessage(params.silentMissingMessage);
		memento->setFromNews(params.fromNews);
		memento->setVideoTimestamp(params.videoTimestamp);
		using OriginMessage = SectionShow::OriginMessage;
		if (const auto origin = std::get_if<OriginMessage>(&params.origin)) {
			if (origin->id && origin->id.peer == peerId) {
				memento->setOriginId(origin->id);
			}
		}
		if (!replyReturns.isEmpty()) {
			memento->setReplyReturns(replyReturns);
		}
		auto showParams = params;
		showParams.way = way;
		showSection(std::move(memento), showParams);
		if (_dialogs && !_dialogs->isHidden()) {
			if (way != Way::Backward) {
				_dialogs->scrollToEntry(Dialogs::RowDescriptor(
					history,
					FullMsgId(history->peer->id, showAtMsgId)));
			}
			_dialogs->update();
		}
		return;
	}

	const auto alreadyThatPeer = _history->peer()
		&& (_history->peer()->id == peerId);
	if (!alreadyThatPeer
		&& preventsCloseSection(
			[=] { showHistory(peerId, params, showAtMsgId); },
			params)) {
		return;
	}

	using OriginMessage = SectionShow::OriginMessage;
	if (const auto origin = std::get_if<OriginMessage>(&params.origin)) {
		if (const auto returnTo = session().data().message(origin->id)) {
			if (returnTo->history()->peer->id == peerId) {
				_history->pushReplyReturn(returnTo);
			}
		}
	}

	_a_dialogsWidth.stop();

	using Way = SectionShow::Way;
	auto way = params.way;
	bool back = (way == Way::Backward || !peerId);
	bool foundInStack = !peerId;
	if (foundInStack || (way == Way::ClearStack)) {
		for (const auto &item : _stack) {
			ClearBotStartToken(item->peer());
		}
		_stack.clear();
	} else {
		if (!params.allowDuplicateInStack) {
			for (auto i = 0, s = int(_stack.size()); i < s; ++i) {
				if (_stack.at(i)->type() == HistoryStackItem
					&& _stack.at(i)->peer()->id == peerId) {
					foundInStack = true;
					while (int(_stack.size()) > i + 1) {
						ClearBotStartToken(_stack.back()->peer());
						_stack.pop_back();
					}
					_stack.pop_back();
					if (!back) {
						back = true;
					}
					break;
				}
			}
		}
		if (const auto activeChat = _controller->activeChatCurrent()) {
			if (const auto peer = activeChat.peer()) {
				if (way == Way::Forward && peer->id == peerId) {
					way = _mainSection ? Way::Backward : Way::ClearStack;
				}
			}
		}
	}

	const auto wasActivePeer = _controller->activeChatCurrent().peer();
	if (params.activation != anim::activation::background) {
		_controller->window().hideSettingsAndLayer();
	}

	auto animatedShow = [&] {
		if (_showAnimation
			|| Core::App().passcodeLocked()
			|| (params.animated == anim::type::instant)) {
			return false;
		}
		if (params.slideFromBottom) {
			return !_history->isHidden();
		}
		if (!peerId) {
			if (isOneColumn()) {
				return _dialogs && firstColumn()->isHidden();
			} else {
				return false;
			}
		}
		if (_history->isHidden()) {
			if (!isOneColumn() && way == Way::ClearStack) {
				return false;
			}
			return (_mainSection != nullptr)
				|| (isOneColumn() && _dialogs && !firstColumn()->isHidden());
		}
		if (back || way == Way::Forward) {
			return true;
		}
		return false;
	};

	auto animationParams = animatedShow()
		? prepareHistoryAnimation(peerId)
		: Window::SectionSlideParams();

	if (!back && (way != Way::ClearStack)) {
		// This may modify the current section, for example remove its contents.
		saveSectionInStack(params);
	}

	if (_history->peer()
		&& _history->peer()->id != peerId
		&& way != Way::Forward) {
		ClearBotStartToken(_history->peer());
	}
	_history->showHistory(peerId, showAtMsgId, params);
	if (alreadyThatPeer && params.reapplyLocalDraft) {
		_history->applyDraft(HistoryWidget::FieldHistoryAction::NewEntry);
	}

	auto noPeer = !_history->peer();
	auto onlyDialogs = noPeer && isOneColumn();
	_mainSection.destroy();

	updateMainSectionShown();
	updateControlsGeometry();

	if (noPeer) {
		_controller->setActiveChatEntry(Dialogs::Key());
		_controller->setChatStyleTheme(_controller->defaultChatTheme());
	}

	if (onlyDialogs) {
		Assert(_dialogs != nullptr);
		_history->hide();
		if (!_showAnimation) {
			const auto direction = back
				? Window::SlideDirection::FromLeft
				: Window::SlideDirection::FromRight;
			showFirstColumn(direction, animationParams);
		}
	} else {
		const auto nowActivePeer = _controller->activeChatCurrent().peer();
		if (nowActivePeer && nowActivePeer != wasActivePeer) {
			session().api().views().removeIncremented(nowActivePeer);
		}
		if (isOneColumn() && _dialogs && !firstColumn()->isHidden()) {
			firstColumn()->hide();
		}
		if (!_showAnimation) {
			if (!animationParams.oldContentCache.isNull()) {
				_history->showAnimated(
					params.slideFromBottom
						? Window::SlideDirection::FromBottom
						: back
						? Window::SlideDirection::FromLeft
						: Window::SlideDirection::FromRight,
					animationParams);
			} else {
				_history->showFast();
				crl::on_main(this, [=] {
					_controller->widget()->setInnerFocus();
				});
			}
		}
	}

	if (_dialogs && !_dialogs->isHidden()) {
		if (!back) {
			if (const auto history = _history->history()) {
				_dialogs->scrollToEntry(Dialogs::RowDescriptor(
					history,
					FullMsgId(history->peer->id, showAtMsgId)));
			}
		}
		_dialogs->update();
	}

	floatPlayerCheckVisibility();

	controller()->dropSubsectionTabs();
}

bool MainWidget::handleDrawToReplyRequest(Data::DrawToReplyRequest request) {
	if (_mainSection) {
		using namespace HistoryView;
		if (const auto с = dynamic_cast<ChatWidget*>(_mainSection.data())) {
			return с->handleDrawToReplyRequest(std::move(request));
		}
		return false;
	}
	return _history->handleDrawToReplyRequest(std::move(request));
}

void MainWidget::showMessage(
		not_null<const HistoryItem*> item,
		const SectionShow &params) {
	const auto peerId = item->history()->peer->id;
	const auto itemId = item->id;
	if (!v::is_null(params.origin)) {
		if (_mainSection) {
			if (EntersOnItsOwn(peerId, params)) {
				item->history()->finishNewsTranslation();
			}
			if (_mainSection->showMessage(peerId, params, itemId)) {
				if (EntersOnItsOwn(peerId, params)) {
					session().api().newsVisit().channelEntered(
						item->history()->peer);
				}
				if (params.activation != anim::activation::background) {
					_controller->window().activate();
					_controller->window().hideSettingsAndLayer();
				}
				return;
			}
		} else if (_history->peer() == item->history()->peer) {
			// showHistory may be redirected to different window,
			// so we don't call activate() on current controller's window.
			showHistory(peerId, params, itemId);
			return;
		}
	}
	if (const auto topic = item->topic()) {
		_controller->showTopic(topic, item->id, params);
		if (params.activation != anim::activation::background) {
			_controller->window().activate();
		}
	} else if (const auto sublist = item->savedSublist()
		; sublist && sublist->parentChat()) {
		_controller->showSublist(sublist, item->id, params);
		if (params.activation != anim::activation::background) {
			_controller->window().activate();
		}
	} else {
		// showPeerHistory may be redirected to different window,
		// so we don't call activate() on current controller's window.
		_controller->showPeerHistory(
			item->history(),
			params,
			item->id);
	}
}

void MainWidget::showForum(
		not_null<Data::Forum*> forum,
		const SectionShow &params) {
	Expects(_dialogs != nullptr);

	_dialogs->showForum(forum, params);

	if (params.activation != anim::activation::background) {
		_controller->window().hideSettingsAndLayer();
	}
}

void MainWidget::showFirstSection(
		std::shared_ptr<Window::SectionMemento> memento,
		anim::type animated) {
	if (!_dialogs || _controller->window().locked()) {
		return;
	}
	const auto animate = (animated == anim::type::normal)
		&& !_showAnimation;
	auto params = Window::SectionSlideParams();
	if (isOneColumn() && isMainSectionShown()) {
		if (animate) {
			params = prepareShowAnimation(false, false);
		}
		_controller->clearSectionStack(SectionShow(
			SectionShow::Way::ClearStack,
			anim::type::instant));
		if (isMainSectionShown()) {
			params = Window::SectionSlideParams();
		}
	}
	if (_firstSection
		&& _firstSection->showInternal(memento.get(), SectionShow(animated))) {
		if (params && !_firstSection->isHidden()) {
			_firstSection->showAnimated(
				Window::SlideDirection::FromRight,
				params);
		}
	} else {
		closeFirstSection(anim::type::instant);

		const auto shown = !_dialogs->isHidden();
		const auto focused = Ui::InFocusChain(_dialogs.get());
		_a_dialogsWidth.stop();
		_firstSection = memento->createWidget(
			this,
			_controller,
			Window::Column::First,
			_dialogs->geometry());
		updateControlsGeometry();

		if (shown && animate && !params) {
			params.oldContentCache = Ui::GrabWidget(_dialogs.get());
		}
		if (focused) {
			setFocus();
		}
		_dialogs->hide();
		if (shown) {
			showFirstColumn(Window::SlideDirection::FromRight, params);
		}
		floatPlayerCheckVisibility();
		orderWidgets();
	}
	if (!_firstSection->isHidden()) {
		_firstSection->setInnerFocus();
		_controller->widget()->setInnerFocus();
	}
}

void MainWidget::closeFirstSection(anim::type animated) {
	if (!_firstSection
		|| (windowId().type == Window::SeparateType::News)) {
		return;
	}
	const auto shown = !_firstSection->isHidden();
	const auto focused = Ui::InFocusChain(_firstSection.data());
	auto params = Window::SectionSlideParams();
	if (shown
		&& (animated == anim::type::normal)
		&& !_showAnimation
		&& !_controller->window().locked()) {
		params.oldContentCache = _firstSection->grabForShowAnimation(params);
	}
	if (focused) {
		setFocus();
	}
	_firstSection.destroy();
	if (shown) {
		showFirstColumn(Window::SlideDirection::FromLeft, params);
	}
	updateDialogsWidthAnimated();
	floatPlayerCheckVisibility();
	if (focused && !params) {
		_controller->widget()->setInnerFocus();
	}
}

Window::SectionWidget *MainWidget::firstSection() const {
	return _firstSection.data();
}

PeerData *MainWidget::peer() const {
	return _history->peer();
}

Ui::ChatTheme *MainWidget::customChatTheme() const {
	if (_mainSection) {
		if (const auto custom = _mainSection->customChatTheme()) {
			return custom;
		}
	}
	return _history->customChatTheme();
}

bool MainWidget::saveSectionInStack(
		const SectionShow &params,
		Window::SectionWidget *newMainSection) {
	if (_mainSection) {
		if (auto memento = _mainSection->createMemento()) {
			if (params.dropSameFromStack
				&& newMainSection
				&& newMainSection->sameTypeAs(memento.get())) {
				// When choosing saved sublist we want to save the original
				// "Saved Messages" in the stack, but don't save every
				// sublist in a new stack entry when clicking them through.
				return false;
			}
			_stack.push_back(std::make_unique<StackItemSection>(
				std::move(memento)));
		} else {
			return false;
		}
	} else if (const auto history = _history->history()) {
		_stack.push_back(std::make_unique<StackItemHistory>(
			history,
			_history->msgId(),
			_history->replyReturns()));
	} else {
		// We pretend that we "saved" the chats list state in stack,
		// so that we do animate a transition from chats list to a section.
		return true;
	}
	const auto raw = _stack.back().get();
	raw->setThirdSectionWeak(_thirdSection.data());
	raw->removeRequests(
	) | rpl::on_next([=] {
		for (auto i = begin(_stack); i != end(_stack); ++i) {
			if (i->get() == raw) {
				_stack.erase(i);
				return;
			}
		}
	}, raw->lifetime());
	return true;
}

void MainWidget::showSection(
		std::shared_ptr<Window::SectionMemento> memento,
		const SectionShow &params) {
	if (_mainSection && _mainSection->showInternal(
			memento.get(),
			params)) {
		if (params.activation != anim::activation::background) {
			_controller->window().hideSettingsAndLayer();
		}
		if (const auto entry = _mainSection->activeChat(); entry.key) {
			_controller->setActiveChatEntry(entry);
		}
		return;
	//
	// Now third section handles only its own showSection() requests.
	// General showSection() should show layer or main_section instead.
	//
	//} else if (_thirdSection && _thirdSection->showInternal(
	//		&memento,
	//		params)) {
	//	return;
	}

	const auto thread = [&]() -> base::weak_ptr<Data::Thread> {
		if (const auto topic = memento->topicForRemoveRequests()) {
			return topic;
		}
		return memento->sublistForRemoveRequests();
	}();
	if (preventsCloseSection([=] {
		// The confirmation can outlive the topic or sublist to be shown.
		const auto info = dynamic_cast<Info::Memento*>(memento.get());
		if ((thread.null() || thread) && (!info || info->stackSize() > 0)) {
			showSection(memento, params);
		}
	}, params)) {
		return;
	}

	// If the window was not resized, but we've enabled
	// tabbedSelectorSectionEnabled or thirdSectionInfoEnabled
	// we need to update adaptive layout to Adaptive::ThirdColumn().
	updateColumnLayout();

	showNewSection(std::move(memento), params);
}

void MainWidget::updateColumnLayout() {
	updateWindowAdaptiveLayout();
}

void MainWidget::columnsRestored() {
	destroyThirdSection();
	_thirdShadow.destroy();
	updateControlsGeometry();
}

Window::SectionSlideParams MainWidget::prepareThirdSectionAnimation(Window::SectionWidget *section) {
	Expects(_thirdSection != nullptr);

	Window::SectionSlideParams result;
	result.withTopBarShadow = section->hasTopBarShadow();
	if (!_thirdSection->hasTopBarShadow()) {
		result.withTopBarShadow = false;
	}
	floatPlayerHideAll();
	result.oldContentCache = _thirdSection->grabForShowAnimation(result);
	floatPlayerShowVisible();
	return result;
}

Window::SectionSlideParams MainWidget::prepareShowAnimation(
		bool willHaveTopBarShadow,
		bool fromBottom) {
	Window::SectionSlideParams result;
	result.withTopBarShadow = willHaveTopBarShadow;
	if (_mainSection) {
		if (!_mainSection->hasTopBarShadow()) {
			result.withTopBarShadow = false;
		}
	} else if (!_history->peer()) {
		result.withTopBarShadow = false;
	}
	result.fromBottom = fromBottom;

	floatPlayerHideAll();
	if (_player) {
		_player->entity()->hideShadowAndDropdowns();
	}
	const auto playerPlaylistVisible = !_playerPlaylist->isHidden();
	if (playerPlaylistVisible) {
		_playerPlaylist->hide();
	}
	const auto hiderVisible = (_hider && !_hider->isHidden());
	if (hiderVisible) {
		_hider->hide();
	}

	auto sectionTop = getMainSectionTop();
	if (_mainSection) {
		result.oldContentCache = _mainSection->grabForShowAnimation(result);
	} else if (!isOneColumn() || !_history->isHidden()) {
		result.oldContentCache = _history->grabForShowAnimation(result);
	} else {
		result.oldContentCache = Ui::GrabWidget(this, QRect(
			0,
			sectionTop,
			_dialogsWidth,
			height() - sectionTop));
	}

	if (_hider && hiderVisible) {
		_hider->show();
	}
	if (playerPlaylistVisible) {
		_playerPlaylist->show();
	}
	if (_player) {
		_player->entity()->showShadowAndDropdowns();
	}
	floatPlayerShowVisible();

	return result;
}

Window::SectionSlideParams MainWidget::prepareMainSectionAnimation(
		Window::SectionWidget *section,
		bool fromBottom) {
	return prepareShowAnimation(section->hasTopBarShadow(), fromBottom);
}

Window::SectionSlideParams MainWidget::prepareHistoryAnimation(PeerId historyPeerId) {
	return prepareShowAnimation(historyPeerId != 0, false);
}

void MainWidget::showNewSection(
		std::shared_ptr<Window::SectionMemento> memento,
		const SectionShow &params) {
	using Column = Window::Column;

	if (_controller->window().locked()) {
		return;
	}
	auto saveInStack = (params.way == SectionShow::Way::Forward);
	const auto thirdSectionTop = getThirdSectionTop();
	const auto newThirdGeometry = QRect(
		width() - _thirdColumnWidth,
		thirdSectionTop,
		_thirdColumnWidth,
		height() - thirdSectionTop);
	const auto mainSectionTop = getMainSectionTop();
	const auto newMainGeometry = QRect(
		_history->x(),
		mainSectionTop,
		_history->width(),
		height() - mainSectionTop);
	const auto third = isThreeColumn() && params.thirdColumn;
	const auto layerRect = parentWidget()->rect();
	if (Info::Profile::ShowBotWidgetPageWhenReady(
			_controller,
			this,
			memento.get(),
			params,
			layerRect,
			third ? newThirdGeometry : newMainGeometry,
			third,
			animatesNewSection(params, third))) {
		return;
	}
	auto newThirdSection = third
		? memento->createWidget(
			this,
			_controller,
			Column::Third,
			newThirdGeometry)
		: nullptr;
	if (newThirdSection) {
		saveInStack = false;
	} else if (auto layer = memento->createLayer(_controller, layerRect)) {
		if (params.activation != anim::activation::background) {
			_controller->hideLayer(anim::type::instant);
		}
		_controller->showSpecialLayer(std::move(layer));
		return;
	}

	if (params.activation != anim::activation::background) {
		_controller->window().hideSettingsAndLayer();
	}

	_a_dialogsWidth.stop();

	auto newMainSection = newThirdSection
		? nullptr
		: memento->createWidget(
			this,
			_controller,
			isOneColumn() ? Column::First : Column::Second,
			newMainGeometry);
	Assert(newMainSection || newThirdSection);

	const auto fromBottom = params.slideFromBottom
		&& !newThirdSection
		&& (_mainSection != nullptr);

	auto animatedShow = animatesNewSection(
		params,
		(newThirdSection != nullptr));
	auto animationParams = animatedShow
		? (newThirdSection
			? prepareThirdSectionAnimation(newThirdSection)
			: prepareMainSectionAnimation(newMainSection, fromBottom))
		: Window::SectionSlideParams();

	setFocus(); // otherwise dialogs widget could be focused.

	if (saveInStack) {
		// This may modify the current section, for example remove its contents.
		if (!saveSectionInStack(params, newMainSection)) {
			saveInStack = false;
			animatedShow = false;
			animationParams = Window::SectionSlideParams();
		}
	}
	auto &settingSection = newThirdSection
		? _thirdSection
		: _mainSection;
	if (newThirdSection) {
		_thirdSection = std::move(newThirdSection);
		_thirdSection->removeRequests(
		) | rpl::on_next([=] {
			destroyThirdSection();
			_thirdShadow.destroy();
			updateControlsGeometry();
		}, _thirdSection->lifetime());
		if (!_thirdShadow) {
			_thirdShadow.create(this);
			_thirdShadow->show();
			orderWidgets();
		}
		updateControlsGeometry();
	} else {
		_mainSection = std::move(newMainSection);
		_history->finishAnimating();
		_history->showHistory(PeerId(), MsgId());

		if (const auto entry = _mainSection->activeChat(); entry.key) {
			_controller->setActiveChatEntry(entry);
		}
		updateMainSectionShown();

		// Depends on SessionController::activeChatEntry
		// for tabbed selector showing in the third column.
		updateControlsGeometry();

		_history->hide();
		if (isOneColumn() && _dialogs) {
			firstColumn()->hide();
		}
	}

	if (animationParams) {
		auto back = (params.way == SectionShow::Way::Backward);
		auto direction = fromBottom
			? Window::SlideDirection::FromBottom
			: (back || settingSection->forceAnimateBack())
			? Window::SlideDirection::FromLeft
			: Window::SlideDirection::FromRight;
		if (isOneColumn()) {
			_controller->removeLayerBlackout();
		}
		settingSection->showAnimated(direction, animationParams);
	} else {
		settingSection->showFast();
	}

	floatPlayerCheckVisibility();
	orderWidgets();
}

bool MainWidget::animatesNewSection(
		const SectionShow &params,
		bool third) const {
	if (_showAnimation
		|| Core::App().passcodeLocked()
		|| (params.animated == anim::type::instant)) {
		return false;
	} else if (params.slideFromBottom && !third && _mainSection) {
		return true;
	} else if (!isOneColumn()
		&& (params.way == SectionShow::Way::ClearStack)) {
		return false;
	}
	return isOneColumn()
		|| (third && _thirdSection)
		|| (!third && isMainSectionShown());
}

void MainWidget::checkMainSectionToLayer() {
	if (!_mainSection) {
		return;
	}
	Ui::FocusPersister persister(this);
	if (auto layer = _mainSection->moveContentToLayer(rect())) {
		_mainSection.destroy();
		_controller->showBackFromStack(
			SectionShow(
				anim::type::instant,
				anim::activation::background));
		_controller->showSpecialLayer(
			std::move(layer),
			anim::type::instant);
	}
	updateMainSectionShown();
}

Window::SeparateId MainWidget::windowId() const {
	return _controller->windowId();
}

bool MainWidget::isPrimary() const {
	return _controller->isPrimary();
}

bool MainWidget::isMainSectionShown() const {
	return _mainSection || _history->peer();
}

bool MainWidget::chatsSearchOpened() const {
	return _dialogs && _dialogs->searchOpened();
}

Dialogs::RowDescriptor MainWidget::resolveChatNext(
		Dialogs::RowDescriptor from) const {
	return _dialogs ? _dialogs->resolveChatNext(from) : Dialogs::RowDescriptor();
}

Dialogs::RowDescriptor MainWidget::resolveChatPrevious(
		Dialogs::RowDescriptor from) const {
	return _dialogs ? _dialogs->resolveChatPrevious(from) : Dialogs::RowDescriptor();
}

bool MainWidget::stackIsEmpty() const {
	return _stack.empty();
}

std::vector<Window::SavedChat> MainWidget::chatStackForSave() const {
	auto result = std::vector<Window::SavedChat>();
	result.reserve(_stack.size() + 1);
	const auto push = [&](Data::Thread *thread, MsgId msgId) {
		if (thread) {
			result.push_back(Window::SavedChatFromThread(thread, msgId));
		}
	};
	const auto pushSection = [&](Window::SectionMemento *memento) {
		using ChatMemento = HistoryView::ChatMemento;
		using PinnedMemento = HistoryView::PinnedMemento;
		using ScheduledMemento = HistoryView::ScheduledMemento;
		if (const auto chat = dynamic_cast<ChatMemento*>(memento)) {
			const auto id = chat->id();
			if (const auto sublist = id.sublist) {
				push(sublist, chat->highlightId());
			} else if (id.repliesRootId) {
				result.push_back(Window::SavedChat{
					.peer = id.history->peer->id,
					.accessHash = Window::SavedAccessHash(id.history->peer),
					.topicRootId = id.repliesRootId,
					.msgId = (IsServerMsgId(chat->highlightId())
						? chat->highlightId()
						: MsgId()),
				});
			}
		} else if (const auto pinned = dynamic_cast<PinnedMemento*>(
				memento)) {
			auto saved = Window::SavedChatFromThread(
				pinned->getThread(),
				pinned->getHighlightId());
			saved.section = Window::SavedChatSection::Pinned;
			result.push_back(saved);
		} else if (const auto scheduled = dynamic_cast<ScheduledMemento*>(
				memento)) {
			const auto topic = scheduled->forumTopic();
			const auto peer = scheduled->getHistory()->peer;
			result.push_back(Window::SavedChat{
				.peer = peer->id,
				.accessHash = Window::SavedAccessHash(peer),
				.topicRootId = topic ? topic->topicRootId() : MsgId(),
				.section = Window::SavedChatSection::Scheduled,
			});
		} else if (const auto log = dynamic_cast<AdminLog::SectionMemento*>(
				memento)) {
			const auto channel = log->getChannel();
			result.push_back(Window::SavedChat{
				.peer = channel->id,
				.accessHash = Window::SavedAccessHash(channel),
				.section = Window::SavedChatSection::AdminLog,
			});
		}
	};
	for (const auto &item : _stack) {
		if (item->type() == HistoryStackItem) {
			const auto history = static_cast<StackItemHistory*>(item.get());
			push(history->history, history->msgId);
		} else if (item->type() == SectionStackItem) {
			const auto section = static_cast<StackItemSection*>(item.get());
			pushSection(section->memento());
		}
	}
	if (_mainSection) {
		const auto entry = _mainSection->activeChat();
		const auto thread = entry.key.thread();
		const auto chat = dynamic_cast<HistoryView::ChatWidget*>(
			_mainSection.data());
		const auto rootId = (chat && thread && thread->asHistory())
			? chat->id().repliesRootId
			: MsgId();
		if (rootId) {
			const auto peer = chat->id().history->peer;
			result.push_back(Window::SavedChat{
				.peer = peer->id,
				.accessHash = Window::SavedAccessHash(peer),
				.topicRootId = rootId,
				.msgId = (IsServerMsgId(entry.fullId.msg)
					? entry.fullId.msg
					: MsgId()),
			});
		} else if (const auto memento
				= _mainSection->createIdentityMemento()) {
			// createMemento() would "take" the state of a section that
			// stays alive, so only an identity memento can be used here.
			pushSection(memento.get());
		} else {
			push(thread, entry.fullId.msg);
		}
	} else if (const auto history = _history->history()) {
		push(history, _history->msgId());
	}
	return result;
}

bool MainWidget::preventsCloseSection(
		Fn<void()> callback,
		Window::SectionCloseReason reason) const {
	if (reason != Window::SectionCloseReason::Window
		&& Core::App().passcodeLocked()) {
		return false;
	}
	if (_mainSection
		&& _mainSection->preventsClose(base::duplicate(callback), reason)) {
		return true;
	}
	return _history && _history->preventsClose(std::move(callback), reason);
}

bool MainWidget::preventsCloseSection(
		Fn<void()> callback,
		const SectionShow &params) const {
	return !params.thirdColumn
		&& (params.activation != anim::activation::background)
		&& preventsCloseSection(std::move(callback));
}

void MainWidget::showNonPremiumLimitToast(bool download) {
	const auto parent = _mainSection
		? ((QWidget*)_mainSection.data())
		: (_dialogs && _history->isHidden())
		? ((QWidget*)firstColumn())
		: ((QWidget*)_history.get());
	const auto link = download
		? tr::lng_limit_download_subscribe_link(tr::now)
		: tr::lng_limit_upload_subscribe_link(tr::now);
	const auto better = session().appConfig().get<double>(download
		? u"upload_premium_speedup_download"_q
		: u"upload_premium_speedup_upload"_q, 10.);
	const auto percent = int(base::SafeRound(better * 100.));
	if (percent <= 100) {
		return;
	}
	const auto increase = ((percent % 100) || percent <= 400)
		? (download
			? tr::lng_limit_download_increase_speed
			: tr::lng_limit_upload_increase_speed)(
				tr::now,
				lt_percent,
				TextWithEntities{ QString::number(percent - 100) },
				tr::rich)
		: (download
			? tr::lng_limit_download_increase_times
			: tr::lng_limit_upload_increase_times)(
				tr::now,
				lt_count,
				percent / 100,
				tr::rich);
	auto text = (download
		? tr::lng_limit_download_subscribe
		: tr::lng_limit_upload_subscribe)(
			tr::now,
			lt_link,
			tr::link(tr::bold(link)),
			lt_increase,
			TextWithEntities{ increase },
			tr::rich);
	auto filter = [=](ClickHandlerPtr handler, Qt::MouseButton button) {
		Settings::ShowPremium(
			controller(),
			download ? u"download_limit"_q : u"upload_limit"_q);
		return false;
	};
	Ui::Toast::Show(parent, {
		.title = (download
			? tr::lng_limit_download_title
			: tr::lng_limit_upload_title)(tr::now),
		.text = std::move(text),
		.filter = std::move(filter),
		.attach = RectPart::Top,
		.duration = 5 * crl::time(1000),
	});
}

bool MainWidget::showBackFromStack(const SectionShow &params) {
	if (preventsCloseSection([=] { showBackFromStack(params); }, params)) {
		return false;
	}

	auto ownWindow = base::weak_ptr<Window::Controller>();
	if (_dialogs
		&& OptionUseNewChatView.value()
		&& params.activation != anim::activation::background) {
		while (!_stack.empty()) {
			const auto memento = OrdinaryChatMemento(_stack.back().get());
			if (!memento) {
				break;
			}
			const auto id = memento->id();
			const auto peer = id.history->peer;
			if (id.history->asForum() || peer->monoforum()) {
				break;
			}
			const auto window = Core::App().separateWindowFor(peer);
			const auto content = window
				? window->widget()->sessionContent()
				: nullptr;
			const auto chat = content
				? dynamic_cast<HistoryView::ChatWidget*>(
					content->_mainSection.data())
				: nullptr;
			if (!chat || chat->id() != id) {
				break;
			} else if (!ownWindow) {
				ownWindow = window;
			}
			_stack.pop_back();
		}
	}
	const auto activateOwnWindow = gsl::finally([&] {
		if (const auto window = ownWindow.get()) {
			window->activate();
		}
	});

	if (_stack.empty()) {
		if (_dialogs) {
			_controller->clearSectionStack(params);
		}
		crl::on_main(this, [=] {
			_controller->widget()->setInnerFocus();
		});
		return (_dialogs != nullptr);
	}
	session().api().saveCurrentDraftToCloud();

	auto item = std::move(_stack.back());
	_stack.pop_back();
	const auto currentHistoryPeer = _history->peer()
		? _history->peer()
		: OptionUseNewChatView.value()
		? _controller->activeChatCurrent().peer()
		: nullptr;
	if (currentHistoryPeer) {
		ClearBotStartToken(currentHistoryPeer);
	}
	_thirdSectionFromStack = item->takeThirdSectionMemento();
	if (item->type() == HistoryStackItem) {
		auto historyItem = static_cast<StackItemHistory*>(item.get());
		_controller->showPeerHistory(
			historyItem->peer()->id,
			params.withWay(SectionShow::Way::Backward),
			ShowAtUnreadMsgId);
		_history->setReplyReturns(
			historyItem->peer()->id,
			std::move(historyItem->replyReturns));
	} else if (item->type() == SectionStackItem) {
		auto sectionItem = static_cast<StackItemSection*>(item.get());
		showNewSection(
			sectionItem->takeMemento(),
			params.withWay(SectionShow::Way::Backward));
	}
	if (_thirdSectionFromStack && _thirdSection) {
		_controller->showSection(
			base::take(_thirdSectionFromStack),
			SectionShow(
				SectionShow::Way::ClearStack,
				anim::type::instant,
				anim::activation::background));

	}
	return true;
}

void MainWidget::orderWidgets() {
	if (_dialogs) {
		_dialogs->raiseWithTooltip();
	}
	if (_player) {
		_player->raise();
	}
	if (_exportTopBar) {
		_exportTopBar->raise();
	}
	if (_callTopBar) {
		_callTopBar->raise();
	}
	if (_sideShadow) {
		_sideShadow->raise();
	}
	if (_thirdShadow) {
		_thirdShadow->raise();
	}
	if (_firstColumnResizeArea) {
		_firstColumnResizeArea->raise();
	}
	if (_thirdColumnResizeArea) {
		_thirdColumnResizeArea->raise();
	}
	if (_connecting) {
		_connecting->raise();
	}
	floatPlayerRaiseAll();
	_playerPlaylist->raise();
	if (_player) {
		_player->entity()->raiseDropdowns();
	}
	if (_hider) _hider->raise();
	_undoToast->raise();
}

QPixmap MainWidget::grabForShowAnimation(const Window::SectionSlideParams &params) {
	QPixmap result;
	floatPlayerHideAll();
	if (_player) {
		_player->entity()->hideShadowAndDropdowns();
	}
	const auto playerPlaylistVisible = !_playerPlaylist->isHidden();
	if (playerPlaylistVisible) {
		_playerPlaylist->hide();
	}
	const auto hiderVisible = (_hider && !_hider->isHidden());
	if (hiderVisible) {
		_hider->hide();
	}

	auto sectionTop = getMainSectionTop();
	if (isOneColumn()) {
		result = Ui::GrabWidget(this, QRect(
			0,
			sectionTop,
			width(),
			height() - sectionTop));
	} else {
		if (_sideShadow) {
			_sideShadow->hide();
		}
		if (_thirdShadow) {
			_thirdShadow->hide();
		}
		result = Ui::GrabWidget(this, QRect(
			_dialogsWidth,
			sectionTop,
			width() - _dialogsWidth,
			height() - sectionTop));
		if (_sideShadow) {
			_sideShadow->show();
		}
		if (_thirdShadow) {
			_thirdShadow->show();
		}
	}
	if (_hider && hiderVisible) {
		_hider->show();
	}
	if (playerPlaylistVisible) {
		_playerPlaylist->show();
	}
	if (_player) {
		_player->entity()->showShadowAndDropdowns();
	}
	floatPlayerShowVisible();
	return result;
}

void MainWidget::windowShown() {
	_history->windowShown();
}

void MainWidget::dialogsToUp() {
	if (_dialogs) {
		_dialogs->jumpToTop();
	}
}

void MainWidget::checkActivation() {
	if (_dialogs) {
		_dialogs->checkActivation();
	}
	_history->checkActivation();
	if (_mainSection) {
		_mainSection->checkActivation();
	}
	if (_firstSection) {
		_firstSection->checkActivation();
	}
}

void MainWidget::showAnimated(QPixmap oldContentCache, bool back) {
	_showAnimation = nullptr;

	showAll();
	floatPlayerHideAll();
	auto newContentCache = Ui::GrabWidget(this);
	hideAll();
	floatPlayerShowVisible();

	_showAnimation = std::make_unique<Window::SlideAnimation>();
	_showAnimation->setDirection(back
		? Window::SlideDirection::FromLeft
		: Window::SlideDirection::FromRight);
	_showAnimation->setRepaintCallback([=] { update(); });
	_showAnimation->setFinishedCallback([=] { showFinished(); });
	_showAnimation->setPixmaps(oldContentCache, newContentCache);
	_showAnimation->start();

	show();
}

void MainWidget::showFinished() {
	_showAnimation = nullptr;

	showAll();
	activate();
}

void MainWidget::paintEvent(QPaintEvent *e) {
	if (_background) {
		checkChatBackground();
	}
	if (_showAnimation) {
		auto p = QPainter(this);
		_showAnimation->paintContents(p);
	}
}

int MainWidget::getMainSectionTop() const {
	return _callTopBarHeight + _exportTopBarHeight + _playerHeight;
}

int MainWidget::getThirdSectionTop() const {
	return 0;
}

void MainWidget::hideAll() {
	if (_dialogs) {
		firstColumn()->hide();
	}
	_history->hide();
	if (_mainSection) {
		_mainSection->hide();
	}
	if (_thirdSection) {
		_thirdSection->hide();
	}
	if (_sideShadow) {
		_sideShadow->hide();
	}
	if (_thirdShadow) {
		_thirdShadow->hide();
	}
	if (_player) {
		_player->setVisible(false);
		_playerHeight = 0;
	}
	if (_callTopBar) {
		_callTopBar->setVisible(false);
		_callTopBarHeight = 0;
	}
}

void MainWidget::showAll() {
	if (cPasswordRecovered()) {
		cSetPasswordRecovered(false);
		_controller->show(Ui::MakeInformBox(
			tr::lng_cloud_password_updated()));
	}
	if (isOneColumn()) {
		if (_sideShadow) {
			_sideShadow->hide();
		}
		if (_hider) {
			_hider->hide();
		}
		if (_mainSection) {
			_mainSection->show();
		} else if (_history->peer()) {
			_history->show();
			_history->updateControlsGeometry();
		} else {
			Assert(_dialogs != nullptr);
			showFirstColumn(Window::SlideDirection::FromLeft, {});
			_history->hide();
		}
		if (_dialogs && isMainSectionShown()) {
			firstColumn()->hide();
		}
	} else {
		if (_sideShadow) {
			_sideShadow->show();
		}
		if (_hider) {
			_hider->show();
		}
		if (_dialogs) {
			showFirstColumn(Window::SlideDirection::FromLeft, {});
		}
		if (_mainSection) {
			_mainSection->show();
		} else {
			_history->show();
			_history->updateControlsGeometry();
		}
		if (_thirdSection) {
			_thirdSection->show();
		}
		if (_thirdShadow) {
			_thirdShadow->show();
		}
	}
	if (_player) {
		_player->setVisible(true);
		_playerHeight = _player->contentHeight();
	}
	if (_callTopBar) {
		_callTopBar->setVisible(true);

		// show() could've send pending resize event that would update
		// the height value and destroy the top bar if it was hiding.
		if (_callTopBar) {
			_callTopBarHeight = _callTopBar->height();
		}
	}
	updateControlsGeometry();
	floatPlayerCheckVisibility();

	_controller->widget()->checkActivation();
}

void MainWidget::resizeEvent(QResizeEvent *e) {
	updateControlsGeometry();
}

void MainWidget::updateMainSectionShown() {
	_controller->setMainSectionShown(_mainSection || _history->peer());
}

void MainWidget::updateControlsGeometry() {
	if (!width()) {
		return;
	}
	updateWindowAdaptiveLayout();
	if (_dialogs) {
		const auto nochat = !_controller->mainSectionShown();
		if (_controller->columns().dialogsWidthRatio(nochat) > 0) {
			_a_dialogsWidth.stop();
		}
		if (!_a_dialogsWidth.animating()) {
			_dialogs->stopWidthAnimation();
		}
	}
	if (isThreeColumn()) {
		if (!_thirdSection
			&& !_controller->takeThirdSectionFromLayer()) {
			auto params = Window::SectionShow(
				Window::SectionShow::Way::ClearStack,
				anim::type::instant,
				anim::activation::background);
			const auto active = _controller->activeChatCurrent();
			if (const auto thread = active.thread()) {
				if (_controller->columns().tabbedSelectorSectionEnabled()) {
					if (_mainSection) {
						_mainSection->pushTabbedSelectorToThirdSection(
							thread,
							params);
					} else {
						_history->pushTabbedSelectorToThirdSection(
							thread,
							params);
					}
				} else if (_controller->columns().thirdSectionInfoEnabled()) {
					_controller->showSection(
						(thread->asTopic()
							? std::make_shared<Info::Memento>(
								thread->asTopic())
							: thread->asSublist()
							? std::make_shared<Info::Memento>(
								thread->asSublist())
							: Info::Memento::Default(
								thread->asHistory()->peer)),
						params.withThirdColumn());
				}
			}
		}
	} else {
		destroyThirdSection();
		_thirdShadow.destroy();
	}
	const auto mainSectionTop = getMainSectionTop();
	auto dialogsWidth = _dialogs
		? int(base::SafeRound(_a_dialogsWidth.value(_dialogsWidth)))
		: isOneColumn()
		? width()
		: 0;
	if (isOneColumn()) {
		if (_callTopBar) {
			_callTopBar->resizeToWidth(dialogsWidth);
			_callTopBar->moveToLeft(0, 0);
		}
		if (_exportTopBar) {
			_exportTopBar->resizeToWidth(dialogsWidth);
			_exportTopBar->moveToLeft(0, _callTopBarHeight);
		}
		if (_player) {
			_player->resizeToWidth(dialogsWidth);
			_player->moveToLeft(0, _callTopBarHeight + _exportTopBarHeight);
		}
		const auto mainSectionGeometry = QRect(
			0,
			mainSectionTop,
			dialogsWidth,
			height() - mainSectionTop);
		if (_dialogs) {
			_dialogs->setGeometryWithTopMoved(
				mainSectionGeometry,
				_contentScrollAddToY);
		}
		if (_firstSection) {
			_firstSection->setGeometryWithTopMoved(
				mainSectionGeometry,
				_contentScrollAddToY);
		}
		_history->setGeometryWithTopMoved(
			mainSectionGeometry,
			_contentScrollAddToY);
		if (_hider) _hider->setGeometry(0, 0, dialogsWidth, height());
	} else {
		auto thirdSectionWidth = _thirdSection ? _thirdColumnWidth : 0;
		if (_thirdSection) {
			auto thirdSectionTop = getThirdSectionTop();
			_thirdSection->setGeometry(
				width() - thirdSectionWidth,
				thirdSectionTop,
				thirdSectionWidth,
				height() - thirdSectionTop);
		}
		const auto shadowTop = _controller->window().verticalShadowTop();
		const auto shadowHeight = height() - shadowTop;
		if (_dialogs) {
			accumulate_min(
				dialogsWidth,
				width() - st::columnMinimalWidthMain);
			_dialogs->setGeometryToLeft(0, 0, dialogsWidth, height());
		}
		if (_firstSection) {
			_firstSection->setGeometryToLeft(0, 0, dialogsWidth, height());
		}
		if (_sideShadow) {
			_sideShadow->setGeometryToLeft(
				dialogsWidth,
				shadowTop,
				st::lineWidth,
				shadowHeight);
		}
		if (_thirdShadow) {
			_thirdShadow->setGeometryToLeft(
				width() - thirdSectionWidth - st::lineWidth,
				shadowTop,
				st::lineWidth,
				shadowHeight);
		}
		const auto mainSectionWidth = width()
			- dialogsWidth
			- thirdSectionWidth;
		if (_callTopBar) {
			_callTopBar->resizeToWidth(mainSectionWidth);
			_callTopBar->moveToLeft(dialogsWidth, 0);
		}
		if (_exportTopBar) {
			_exportTopBar->resizeToWidth(mainSectionWidth);
			_exportTopBar->moveToLeft(dialogsWidth, _callTopBarHeight);
		}
		if (_player) {
			_player->resizeToWidth(mainSectionWidth);
			_player->moveToLeft(
				dialogsWidth,
				_callTopBarHeight + _exportTopBarHeight);
		}
		_history->setGeometryWithTopMoved(QRect(
			dialogsWidth,
			mainSectionTop,
			mainSectionWidth,
			height() - mainSectionTop
		), _contentScrollAddToY);
		if (_hider) {
			_hider->setGeometryToLeft(
				dialogsWidth,
				0,
				mainSectionWidth,
				height());
		}
	}
	if (_mainSection) {
		const auto mainSectionGeometry = QRect(
			_history->x(),
			mainSectionTop,
			_history->width(),
			height() - mainSectionTop);
		_mainSection->setGeometryWithTopMoved(
			mainSectionGeometry,
			_contentScrollAddToY);
	}
	refreshResizeAreas();
	if (_player) {
		_player->entity()->updateDropdownsGeometry();
	}
	updateMediaPlaylistPosition(_playerPlaylist->x());
	_contentScrollAddToY = 0;

	floatPlayerUpdatePositions();
}

void MainWidget::destroyThirdSection() {
	if (const auto strong = _thirdSection.data()) {
		if (Ui::InFocusChain(strong)) {
			setFocus();
		}
	}
	_thirdSection.destroy();
}

void MainWidget::refreshResizeAreas() {
	if (!isOneColumn() && _dialogs) {
		ensureFirstColumnResizeAreaCreated();
		_firstColumnResizeArea->setGeometryToLeft(
			_history->x(),
			0,
			st::historyResizeWidth,
			height());
	} else if (_firstColumnResizeArea) {
		_firstColumnResizeArea.destroy();
	}

	if (isThreeColumn() && _thirdSection) {
		ensureThirdColumnResizeAreaCreated();
		_thirdColumnResizeArea->setGeometryToLeft(
			_thirdSection->x(),
			0,
			st::historyResizeWidth,
			height());
	} else if (_thirdColumnResizeArea) {
		_thirdColumnResizeArea.destroy();
	}
}

template <typename MoveCallback, typename FinishCallback>
void MainWidget::createResizeArea(
		object_ptr<Ui::ResizeArea> &area,
		MoveCallback &&moveCallback,
		FinishCallback &&finishCallback) {
	area.create(this);
	area->show();
	area->addMoveLeftCallback(
		std::forward<MoveCallback>(moveCallback));
	area->addMoveFinishedCallback(
		std::forward<FinishCallback>(finishCallback));
	orderWidgets();
}

void MainWidget::ensureFirstColumnResizeAreaCreated() {
	Expects(_dialogs != nullptr);

	if (_firstColumnResizeArea) {
		return;
	}
	auto moveLeftCallback = [=](int globalLeft) {
		const auto newWidth = globalLeft - mapToGlobal(QPoint(0, 0)).x();
		const auto newRatio = (newWidth < st::columnMinimalWidthLeft / 2)
			? 0.
			: float64(newWidth) / width();
		const auto nochat = !_controller->mainSectionShown();
		_controller->columns().updateDialogsWidthRatio(newRatio, nochat);
	};
	auto moveFinishedCallback = [=] {
		if (isOneColumn()) {
			return;
		}
		const auto nochat = !_controller->mainSectionShown();
		if (_controller->columns().dialogsWidthRatio(nochat) > 0) {
			_controller->columns().updateDialogsWidthRatio(
				float64(_dialogsWidth) / width(),
				nochat);
		}
		Core::App().saveSettingsDelayed();
	};
	createResizeArea(
		_firstColumnResizeArea,
		std::move(moveLeftCallback),
		std::move(moveFinishedCallback));
}

void MainWidget::ensureThirdColumnResizeAreaCreated() {
	if (_thirdColumnResizeArea) {
		return;
	}
	auto moveLeftCallback = [=](int globalLeft) {
		auto newWidth = mapToGlobal(QPoint(width(), 0)).x() - globalLeft;
		_controller->columns().setThirdColumnWidth(newWidth);
	};
	auto moveFinishedCallback = [=] {
		if (!isThreeColumn() || !_thirdSection) {
			return;
		}
		_controller->columns().setThirdColumnWidth(std::clamp(
			_controller->columns().thirdColumnWidth(),
			st::columnMinimalWidthThird,
			st::columnMaximalWidthThird));
		Core::App().saveSettingsDelayed();
	};
	createResizeArea(
		_thirdColumnResizeArea,
		std::move(moveLeftCallback),
		std::move(moveFinishedCallback));
}

void MainWidget::updateDialogsWidthAnimated() {
	const auto nochat = !_controller->mainSectionShown();
	if (!_dialogs || _controller->columns().dialogsWidthRatio(nochat) > 0) {
		return;
	}
	auto dialogsWidth = _dialogsWidth;
	updateWindowAdaptiveLayout();
	if (_controller->columns().dialogsWidthRatio(nochat) == 0.
		&& (_dialogsWidth != dialogsWidth
			|| _a_dialogsWidth.animating())) {
		_dialogs->startWidthAnimation();
		_a_dialogsWidth.start(
			[this] { updateControlsGeometry(); },
			dialogsWidth,
			_dialogsWidth,
			st::dialogsWidthDuration,
			anim::easeOutCirc);
		updateControlsGeometry();
	}
}

Window::AbstractSectionWidget *MainWidget::chatColumn() const {
	if (_mainSection) {
		return _mainSection.data();
	}
	return _history->peer() ? _history.get() : nullptr;
}

Window::AbstractSectionWidget *MainWidget::firstColumn() const {
	if (_firstSection) {
		return _firstSection.data();
	}
	return _dialogs.get();
}

void MainWidget::showFirstColumn(
		Window::SlideDirection direction,
		const Window::SectionSlideParams &params) {
	const auto reveal = [&](auto &&widget) {
		if (params) {
			widget->showAnimated(direction, params);
		} else {
			widget->showFast();
		}
	};
	if (_firstSection) {
		reveal(_firstSection);
	} else {
		reveal(_dialogs);
	}
}

bool MainWidget::saveThirdSectionToStackBack() const {
	return !_stack.empty()
		&& _thirdSection != nullptr
		&& _stack.back()->thirdSectionWeak() == _thirdSection.data();
}

auto MainWidget::thirdSectionForCurrentMainSection(
	Dialogs::Key key)
-> std::shared_ptr<Window::SectionMemento> {
	if (_thirdSectionFromStack) {
		return std::move(_thirdSectionFromStack);
	} else if (const auto topic = key.topic()) {
		return std::make_shared<Info::Memento>(topic);
	} else if (const auto sublist = key.sublist()
		; sublist && sublist->parentChat()) {
		return std::make_shared<Info::Memento>(sublist);
	} else if (const auto peer = key.peer()) {
		return Info::Memento::Default(peer);
	} else if (const auto sublist = key.sublist()) {
		return Info::Memento::Default(sublist->owningHistory()->peer);
	}
	Unexpected("Key in MainWidget::thirdSectionForCurrentMainSection().");
}

void MainWidget::updateThirdColumnToCurrentChat(
		Dialogs::Key key,
		bool canWrite) {
	auto saveOldThirdSection = [&] {
		if (saveThirdSectionToStackBack()) {
			_stack.back()->setThirdSectionMemento(
				_thirdSection->createMemento());
			destroyThirdSection();
		}
	};
	auto &columns = _controller->columns();
	auto params = Window::SectionShow(
		Window::SectionShow::Way::ClearStack,
		anim::type::instant,
		anim::activation::background);
	auto switchInfoFast = [&] {
		saveOldThirdSection();

		//
		// Like in _controller->showPeerInfo()
		//
		if (isThreeColumn()
			&& !columns.thirdSectionInfoEnabled()) {
			columns.setThirdSectionInfoEnabled(true);
			Core::App().saveSettingsDelayed();
		}

		_controller->showSection(
			thirdSectionForCurrentMainSection(key),
			params.withThirdColumn());
	};
	auto switchTabbedFast = [&](not_null<Data::Thread*> thread) {
		saveOldThirdSection();
		return _mainSection
			? _mainSection->pushTabbedSelectorToThirdSection(thread, params)
			: _history->pushTabbedSelectorToThirdSection(thread, params);
	};
	if (isThreeColumn()
		&& columns.tabbedSelectorSectionEnabled()
		&& key) {
		if (!canWrite) {
			switchInfoFast();
			columns.setTabbedSelectorSectionEnabled(true);
			columns.setTabbedReplacedWithInfo(true);
		} else if (columns.tabbedReplacedWithInfo()
			&& key.thread()
			&& switchTabbedFast(key.thread())) {
			columns.setTabbedReplacedWithInfo(false);
		}
	} else {
		columns.setTabbedReplacedWithInfo(false);
		if (!key) {
			if (_thirdSection) {
				destroyThirdSection();
				_thirdShadow.destroy();
				updateControlsGeometry();
			}
		} else if (isThreeColumn()
			&& columns.thirdSectionInfoEnabled()) {
			switchInfoFast();
		}
	}
}

void MainWidget::updateMediaPlaylistPosition(int x) {
	if (_player) {
		auto playlistLeft = x;
		auto playlistWidth = _playerPlaylist->width();
		auto playlistTop = _player->y() + _player->height();
		auto rightEdge = width();
		if (playlistLeft + playlistWidth > rightEdge) {
			playlistLeft = rightEdge - playlistWidth;
		} else if (playlistLeft < 0) {
			playlistLeft = 0;
		}
		_playerPlaylist->move(playlistLeft, playlistTop);
	}
}

void MainWidget::returnTabbedSelector() {
	if (!_mainSection || !_mainSection->returnTabbedSelector()) {
		_history->returnTabbedSelector();
	}
}

bool MainWidget::relevantForDialogsFocus(not_null<QWidget*> widget) const {
	if (!_dialogs || widget->window() != window()) {
		return false;
	}
	while (true) {
		if (widget.get() == this) {
			return true;
		}
		const auto parent = widget->parentWidget();
		if (!parent) {
			return false;
		}
		widget = parent;
	}
	Unexpected("Should never be here.");
}

bool MainWidget::eventFilter(QObject *o, QEvent *e) {
	const auto widget = o->isWidgetType()
		? static_cast<QWidget*>(o)
		: nullptr;
	if (e->type() == QEvent::FocusIn) {
		if (widget && relevantForDialogsFocus(widget)) {
			_dialogs->updateHasFocus(widget);
		} else if (widget == window()) {
			crl::on_main(this, [=] {
				_controller->widget()->setInnerFocus();
			});
		}
	} else if (e->type() == QEvent::MouseButtonPress) {
		if (widget && (widget->window() == window())) {
			const auto event = static_cast<QMouseEvent*>(e);
			if (event->button() == Qt::BackButton) {
				const auto fromFirstSection = _firstSection
					&& (widget == _firstSection.data()
						|| _firstSection->isAncestorOf(widget)
						|| (!_firstSection->isHidden()
							&& (windowId().type
								== Window::SeparateType::News)));
				if (!Core::App().hideMediaView()
					&& !_controller->window().closeLayerByBackButton()) {
					if (fromFirstSection) {
						if (!_firstSection->showBackInternal()) {
							closeFirstSection(anim::type::normal);
						}
					} else if (!_dialogs
						|| _dialogs->isHidden()
						|| !_dialogs->cancelSearchByMouseBack()) {
						handleHistoryBack();
					}
				}
				return true;
			}
		}
	} else if (e->type() == QEvent::Wheel) {
		if (widget && (widget->window() == window())) {
			if (const auto result = floatPlayerFilterWheelEvent(o, e)) {
				return *result;
			}
		}
	}
	return RpWidget::eventFilter(o, e);
}

void MainWidget::handleAdaptiveLayoutUpdate() {
	showAll();
	if (_sideShadow) {
		_sideShadow->setVisible(!isOneColumn());
	}
	if (_player) {
		_player->updateAdaptiveLayout();
	}
}

void MainWidget::handleHistoryBack() {
	if (_mainSection && _mainSection->showBackInternal()) {
		return;
	} else if (_firstSection) {
		_controller->showBackFromStack();
		if (_firstSection && !_firstSection->isHidden()) {
			_firstSection->setInnerFocus();
		}
		return;
	}
	const auto openedFolder = _controller->openedFolder().current();
	const auto openedForum = _controller->shownForum().current();
	const auto rootPeer = !_stack.empty()
		? _stack.front()->peer()
		: _history->peer()
		? _history->peer()
		: _mainSection
		? _mainSection->activeChat().key.peer()
		: nullptr;
	const auto rootHistory = rootPeer
		? rootPeer->owner().historyLoaded(rootPeer)
		: nullptr;
	const auto rootFolder = rootHistory ? rootHistory->folder() : nullptr;
	if (openedForum
		&& _stack.empty()
		&& (!rootPeer || rootPeer->forum() != openedForum)) {
		_controller->closeForum();
	} else if (!openedFolder
		|| (rootFolder == openedFolder)
		|| (!_dialogs || _dialogs->isHidden())) {
		_controller->showBackFromStack();
		if (_dialogs) {
			_dialogs->setInnerFocus();
		}
	} else {
		_controller->closeFolder();
	}
}

void MainWidget::updateWindowAdaptiveLayout() {
	const auto nochat = !_controller->mainSectionShown();

	auto layout = _controller->computeColumnLayout();
	auto dialogsWidthRatio = _controller->columns().dialogsWidthRatio(nochat);

	// Check if we are in a single-column layout in a wide enough window
	// for the normal layout. If so, switch to the normal layout.
	if (layout.windowLayout == Window::Adaptive::WindowLayout::OneColumn) {
		auto chatWidth = layout.chatWidth;
		//if (session().settings().tabbedSelectorSectionEnabled()
		//	&& chatWidth >= _history->minimalWidthForTabbedSelectorSection()) {
		//	chatWidth -= _history->tabbedSelectorSectionWidth();
		//}
		auto minimalNormalWidth = st::columnMinimalWidthLeft
			+ st::columnMinimalWidthMain;
		if (chatWidth >= minimalNormalWidth) {
			// Switch layout back to normal in a wide enough window.
			layout.windowLayout = Window::Adaptive::WindowLayout::Normal;
			layout.dialogsWidth = st::columnMinimalWidthLeft;
			layout.chatWidth = layout.bodyWidth - layout.dialogsWidth;
			dialogsWidthRatio = float64(layout.dialogsWidth) / layout.bodyWidth;
		}
	}

	// Check if we are going to create the third column and shrink the
	// dialogs widget to provide a wide enough chat history column.
	// Don't shrink the column on the first call, when window is inited.
	if (layout.windowLayout == Window::Adaptive::WindowLayout::ThreeColumn
		&& _controller->widget()->positionInited()) {
		//auto chatWidth = layout.chatWidth;
		//if (_history->willSwitchToTabbedSelectorWithWidth(chatWidth)) {
		//	auto thirdColumnWidth = _history->tabbedSelectorSectionWidth();
		//	auto twoColumnsWidth = (layout.bodyWidth - thirdColumnWidth);
		//	auto sameRatioChatWidth = twoColumnsWidth - qRound(dialogsWidthRatio * twoColumnsWidth);
		//	auto desiredChatWidth = qMax(sameRatioChatWidth, HistoryView::WideChatWidth());
		//	chatWidth -= thirdColumnWidth;
		//	auto extendChatBy = desiredChatWidth - chatWidth;
		//	accumulate_min(extendChatBy, layout.dialogsWidth - st::columnMinimalWidthLeft);
		//	if (extendChatBy > 0) {
		//		layout.dialogsWidth -= extendChatBy;
		//		layout.chatWidth += extendChatBy;
		//		dialogsWidthRatio = float64(layout.dialogsWidth) / layout.bodyWidth;
		//	}
		//}
	}

	_controller->columns().updateDialogsWidthRatio(dialogsWidthRatio, nochat);

	auto useSmallColumnWidth = !isOneColumn()
		&& !dialogsWidthRatio
		&& !_controller->chatsForceDisplayWide()
		&& !_firstSection;
	_dialogsWidth = !_dialogs
		? 0
		: useSmallColumnWidth
		? _controller->dialogsSmallColumnWidth()
		: layout.dialogsWidth;
	_thirdColumnWidth = layout.thirdWidth;
	_controller->adaptive().setWindowLayout(layout.windowLayout);
}

int MainWidget::backgroundFromY() const {
	return -getMainSectionTop();
}

bool MainWidget::contentOverlapped(const QRect &globalRect) {
	return _history->contentOverlapped(globalRect)
		|| (_mainSection && _mainSection->contentOverlapped(globalRect))
		/*|| _playerPlaylist->overlaps(globalRect)*/;
}

void MainWidget::activate() {
	if (_showAnimation) {
		return;
	}
	if (_firstSection && Ui::InFocusChain(_firstSection.data())) {
		_firstSection->setInnerFocus();
	} else if (_mainSection) {
		_mainSection->setInnerFocus();
	} else if (_hider) {
		Assert(_dialogs != nullptr);
		_dialogs->setInnerFocus();
	} else if (!_controller->isLayerShown()) {
		// A window without a chats list can be empty while its topic loads.
		if (_history->peer()) {
			_history->activate();
		} else if (_firstSection) {
			_firstSection->setInnerFocus();
		} else if (_dialogs) {
			_dialogs->setInnerFocus();
		}
	}
	_controller->widget()->fixOrder();
}

void MainWidget::handleStartFiles(QStringList paths) {
	if (!paths.isEmpty()) {
		const auto chosen = [=](not_null<Data::Thread*> thread) {
			return sendPaths(thread, paths);
		};
		Window::ShowChooseRecipientBox(_controller, chosen);
	}
}

bool MainWidget::animatingShow() const {
	return _showAnimation != nullptr;
}

bool MainWidget::isOneColumn() const {
	return _controller->adaptive().isOneColumn();
}

bool MainWidget::isNormalColumn() const {
	return _controller->adaptive().isNormal();
}

bool MainWidget::isThreeColumn() const {
	return _controller->adaptive().isThreeColumn();
}
