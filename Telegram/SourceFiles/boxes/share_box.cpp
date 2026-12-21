/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/share_box.h"

#include "api/api_premium.h"
#include "api/api_sending.h"
#include "apiwrap.h"
#include "base/call_delayed.h"
#include "base/qthelp_url.h"
#include "base/random.h"
#include "boxes/peer_list_controllers.h"
#include "boxes/share_community_cells.h"
#include "boxes/share_topic_grid.h"
#include "chat_helpers/emoji_suggestions_widget.h"
#include "chat_helpers/message_field.h"
#include "chat_helpers/share_message_phrase_factory.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/ui_integration.h"
#include "data/business/data_shortcut_messages.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat_filters.h"
#include "data/data_community.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_game.h"
#include "data/data_histories.h"
#include "data/data_peer_values.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "history/view/controls/history_view_forward_panel.h"
#include "history/view/history_view_context_menu.h" // CopyPostLink.
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_icon.h"
#include "main/main_session.h"
#include "media/stories/media_stories_post.h"
#include "menu/menu_check_item.h"
#include "menu/menu_send.h"
#include "secret_chats/secret_chats_forward.h"
#include "settings/sections/settings_premium.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "storage/storage_media_prepare.h"
#include "ui/boxes/confirm_box.h"
#include "ui/boxes/peer_qr_box.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/text/text_options.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/chat_filters_tabs_strip.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/multi_select.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_calls.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_share_box.h"

#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>

namespace {
constexpr auto kStoryRepostLottieStartDelay = crl::time(450);

struct DestinationRequest {
	not_null<PeerData*> peer;
	Fn<QPoint()> globalAnchor;
	Fn<void(not_null<Data::Thread*>)> chosen;
};

[[nodiscard]] bool IsCommunity(not_null<PeerData*> peer) {
	const auto channel = peer->asChannel();
	return channel && channel->isCommunity();
}

} // namespace

class ShareBox::Inner final : public Ui::RpWidget {
public:
	Inner(
		QWidget *parent,
		const Descriptor &descriptor,
		std::shared_ptr<Ui::Show> show);

	void setPeerSelectedChangedCallback(
		Fn<void(not_null<Data::Thread*> thread, bool selected)> callback);
	Fn<void(DestinationRequest)> showTopics;
	QPointer<ShareTopicGrid> topicGrid;
	[[nodiscard]] QRect cellRect(int index) const;
	[[nodiscard]] Data::Thread *selectionFor(not_null<PeerData*> peer) const;
	void peerUnselected(not_null<PeerData*> peer);

	[[nodiscard]] std::vector<not_null<Data::Thread*>> selected() const;
	[[nodiscard]] bool hasSelected() const;

	void peopleReceived(
		const QString &query,
		const QVector<MTPPeer> &my,
		const QVector<MTPPeer> &people);

	void activateSkipRow(int direction);
	void activateSkipColumn(int direction);
	void activateSkipPage(int pageHeight, int direction);
	void updateFilter(QString filter = QString());
	[[nodiscard]] bool isFilterEmpty() const;
	void selectActive();

	rpl::producer<Ui::ScrollToRequest> scrollToRequests() const;
	rpl::producer<> searchRequests() const;

	void applyChatFilter(FilterId id);

protected:
	void visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) override;

	void paintEvent(QPaintEvent *e) override;
	void enterEventHook(QEnterEvent *e) override;
	void leaveEventHook(QEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	struct Chat {
		Chat(
			not_null<History*> history,
			const style::PeerListItem &st,
			Fn<void()> updateCallback);

		not_null<History*> history;
		not_null<PeerData*> peer;
		Data::ForumTopic *topic = nullptr;
		Data::SavedSublist *sublist = nullptr;
		rpl::lifetime topicLifetime;
		rpl::lifetime sublistLifetime;
		Ui::RoundImageCheckbox checkbox;
		Ui::Text::String name;
		Ui::Animations::Simple nameActive;
		Api::MessageMoneyRestriction restriction;
		RestrictionBadgeCache badgeCache;
	};

	void invalidateCache();
	bool showLockedError(not_null<Chat*> chat);
	void refreshRestrictedRows();

	[[nodiscard]] int displayedChatsCount() const;
	[[nodiscard]] not_null<Data::Thread*> chatThread(
		not_null<Chat*> chat) const;

	[[nodiscard]] bool hasStoryRepost() const {
		return _hasStoryRepost
			&& _chatsIndexed.get() == _defaultChatsIndexed.get()
			&& _filter.isEmpty();
	}
	[[nodiscard]] QRect storyRepostRect() const;
	void paintStoryRepost(QPainter &p);

	void paintChat(QPainter &p, not_null<Chat*> chat, int index);
	void updateChat(not_null<PeerData*> peer);
	void updateChatName(not_null<Chat*> chat);
	void initChatRestriction(not_null<Chat*> chat);
	void repaintChat(not_null<PeerData*> peer);
	int chatIndex(not_null<PeerData*> peer) const;
	void repaintChatAtIndex(int index);
	Chat *getChatAtIndex(int index);

	void loadProfilePhotos();
	void preloadUserpic(not_null<Dialogs::Entry*> entry);
	void changeCheckState(Chat *chat);
	[[nodiscard]] DestinationRequest destinationRequest(
		not_null<PeerData*> peer);
	void chooseMonoforumSublist(not_null<Data::SavedMessages*> monoforum);
	enum class ChangeStateWay {
		Default,
		SkipCallback,
	};
	void changePeerCheckState(
		not_null<Chat*> chat,
		bool checked,
		ChangeStateWay useCallback = ChangeStateWay::Default);

	not_null<Chat*> getChat(not_null<Dialogs::Row*> row);
	not_null<Chat*> getChat(not_null<History*> history);
	void setActive(int active);
	void updateUpon(const QPoint &pos);
	[[nodiscard]] int restingIndexAt(QPoint pos) const;
	[[nodiscard]] std::pair<int, int> cellsInside(QRect r) const;

	void refresh();

	const Descriptor &_descriptor;
	const std::shared_ptr<Ui::Show> _show;
	const style::PeerList &_st;

	float64 _columnSkip = 0.;
	float64 _rowWidthReal = 0.;
	int _rowsLeft = 0;
	int _rowsTop = 0;
	int _rowWidth = 0;
	int _rowHeight = 0;
	int _columnCount = 4;
	int _active = -1;
	int _upon = -1;
	int _visibleTop = 0;

	std::unique_ptr<Dialogs::IndexedList> _defaultChatsIndexed;
	std::unique_ptr<Dialogs::IndexedList> _customChatsIndexed;
	not_null<Dialogs::IndexedList*> _chatsIndexed;
	QString _filter;
	std::vector<not_null<Dialogs::Row*>> _filtered;

	std::map<not_null<PeerData*>, std::unique_ptr<Chat>> _dataMap;
	std::vector<not_null<Data::Thread*>> _selected;
	base::flat_map<PeerId, Ui::PeerUserpicView> _memberAvatars;
	Ui::CommunityUserpicEffect _communityUserpic;

	Fn<void(not_null<Data::Thread*>, bool)> _peerSelectedChangedCallback;
	bool _hasStoryRepost = false;
	Ui::Text::String _storyRepostName;
	std::unique_ptr<Lottie::Icon> _storyRepostLottie;

	bool _searching = false;
	QString _lastQuery;
	std::vector<PeerData*> _byUsernameFiltered;
	std::vector<std::unique_ptr<Chat>> d_byUsernameFiltered;

	rpl::event_stream<Ui::ScrollToRequest> _scrollToRequests;
	rpl::event_stream<> _searchRequests;

};

ShareBox::ShareBox(QWidget*, Descriptor &&descriptor)
: _descriptor(std::move(descriptor))
, _api(&_descriptor.session->mtp())
, _select(
	this,
	(_descriptor.st.multiSelect
		? *_descriptor.st.multiSelect
		: st::defaultMultiSelect),
	tr::lng_participant_filter())
, _comment(
	this,
	object_ptr<Ui::InputField>(
		this,
		(_descriptor.st.comment
			? *_descriptor.st.comment
			: st::shareComment),
		Ui::InputField::Mode::MultiLine,
		tr::lng_photos_comment()),
	st::shareCommentPadding)
, _bottomWidget(std::move(_descriptor.bottomWidget))
, _copyLinkText(_descriptor.copyLinkText
	? std::move(_descriptor.copyLinkText)
	: tr::lng_share_copy_link())
, _searchTimer([=] { searchByUsername(); }) {
	if (_bottomWidget) {
		_bottomWidget->setParent(this);
		_bottomWidget->resizeToWidth(st::boxWideWidth);
		_bottomWidget->show();
	}
}

void ShareBox::prepareCommentField() {
	_comment->hide(anim::type::instant);

	rpl::combine(
		heightValue(),
		_comment->heightValue(),
		(_bottomWidget
			? _bottomWidget->heightValue()
			: (rpl::single(0) | rpl::type_erased))
	) | rpl::on_next([=](int height, int comment, int bottom) {
		_comment->moveToLeft(0, height - bottom - comment);
		if (_bottomWidget) {
			_bottomWidget->moveToLeft(0, height - bottom);
		}
	}, _comment->lifetime());

	const auto field = _comment->entity();

	field->submits(
	) | rpl::on_next([=] {
		submit({});
	}, field->lifetime());

	if (const auto show = uiShow(); show->valid()) {
		InitMessageFieldHandlers({
			.session = _descriptor.session,
			.show = Main::MakeSessionShow(show, _descriptor.session),
			.field = field,
			.fieldStyle = _descriptor.st.label,
		});
	}
	field->setSubmitSettings(Core::App().settings().sendSubmitWay());

	field->changes() | rpl::on_next([=] {
		if (!field->getLastText().isEmpty()) {
			setCloseByOutsideClick(false);
		} else if (_inner->selected().empty()) {
			setCloseByOutsideClick(true);
		}
		computeStarsCount();
	}, field->lifetime());

	Ui::SendPendingMoveResizeEvents(_comment);
	if (_bottomWidget) {
		Ui::SendPendingMoveResizeEvents(_bottomWidget);
	}
}

void ShareBox::prepare() {
	prepareCommentField();

	_select->resizeToWidth(st::boxWideWidth);
	Ui::SendPendingMoveResizeEvents(_select);

	auto title = rpl::combine(
		_descriptor.titleOverride
			? std::move(_descriptor.titleOverride)
			: tr::lng_share_title(),
		_destinationTitle.value(),
		[](QString title, QString nested) {
			return nested.isEmpty() ? title : nested;
		});
	setTitle(std::move(title));

	_inner = setInnerWidget(
		object_ptr<Inner>(this, _descriptor, uiShow()),
		getTopScrollSkip(),
		getBottomScrollSkip());

	_inner->showTopics = [=](DestinationRequest request) {
		if (_topics) {
			return;
		}
		if (_inner->topicGrid) {
			_inner->topicGrid->finishClose();
		}
		const auto &[peer, anchor, chosen] = request;
		const auto originalTop = scrollTop();
		_recipientQuery = _select->getQuery();
		_topics = Ui::CreateChild<ShareTopicGrid>(
			this,
			peer,
			_descriptor.filterCallback,
			[=](QString query) { _select->setQuery(query); },
			[=](QString title) { _destinationTitle = std::move(title); },
			[=](not_null<PeerData*> peer) {
				return _inner->selectionFor(peer);
			},
			!_recipientQuery.isEmpty(),
			[=](not_null<Data::Thread*> thread) {
				chosen(thread);
				if (!IsCommunity(peer) || !_recipientQuery.isEmpty()) {
					_recipientQuery.clear();
					applyFilterUpdate({});
				}
			},
			[=] {
				_topics = nullptr;
				_destinationTitle = QString();
				_select->setQuery(_recipientQuery);
				updateScrollSkips();
				if (IsCommunity(peer)) {
					scrollToY(originalTop);
				}
				createButtons();
				setInnerFocus();
			});
		_inner->topicGrid = _topics;
		_select->clearQuery();
		updateScrollSkips();
		createButtons();
		const auto transitionAnchor = [=] {
			if (IsCommunity(peer)) {
				scrollToY(originalTop);
			}
			return anchor();
		};
		_topics->open(transitionAnchor, [=] { _inner->update(); });
		_select->setInnerFocus();
	};

	createButtons();

	setDimensions(st::boxWideWidth, st::boxMaxListHeight);

	_select->setQueryChangedCallback([=](const QString &query) {
		if (_topics) {
			_topics->filter(query);
			return;
		}
		applyFilterUpdate(query);
		if (_chatsFilters) {
			updateScrollSkips();
			scrollToY(0);
		}
	});
	_select->setItemRemovedCallback([=](uint64 itemId) {
		if (const auto peer = _descriptor.session->data().peerLoaded(PeerId(itemId))) {
			_inner->peerUnselected(peer);
			selectedChanged();
			update();
		}
	});
	_select->setResizedCallback([=] { updateScrollSkips(); });
	_select->setSubmittedCallback([=](Qt::KeyboardModifiers modifiers) {
		if (_topics) {
			_topics->choose();
		} else if (modifiers.testFlag(Qt::ControlModifier)
			|| modifiers.testFlag(Qt::MetaModifier)) {
			submit({});
		} else {
			_inner->selectActive();
		}
	});
	rpl::combine(
		_comment->heightValue(),
		(_bottomWidget
			? _bottomWidget->heightValue()
			: rpl::single(0) | rpl::type_erased)
	) | rpl::on_next([=] {
		updateScrollSkips();
	}, _comment->lifetime());

	_inner->searchRequests(
	) | rpl::on_next([=] {
		needSearchByUsername();
	}, _inner->lifetime());

	_inner->scrollToRequests(
	) | rpl::on_next([=](const Ui::ScrollToRequest &request) {
		scrollTo(request);
	}, _inner->lifetime());

	_inner->setPeerSelectedChangedCallback([=](
			not_null<Data::Thread*> thread,
			bool checked) {
		innerSelectedChanged(thread, checked);
		if (checked) {
			setCloseByOutsideClick(false);
		} else if (_inner->selected().empty()
			&& _comment->entity()->getLastText().isEmpty()) {
			setCloseByOutsideClick(true);
		}
	});

	_descriptor.session->changes().peerUpdates(
		Data::PeerUpdate::Flag::StarsPerMessage
	) | rpl::on_next([=] {
		computeStarsCount();
	}, lifetime());

	Ui::Emoji::SuggestionsController::Init(
		getDelegate()->outerContainer(),
		_comment->entity(),
		_descriptor.session,
		{ .suggestCustomEmoji = true });

	_select->raise();

	{
		const auto chatsFilters = AddChatFiltersTabsStrip(
			this,
			_descriptor.session,
			[this](FilterId id) {
				_inner->applyChatFilter(id);
				searchByUsername(true);
				scrollToY(0);
			},
			Window::GifPauseReason::Layer,
			nullptr,
			false,
			true);
		chatsFilters->lower();
		chatsFilters->heightValue() | rpl::on_next([this](int h) {
			updateScrollSkips();
			scrollToY(0);
		}, lifetime());
		_select->heightValue() | rpl::on_next([=](int h) {
			chatsFilters->moveToLeft(0, h);
		}, chatsFilters->lifetime());
		_chatsFilters = chatsFilters;
	}
}

int ShareBox::getTopScrollSkip() const {
	return (_select->isHidden() ? 0 : _select->height())
		+ ((_chatsFilters && _inner && _inner->isFilterEmpty())
			? _chatsFilters->height()
			: 0);
}

int ShareBox::getBottomScrollSkip() const {
	return (_comment->isHidden() ? 0 : _comment->height())
		+ (_bottomWidget ? _bottomWidget->height() : 0);
}

int ShareBox::contentHeight() const {
	return height() - getTopScrollSkip() - getBottomScrollSkip();
}

void ShareBox::updateScrollSkips() {
	setInnerTopSkip(getTopScrollSkip(), true);
	setInnerBottomSkip(getBottomScrollSkip());
	if (const auto grid = _inner ? _inner->topicGrid.data() : nullptr) {
		const auto bottom = (!_topics || grid->community())
			? getBottomScrollSkip()
			: 0;
		const auto area = rect().adjusted(0, _select->height(), 0, -bottom);
		grid->setHeaderHeight(getTopScrollSkip() - _select->height());
		grid->setGeometry(area);
	}
}

bool ShareBox::searchByUsername(bool searchCache) {
	auto query = _topics ? _recipientQuery : _select->getQuery();
	if (query.isEmpty()) {
		if (_peopleRequest) {
			_peopleRequest = 0;
		}
		return true;
	}
	if (!query.isEmpty()) {
		if (searchCache) {
			auto i = _peopleCache.constFind(query);
			if (i != _peopleCache.cend()) {
				_peopleQuery = query;
				_peopleRequest = 0;
				peopleDone(i.value(), 0);
				return true;
			}
		} else if (_peopleQuery != query) {
			_peopleQuery = query;
			_peopleFull = false;
			_peopleRequest = _api.request(MTPcontacts_Search(
				MTP_flags(0),
				MTP_string(_peopleQuery),
				MTP_int(SearchPeopleLimit)
			)).done([=](const MTPcontacts_Found &result, mtpRequestId requestId) {
				peopleDone(result, requestId);
			}).fail([=](const MTP::Error &error, mtpRequestId requestId) {
				peopleFail(error, requestId);
			}).send();
			_peopleQueries.insert(_peopleRequest, _peopleQuery);
		}
	}
	return false;
}

void ShareBox::needSearchByUsername() {
	if (!searchByUsername(true)) {
		_searchTimer.callOnce(AutoSearchTimeout);
	}
}

void ShareBox::peopleDone(
		const MTPcontacts_Found &result,
		mtpRequestId requestId) {
	Expects(result.type() == mtpc_contacts_found);

	auto query = _peopleQuery;

	auto i = _peopleQueries.find(requestId);
	if (i != _peopleQueries.cend()) {
		query = i.value();
		_peopleCache[query] = result;
		_peopleQueries.erase(i);
	}

	if (_peopleRequest == requestId) {
		switch (result.type()) {
		case mtpc_contacts_found: {
			const auto &found = result.c_contacts_found();
			_descriptor.session->data().processUsers(found.vusers());
			_descriptor.session->data().processChats(found.vchats());
			_inner->peopleReceived(
				query,
				found.vmy_results().v,
				found.vresults().v);
		} break;
		}

		_peopleRequest = 0;
	}
}

void ShareBox::peopleFail(const MTP::Error &error, mtpRequestId requestId) {
	if (_peopleRequest == requestId) {
		_peopleRequest = 0;
		_peopleFull = true;
	}
}

void ShareBox::setInnerFocus() {
	if (_comment->isHidden()) {
		_select->setInnerFocus();
	} else {
		_comment->entity()->setFocusFast();
	}
}

void ShareBox::resizeEvent(QResizeEvent *e) {
	BoxContent::resizeEvent(e);

	_select->resizeToWidth(width());
	_select->moveToLeft(0, 0);

	updateScrollSkips();

	_inner->resizeToWidth(width());
}

void ShareBox::keyPressEvent(QKeyEvent *e) {
	if (_topics && _topics->handleKey(e->key())) {
		return;
	}
	auto focused = focusWidget();
	if (_select == focused || _select->isAncestorOf(focusWidget())) {
		if (e->key() == Qt::Key_Up) {
			_inner->activateSkipColumn(-1);
		} else if (e->key() == Qt::Key_Down) {
			_inner->activateSkipColumn(1);
		} else if (e->key() == Qt::Key_PageUp) {
			_inner->activateSkipPage(contentHeight(), -1);
		} else if (e->key() == Qt::Key_PageDown) {
			_inner->activateSkipPage(contentHeight(), 1);
		} else {
			BoxContent::keyPressEvent(e);
		}
	} else {
		BoxContent::keyPressEvent(e);
	}
}

SendMenu::Details ShareBox::sendMenuDetails() const {
	const auto selected = _inner->selected();
	if (ranges::any_of(selected, [](const auto thread) {
			return thread->peer()->isSecretChat();
		})) {
		return { .type = SendMenu::Type::SilentOnly };
	}
	const auto hasPaid = [&] {
		for (const auto &thread : selected) {
			if (thread->peer()->starsPerMessageChecked()) {
				return true;
			}
		}
		return false;
	}();
	const auto type = hasPaid
		? SendMenu::Type::SilentOnly
		: ranges::all_of(
			selected | ranges::views::transform(&Data::Thread::peer),
			HistoryView::CanScheduleUntilOnline)
		? SendMenu::Type::ScheduledToUser
		: (selected.size() == 1 && selected.front()->peer()->isSelf())
		? SendMenu::Type::Reminder
		: SendMenu::Type::Scheduled;

	// We can't support effect here because we don't have ChatHelpers::Show.
	return { .type = type, .effectAllowed = false };
}

void ShareBox::showMenu(not_null<Ui::RpWidget*> parent) {
	if (_menu) {
		_menu = nullptr;
		return;
	}
	_menu.emplace(parent, st::popupMenuWithIcons);

	const auto selected = _inner->selected();
	const auto names = ranges::any_of(selected, [](const auto thread) {
		return !thread->peer()->isSecretChat();
	});
	const auto showOptions = _descriptor.forwardOptions.show
		&& (names || _forwardOptions.captionsCount);
	if (showOptions) {
		auto createView = [&](rpl::producer<QString> &&text, bool checked) {
			auto item = base::make_unique_q<Menu::ItemWithCheck>(
				_menu->menu(),
				st::popupMenuWithIcons.menu,
				QString(),
				nullptr,
				nullptr,
				nullptr);
			std::move(
				text
			) | rpl::on_next([action = item.get()](QString text) {
				action->setText(text);
			}, item->lifetime());
			item->init(checked);
			const auto view = item->checkView();
			_menu->addAction(std::move(item));
			return view;
		};
		Ui::FillForwardOptions(
			std::move(createView),
			_forwardOptions,
			[=](Ui::ForwardOptions value) { _forwardOptions = value; },
			_menu->lifetime(),
			names);

		if (sendMenuDetails().type != SendMenu::Type::Disabled) {
			_menu->addSeparator();
		}
	}

	using namespace SendMenu;
	const auto sendAction = crl::guard(this, [=](Action action, Details) {
		if (action.type == ActionType::Send) {
			submit(action.options);
			return;
		}
		const auto st = _descriptor.st.scheduleBox
			? *_descriptor.st.scheduleBox
			: HistoryView::ScheduleBoxStyleArgs();
		uiShow()->showBox(
			HistoryView::PrepareScheduleBox(
				this,
				_descriptor.session,
				sendMenuDetails(),
				[=](Api::SendOptions options) { submit(options); },
				action.options,
				HistoryView::DefaultScheduleTime(),
				st));
	});
	_menu->setForcedVerticalOrigin(Ui::PopupMenu::VerticalOrigin::Bottom);
	const auto result = FillSendMenu(
		_menu.get(),
		nullptr, // showForEffect.
		sendMenuDetails(),
		sendAction);
	if (result == SendMenu::FillMenuResult::Prepared) {
		_menu->popupPrepared();
	} else if (showOptions
		&& result != SendMenu::FillMenuResult::Failed) {
		_menu->popup(QCursor::pos());
	}
}

void ShareBox::createButtons() {
	clearButtons();
	if (_topics && !_topics->community()) {
		addButton(tr::lng_create_group_back(), [=] { _topics->dismiss(); });
		return;
	}
	if (_hasSelected) {
		const auto send = addButton(tr::lng_share_confirm(), [=] {
			submit({});
		});
		_forwardOptions.sendersCount
			= _descriptor.forwardOptions.sendersCount;
		_forwardOptions.captionsCount
			= _descriptor.forwardOptions.captionsCount;

		send->setAcceptBoth();
		send->clicks(
		) | rpl::on_next([=](Qt::MouseButton button) {
			if (button == Qt::RightButton) {
				showMenu(send);
			}
		}, send->lifetime());
		send->setText(PaidSendButtonText(
			_starsToSend.value(),
			tr::lng_share_confirm()));
	} else if (_descriptor.copyCallback) {
		addButton(_copyLinkText.value(), [=] { copyLink(); });

		const auto &style = _descriptor.st.scheduleBox;
		const auto top = addTopButton(style
			? *style->topButtonStyle
			: st::boxTitleMenu);
		top->setClickedCallback([=] {
			const auto &menuStyle = style
				? *style->popupMenuStyle
				: st::popupMenuWithIcons;
			_menu.emplace(top, menuStyle);
			_menu->addAction(
				tr::lng_group_invite_context_qr(tr::now),
				[=] { showLinkQr(); },
				&st::menuIconQrCode);
			_menu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
			const auto point = QPoint(top->width(), top->height());
			_menu->popup(top->mapToGlobal(point));
		});
	}
	if (_topics) {
		addButton(tr::lng_create_group_back(), [=] { _topics->dismiss(); });
	} else {
		addButton(tr::lng_cancel(), [=] { closeBox(); });
	}
}

void ShareBox::applyFilterUpdate(const QString &query) {
	scrollToY(0);
	_inner->updateFilter(query);
}

void ShareBox::addPeerToMultiSelect(not_null<Data::Thread*> thread) {
	auto addItemWay = Ui::MultiSelect::AddItemWay::Default;
	const auto peer = thread->peer();
	const auto topic = thread->asTopic();
	const auto sublist = thread->asSublist();
	_select->addItem(
		peer->id.value,
		(topic
			? topic->title()
			: sublist
			? sublist->sublistPeer()->shortName()
			: peer->isSelf()
			? tr::lng_saved_short(tr::now)
			: peer->shortName()),
		st::activeButtonBg,
		((topic || sublist)
			? ForceRoundUserpicCallback(peer)
			: PaintUserpicCallback(peer, true)),
		addItemWay);
}

void ShareBox::innerSelectedChanged(
		not_null<Data::Thread*> thread,
		bool checked) {
	if (checked) {
		addPeerToMultiSelect(thread);
		if (!_topics || _topics->community()) {
			_select->clearQuery();
		}
	} else {
		_select->removeItem(thread->peer()->id.value);
	}
	selectedChanged();
	update();
}

void ShareBox::submit(Api::SendOptions options) {
	_submitLifetime.destroy();

	auto threads = _inner->selected();
	const auto weak = base::make_weak(this);
	const auto field = _comment->entity();
	auto comment = field->getTextWithAppliedMarkdown();
	const auto checkPaid = [=] {
		if (!_descriptor.countMessagesCallback) {
			return true;
		}
		const auto withPaymentApproved = crl::guard(weak, [=](int approved) {
			auto copy = options;
			copy.starsApproved = approved;
			submit(copy);
		});
		const auto messagesCount = _descriptor.countMessagesCallback(
			comment);
		const auto alreadyApproved = options.starsApproved;
		auto paid = std::vector<not_null<PeerData*>>();
		auto waiting = base::flat_set<not_null<PeerData*>>();
		auto totalStars = 0;
		for (const auto &thread : threads) {
			const auto peer = thread->peer();
			const auto details = ComputePaymentDetails(peer, messagesCount);
			if (!details) {
				waiting.emplace(peer);
			} else if (details->stars > 0) {
				totalStars += details->stars;
				paid.push_back(peer);
			}
		}
		if (!waiting.empty()) {
			_descriptor.session->changes().peerUpdates(
				Data::PeerUpdate::Flag::FullInfo
			) | rpl::on_next([=](const Data::PeerUpdate &update) {
				if (waiting.contains(update.peer)) {
					withPaymentApproved(alreadyApproved);
				}
			}, _submitLifetime);

			if (!_descriptor.session->credits().loaded()) {
				_descriptor.session->credits().loadedValue(
				) | rpl::filter(
					rpl::mappers::_1
				) | rpl::take(1) | rpl::on_next([=] {
					withPaymentApproved(alreadyApproved);
				}, _submitLifetime);
			}
			return false;
		} else if (totalStars > alreadyApproved) {
			const auto show = uiShow();
			const auto session = _descriptor.session;
			const auto sessionShow = Main::MakeSessionShow(show, session);
			const auto scheduleBoxSt = _descriptor.st.scheduleBox.get();
			ShowSendPaidConfirm(sessionShow, paid, SendPaymentDetails{
				.messages = messagesCount,
				.stars = totalStars,
			}, [=] { withPaymentApproved(totalStars); }, PaidConfirmStyles{
				.label = (scheduleBoxSt
					? scheduleBoxSt->chooseDateTimeArgs.labelStyle
					: nullptr),
				.checkbox = _descriptor.st.checkbox,
			});
			return false;
		}
		return true;
	};
	if (const auto onstack = _descriptor.submitCallback) {
		const auto forwardOptions = !_descriptor.forwardOptions.show
			? Data::ForwardOptions::PreserveInfo
			: (_forwardOptions.captionsCount
				&& _forwardOptions.dropCaptions)
			? Data::ForwardOptions::NoNamesAndCaptions
			: _forwardOptions.dropNames
			? Data::ForwardOptions::NoSenderNames
			: Data::ForwardOptions::PreserveInfo;
		onstack(
			std::move(threads),
			checkPaid,
			std::move(comment),
			options,
			forwardOptions);
	}
}

void ShareBox::showLinkQr() {
	const auto link = _descriptor.qrLink();
	if (link.isEmpty()) {
		return;
	}
	const auto peer = _descriptor.qrPeer;
	const auto title = st::peerQrTitle.style.font->elided(
		peer ? peer->name() : tr::lng_group_invite_share(tr::now),
		st::peerQrCardWidth);
	const auto address = st::peerQrAbout.style.font->elided(
		link.startsWith(u"https://t.me/"_q)
			? link.mid(u"https://"_q.size())
			: link,
		st::peerQrCardWidth,
		Qt::ElideMiddle);
	uiShow()->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		Ui::FillPeerQrBox(
			box,
			nullptr,
			link,
			rpl::single(address),
			rpl::single(title));
	}));
}

void ShareBox::copyLink() const {
	if (const auto onstack = _descriptor.copyCallback) {
		onstack();
	}
}

void ShareBox::selectedChanged() {
	_submitLifetime.destroy();

	auto hasSelected = _inner->hasSelected();
	if (_hasSelected != hasSelected) {
		_hasSelected = hasSelected;
		createButtons();
		_comment->toggle(_hasSelected, anim::type::normal);
		_comment->resizeToWidth(st::boxWideWidth);
	}
	computeStarsCount();
	update();
}

void ShareBox::computeStarsCount() {
	auto perMessage = 0;
	for (const auto &thread : _inner->selected()) {
		perMessage += thread->peer()->starsPerMessageChecked();
	}
	if (!perMessage) {
		_starsToSend = 0;
		return;
	}
	const auto messagesCount = _descriptor.countMessagesCallback
		? _descriptor.countMessagesCallback(_comment
			? _comment->entity()->getTextWithAppliedMarkdown()
			: TextWithTags())
		: 0;
	_starsToSend = perMessage * messagesCount;
}

void ShareBox::scrollTo(Ui::ScrollToRequest request) {
	scrollToY(request.ymin, request.ymax);
	//auto scrollTop = scrollArea()->scrollTop(), scrollBottom = scrollTop + scrollArea()->height();
	//auto from = scrollTop, to = scrollTop;
	//if (scrollTop > top) {
	//	to = top;
	//} else if (scrollBottom < bottom) {
	//	to = bottom - (scrollBottom - scrollTop);
	//}
	//if (from != to) {
	//	_scrollAnimation.start([this]() { scrollAnimationCallback(); }, from, to, st::shareScrollDuration, anim::sineInOut);
	//}
}

void ShareBox::scrollAnimationCallback() {
	//auto scrollTop = qRound(_scrollAnimation.current(scrollArea()->scrollTop()));
	//scrollArea()->scrollToY(scrollTop);
}

ShareBox::Inner::Inner(
	QWidget *parent,
	const Descriptor &descriptor,
	std::shared_ptr<Ui::Show> show)
: RpWidget(parent)
, _descriptor(descriptor)
, _show(std::move(show))
, _st(_descriptor.st.peerList
	? *_descriptor.st.peerList
	: st::shareBoxList)
, _defaultChatsIndexed(
	std::make_unique<Dialogs::IndexedList>(
		Dialogs::SortMode::Add))
, _chatsIndexed(_defaultChatsIndexed.get()) {
	_hasStoryRepost = (_descriptor.repostStoryCallback != nullptr);
	_rowsTop = st::shareRowsTop;
	_rowHeight = st::shareRowHeight;
	setAttribute(Qt::WA_OpaquePaintEvent);
	_storyRepostName.setText(
		_st.item.nameStyle,
		tr::lng_repost_to_story(tr::now));
	if (_hasStoryRepost) {
		_storyRepostLottie = Lottie::MakeIcon({
			.name = u"story_repost"_q,
			.sizeOverride = Size(st::shareStoryRepostIconSize),
		});
		base::call_delayed(kStoryRepostLottieStartDelay, this, [=] {
			if (_storyRepostLottie) {
				_storyRepostLottie->animate([=] {
					update(storyRepostRect());
				}, 0, _storyRepostLottie->framesCount() - 1);
			}
		});
	}

	if (_descriptor.moneyRestrictionError) {
		const auto session = _descriptor.session;
		rpl::merge(
			Data::AmPremiumValue(session) | rpl::to_empty,
			session->api().premium().someMessageMoneyRestrictionsResolved()
		) | rpl::on_next([=] {
			refreshRestrictedRows();
		}, lifetime());
	}

	const auto self = _descriptor.session->user();
	const auto selfHistory = self->owner().history(self);
	if (_descriptor.filterCallback(selfHistory)) {
		_defaultChatsIndexed->addToEnd(selfHistory);
	}
	const auto addList = [&](not_null<Dialogs::IndexedList*> list) {
		for (const auto &row : list->all()) {
			if (const auto history = row->history()) {
				if (!history->peer->isSelf()
					&& (history->asForum()
						|| IsCommunity(history->peer)
						|| _descriptor.filterCallback(history))) {
					_defaultChatsIndexed->addToEnd(history);
				}
			}
		}
	};
	addList(_descriptor.session->data().chatsList()->indexed());
	const auto id = Data::Folder::kId;
	if (const auto folder = _descriptor.session->data().folderLoaded(id)) {
		addList(folder->chatsList()->indexed());
	}
	addList(_descriptor.session->data().contactsNoChatsList());

	_filter = u"a"_q;
	updateFilter();

	_descriptor.session->changes().peerUpdates(
		Data::PeerUpdate::Flag::Photo
	) | rpl::on_next([=](const Data::PeerUpdate &update) {
		updateChat(update.peer);
	}, lifetime());

	_descriptor.session->changes().realtimeNameUpdates(
	) | rpl::on_next([=](const Data::NameUpdate &update) {
		_defaultChatsIndexed->peerNameChanged(
			update.peer,
			update.oldFirstLetters);
	}, lifetime());

	_descriptor.session->data().dialogsRowReplacements(
	) | rpl::on_next([=](Data::Session::DialogsRowReplacement r) {
		for (auto i = begin(_filtered); i != end(_filtered);) {
			if (*i != r.old) {
				++i;
			} else if (r.now) {
				*i = r.now;
				++i;
			} else {
				i = _filtered.erase(i);
			}
		}
	}, lifetime());

	_descriptor.session->downloaderTaskFinished(
	) | rpl::on_next([=] {
		update();
	}, lifetime());

	style::PaletteChanged(
	) | rpl::on_next([=] {
		invalidateCache();
	}, lifetime());
}

void ShareBox::Inner::invalidateCache() {
	for (const auto &[peer, data] : _dataMap) {
		data->checkbox.invalidateCache();
	}
}

bool ShareBox::Inner::showLockedError(not_null<Chat*> chat) {
	if (!chat->restriction.premiumRequired) {
		return false;
	}
	::Settings::ShowPremiumPromoToast(
		Main::MakeSessionShow(_show, _descriptor.session),
		ChatHelpers::ResolveWindowDefault(),
		_descriptor.moneyRestrictionError(chat->peer->asUser()).text,
		u"require_premium"_q);
	return true;
}

void ShareBox::Inner::refreshRestrictedRows() {
	auto changed = false;
	for (const auto &[peer, data] : _dataMap) {
		const auto history = data->history;
		const auto restriction = Api::ResolveMessageMoneyRestrictions(
			history->peer,
			history);
		if (data->restriction != restriction) {
			data->restriction = restriction;
			changed = true;
		}
	}
	for (const auto &data : d_byUsernameFiltered) {
		const auto history = data->history;
		const auto restriction = Api::ResolveMessageMoneyRestrictions(
			history->peer,
			history);
		if (data->restriction != restriction) {
			data->restriction = restriction;
			changed = true;
		}
	}
	if (changed) {
		update();
	}
}

void ShareBox::Inner::visibleTopBottomUpdated(
		int visibleTop,
		int visibleBottom) {
	_visibleTop = visibleTop;
	loadProfilePhotos();
}

void ShareBox::Inner::activateSkipRow(int direction) {
	activateSkipColumn(direction * _columnCount);
}

int ShareBox::Inner::displayedChatsCount() const {
	const auto base = _filter.isEmpty()
		? _chatsIndexed->size()
		: (_filtered.size() + d_byUsernameFiltered.size());
	return base + (hasStoryRepost() ? 1 : 0);
}

void ShareBox::Inner::activateSkipColumn(int direction) {
	if (_active < 0) {
		if (direction > 0) {
			setActive(0);
		}
		return;
	}
	auto count = displayedChatsCount();
	auto active = _active + direction;
	if (active < 0) {
		active = (_active > 0) ? 0 : -1;
	}
	if (active >= count) {
		active = count - 1;
	}
	setActive(active);
}

void ShareBox::Inner::activateSkipPage(int pageHeight, int direction) {
	activateSkipRow(direction * (pageHeight / _rowHeight));
}

void ShareBox::Inner::updateChat(not_null<PeerData*> peer) {
	if (const auto i = _dataMap.find(peer); i != end(_dataMap)) {
		updateChatName(i->second.get());
		repaintChat(peer);
	}
}

void ShareBox::Inner::updateChatName(not_null<Chat*> chat) {
	const auto peer = chat->peer;
	if (chat->topic) {
		chat->name.setMarkedText(
			_st.item.nameStyle,
			chat->topic->titleWithIconOrLogo(),
			Ui::NameTextOptions(),
			Core::TextContext({
				.session = &peer->session(),
				.repaint = [=] { repaintChat(peer); },
			}));
		return;
	}
	const auto text = chat->sublist
		? chat->sublist->sublistPeer()->name()
		: peer->isSelf()
		? tr::lng_saved_messages(tr::now)
		: peer->isRepliesChat()
		? tr::lng_replies_messages(tr::now)
		: peer->isVerifyCodes()
		? tr::lng_verification_codes(tr::now)
		: peer->name();
	chat->name.setText(_st.item.nameStyle, text, Ui::NameTextOptions());
}

void ShareBox::Inner::initChatRestriction(not_null<Chat*> chat) {
	if (_descriptor.moneyRestrictionError) {
		const auto history = chat->history;
		const auto restriction = Api::ResolveMessageMoneyRestrictions(
			history->peer,
			history);
		if (restriction || restriction.known) {
			chat->restriction = restriction;
		}
	}
}

void ShareBox::Inner::repaintChatAtIndex(int index) {
	if (index < 0) return;

	auto row = index / _columnCount;
	auto column = index % _columnCount;
	update(style::rtlrect(
		_rowsLeft + int(std::floor(column * _rowWidthReal)),
		row * _rowHeight,
		_rowWidth,
		_rowHeight,
		width()));
}

ShareBox::Inner::Chat *ShareBox::Inner::getChatAtIndex(int index) {
	if (index < 0) {
		return nullptr;
	} else if (hasStoryRepost()) {
		if (index == 0) {
			return nullptr;
		}
		--index;
	}
	const auto row = [=] {
		if (_filter.isEmpty()) {
			return (index < _chatsIndexed->size())
				? (_chatsIndexed->begin() + index)->get()
				: nullptr;
		}
		return (index < _filtered.size())
			? _filtered[index].get()
			: nullptr;
	}();
	if (row) {
		return static_cast<Chat*>(row->attached);
	}

	if (!_filter.isEmpty()) {
		index -= _filtered.size();
		if (index >= 0 && index < d_byUsernameFiltered.size()) {
			return d_byUsernameFiltered[index].get();
		}
	}
	return nullptr;
}

void ShareBox::Inner::repaintChat(not_null<PeerData*> peer) {
	repaintChatAtIndex(chatIndex(peer));
}

int ShareBox::Inner::chatIndex(not_null<PeerData*> peer) const {
	int index = 0;
	const auto shift = hasStoryRepost() ? 1 : 0;
	if (_filter.isEmpty()) {
		for (const auto &row : _chatsIndexed->all()) {
			if (const auto history = row->history()) {
				if (history->peer == peer) {
					return index + shift;
				}
			}
			++index;
		}
	} else {
		for (const auto &row : _filtered) {
			if (const auto history = row->history()) {
				if (history->peer == peer) {
					return index;
				}
			}
			++index;
		}
		for (const auto &row : d_byUsernameFiltered) {
			if (row->peer == peer) {
				return index;
			}
			++index;
		}
	}
	return -1;
}

void ShareBox::Inner::loadProfilePhotos() {
	if (!parentWidget()) {
		return;
	}
	auto yFrom = std::max(_visibleTop, 0);
	if (auto part = (yFrom % _rowHeight)) {
		yFrom -= part;
	}
	int yTo = yFrom + parentWidget()->height() * 5 * _columnCount;
	if (!yTo) {
		return;
	}
	yFrom *= _columnCount;
	yTo *= _columnCount;

	if (_filter.isEmpty()) {
		if (!_chatsIndexed->empty()) {
			const auto shift = hasStoryRepost() ? 1 : 0;
			const auto index = std::max(0, yFrom / _rowHeight - shift);
			auto i = _chatsIndexed->begin()
				+ std::min(index, _chatsIndexed->size());
			for (auto end = _chatsIndexed->cend(); i != end; ++i) {
				if (((*i)->index() * _rowHeight) >= yTo) {
					break;
				}
				preloadUserpic((*i)->entry());
			}
		}
	} else {
		const auto from = std::max(yFrom / _rowHeight, 0);
		const auto to = std::max((yTo / _rowHeight) + 1, from);

		const auto fto = std::min(to, int(_filtered.size()));
		const auto ffrom = std::min(from, fto);
		for (auto i = ffrom; i != fto; ++i) {
			preloadUserpic(_filtered[i]->entry());
		}

		const auto uto = std::min(
			to - int(_filtered.size()),
			int(d_byUsernameFiltered.size()));
		const auto ufrom = std::min(
			std::max(from - int(_filtered.size()), 0),
			uto);
		for (auto i = ufrom; i != uto; ++i) {
			preloadUserpic(d_byUsernameFiltered[i]->history);
		}
	}
}

void ShareBox::Inner::preloadUserpic(not_null<Dialogs::Entry*> entry) {
	entry->chatListPreloadData();
	const auto history = entry->asHistory();
	if (!_descriptor.moneyRestrictionError || !history) {
		return;
	} else if (!Api::ResolveMessageMoneyRestrictions(
			history->peer,
			history).known) {
		if (const auto user = history->peer->asUser()) {
			const auto api = &_descriptor.session->api();
			api->premium().resolveMessageMoneyRestrictions(user);
		}
	}
}

auto ShareBox::Inner::getChat(not_null<Dialogs::Row*> row)
-> not_null<Chat*> {
	Expects(row->history() != nullptr);

	if (const auto data = static_cast<Chat*>(row->attached)) {
		return data;
	}
	const auto chat = getChat(row->history());
	row->attached = chat.get();
	return chat;
}

auto ShareBox::Inner::getChat(not_null<History*> history)
-> not_null<Chat*> {
	const auto peer = history->peer;
	if (const auto i = _dataMap.find(peer); i != end(_dataMap)) {
		return i->second.get();
	}
	const auto &[i, ok] = _dataMap.emplace(
		peer,
		std::make_unique<Chat>(history, _st.item, [=] {
			repaintChat(peer);
		}));
	updateChatName(i->second.get());
	initChatRestriction(i->second.get());
	return i->second.get();
}

void ShareBox::Inner::setActive(int active) {
	if (active != _active) {
		auto changeNameFg = [this](int index, float64 from, float64 to) {
			if (hasStoryRepost() && index == 0) {
				repaintChatAtIndex(0);
				return;
			}
			if (auto chat = getChatAtIndex(index)) {
				chat->nameActive.start([this, peer = chat->peer] {
					repaintChat(peer);
				}, from, to, st::shareActivateDuration);
			}
		};
		changeNameFg(_active, 1., 0.);
		_active = active;
		changeNameFg(_active, 0., 1.);
	}
	auto y = (_active < _columnCount) ? 0 : (_rowsTop + ((_active / _columnCount) * _rowHeight));
	_scrollToRequests.fire({ y, y + _rowHeight });
}

void ShareBox::Inner::paintChat(
		QPainter &p,
		not_null<Chat*> chat,
		int index) {
	auto x = _rowsLeft
		+ int(std::floor((index % _columnCount) * _rowWidthReal));
	auto y = _rowsTop + (index / _columnCount) * _rowHeight;

	auto outerWidth = width();
	auto photoLeft = (_rowWidth - (_st.item.checkbox.imageRadius * 2)) / 2;
	auto photoTop = st::sharePhotoTop;
	const auto community = IsCommunity(chat->peer);
	const auto members = community
		? SelectedCommunityPeers(chat->peer, _selected)
		: std::vector<not_null<PeerData*>>();
	if (community) {
		const auto size = _st.item.checkbox.imageRadius * 2;
		const auto area = style::rtlrect(
			x + photoLeft,
			y + photoTop,
			size,
			size,
			width());
		Ui::PaintCommunityUserpicEffect(
			p,
			_communityUserpic,
			area.x(),
			area.y(),
			size,
			st::windowSubTextFg->c);
		if (chat->checkbox.checked() != !members.empty()) {
			chat->checkbox.setChecked(!members.empty());
		}
	}
	chat->checkbox.paint(p, x + photoLeft, y + photoTop, outerWidth);

	if (chat->restriction) {
		PaintRestrictionBadge(
			p,
			&_st.item,
			chat->restriction.starsPerMessage,
			chat->badgeCache,
			x + photoLeft,
			y + photoTop,
			outerWidth,
			_st.item.checkbox.imageRadius * 2);
	}

	auto nameActive = chat->nameActive.value((index == _active) ? 1. : 0.);
	p.setPen(anim::pen(_st.item.nameFg, _st.item.nameFgChecked, nameActive));

	auto nameWidth = (_rowWidth - st::shareColumnSkip);
	auto nameLeft = st::shareColumnSkip / 2;
	auto nameTop = photoTop + _st.item.checkbox.imageRadius * 2 + st::shareNameTop;
	if (!members.empty()) {
		PaintCommunitySelection(
			p,
			members,
			_memberAvatars,
			cellRect(index),
			y + nameTop);
		return;
	}
	const auto context = Ui::Text::PaintContext{
		.position = { x + nameLeft, y + nameTop },
		.outerWidth = outerWidth,
		.availableWidth = nameWidth,
		.align = style::al_top,
		.pausedEmoji = !isActiveWindow(),
		.elisionLines = 2,
		.elisionBreakEverywhere = true,
	};
	chat->name.draw(p, context);
}

ShareBox::Inner::Chat::Chat(
	not_null<History*> history,
	const style::PeerListItem &st,
	Fn<void()> updateCallback)
: history(history)
, peer(history->peer)
, checkbox(
	st.checkbox,
	updateCallback,
	PaintUserpicCallback(peer, true),
	[=](int size) {
		const auto channel = peer->asChannel();
		return (peer->isForum()
			|| peer->isMonoforum()
			|| (channel && channel->isCommunity()))
			? int(size * Ui::ForumUserpicRadiusMultiplier())
			: std::optional<int>();
	})
, name(st.checkbox.imageRadius * 2) {
}

QRect ShareBox::Inner::cellRect(int index) const {
	return style::rtlrect(
		_rowsLeft + int(std::floor((index % _columnCount) * _rowWidthReal)),
		_rowsTop + (index / _columnCount) * _rowHeight,
		_rowWidth,
		_rowHeight,
		width());
}

void ShareBox::Inner::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	auto r = e->rect();
	p.setClipRect(r);
	p.fillRect(r, _st.bg);
	auto [indexFrom, indexTo] = cellsInside(r);
	if (topicGrid) {
		for (auto i = indexFrom; i < indexTo; ++i) {
			p.save();
			topicGrid->transformParentCell(p, this, cellRect(i));
			if (const auto chat = getChatAtIndex(i)) {
				paintChat(p, chat, i);
			} else if (hasStoryRepost() && !i) {
				paintStoryRepost(p);
			}
			p.restore();
		}
		return;
	}
	if (_filter.isEmpty()) {
		if (hasStoryRepost()) {
			if (indexFrom == 0) {
				paintStoryRepost(p);
			}
			auto chatIndexFrom = std::max(0, indexFrom - 1);
			const auto chatIndexTo = std::max(0, indexTo - 1);
			if (!_chatsIndexed->empty()) {
				auto i = _chatsIndexed->begin()
					+ std::min(chatIndexFrom, _chatsIndexed->size());
				for (auto end = _chatsIndexed->cend(); i != end; ++i) {
					if (chatIndexFrom >= chatIndexTo) {
						break;
					}
					paintChat(p, getChat(*i), chatIndexFrom + 1);
					++chatIndexFrom;
				}
			}
		} else if (!_chatsIndexed->empty()) {
			auto i = _chatsIndexed->begin()
				+ std::min(indexFrom, _chatsIndexed->size());
			for (auto end = _chatsIndexed->cend(); i != end; ++i) {
				if (indexFrom >= indexTo) {
					break;
				}
				paintChat(p, getChat(*i), indexFrom);
				++indexFrom;
			}
		} else {
			p.setFont(st::noContactsFont);
			p.setPen(_st.about.textFg);
			p.drawText(
				rect().marginsRemoved(st::boxPadding),
				tr::lng_bot_no_chats(tr::now),
				style::al_center);
		}
	} else {
		if (_filtered.empty()
			&& _byUsernameFiltered.empty()
			&& !_searching) {
			p.setFont(st::noContactsFont);
			p.setPen(_st.about.textFg);
			p.drawText(
				rect().marginsRemoved(st::boxPadding),
				tr::lng_bot_chats_not_found(tr::now),
				style::al_center);
		} else {
			auto filteredSize = _filtered.size();
			if (filteredSize) {
				if (indexFrom < 0) indexFrom = 0;
				while (indexFrom < indexTo) {
					if (indexFrom >= _filtered.size()) {
						break;
					}
					paintChat(p, getChat(_filtered[indexFrom]), indexFrom);
					++indexFrom;
				}
				indexFrom -= filteredSize;
				indexTo -= filteredSize;
			}
			if (!_byUsernameFiltered.empty()) {
				if (indexFrom < 0) indexFrom = 0;
				while (indexFrom < indexTo) {
					if (indexFrom >= d_byUsernameFiltered.size()) {
						break;
					}
					paintChat(
						p,
						d_byUsernameFiltered[indexFrom].get(),
						filteredSize + indexFrom);
					++indexFrom;
				}
			}
		}
	}
}

void ShareBox::Inner::enterEventHook(QEnterEvent *e) {
	setMouseTracking(true);
}

void ShareBox::Inner::leaveEventHook(QEvent *e) {
	setMouseTracking(false);
}

void ShareBox::Inner::mouseMoveEvent(QMouseEvent *e) {
	updateUpon(e->pos());
	setCursor((_upon >= 0) ? style::cur_pointer : style::cur_default);
}

void ShareBox::Inner::updateUpon(const QPoint &pos) {
	if (!topicGrid) {
		_upon = restingIndexAt(pos);
		return;
	}
	_upon = -1;
	const auto [first, end] = cellsInside(visibleRegion().boundingRect());
	for (auto i = end; i-- > first;) {
		const auto resting = topicGrid->parentCellPoint(
			this,
			cellRect(i),
			pos);
		if (restingIndexAt(resting) == i) {
			_upon = i;
			return;
		}
	}
}

std::pair<int, int> ShareBox::Inner::cellsInside(QRect r) const {
	const auto count = displayedChatsCount();
	const auto [from, till] = Ui::RowsInRange(
		r.y(),
		r.y() + r.height(),
		_rowHeight,
		(count + _columnCount - 1) / _columnCount);
	return { from * _columnCount, std::min(count, till * _columnCount) };
}

int ShareBox::Inner::restingIndexAt(QPoint pos) const {
	auto x = pos.x(), y = pos.y();
	auto row = (y - _rowsTop) / _rowHeight;
	auto column = int(std::floor((x - _rowsLeft) / _rowWidthReal));

	if (column < 0 || column >= _columnCount) {
		return -1;
	}

	auto left = _rowsLeft
		+ int(std::floor(column * _rowWidthReal))
		+ st::shareColumnSkip / 2;
	auto top = _rowsTop + row * _rowHeight + st::sharePhotoTop;
	auto xupon = (x >= left) && (x < left + (_rowWidth - st::shareColumnSkip));
	auto yupon = (y >= top) && (y < top + _st.item.checkbox.imageRadius * 2 + st::shareNameTop + _st.item.nameStyle.font->height * 2);
	auto upon = (xupon && yupon) ? (row * _columnCount + column) : -1;
	if (upon >= displayedChatsCount()) {
		upon = -1;
	}
	return upon;
}

void ShareBox::Inner::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		updateUpon(e->pos());
		if (hasStoryRepost() && _upon == 0) {
			const auto callback = _descriptor.repostStoryCallback;
			_show->hideLayer();
			if (callback) {
				callback();
			}
			return;
		}
		changeCheckState(getChatAtIndex(_upon));
	}
}

void ShareBox::Inner::selectActive() {
	const auto index = (_active > 0) ? _active : 0;
	if (hasStoryRepost() && index == 0) {
		const auto callback = _descriptor.repostStoryCallback;
		_show->hideLayer();
		if (callback) {
			callback();
		}
		return;
	}
	changeCheckState(getChatAtIndex(index));
}

QRect ShareBox::Inner::storyRepostRect() const {
	const auto size = _st.item.checkbox.imageRadius * 2;
	const auto photoLeft = (_rowWidth - size) / 2;
	return QRect(
		_rowsLeft + photoLeft,
		_rowsTop + st::sharePhotoTop,
		size,
		size);
}

void ShareBox::Inner::paintStoryRepost(QPainter &p) {
	const auto outerWidth = width();
	const auto circleRect = storyRepostRect();
	const auto x = _rowsLeft;
	const auto y = _rowsTop;
	const auto size = circleRect.width();

	auto hq = PainterHighQualityEnabler(p);
	auto gradient = QLinearGradient(
		circleRect.topLeft(),
		circleRect.bottomRight());
	gradient.setStops({
		{ 0., st::groupCallMuted1->c },
		{ 1., st::groupCallLive1->c },
	});
	p.setPen(Qt::NoPen);
	p.setBrush(gradient);
	p.drawEllipse(circleRect);

	if (_storyRepostLottie) {
		_storyRepostLottie->paintInCenter(p, circleRect);
	}

	const auto active = (_active == 0);
	p.setPen(anim::pen(
		_st.item.nameFg,
		_st.item.nameFgChecked,
		active ? 1. : 0.));

	const auto nameWidth = (_rowWidth - st::shareColumnSkip);
	const auto nameLeft = st::shareColumnSkip / 2;
	const auto nameTop = st::sharePhotoTop + size + st::shareNameTop;
	_storyRepostName.drawLeftElided(
		p,
		x + nameLeft,
		y + nameTop,
		nameWidth,
		outerWidth,
		2,
		style::al_top,
		0, -1, 0, true);
}

void ShareBox::Inner::resizeEvent(QResizeEvent *e) {
	_columnSkip = (width() - _columnCount * _st.item.checkbox.imageRadius * 2) / float64(_columnCount + 1);
	_rowWidthReal = _st.item.checkbox.imageRadius * 2 + _columnSkip;
	_rowsLeft = int(std::floor(_columnSkip / 2));
	_rowWidth = int(std::floor(_rowWidthReal));
	update();
}

void ShareBox::Inner::changeCheckState(Chat *chat) {
	if (!chat || showLockedError(chat)) {
		return;
	} else if (!_filter.isEmpty()) {
		const auto history = chat->peer->owner().history(chat->peer);
		auto row = _chatsIndexed->getRow(history);
		if (!row) {
			row = _chatsIndexed->addToEnd(history).main;
		}
		chat = getChat(row);
		if (!chat->checkbox.checked()) {
			_chatsIndexed->moveToTop(history);
		}
	}

	const auto checked = chat->checkbox.checked();
	const auto forum = chat->peer->forum();
	const auto monoforum = chat->peer->monoforum();
	const auto community = IsCommunity(chat->peer);
	if (community || (!checked && forum)) {
		showTopics(destinationRequest(chat->peer));
	} else if (checked || !monoforum) {
		changePeerCheckState(chat, !checked);
	} else {
		chooseMonoforumSublist(monoforum);
	}
}

DestinationRequest ShareBox::Inner::destinationRequest(
		not_null<PeerData*> peer) {
	const auto original = cellRect(chatIndex(peer));
	const auto fallback = mapToGlobal(rect::center(original));
	const auto anchor = [=] {
		const auto index = chatIndex(peer);
		return (index < 0)
			? fallback
			: mapToGlobal(rect::center(cellRect(index)));
	};
	auto chosen = [=](not_null<Data::Thread*> thread) {
		const auto chat = getChat(thread->owningHistory());
		if (chat->checkbox.checked()) {
			changePeerCheckState(chat, false);
			return;
		}
		if (showLockedError(chat)) {
			return;
		}
		if (const auto topic = thread->asTopic()) {
			chat->topic = topic;
			chat->topic->destroyed(
			) | rpl::on_next([=] {
				changePeerCheckState(chat, false);
			}, chat->topicLifetime);
		}
		if (const auto sublist = thread->asSublist()) {
			chat->sublist = sublist;
			sublist->destroyed() | rpl::on_next([=] {
				changePeerCheckState(chat, false);
			}, chat->sublistLifetime);
		}
		updateChatName(chat);
		changePeerCheckState(chat, true);
	};
	return {
		.peer = peer,
		.globalAnchor = anchor,
		.chosen = std::move(chosen),
	};
}

void ShareBox::Inner::chooseMonoforumSublist(
		not_null<Data::SavedMessages*> monoforum) {
	const auto guard = base::make_weak(this);
	const auto weak = std::make_shared<base::weak_qptr<Ui::BoxContent>>();
	auto chosen = [=](not_null<Data::SavedSublist*> sublist) {
		if (const auto strong = *weak) {
			strong->closeBox();
		}
		if (!guard) {
			return;
		}
		const auto row = _chatsIndexed->getRow(sublist->owningHistory());
		if (!row) {
			return;
		}
		const auto chat = getChat(row);
		if (chat->checkbox.checked()) {
			changePeerCheckState(chat, false);
		}
		chat->sublist = sublist;
		chat->sublist->destroyed(
		) | rpl::on_next([=] {
			changePeerCheckState(chat, false);
		}, chat->sublistLifetime);
		updateChatName(chat);
		changePeerCheckState(chat, true);
	};
	auto initBox = [=](not_null<PeerListBox*> box) {
		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});

		monoforum->destroyed(
		) | rpl::on_next([=] {
			box->closeBox();
		}, box->lifetime());
	};
	auto filter = [=](not_null<Data::SavedSublist*> sublist) {
		return guard && _descriptor.filterCallback(sublist);
	};
	auto box = Box<PeerListBox>(
		std::make_unique<ChooseSublistBoxController>(
			monoforum,
			std::move(chosen),
			std::move(filter)),
		std::move(initBox));
	*weak = box.data();
	_show->showBox(std::move(box));
}

void ShareBox::Inner::peerUnselected(not_null<PeerData*> peer) {
	if (const auto i = _dataMap.find(peer); i != end(_dataMap)) {
		changePeerCheckState(
			i->second.get(),
			false,
			ChangeStateWay::SkipCallback);
	}
}

void ShareBox::Inner::setPeerSelectedChangedCallback(
		Fn<void(not_null<Data::Thread*> thread, bool selected)> callback) {
	_peerSelectedChangedCallback = std::move(callback);
}

void ShareBox::Inner::changePeerCheckState(
		not_null<Chat*> chat,
		bool checked,
		ChangeStateWay useCallback) {
	chat->checkbox.setChecked(checked);
	const auto thread = chatThread(chat);
	if (checked) {
		_selected.push_back(thread);
		if (!topicGrid || !topicGrid->community()) {
			setActive(chatIndex(chat->peer));
		}
	} else {
		std::erase(_selected, thread);
		if (chat->topic) {
			chat->topicLifetime.destroy();
			chat->topic = nullptr;
			updateChatName(chat);
		}
		if (chat->sublist) {
			chat->sublistLifetime.destroy();
			chat->sublist = nullptr;
			updateChatName(chat);
		}
	}
	if (topicGrid) {
		topicGrid->updateSelection();
	}
	update();
	if (useCallback != ChangeStateWay::SkipCallback
		&& _peerSelectedChangedCallback) {
		_peerSelectedChangedCallback(thread, checked);
	}
}

bool ShareBox::Inner::hasSelected() const {
	return _selected.size();
}

void ShareBox::Inner::updateFilter(QString filter) {
	_lastQuery = filter.toLower().trimmed();

	auto words = TextUtilities::PrepareSearchWords(_lastQuery);
	filter = words.isEmpty() ? QString() : words.join(' ');
	if (_filter != filter) {
		_filter = filter;

		_byUsernameFiltered.clear();
		d_byUsernameFiltered.clear();

		if (_filter.isEmpty()) {
			refresh();
		} else {
			_filtered = _chatsIndexed->filtered(words);
			refresh();

			_searching = true;
			_searchRequests.fire({});
		}
		setActive(-1);
		loadProfilePhotos();
		update();
	}
}

bool ShareBox::Inner::isFilterEmpty() const {
	return _filter.isEmpty();
}

rpl::producer<Ui::ScrollToRequest> ShareBox::Inner::scrollToRequests() const {
	return _scrollToRequests.events();
}

rpl::producer<> ShareBox::Inner::searchRequests() const {
	return _searchRequests.events();
}

void ShareBox::Inner::applyChatFilter(FilterId id) {
	setActive(-1);
	if (!id) {
		_chatsIndexed = _defaultChatsIndexed.get();
	} else {
		_customChatsIndexed = std::make_unique<Dialogs::IndexedList>(
			Dialogs::SortMode::Add);
		_chatsIndexed = _customChatsIndexed.get();

		const auto addList = [&](not_null<Dialogs::IndexedList*> list) {
			for (const auto &row : list->all()) {
				if (const auto history = row->history()) {
					if (history->asForum()
							|| IsCommunity(history->peer)
							|| _descriptor.filterCallback(history)) {
						_customChatsIndexed->addToEnd(history);
					}
				}
			}
		};
		const auto &data = _descriptor.session->data();
		addList(data.chatsFilters().chatsList(id)->indexed());
	}
	if (!_filter.isEmpty()) {
		// Rows in _filtered may belong to the just destroyed list.
		_filtered = _chatsIndexed->filtered(
			_filter.split(' ', Qt::SkipEmptyParts));

		// Global results are deduplicated against the list, refill them.
		_byUsernameFiltered.clear();
		d_byUsernameFiltered.clear();
	}
	refresh();
}

void ShareBox::Inner::peopleReceived(
		const QString &query,
		const QVector<MTPPeer> &my,
		const QVector<MTPPeer> &people) {
	_lastQuery = query.toLower().trimmed();
	if (_lastQuery.at(0) == '@') {
		_lastQuery = _lastQuery.mid(1);
	}
	int32 already = _byUsernameFiltered.size();
	_byUsernameFiltered.reserve(already + my.size() + people.size());
	d_byUsernameFiltered.reserve(already + my.size() + people.size());
	const auto feedList = [&](const QVector<MTPPeer> &list) {
		for (const auto &data : list) {
			if (const auto peer = _descriptor.session->data().peerLoaded(
					peerFromMTP(data))) {
				const auto history = _descriptor.session->data().history(
					peer);
				if (!history->asForum()
					&& !IsCommunity(peer)
					&& !_descriptor.filterCallback(history)) {
					continue;
				} else if (history && _chatsIndexed->getRow(history)) {
					continue;
				} else if (base::contains(_byUsernameFiltered, peer)) {
					continue;
				}
				_byUsernameFiltered.push_back(peer);
				d_byUsernameFiltered.push_back(std::make_unique<Chat>(
					history,
					_st.item,
					[=] { repaintChat(peer); }));
				updateChatName(d_byUsernameFiltered.back().get());
				initChatRestriction(d_byUsernameFiltered.back().get());
			}
		}
	};
	feedList(my);
	feedList(people);

	_searching = false;
	refresh();
}

void ShareBox::Inner::refresh() {
	auto count = displayedChatsCount();
	if (count) {
		auto rows = (count / _columnCount) + (count % _columnCount ? 1 : 0);
		resize(width(), _rowsTop + rows * _rowHeight);
	} else {
		resize(width(), st::noContactsHeight);
	}
	loadProfilePhotos();
	update();
}

not_null<Data::Thread*> ShareBox::Inner::chatThread(
		not_null<Chat*> chat) const {
	return chat->topic
		? (Data::Thread*)chat->topic
		: chat->sublist
		? (Data::Thread*)chat->sublist
		: chat->peer->owner().history(chat->peer).get();
}

std::vector<not_null<Data::Thread*>> ShareBox::Inner::selected() const {
	return _selected;
}

Data::Thread *ShareBox::Inner::selectionFor(not_null<PeerData*> peer) const {
	const auto i = _dataMap.find(peer);
	return (i != end(_dataMap) && i->second->checkbox.checked())
		? chatThread(i->second.get()).get()
		: nullptr;
}

ChatHelpers::ForwardedMessagePhraseArgs CreateForwardedMessagePhraseArgs(
		const std::vector<not_null<Data::Thread*>> &result,
		const MessageIdsList &msgIds) {
	const auto toCount = result.size();
	return {
		.toCount = result.size(),
		.singleMessage = (msgIds.size() <= 1),
		.to1 = (toCount > 0) ? result.front()->peer().get() : nullptr,
		.to2 = (toCount > 1) ? result[1]->peer().get() : nullptr,
	};
}

void ShowForwardedMessageToast(
		std::shared_ptr<Ui::Show> show,
		not_null<Main::Session*> session,
		ChatHelpers::ForwardedMessagePhraseArgs args) {
	const auto phrase = rpl::variable<TextWithEntities>(
		ChatHelpers::ForwardedMessagePhrase(args)).current();
	if (phrase.empty()) {
		return;
	}
	const auto icon = ChatHelpers::ForwardedMessagePhraseIcon(args);
	base::call_delayed(st::boxDuration, session, [=] {
		if (!show->valid()) {
			return;
		}
		show->showToast({
			.text = phrase,
			.filter = ChatHelpers::ForwardedToSavedMessagesFilter(session),
			.iconLottie = icon,
			.iconLottieSize = st::toastLottieIconSize,
		});
	});
}

ShareBox::CountMessagesCallback ShareBox::DefaultForwardCountMessages(
		not_null<History*> history,
		MessageIdsList msgIds) {
	return [=](const TextWithTags &comment) {
		const auto items = history->owner().idsToItems(msgIds);
		return int(items.size())
			+ CountSharedTextParts(&history->session(), comment);
	};
}

ShareBox::SubmitCallback ShareBox::DefaultForwardCallback(
		std::shared_ptr<Ui::Show> show,
		not_null<History*> history,
		MessageIdsList msgIds,
		std::optional<TimeId> videoTimestamp) {
	struct State final {
		size_t pending = 0;
		bool failed = false;
	};
	const auto state = std::make_shared<State>();
	return [=](
			std::vector<not_null<Data::Thread*>> &&result,
			Fn<bool()> checkPaid,
			TextWithTags comment,
			Api::SendOptions options,
			Data::ForwardOptions forwardOptions) {
		if (state->pending) {
			return; // Share clicked already.
		}
		state->failed = false;

		const auto items = history->owner().idsToItems(msgIds);
		const auto existingIds = history->owner().itemsToIds(items);
		if (existingIds.empty() || result.empty()) {
			return;
		}
		const auto hasSecret = ranges::any_of(result, [](const auto thread) {
			return thread->peer()->isSecretChat();
		});
		if (hasSecret
			&& (items.size() != msgIds.size()
				|| options.scheduled
				|| options.sendAs
				|| options.shortcutId)) {
			show->showToast(tr::lng_secret_forward_unavailable(tr::now));
			return;
		}
		if (HistoryView::Controls::HasRichPage(items)) {
			forwardOptions = HistoryView::Controls::NormalizeForwardOptions(
				&history->session(),
				items,
				forwardOptions);
		}

		const auto error = GetErrorForSending(
			result,
			{ .forward = &items, .text = &comment });
		if (error.error) {
			show->showBox(MakeSendErrorBox(error, result.size() > 1));
			return;
		} else if (!checkPaid()) {
			return;
		}

		using Flag = MTPmessages_ForwardMessages::Flag;
		const auto commonSendFlags = Flag(0)
			| Flag::f_with_my_score
			| (options.scheduled ? Flag::f_schedule_date : Flag(0))
			| ((options.scheduled && options.scheduleRepeatPeriod)
				? Flag::f_schedule_repeat_period
				: Flag(0))
			| ((forwardOptions != Data::ForwardOptions::PreserveInfo)
				? Flag::f_drop_author
				: Flag(0))
			| ((forwardOptions == Data::ForwardOptions::NoNamesAndCaptions)
				? Flag::f_drop_media_captions
				: Flag(0))
			| (videoTimestamp.has_value()
				? Flag::f_video_timestamp
				: Flag(0));
		const auto ranges = CollectForwardRanges(items);
		if (ranges.empty()) {
			return;
		}
		auto &api = history->session().api();
		auto &histories = history->owner().histories();
		const auto donePhraseArgs = CreateForwardedMessagePhraseArgs(
			result,
			msgIds);
		const auto background = hasSecret
			&& ranges::any_of(items, [](not_null<HistoryItem*> item) {
				const auto media = item->media();
				return media
					&& !media->webpage()
					&& (media->photo() || media->document());
			});
		const auto showRecentForwardsToSelf = result.size() == 1
			&& result.front()->peer()->isSelf()
			&& history->session().premium();
		state->pending = 1;
		for (const auto &thread : result) {
			state->pending += thread->peer()->isSecretChat() ? 1 : ranges.size();
		}
		const auto finish = [=](bool success) {
			state->failed |= !success;
			if (!--state->pending && show->valid()) {
				if (!hasSecret) {
					show->hideLayer();
				}
				if (!state->failed && !background) {
					ShowForwardedMessageToast(
						show,
						&history->session(),
						donePhraseArgs);
				}
			}
		};
		for (const auto &thread : result) {
			const auto peer = thread->peer();
			if (const auto secret = peer->asSecretChat()) {
				const auto done = [=](SecretChats::ForwardResult result) {
					const auto sent = result.complete();
					if (!sent && !state->failed && show->valid()) {
						show->showToast(
							tr::lng_secret_forward_failed(tr::now));
					}
					finish(sent);
				};
				SecretChats::Forward(
					secret,
					{ .ids = existingIds, .options = forwardOptions },
					comment,
					done,
					{},
					ShouldSendSilent(peer, options));
				continue;
			}
			const auto threadHistory = thread->owningHistory();
			const auto forum = threadHistory->asForum();
			const auto needNewTopic = forum
				&& forum->bot()
				&& Data::IsBotUserCreatesTopics(peer)
				&& !thread->asTopic();
			const auto effectiveThread = [&]() -> not_null<Data::Thread*> {
				if (needNewTopic) {
					const auto topic = forum->reserveNewBotTopic();
					Assert(topic != nullptr);
					return topic;
				}
				return thread;
			}();

			if (!comment.text.isEmpty()) {
				auto message = Api::MessageToSend(
					Api::SendAction::FromOutsideChat(
						effectiveThread,
						options));
				message.textWithTags = comment;
				api.sendMessage(std::move(message));
			}

			const auto topicRootId = effectiveThread->topicRootId();
			const auto sublistPeer = needNewTopic
				? nullptr
				: thread->maybeSublistPeer();
			const auto fromPeer = history->peer;
			const auto requestFail = [=](
					const MTP::Error &error,
					const MTP::Response &) {
				const auto type = error.type();
				if (type.startsWith(
						u"ALLOW_PAYMENT_REQUIRED_"_q)) {
					history->session().api().sendMessageFail(
						type,
						peer,
						0,
						FullMsgId(),
						show);
				} else if (type
					== u"VOICE_MESSAGES_FORBIDDEN"_q) {
					show->showToast(
						tr::lng_restricted_send_voice_messages(
							tr::now,
							lt_user,
							peer->name()));
				}
				finish(false);
			};
			for (const auto &range : ranges) {
				const auto msgCount = int(range.items.size());
				const auto starsPaid = std::min(
					options.starsApproved,
					msgCount * peer->starsPerMessageChecked());
				if (starsPaid) {
					options.starsApproved -= starsPaid;
				}
				const auto item = range.items.front();
				if (item->isSavedMusicItem()) {
					auto action = Api::SendAction(effectiveThread, options);
					action.options.starsApproved = starsPaid;
					if (sublistPeer) {
						action.replyTo.monoforumPeerId = sublistPeer->id;
					}
					Api::ForwardSavedMusic(action, item, finish);
					continue;
				}
				const auto mtpMsgIds = ForwardRangeIds(
					&history->session(),
					range);
				const auto sendFlags = commonSendFlags
					| (ShouldSendSilent(peer, options)
						? Flag::f_silent
						: Flag(0))
					| (options.shortcutId
						? Flag::f_quick_reply_shortcut
						: Flag(0))
					| (starsPaid ? Flag::f_allow_paid_stars : Flag())
					| (sublistPeer ? Flag::f_reply_to : Flag())
					| (options.suggest ? Flag::f_suggested_post : Flag())
					| (options.effectId ? Flag::f_effect : Flag())
					| (range.fromEphemeral
						? Flag::f_from_ephemeral
						: Flag(0));
				auto buildMessage = [=](
						not_null<History*> history,
						FullReplyTo replyTo)
					-> Data::Histories::PreparedMessage {
					const auto kGeneralId
						= Data::ForumTopic::kGeneralId;
					const auto realTopMsgId
						= (replyTo.topicRootId == kGeneralId)
						? MsgId(0)
						: replyTo.topicRootId;
					auto flags = sendFlags;
					if (realTopMsgId) {
						flags |= Flag::f_top_msg_id;
					} else {
						flags &= ~Flag::f_top_msg_id;
					}
					auto randoms = QVector<MTPlong>(msgCount);
					for (auto &value : randoms) {
						value = base::RandomValue<MTPlong>();
					}
					return MTPmessages_ForwardMessages(
						MTP_flags(flags),
						fromPeer->input(),
						MTP_vector<MTPint>(mtpMsgIds),
						MTP_vector<MTPlong>(randoms),
						history->peer->input(),
						MTP_int(realTopMsgId),
						(sublistPeer
							? MTP_inputReplyToMonoForum(
								sublistPeer->input())
							: MTPInputReplyTo()),
						MTP_int(options.scheduled),
						MTP_int(options.scheduleRepeatPeriod),
						MTP_inputPeerEmpty(),
						Data::ShortcutIdToMTP(
							&history->session(),
							options.shortcutId),
						MTP_long(options.effectId),
						MTP_int(videoTimestamp.value_or(0)),
						MTP_long(starsPaid),
						Api::SuggestToMTP(options.suggest));
				};
				histories.sendPreparedMessage(
					threadHistory,
					FullReplyTo{ .topicRootId = topicRootId },
					uint64(0),
					std::move(buildMessage),
					[=](const MTPUpdates &updates,
							const MTP::Response &) {
						if (showRecentForwardsToSelf) {
							ApiWrap::ProcessRecentSelfForwards(
								&threadHistory->session(),
								updates,
								peer->id,
								history->peer->id);
						}
						finish(true);
					},
					requestFail);
			}
		}
		if (hasSecret && show->valid()) {
			show->hideLayer();
			if (background && !state->failed) {
				show->showToast(tr::lng_secret_forward_started(tr::now));
			}
		}
		finish(true);
	};
}

ShareBoxStyleOverrides DarkShareBoxStyle() {
	using namespace HistoryView;

	const auto schedule = [&] {
		auto date = Ui::ChooseDateTimeStyleArgs();
		date.labelStyle = &st::groupCallBoxLabel;
		date.dateFieldStyle = &st::groupCallScheduleDateField;
		date.timeFieldStyle = &st::groupCallScheduleTimeField;
		date.separatorStyle = &st::callMuteButtonLabel;
		date.atStyle = &st::callMuteButtonLabel;
		date.calendarStyle = &st::groupCallCalendarColors;

		auto st = ScheduleBoxStyleArgs();
		st.topButtonStyle = &st::groupCallMenuToggle;
		st.popupMenuStyle = &st::groupCallPopupMenu;
		st.chooseDateTimeArgs = std::move(date);
		return st;
	};
	return {
		.multiSelect = &st::groupCallMultiSelect,
		.comment = &st::groupCallShareBoxComment,
		.peerList = &st::groupCallShareBoxList,
		.label = &st::groupCallField,
		.checkbox = &st::groupCallCheckbox,
		.scheduleBox = std::make_shared<ScheduleBoxStyleArgs>(schedule()),
	};
}

void FastShareMessage(
		std::shared_ptr<Main::SessionShow> show,
		not_null<HistoryItem*> item,
		ShareBoxStyleOverrides st,
		Window::SessionController *controller) {
	const auto history = item->history();
	const auto owner = &history->owner();
	const auto session = &history->session();
	const auto msgIds = owner->itemOrItsGroup(item);
	const auto isGame = item->getMessageBot()
		&& item->media()
		&& (item->media()->game() != nullptr);
	const auto canCopyLink = item->hasDirectLink() || isGame;

	const auto items = owner->idsToItems(msgIds);
	const auto hasCaptions = ranges::any_of(items, [](auto item) {
		return item->media()
			&& !item->originalText().text.isEmpty()
			&& item->media()->allowsEditCaption();
	});
	const auto hasOnlyForcedForwardedInfo = hasCaptions
		? false
		: ranges::all_of(items, [](auto item) {
			return item->media() && item->media()->forceForwardedInfo();
		});
	const auto canShowRichForwardOptions
		= !HistoryView::Controls::HasRichPage(items)
		|| HistoryView::Controls::CanHideForwardAuthor(session, items);

	const auto qrLink = [=]() -> QString {
		const auto item = owner->message(msgIds[0]);
		if (!item) {
			return {};
		} else if (item->hasDirectLink()) {
			return session->api().exportDirectMessageLink(item, false);
		}
		const auto bot = item->getMessageBot();
		const auto game = item->media() ? item->media()->game() : nullptr;
		return (bot && game)
			? session->createInternalLinkFull(
				bot->username() + u"?game="_q + game->shortName)
			: QString();
	};
	auto copyCallback = [=] {
		const auto item = owner->message(msgIds[0]);
		if (!item) {
			return;
		} else if (item->hasDirectLink()) {
			using namespace HistoryView;
			CopyPostLink(show, item->fullId(), Context::History);
		} else if (const auto link = qrLink(); !link.isEmpty()) {
			QGuiApplication::clipboard()->setText(link);
			show->showToast({
				.text = { tr::lng_share_game_link_copied(tr::now) },
				.iconLottie = u"toast/voip_invite"_q,
				.iconLottieSize = st::toastLottieIconSize,
			});
		}
	};

	const auto requiredRight = item->requiredSendRight();
	const auto requiresInline = item->requiresSendInlineRight();
	auto filterCallback = [=](not_null<Data::Thread*> thread) {
		if (thread->peer()->isSecretChat()) {
			const auto current = owner->idsToItems(msgIds);
			return current.size() == msgIds.size()
				&& SecretChats::CanForward(thread->peer(), current);
		} else if (const auto user = thread->peer()->asUser()) {
			if (user->canSendIgnoreMoneyRestrictions()) {
				return true;
			}
		}
		return Data::CanSend(thread, requiredRight)
			&& (!requiresInline
				|| Data::CanSend(thread, ChatRestriction::SendInline))
			&& (!isGame || !thread->peer()->isBroadcast());
	};
	auto copyLinkCallback = canCopyLink
		? Fn<void()>(std::move(copyCallback))
		: Fn<void()>();
	auto descriptor = ShareBox::Descriptor{
		.session = session,
		.copyCallback = std::move(copyLinkCallback),
		.qrLink = qrLink,
		.qrPeer = isGame ? item->getMessageBot() : history->peer.get(),
		.countMessagesCallback = ShareBox::DefaultForwardCountMessages(
			history,
			msgIds),
		.submitCallback = ShareBox::DefaultForwardCallback(
			show,
			history,
			msgIds),
		.filterCallback = std::move(filterCallback),
		.st = st,
		.forwardOptions = {
			.sendersCount = ItemsForwardSendersCount(items),
			.captionsCount = ItemsForwardCaptionsCount(items),
			.show = !hasOnlyForcedForwardedInfo
				&& canShowRichForwardOptions,
		},
		.moneyRestrictionError = ShareMessageMoneyRestrictionError(),
	};
	if (controller && Media::Stories::CanRepostMessageToStory(item)) {
		const auto repostId = item->fullId();
		descriptor.repostStoryCallback = [=] {
			if (const auto item = owner->message(repostId)) {
				Media::Stories::RepostMessageToStory(controller, item);
			}
		};
	}
	show->show(
		Box<ShareBox>(std::move(descriptor)),
		Ui::LayerOption::CloseOther);
}

void FastShareMessageToSelf(
		std::shared_ptr<Main::SessionShow> show,
		not_null<HistoryItem*> item) {
	const auto self = show->session().user();
	auto &owner = self->owner();
	const auto items = owner.idsToItems(owner.itemOrItsGroup(item));
	const auto donePhraseArgs = ChatHelpers::ForwardedMessagePhraseArgs{
		.toCount = 1,
		.singleMessage = (items.size() == 1),
		.to1 = self,
		.to2 = nullptr,
	};
	auto sendAction = Api::SendAction(owner.history(self));
	sendAction.clearDraft = false;
	show->session().api().forwardMessages(
		Data::ResolvedForwardDraft{ .items = items },
		std::move(sendAction),
		[=] {
			auto phrase = rpl::variable<TextWithEntities>(
				ChatHelpers::ForwardedMessagePhrase(
					donePhraseArgs)).current();
			if (!phrase.empty()) {
				show->showToast({
					.text = std::move(phrase),
					.filter = ChatHelpers::ForwardedToSavedMessagesFilter(
						&show->session()),
					.iconLottie = ChatHelpers::ForwardedMessagePhraseIcon(
						donePhraseArgs),
					.iconLottieSize = st::toastLottieIconSize,
				});
			}
		});
}

void FastShareMessage(
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> item,
		ShareBoxStyleOverrides st) {
	FastShareMessage(controller->uiShow(), item, st, controller.get());
}

void FastShareLink(
		not_null<Window::SessionController*> controller,
		const QString &url,
		ShareBoxStyleOverrides st) {
	FastShareLink(controller->uiShow(), url, st);
}

void FastShareLink(
		std::shared_ptr<Main::SessionShow> show,
		const QString &url,
		ShareBoxStyleOverrides st) {
	const auto box = std::make_shared<base::weak_qptr<Ui::BoxContent>>();
	const auto sending = std::make_shared<bool>();
	auto copyCallback = [=] {
		QGuiApplication::clipboard()->setText(url);
		show->showToast({
			.text = { tr::lng_background_link_copied(tr::now) },
			.iconLottie = u"toast/voip_invite"_q,
			.iconLottieSize = st::toastLottieIconSize,
		});
	};
	auto countMessagesCallback = [=](const TextWithTags &comment) {
		return CountSharedTextParts(
			&show->session(),
			ShareLinkText(url, comment));
	};
	auto submitCallback = [=](
			std::vector<not_null<::Data::Thread*>> &&result,
			Fn<bool()> checkPaid,
			TextWithTags &&comment,
			Api::SendOptions options,
			::Data::ForwardOptions) {
		if (*sending || result.empty()) {
			return;
		}

		const auto error = GetErrorForSending(
			result,
			{ .text = &comment });
		if (error.error) {
			if (const auto weak = *box) {
				weak->getDelegate()->show(
					MakeSendErrorBox(error, result.size() > 1));
			}
			return;
		} else if (!checkPaid()) {
			return;
		}

		*sending = true;
		const auto text = ShareLinkText(url, std::move(comment));
		auto &api = show->session().api();
		for (const auto &thread : result) {
			auto message = Api::MessageToSend(
				Api::SendAction::FromOutsideChat(thread, options));
			message.textWithTags = text;
			api.sendMessage(std::move(message));
		}
		if (*box) {
			(*box)->closeBox();
		}
		show->showToast(tr::lng_share_done(tr::now));
	};
	auto filterCallback = [](not_null<::Data::Thread*> thread) {
		if (const auto user = thread->peer()->asUser()) {
			if (user->canSendIgnoreMoneyRestrictions()) {
				return true;
			}
		}
		return ::Data::CanSend(thread, ChatRestriction::SendOther);
	};
	*box = show->show(
		Box<ShareBox>(ShareBox::Descriptor{
			.session = &show->session(),
			.copyCallback = std::move(copyCallback),
			.qrLink = [=] { return url; },
			.countMessagesCallback = std::move(countMessagesCallback),
			.submitCallback = std::move(submitCallback),
			.filterCallback = std::move(filterCallback),
			.st = st,
			.moneyRestrictionError = ShareMessageMoneyRestrictionError(),
		}),
		Ui::LayerOption::KeepOther,
		anim::type::normal);
}

TextWithTags ShareLinkText(const QString &link, TextWithTags comment) {
	if (comment.empty()) {
		return { link };
	}
	comment.text = link + "\n" + comment.text;
	const auto add = link.size() + 1;
	for (auto &tag : comment.tags) {
		tag.offset += add;
	}
	return comment;
}

base::weak_qptr<Ui::BoxContent> FastShareImage(
		std::shared_ptr<Main::SessionShow> show,
		QImage image,
		const QString &caption) {
	const auto box = std::make_shared<base::weak_qptr<Ui::BoxContent>>();
	const auto sending = std::make_shared<bool>();
	const auto countMessages = [=](const TextWithTags &comment) {
		return 1 + CountSharedTextParts(&show->session(), comment);
	};
	auto submitCallback = [=](
			std::vector<not_null<::Data::Thread*>> &&result,
			Fn<bool()> checkPaid,
			TextWithTags &&comment,
			Api::SendOptions options,
			::Data::ForwardOptions) {
		if (*sending || result.empty()) {
			return;
		}

		const auto error = GetErrorForSending(
			result,
			{ .text = &comment, .messagesCount = countMessages(comment) });
		if (error.error) {
			if (const auto weak = *box) {
				weak->getDelegate()->show(
					MakeSendErrorBox(error, result.size() > 1));
			}
			return;
		} else if (!checkPaid()) {
			return;
		}

		*sending = true;
		auto &api = show->session().api();
		for (const auto &thread : result) {
			auto action = Api::SendAction::FromOutsideChat(thread, options);
			if (!comment.empty()) {
				auto message = Api::MessageToSend(action);
				message.textWithTags = comment;
				api.sendMessage(std::move(message));
			}
			auto list = Storage::PrepareMediaFromImage(
				QImage(image),
				QByteArray(),
				st::sendMediaPreviewSize);
			auto &file = list.files.front();
			file.caption = TextWithTags{ caption };
			file.sendLargePhotos = true;
			api.sendFiles(
				std::move(list),
				SendMediaType::Photo,
				nullptr,
				std::move(action));
		}
		if (*box) {
			(*box)->closeBox();
		}
		show->showToast(tr::lng_share_done(tr::now));
	};
	auto filterCallback = [](not_null<::Data::Thread*> thread) {
		if (const auto user = thread->peer()->asUser()) {
			if (user->canSendIgnoreMoneyRestrictions()) {
				return true;
			}
		}
		return ::Data::CanSend(thread, ChatRestriction::SendPhotos);
	};
	*box = show->show(
		Box<ShareBox>(ShareBox::Descriptor{
			.session = &show->session(),
			.countMessagesCallback = countMessages,
			.submitCallback = std::move(submitCallback),
			.filterCallback = std::move(filterCallback),
			.moneyRestrictionError = ShareMessageMoneyRestrictionError(),
		}),
		Ui::LayerOption::KeepOther,
		anim::type::normal);
	return *box;
}

auto ShareMessageMoneyRestrictionError()
-> Fn<RecipientMoneyRestrictionError(not_null<UserData*>)> {
	return WriteMoneyRestrictionError;
}
