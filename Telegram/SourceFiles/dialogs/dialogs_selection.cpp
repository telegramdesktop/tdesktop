/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_selection.h"

#include "api/api_blocked_peers.h"
#include "api/api_chat_filters.h"
#include "apiwrap.h"
#include "boxes/choose_filter_box.h"
#include "boxes/premium_limits_box.h"
#include "core/application.h"
#include "data/notify/data_notify_settings.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_histories.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_archive.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_inner_widget.h"
#include "dialogs/dialogs_undo.h"
#include "history/history.h"
#include "history/history_undo.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_mark_as_read.h"
#include "ui/boxes/confirm_box.h"
#include "ui/controls/action_bar.h"
#include "ui/controls/declarative_view.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/popup_menu.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_dialogs.h"
#include "styles/style_dialogs_widget.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

#include <QtCore/QMap>
#include <QtCore/QMimeData>

namespace Dialogs {
namespace {

[[nodiscard]] bool CanBlock(not_null<History*> history) {
	const auto user = history->peer->asUser();
	return user
		&& !user->isSelf()
		&& !user->isInaccessible()
		&& !user->isSupport()
		&& !user->isNotificationsUser()
		&& !user->isRepliesChat()
		&& !user->isVerifyCodes()
		&& !user->isBlocked();
}

[[nodiscard]] bool CanRevokePrivateHistory(not_null<History*> history) {
	const auto peer = history->peer;
	return peer->isUser() && peer->canRevokeFullHistory();
}

} // namespace

void InnerWidget::forEachVisibleChat(Fn<void(History*)> callback) const {
	const auto skip = dialogsOffset();
	const auto bottom = _visibleBottom - skip;
	const auto &list = _shownList->all();
	for (auto i = list.findByY(_visibleTop - skip); i != list.cend(); ++i) {
		const auto row = *i;
		if (row->top() >= bottom) {
			break;
		}
		if (const auto history = row->history()) {
			callback(history);
		}
	}
}

bool InnerWidget::canDragSelect() const {
	return _selectionPress
		&& !_qdragging
		&& _pressButton == Qt::LeftButton
		&& _pressed
		&& selecting()
		&& canSelectChat(_pressed->history());
}

void InnerWidget::updateDragSelection(QPoint globalPosition) {
	_selection->updateDrag(
		_shownList,
		_pressed,
		mapFromGlobal(globalPosition).y() - dialogsOffset());
}

bool InnerWidget::toggleChatByKey(Qt::KeyboardModifiers modifiers) {
	if (!_selection
		|| _state != WidgetState::Default
		|| _openedCommunity
		|| _openedForum
		|| _savedSublists) {
		return false;
	}
	if (!_selected || !Selection::CanSelect(_selected->history())) {
		const auto top = _visibleTop - dialogsOffset();
		const auto &list = _shownList->all();
		for (auto i = list.findByY(top); i != list.cend(); ++i) {
			const auto row = i->get();
			if (Selection::CanSelect(row->history())) {
				const auto index = row->index()
					+ int(_collapsedRows.size())
					- int(_skipTopDialog);
				selectChildByIndex(index);
				break;
			}
		}
	}
	if (_selected) {
		const auto history = _selected->history();
		_selection->toggle(
			_shownList,
			history,
			_selection->contains(history) ? Qt::NoModifier : modifiers);
	}
	return true;
}

Selection::Selection(
	not_null<InnerWidget*> inner,
	not_null<Window::SessionController*> controller,
	not_null<Ui::RpWidget*> parent,
	not_null<Ui::RpWidget*> header,
	Fn<bool(History*)> repaint,
	Fn<void()> modeChanged)
: _inner(inner)
, _controller(controller)
, _parent(parent)
, _header(header)
, _repaint(std::move(repaint))
, _modeChanged(std::move(modeChanged))
, _check(st::defaultPeerListCheck, nullptr) {
	_check.setChecked(true, anim::type::instant);
}

Selection::~Selection() = default;

bool Selection::CanSelect(History *history) {
	if (!history || history->useTopPromotion()) {
		return false;
	}
	const auto channel = history->peer->asChannel();
	return !channel || !channel->isCommunity();
}

bool Selection::contains(History *history) const {
	return _selected.contains(history);
}

bool Selection::canDragToField() const {
	return ranges::all_of(_selected, [](History *history) {
		return !history->peer->username().isEmpty();
	});
}

void Selection::prepareDrag(
		not_null<IndexedList*> list,
		not_null<QMimeData*> data) {
	if (_controller->session().data().chatsFilters().has()) {
		_folderDrag = PrepareSelectedChatsDrag(
			_controller,
			_inner->filterId(),
			data,
			{ _selected.begin(), _selected.end() },
			crl::guard(_inner, [=] { clear(); }));
	}
	auto names = QMap<int, QString>();
	for (const auto history : _selected) {
		const auto username = history->peer->username();
		const auto row = list->getRow(history);
		if (username.isEmpty() || !row) {
			return;
		}
		names.insert(row->index(), '@' + username);
	}
	data->setData(
		u"application/x-telegram-input-field"_q,
		names.values().join(u'\n').toUtf8());
}

void Selection::updateDrag(
		not_null<IndexedList*> list,
		not_null<Row*> from,
		int y) {
	const auto start = from->index();
	const auto reset = _drag
		&& (_drag->from != start || _drag->till >= list->size());
	if (!reset) {
		const auto row = _drag ? list->cbegin()[_drag->till] : from;
		if (y >= row->top() && y < row->top() + row->height()) {
			return;
		}
	}
	const auto end = list->rowAtY(std::clamp(y, 0, list->height() - 1));
	if (!end) {
		return;
	}
	const auto till = end->index();
	if (!_drag && start == till) {
		return;
	}
	const auto previous = _drag ? _drag->changed.size() : 0;
	if (!_drag || reset) {
		if (_drag) {
			_changing.clear();
			_repaint(nullptr);
		}
		_anchor = contains(from->history()) ? nullptr : from->history();
		_drag = Drag{
			.from = start,
			.till = start,
			.check = (_anchor != nullptr),
			.changed = { from->history() },
		};
		animate(from->history(), _drag->check);
	} else if (_drag->till == till) {
		return;
	}
	auto &drag = *_drag;
	const auto step = (till > drag.till) ? 1 : -1;
	while (drag.till != till) {
		const auto growing = (drag.till - start) * step >= 0;
		const auto index = growing ? (drag.till + step) : drag.till;
		drag.till += step;
		const auto history = list->cbegin()[index]->history();
		if (!CanSelect(history) || contains(history) == drag.check) {
			continue;
		}
		if (growing) {
			drag.changed.emplace(history);
		} else {
			drag.changed.erase(history);
		}
		animate(history, growing ? drag.check : !drag.check);
	}
	if (reset || drag.changed.size() != previous) {
		const auto delta = int(drag.changed.size());
		const auto count = int(_selected.size());
		_barUpdates.fire(drag.check ? count + delta : count - delta);
	}
}

void Selection::finishDrag() {
	_folderDrag.destroy();
	if (!_drag) {
		return;
	}
	auto drag = std::move(*_drag);
	_drag.reset();
	if (drag.check) {
		_selected.merge(drag.changed);
	} else {
		for (const auto history : drag.changed) {
			_selected.erase(history);
		}
	}
	refresh();
	if (!active()) {
		_modeChanged();
	}
}

void Selection::toggle(
		not_null<IndexedList*> list,
		History *history,
		Qt::KeyboardModifiers modifiers) {
	if (_drag || !CanSelect(history) || !list->contains(history)) {
		return;
	}
	const auto wasActive = active();
	const auto start = (_anchor && (modifiers & Qt::ShiftModifier))
		? list->getRow(_anchor)
		: nullptr;
	if (start && _anchor != history) {
		auto first = list->find(start);
		auto last = list->find(list->getRow(history));
		if (first > last) {
			std::swap(first, last);
		}
		for (; first <= last; ++first) {
			if (const auto item = (*first)->history()
				; CanSelect(item) && _selected.emplace(item).second) {
				animate(item, true);
			}
		}
	} else {
		const auto checked = _selected.emplace(history).second;
		if (!checked) {
			_selected.erase(history);
		}
		_anchor = checked ? history : nullptr;
		animate(history, checked);
	}
	refresh();
	if (wasActive != active()) {
		_modeChanged();
	}
}

void Selection::animate(History *history, bool checked) {
	if (!_repaint(history) || anim::Disabled()) {
		_changing.erase(history);
		return;
	}
	const auto [i, inserted] = _changing.try_emplace(
		history,
		st::defaultPeerListCheck,
		[=] { _repaint(history); });
	auto &check = i->second;
	if (inserted) {
		check.setChecked(!checked, anim::type::instant);
	}
	check.setChecked(checked);
	check.setFinishedCallback([=] { _changing.erase(history); });
}

QRect Selection::CheckRect() {
	const auto &row = st::defaultDialogRow;
	const auto &check = st::defaultPeerListCheck;
	const auto offset = row.photoSize - check.size;
	const auto size = check.size + 2 * check.width;
	return QRect(
		row.padding.left() + offset,
		row.padding.top() + offset,
		size,
		size);
}

void Selection::paint(QPainter &p, History *history, int width) const {
	const auto i = _changing.find(history);
	if (i == _changing.end()) {
		const auto checked = (_drag && _drag->changed.contains(history))
			? _drag->check
			: contains(history);
		if (!checked) {
			return;
		}
	}
	const auto &check = (i == _changing.end()) ? _check : i->second;
	const auto rect = CheckRect();
	const auto skip = st::defaultPeerListCheck.width;
	check.paint(p, rect.x() + skip, rect.y() + skip, width);
}

void Selection::remove(History *history) {
	if (_drag) {
		_drag->from = -1;
		_drag->changed.erase(history);
	}
	if (history == _anchor) {
		_anchor = nullptr;
	}
	_changing.erase(history);
	if (_selected.erase(history)) {
		refresh();
		if (!active()) {
			_drag.reset();
			_changing.clear();
			_repaint(nullptr);
			_modeChanged();
		}
	}
}

void Selection::clear(anim::type animated) {
	if (_drag || animated == anim::type::instant) {
		_drag.reset();
		_changing.clear();
		_repaint(nullptr);
	}
	if (active()) {
		_anchor = nullptr;
		if (animated == anim::type::normal) {
			_inner->forEachVisibleChat([=](History *history) {
				if (contains(history)) {
					animate(history, false);
				}
			});
			std::erase_if(_changing, [](const auto &entry) {
				return entry.second.checked();
			});
		}
		_selected.clear();
		refresh(animated);
		_modeChanged();
	}
}

void Selection::setupBar() {
	namespace D = Ui::Declarative;
	const auto edge = st::dialogsFilterPadding.x();
	const auto skip = st::dialogsFilterSkip;
	const auto &button = st::dialogsSelectionButton;
	auto args = D::Slide::Args{
		.under = _header,
		.background = st::dialogsBg,
		.accessibleName = _barUpdates.events() | rpl::map([](int count) {
			return tr::lng_dialogs_selected(tr::now, lt_count, count);
		}),
	};
	const auto view = _bar.emplace(_parent, std::move(args))->entity();
	auto row = D::Row({
		.padding = { edge, 0, edge, 0 },
		.children = {
			view->button({
				.st = st::dialogsSelectionCancel,
				.text = tr::lng_cancel(tr::now),
				.execute = [=] { clear(); },
				.bind = &_cancelButton,
			}),
			D::Padding(
				{ skip, 0, skip, 0 },
				view->number({
					.value = _barUpdates.events(),
					.font = st::semiboldFont,
					.fg = st::windowFg,
					.reserve = u"0000"_q,
				})),
			D::Actions(
				view,
				{
					.st = button,
					.maxActions = ActionCount,
					.maxStep = st::dialogsMenuToggle.width,
					.transition = {
						.enter = QPoint(0, -st::semiboldFont->height),
						.exit = QPoint(0, st::semiboldFont->height),
						.duration = st::slideWrapDuration,
						.easing = anim::easeOutCirc,
					},
					.items = _barUpdates.events() | rpl::filter([=] {
						return !_drag;
					}) | rpl::map([=] { return actions(); }),
					.bind = &_actions,
				}),
			D::CenterWhenNarrow(
				view->button({
					.st = button,
					.text = tr::lng_profile_action_short_more(tr::now),
					.execute = [=] { showMenu(menuPosition()); },
					.bind = &_menuButton,
				})),
		},
	});
	view->setContent(std::move(row));
}

QPoint Selection::menuPosition() const {
	return _menuButton->mapToGlobal(
		QPoint(_menuButton->width(), _menuButton->height()));
}

void Selection::refresh(anim::type animated) {
	_folderDrag.destroy();
	if (_menu) {
		_menu->hideMenu();
	}
	if (!active()) {
		_watch.destroy();
		_bar->toggle(false, animated);
		return;
	}
	if (!_bar) {
		setupBar();
	}
	if (!_watch) {
		watchActions();
	}
	_barUpdates.fire(int(_selected.size()));
	_bar->toggle(true, animated);
}

void Selection::watchActions() {
	using Flag = Data::HistoryUpdate::Flag;
	auto &changes = _controller->session().changes();
	const auto update = [=](History *history) {
		if (!_drag && contains(history)) {
			_barUpdates.fire(int(_selected.size()));
		}
	};
	changes.historyUpdates(
		Flag::IsPinned | Flag::UnreadView | Flag::Folder
	) | rpl::on_next([=](const Data::HistoryUpdate &change) {
		update(change.history);
	}, _watch);
	changes.peerUpdates(
		Data::PeerUpdate::Flag::Notifications
	) | rpl::on_next([=](const Data::PeerUpdate &change) {
		update(change.peer->owner().historyLoaded(change.peer));
	}, _watch);
}

void Selection::showMenu(std::optional<QPoint> mousePosition) {
	_menu = base::make_unique_q<Ui::PopupMenu>(
		_parent,
		st::popupMenuWithIcons);
	using Source = Ui::Menu::TriggeredSource;
	const auto source = mousePosition ? Source::Mouse : Source::Keyboard;
	_actions->fillMenu(_menu.get(), source);
	const auto add = Ui::Menu::CreateAddActionCallback(_menu);
	add({
		.text = tr::lng_filters_title(tr::now),
		.handler = nullptr,
		.icon = &st::menuIconAddToFolder,
		.fillSubmenu = [=](not_null<Ui::PopupMenu*> menu) {
			FillSelectedChatsFilterMenu(
				_controller,
				menu,
				{ _selected.begin(), _selected.end() },
				[=] { clear(); });
		},
		.submenuSt = &st::foldersMenu,
	});
	if (allowed(Operation::Clear)) {
		add(
			tr::lng_profile_clear_history(tr::now),
			[=] { confirm(Operation::Clear); },
			&st::menuIconClear);
	}
	if (allowed(Operation::Block)) {
		add({
			.text = (_selected.size() > 1)
				? tr::lng_dialogs_block(tr::now)
				: (*_selected.begin())->peer->isBot()
				? tr::lng_profile_block_bot(tr::now)
				: tr::lng_profile_block_user(tr::now),
			.handler = [=] { confirm(Operation::Block); },
			.icon = &st::menuIconBlockAttention,
			.isAttention = true,
		});
	}
	if (allowed(Operation::Delete)) {
		add({
			.text = tr::lng_context_delete_selected(tr::now),
			.handler = [=] { confirm(Operation::Delete); },
			.icon = &st::menuIconDeleteAttention,
			.isAttention = true,
		});
	}
	if (source == Source::Keyboard || _cancelButton->isHidden()) {
		_menu->addSeparator();
		_menu->addAction(
			tr::lng_selected_clear(tr::now),
			[=] { clear(); },
			&st::menuIconCancel);
	}
	const auto menu = QPointer(_menu.get());
	menu->popup(mousePosition.value_or(menuPosition()));
	if (source == Source::Keyboard && menu) {
		menu->menu()->setShowSource(source);
	}
}

std::vector<Ui::ActionBarItem> Selection::actions() {
	auto result = std::vector<Ui::ActionBarItem>();
	const auto apply = [=](Fn<void(not_null<History*>)> change) {
		return [=] {
			const auto selected = _selected;
			clear();
			for (const auto history : selected) {
				change(history);
			}
		};
	};
	const auto read = ranges::any_of(_selected, [](History *history) {
		return MarkAsReadMenu::IsUnreadThread(history);
	});
	if (ranges::all_of(_selected, [=](History *history) {
		return history->canToggleUnread(read);
	})) {
		result.push_back({
			Read,
			read ? tr::lng_context_mark_read(tr::now)
				: tr::lng_context_mark_unread(tr::now),
			read ? &st::menuIconMarkRead : &st::menuIconMarkUnread,
			apply([=](not_null<History*> history) {
				if (read) {
					MarkAsReadMenu::MarkAsReadThread(history);
				} else {
					history->owner().histories().changeDialogUnreadMark(
						history,
						true);
				}
			}),
		});
	}
	if (ranges::none_of(_selected, [](History *history) {
		return history->peer->isSelf() || history->isForum();
	})) {
		const auto mute = ranges::any_of(_selected, [](History *history) {
			return !history->owner().notifySettings().isMuted(history);
		});
		result.push_back({
			Mute,
			mute ? tr::lng_mute_menu_mute(tr::now)
				: tr::lng_mute_menu_unmute(tr::now),
			mute ? &st::menuIconMute : &st::menuIconUnmute,
			apply([=](not_null<History*> history) {
				auto &settings = history->owner().notifySettings();
				if (settings.isMuted(history) != mute) {
					settings.update(
						history,
						mute
							? Data::MuteValue{ .forever = true }
							: Data::MuteValue{ .unmute = true });
				}
			}),
		});
	}
	if (ranges::all_of(_selected, [](History *history) {
		return Window::CanArchive(history, history->peer);
	})) {
		const auto archive = ranges::all_of(_selected, [](History *history) {
			return !Window::IsArchived(history);
		});
		result.push_back({
			Archive,
			archive ? tr::lng_archived_add(tr::now)
				: tr::lng_archived_remove(tr::now),
			archive ? &st::menuIconArchive : &st::menuIconUnarchive,
			[=] {
				auto change = std::vector<not_null<History*>>();
				for (const auto history : _selected) {
					if (Window::IsArchived(history) != archive) {
						change.push_back(history);
					}
				}
				clear();
				if (archive) {
					ArchiveChats(_controller->uiShow(), change);
				} else {
					_controller->session().api().toggleHistoriesArchived(
						change,
						false);
				}
			},
		});
	}
	if (ranges::all_of(_selected, [](History *history) {
		return history->folderKnown() && !history->fixedOnTopIndex();
	})) {
		const auto filterId = _inner->filterId();
		const auto pinned = ranges::all_of(_selected, [=](History *history) {
			return history->isPinnedDialog(filterId);
		});
		result.push_back({
			Pin,
			pinned ? tr::lng_context_unpin_from_top(tr::now)
				: tr::lng_context_pin_to_top(tr::now),
			pinned ? &st::menuIconUnpin : &st::menuIconPin,
			[=] { pin(!pinned); },
		});
	}
	return result;
}

void Selection::pin(bool pinned) {
	if (!active() || _controller->showFrozenError()) {
		return;
	}
	const auto filterId = _inner->filterId();
	const auto session = &_controller->session();
	auto &data = session->data();
	const auto folder = (*_selected.begin())->folder();
	auto change = std::vector<not_null<History*>>();
	for (const auto history : _selected) {
		if (history->isPinnedDialog(filterId) != pinned) {
			change.push_back(history);
		}
	}
	if (filterId) {
		const auto &filters = data.chatsFilters().list();
		const auto i = ranges::find(filters, filterId, &Data::ChatFilter::id);
		if (i == end(filters)) {
			return;
		}
		const auto extra = ranges::count_if(change, [&](History *history) {
			return !i->always().contains(history);
		});
		const auto count = int(i->always().size()) + extra;
		if (pinned && count > data.pinnedChatsLimit(filterId)) {
			_controller->show(Box(FilterPinsLimitBox, session, filterId));
			return;
		}
	} else if (pinned
		&& data.pinnedChatsOrder(folder).size() + change.size()
			> data.pinnedChatsLimit(folder)) {
		_controller->show(folder
			? Box(FolderPinsLimitBox, session)
			: Box(PinsLimitBox, session));
		return;
	}
	const auto position = [=](History *history) {
		return history->chatListLinks(filterId)->main->index();
	};
	ranges::sort(change, ranges::greater(), position);
	clear();
	for (const auto &history : change) {
		data.setChatPinned(history, filterId, pinned);
	}
	if (filterId) {
		Api::SaveNewFilterPinned(session, filterId);
	} else {
		session->api().savePinnedOrder(folder);
	}
}

bool Selection::allowed(Operation operation) const {
	if (operation == Operation::Block) {
		return ranges::any_of(_selected, CanBlock);
	}
	return ranges::all_of(_selected, [=](History *history) {
		const auto peer = history->peer;
		const auto single = (_selected.size() == 1);
		if (operation == Operation::Clear) {
			if (const auto channel = peer->asChannel()) {
				return channel->amIn()
					&& channel->isMegagroup()
					&& !channel->isPublic()
					&& !channel->isForum()
					&& !channel->isMonoforum();
			}
			return single || !peer->isSelf();
		}
		if (const auto channel = peer->asChannel()) {
			return channel->amIn()
				&& !channel->isMonoforum()
				&& (single || !channel->amCreator());
		} else if (const auto chat = peer->asChat()) {
			return single || !chat->amCreator();
		}
		return single || !peer->isSelf();
	});
}

void Selection::confirm(Operation operation) {
	if (!active() || !allowed(operation) || _controller->showFrozenError()) {
		return;
	}
	if (_selected.size() == 1) {
		const auto peer = (*_selected.begin())->peer;
		clear();
		if (operation == Operation::Clear) {
			Window::ClearHistoryHandler(_controller, peer)();
		} else if (operation == Operation::Block) {
			_controller->show(
				Box(
					Window::PeerMenuBlockUserBox,
					&_controller->window(),
					peer,
					v::null,
					v::null));
		} else {
			Window::DeleteAndLeaveHandler(_controller, peer)();
		}
		return;
	}
	const auto selected = _selected;
	auto block = std::vector<History*>();
	if (operation == Operation::Block) {
		std::copy_if(
			begin(selected),
			end(selected),
			std::back_inserter(block),
			CanBlock);
	}
	const auto count = (operation == Operation::Block)
		? block.size()
		: selected.size();
	const auto leave = ranges::any_of(_selected, [](History *history) {
		return !history->peer->isUser();
	});
	const auto text = (operation == Operation::Clear
		? tr::lng_dialogs_clear_sure
		: operation == Operation::Block
		? tr::lng_dialogs_block_sure
		: leave
		? tr::lng_dialogs_delete_leave_sure
		: tr::lng_dialogs_delete_sure)(tr::now, lt_count, count);
	const auto done = crl::guard(_bar.get(), [=](bool revoke, bool stop) {
		if (_selected != selected || !allowed(operation)) {
			return;
		}
		clear();
		if (operation == Operation::Delete) {
			auto chats = std::vector<ChatToDelete>();
			chats.reserve(selected.size());
			for (const auto history : selected) {
				const auto peer = history->peer;
				chats.push_back({
					peer,
					revoke && CanRevokePrivateHistory(history),
					stop && peer->isBot() && CanBlock(history),
				});
			}
			DeleteChatsWithUndo(std::move(chats));
		} else if (operation == Operation::Clear) {
			HistoryView::ClearWithUndo(
				{ begin(selected), end(selected) },
				revoke);
		} else {
			for (const auto history : block) {
				if (CanBlock(history)) {
					auto &api = history->session().api();
					api.blockedPeers().block(history->peer);
				}
			}
		}
	});
	const auto offerRevoke = (operation != Operation::Block)
		&& ranges::any_of(selected, CanRevokePrivateHistory);
	const auto offerStop = (operation == Operation::Delete)
		&& ranges::any_of(selected, [](History *history) {
			return history->peer->isBot() && CanBlock(history);
		});
	_controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		struct Options {
			Ui::Checkbox *revoke = nullptr;
			Ui::Checkbox *stop = nullptr;
		};
		const auto options = box->lifetime().make_state<Options>();
		auto args = Ui::ConfirmBoxArgs{
			.text = text,
			.confirmed = [=](Fn<void()> close) {
				const auto revoke = options->revoke
					&& options->revoke->checked();
				const auto stop = options->stop && options->stop->checked();
				close();
				done(revoke, stop);
			},
			.confirmText = (operation == Operation::Block)
				? tr::lng_blocked_list_confirm_ok()
				: (operation == Operation::Clear)
				? tr::lng_profile_clear_history()
				: tr::lng_box_delete(),
			.confirmStyle = &st::attentionBoxButton,
		};
		Ui::ConfirmBox(box, std::move(args));
		const auto add = [=](const QString &label) {
			return box->addRow(
				object_ptr<Ui::Checkbox>(
					box,
					label,
					false,
					st::defaultBoxCheckbox));
		};
		if (offerRevoke) {
			options->revoke = add(tr::lng_dialogs_delete_for_all(tr::now));
		}
		if (offerStop) {
			options->stop = add(tr::lng_dialogs_stop_bots(tr::now));
		}
	}));
}

} // namespace Dialogs
