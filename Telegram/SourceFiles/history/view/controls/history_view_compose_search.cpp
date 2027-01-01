/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_compose_search.h"

#include "api/api_messages_search_merged.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "base/weak_ptr.h"
#include "boxes/peer_list_box.h"
#include "core/click_handler_types.h"
#include "core/shortcuts.h"
#include "core/ui_integration.h"
#include "data/data_message_reactions.h"
#include "data/data_saved_messages.h"
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "dialogs/ui/chat_search_in.h"
#include "dialogs/ui/dialogs_layout.h"
#include "dialogs/dialogs_key.h"
#include "dialogs/dialogs_search_from_controllers.h" // SearchFromBox
#include "dialogs/dialogs_search_tags.h"
#include "history/view/controls/history_view_secret_search_record_row.h"
#include "history/view/history_view_context_menu.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "mainwidget.h"
#include "main/main_session.h"
#include "secret_chats/secret_chats_chat.h"
#include "secret_chats/secret_chats_instance.h"
#include "secret_chats/secret_chats_view_request.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/effects/show_animation.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/multi_select.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/widgets/shadow.h"
#include "ui/ui_utility.h"
#include "window/section_memento.h"
#include "window/section_widget.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_dialogs.h"
#include "styles/style_info.h"

#include <QtGui/QPainter>

namespace HistoryView {
namespace {

using Activation = ComposeSearch::Activation;
using SearchRequest = Api::MessagesSearchMerged::Request;

[[nodiscard]] inline bool HasChooseFrom(not_null<History*> history) {
	if (const auto peer = history->peer) {
		return (peer->isChat() || peer->isMegagroup());
	}
	return false;
}

[[nodiscard]] PeerListRowId SearchRowId(FullMsgId id) {
	return PeerListRowId(peerIsChannel(id.peer)
		? id.msg.bare
		: (id.msg - ServerMaxMsgId).bare);
}

class Row final : public PeerListRow {
public:
	explicit Row(std::unique_ptr<Dialogs::FakeRow> fakeRow);

	[[nodiscard]] not_null<Dialogs::FakeRow*> fakeRow() const;

	void elementsStopLastRipple() override;

private:
	const std::unique_ptr<Dialogs::FakeRow> _fakeRow;

};

Row::Row(std::unique_ptr<Dialogs::FakeRow> fakeRow)
: PeerListRow(
	fakeRow->searchInChat().history()->peer,
	SearchRowId(fakeRow->item()->fullId()))
, _fakeRow(std::move(fakeRow)) {
}

not_null<Dialogs::FakeRow*> Row::fakeRow() const {
	return _fakeRow.get();
}

void Row::elementsStopLastRipple() {
	_fakeRow->stopLastRipple();
}

class ListController final
	: public PeerListController
	, public base::has_weak_ptr {
public:
	explicit ListController(not_null<History*> history);

	Main::Session &session() const override;
	void prepare() override;
	void rowClicked(not_null<PeerListRow*> row) override;

	int customRowHeight() override;
	void customRowPaint(
		QPainter &p,
		crl::time now,
		not_null<PeerListRow*> row,
		bool selected) override;
	bool customRowSelectionPoint(
		not_null<PeerListRow*> row,
		int x,
		int y) override;
	void customRowAddRipple(
		not_null<PeerListRow*> row,
		QPoint point,
		Fn<void()> updateCallback) override;

	void loadMoreRows() override;

	void selectSkip(int direction) {
		_content->selectSkip(direction);
	}
	void submit() {
		if (!_content->hasSelection()) {
			_content->selectSkip(1);
		}
		_content->submitted();
	}
	void selectPage(int height, int direction) {
		_content->selectSkipPage(height, direction);
	}
	void setContent(PeerListContent *content);
	void addItems(gsl::span<const FullMsgId> ids, bool clear);
	void setQuery(const QString &query);

	[[nodiscard]] rpl::producer<FullMsgId> showItemRequests() const;
	[[nodiscard]] rpl::producer<> searchMoreRequests() const;
	[[nodiscard]] rpl::producer<> resetScrollRequests() const;

private:
	void loadPreviews(size_t count, std::vector<MsgId> ids);
	void pruneExpiredRows();

	const not_null<History*> _history;
	SecretChatData *const _secret;
	PeerListContent *_content = nullptr;
	rpl::event_stream<FullMsgId> _showItemRequests;
	rpl::event_stream<> _searchMoreRequests;
	rpl::event_stream<> _resetScrollRequests;

	QString _query;
	base::Timer _expiryTimer;
	uint64 _revision = 0;
	size_t _submitted = 0;
	SecretChats::ViewRequest _previews;

};

ListController::ListController(not_null<History*> history)
: _history(history)
, _secret(history->peer->asSecretChat()) {
	_expiryTimer.setCallback([=] { pruneExpiredRows(); });
}

Main::Session &ListController::session() const {
	return _history->session();
}

void ListController::prepare() {
	_history->owner().itemRemoved(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		if (_secret
			&& (item->history() != _history
				|| session().secretChats().replacingHistoryWindow(_secret))) {
			return;
		}
		const auto id = _secret
			? PeerListRowId(item->fullId().msg.bare)
			: SearchRowId(item->fullId());
		const auto row = delegate()->peerListFindRow(id);
		if (row
			&& (_secret
				|| (static_cast<Row*>(row)->fakeRow()
					->item() == item))) {
			delegate()->peerListRemoveRow(row);
			delegate()->peerListRefreshRows();
		}
	}, lifetime());
}

void ListController::rowClicked(not_null<PeerListRow*> row) {
	if (_secret
		&& !static_cast<SecretSearchRecordRow*>(
			row.get())->available()) {
		return;
	}
	_showItemRequests.fire_copy(_secret
		? FullMsgId{ _history->peer->id, MsgId(row->id()) }
		: static_cast<Row*>(row.get())->fakeRow()->item()->fullId());
}

int ListController::customRowHeight() {
	return st::dialogsRowHeight;
}

void ListController::customRowPaint(
		QPainter &p,
		crl::time now,
		not_null<PeerListRow*> row,
		bool selected) {
	const auto outerWidth = _content->width();
	if (_secret) {
		static_cast<SecretSearchRecordRow*>(row.get())->paint(
			p,
			QRect(0, 0, outerWidth, st::dialogsRowHeight),
			selected);
		return;
	}
	const auto fakeRow = static_cast<Row*>(row.get())->fakeRow();
	Dialogs::Ui::RowPainter::Paint(p, fakeRow, {
		.st = &st::defaultDialogRow,
		.currentBg = st::dialogsBg,
		.now = now,
		.searchLowerText = QStringView(_query),
		.width = outerWidth,
		.selected = selected,
		.search = true,
	});
}

bool ListController::customRowSelectionPoint(
		not_null<PeerListRow*> row,
		int x,
		int y) {
	return true;
}

void ListController::customRowAddRipple(
		not_null<PeerListRow*> row,
		QPoint point,
		Fn<void()> updateCallback) {
	if (_secret) {
		return;
	}
	static_cast<Row*>(row.get())->fakeRow()->addRipple(
		point,
		QSize(_content->width(), st::dialogsRowHeight),
		std::move(updateCallback));
}

void ListController::loadMoreRows() {
	_searchMoreRequests.fire({});
}

void ListController::setContent(PeerListContent *content) {
	_content = content;
}

rpl::producer<FullMsgId> ListController::showItemRequests() const {
	return _showItemRequests.events();
}

rpl::producer<> ListController::searchMoreRequests() const {
	return _searchMoreRequests.events();
}

rpl::producer<> ListController::resetScrollRequests() const {
	return _resetScrollRequests.events();
}

void ListController::addItems(gsl::span<const FullMsgId> ids, bool clear) {
	if (clear) {
		++_revision;
		_submitted = 0;
		_previews.cancel();
		_resetScrollRequests.fire({});
		_content->clearRows();
	}

	const auto &owner = _history->owner();
	const auto key = Dialogs::Key{ _history };
	if (_secret && !ids.empty()) {
		const auto start = std::min(_submitted, size_t(ids.size()));
		if (start < ids.size()) {
			auto page = std::vector<MsgId>();
			page.reserve(ids.size() - start);
			for (auto i = start; i < ids.size(); ++i) {
				page.push_back(ids[i].msg);
			}
			loadPreviews(ids.size(), std::move(page));
		}
		return;
	}
	for (const auto &id : ids) {
		if (const auto item = owner.message(id)) {
			const auto shared = std::make_shared<Row*>(nullptr);
			auto row = std::make_unique<Row>(
				std::make_unique<Dialogs::FakeRow>(
					key,
					item,
					[=] { delegate()->peerListUpdateRow(*shared); }));
			*shared = row.get();
			delegate()->peerListAppendRow(std::move(row));
		}
	}

	delegate()->peerListRefreshRows();
	if (_secret && delegate()->peerListFullRowsCount()) {
		_expiryTimer.callOnce(1000);
	}

	if (!delegate()->peerListFullRowsCount()) {
		_showItemRequests.fire({});
	}
}

void ListController::loadPreviews(size_t count, std::vector<MsgId> ids) {
	const auto chat = session().secretChats().chatByRawId(_secret->rawId());
	if (!chat) {
		return;
	}
	const auto bytes = ids.size() * sizeof(MsgId);
	_previews.submit(
		&session(),
		[
		weak = base::make_weak(this),
		revision = ++_revision,
		target = base::make_weak(chat),
		count,
		msgIds = std::move(ids)
	]() mutable -> SecretChats::Task<> {
		if (!weak || weak->_revision != revision || !target) {
			co_return;
		}
		const auto valid = target->viewGuard();
		if (!valid()) {
			co_return;
		}
		const auto previews = co_await target->recordPreviews(msgIds);
		if (!weak || weak->_revision != revision || !target) {
			co_return;
		}
		if (!valid()) {
			const auto available = target->viewGuard();
			if (available()) {
				weak->loadPreviews(count, std::move(msgIds));
			}
			co_return;
		}
		weak->_submitted = count;
		const auto list = weak->delegate();
		for (auto i = 0; i != int(msgIds.size()); ++i) {
			const auto &preview = previews[i];
			if (!preview.valid || !target->recordAccessible(msgIds[i])) {
				continue;
			}
			list->peerListAppendRow(
				std::make_unique<SecretSearchRecordRow>(
					weak->_history->peer,
					msgIds[i],
					preview.text.isEmpty() ? u"[media]"_q : preview.text,
					preview.date,
					preview.out,
					preview.deadline));
		}
		list->peerListRefreshRows();
		if (weak && list->peerListFullRowsCount()) {
			weak->_expiryTimer.callOnce(1000);
		} else if (weak) {
			weak->_showItemRequests.fire({});
		}
	},
		bytes);
}

void ListController::pruneExpiredRows() {
	auto changed = false;
	for (auto i = 0; i < delegate()->peerListFullRowsCount();) {
		const auto row = delegate()->peerListRowAt(i);
		if (static_cast<SecretSearchRecordRow*>(
			row.get())->available()) {
			++i;
		} else {
			delegate()->peerListRemoveRow(row);
			changed = true;
		}
	}
	if (changed) {
		delegate()->peerListRefreshRows();
	}
	if (delegate()->peerListFullRowsCount()) {
		_expiryTimer.callOnce(1000);
	}
}

void ListController::setQuery(const QString &query) {
	_query = query;
}

struct List {
	base::unique_qptr<Ui::RpWidget> container;
	std::unique_ptr<ListController> controller;
};

List CreateList(
		not_null<Ui::RpWidget*> parent,
		not_null<History*> history,
		rpl::producer<not_null<QKeyEvent*>> scrollKeys) {
	auto list = List{
		base::make_unique_q<Ui::RpWidget>(parent),
		std::make_unique<ListController>(history),
	};
	const auto scroll = Ui::CreateChild<Ui::ScrollArea>(list.container.get());

	using Delegate = PeerListContentDelegateSimple;
	const auto delegate = scroll->lifetime().make_state<Delegate>();
	list.controller->setStyleOverrides(&st::searchInChatPeerList);

	const auto content = scroll->setOwnedWidget(
		object_ptr<PeerListContent>(scroll, list.controller.get()));

	list.controller->resetScrollRequests(
	) | rpl::on_next([=] {
		scroll->scrollToY(0);
	}, scroll->lifetime());

	scroll->scrolls(
	) | rpl::on_next([=] {
		const auto top = scroll->scrollTop();
		content->setVisibleTopBottom(top, top + scroll->height());
	}, scroll->lifetime());

	content->scrollToRequests(
	) | rpl::on_next([=](Ui::ScrollToRequest request) {
		scroll->scrollToY(request.ymin, request.ymax);
	}, scroll->lifetime());

	delegate->setContent(content);
	list.controller->setDelegate(delegate);
	list.controller->setContent(content);
	content->setMode(PeerListContent::Mode::Custom);

	list.container->sizeValue(
	) | rpl::on_next([=](const QSize &size) {
		content->resize(size.width(), content->height());
		scroll->resize(size);
	}, list.container->lifetime());

	list.container->paintRequest(
	) | rpl::on_next([weak = base::make_weak(list.container.get())](
			const QRect &r) {
		auto p = QPainter(weak.get());
		p.fillRect(r, st::dialogsBg);
	}, list.container->lifetime());

	std::move(
		scrollKeys
	) | rpl::on_next([=](not_null<QKeyEvent*> e) {
		const auto delta = scroll->height();
		const auto now = scroll->scrollTop();
		scroll->scrollToY((e->key() == Qt::Key_PageUp)
			? (now - delta)
			: (now + delta));
	}, scroll->lifetime());

	return list;
}

class SecretSearchMemento final : public Window::SectionMemento {
public:
	SecretSearchMemento(not_null<History*> history, const QString &query)
	: history(history), query(query) {
	}

	object_ptr<Window::SectionWidget> createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) override;

	const not_null<History*> history;
	const QString query;
};

class SecretSearchSection final : public Window::SectionWidget {
public:
	SecretSearchSection(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		not_null<History*> history,
		const QString &query);

	bool showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) override;
	bool floatPlayerHandleWheelEvent(QEvent *e) override {
		return false;
	}
	QRect floatPlayerAvailableRect() override {
		return mapToGlobal(rect());
	}

private:
	void doSetInnerFocus() override {
		_field.setFocusFast();
	}
	void paintEvent(QPaintEvent *e) override;
	void keyPressEvent(QKeyEvent *e) override;
	void closeSearch();
	void jumpTo(FullMsgId id);

	const not_null<History*> _history;
	Ui::IconButton _back;
	Ui::InputField _field;
	Ui::CrossButton _clear;
	Dialogs::ChatSearchIn _in;
	List _list;
	Ui::FlatLabel _empty;
	Api::MessagesSearch _search;
	base::Timer _searchTimer;
	MessageIdsList _ids;
	SecretChats::ViewRequest _jump;
	base::has_weak_ptr _jumpGuard;
};

object_ptr<Window::SectionWidget> SecretSearchMemento::createWidget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		Window::Column column,
		const QRect &geometry) {
	auto result = object_ptr<SecretSearchSection>(
		parent,
		controller,
		history,
		query);
	result->setGeometry(geometry);
	return result;
}

SecretSearchSection::SecretSearchSection(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	not_null<History*> history,
	const QString &query)
: SectionWidget(parent, controller)
, _history(history)
, _back(this, st::historyTopBarBack)
, _field(this, st::dialogsFilter, tr::lng_dlg_filter())
, _clear(&_field, st::dialogsCancelSearch)
, _in(this)
, _list(CreateList(this, history, rpl::never<not_null<QKeyEvent*>>()))
, _empty(
	_list.container.get(),
	tr::lng_search_messages_none(),
	st::dialogsEmptyLabel)
, _search(history)
, _searchTimer([=] {
	_search.searchMessages({ .query = _field.getLastText() });
}) {
	Expects(history->peer->isSecretChat());

	using Tab = Dialogs::ChatSearchTab;
	_in.apply(
		{ { Tab::ThisPeer, Ui::MakeUserpicThumbnail(history->peer) } },
		Tab::ThisPeer,
		Dialogs::ChatSearchPeerTabType::Chat,
		nullptr,
		QString());
	_in.cancelInRequests() | rpl::on_next([=] {
		closeSearch();
	}, lifetime());
	_back.setClickedCallback([=] { closeSearch(); });
	controller->activeChatEntryChanges(
	) | rpl::on_next([=](const Dialogs::RowDescriptor &entry) {
		invalidate_weak_ptrs(&_jumpGuard);
		if (entry.key && entry.key.history() != _history
			&& controller->content()->firstSection() == this) {
			controller->content()->closeFirstSection(anim::type::instant);
		}
	}, lifetime());
	_empty.hide();
	_clear.setClickedCallback([=] {
		_field.setText(QString());
		_field.setFocusFast();
	});
	_field.setAdditionalMargins(QMargins(0, 0, _clear.width(), 0));
	_field.cancelled() | rpl::on_next([=] {
		if (_field.getLastText().isEmpty()) {
			closeSearch();
		} else {
			_field.setText(QString());
		}
	}, lifetime());
	_field.submits() | rpl::on_next([=] {
		_list.controller->submit();
	}, lifetime());
	_field.changes() | rpl::on_next([=] {
		invalidate_weak_ptrs(&_jumpGuard);
		_jump.cancel();
		_ids.clear();
		_empty.hide();
		_clear.toggle(!_field.getLastText().isEmpty(), anim::type::normal);
		_list.controller->addItems({}, true);
		_searchTimer.cancel();
		if (_field.getLastText().trimmed().isEmpty()) {
			_search.searchMessages({});
		} else {
			_searchTimer.callOnce(AutoSearchTimeout);
		}
	}, lifetime());
	_search.messagesFounds(
	) | rpl::on_next([=](const Api::FoundMessages &data) {
		if (_searchTimer.isActive()) {
			return;
		}
		_ids.insert(end(_ids), begin(data.messages), end(data.messages));
		_empty.setVisible(_ids.empty()
			&& !_field.getLastText().trimmed().isEmpty());
		_list.controller->addItems(_ids, !data.localContinuation);
	}, lifetime());
	_list.controller->searchMoreRequests() | rpl::on_next([=] {
		if (!_ids.empty()) {
			_search.searchMore();
		}
	}, lifetime());
	_list.controller->showItemRequests() | rpl::on_next([=](FullMsgId id) {
		if (id && ranges::contains(_ids, id)) {
			jumpTo(id);
		}
	}, lifetime());
	sizeValue() | rpl::on_next([=](QSize size) {
		const auto left = _back.width();
		const auto top = st::topBarHeight;
		_back.moveToLeft(0, (top - _back.height()) / 2);
		_field.setGeometryToLeft(
			left,
			(top - _field.height()) / 2,
			std::max(size.width() - left - st::dialogsFilterPadding.x(), 0),
			_field.height());
		_clear.moveToRight(0, 0);
		_empty.moveToLeft(
			(size.width() - _empty.width()) / 2,
			(st::dialogsEmptyHeight - _empty.height()) / 2);
		_in.resizeToWidth(size.width());
		_in.moveToLeft(0, top);
		const auto skip = top + _in.height();
		_list.container->setGeometry(
			0, skip, size.width(), std::max(size.height() - skip, 0));
	}, lifetime());
	_field.setText(query);
}

bool SecretSearchSection::showInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) {
	const auto own = dynamic_cast<SecretSearchMemento*>(memento.get());
	if (!own || own->history != _history) {
		return false;
	}
	if (!own->query.isEmpty()) {
		_field.setText(own->query);
	}
	doSetInnerFocus();
	return true;
}

void SecretSearchSection::paintEvent(QPaintEvent *e) {
	if (animatingShow()) {
		SectionWidget::paintEvent(e);
	} else {
		QPainter(this).fillRect(e->rect(), st::dialogsBg);
	}
}

void SecretSearchSection::keyPressEvent(QKeyEvent *e) {
	if (e->key() == Qt::Key_Up || e->key() == Qt::Key_Down) {
		_list.controller->selectSkip(e->key() == Qt::Key_Up ? -1 : 1);
	} else if (e->key() == Qt::Key_PageUp || e->key() == Qt::Key_PageDown) {
		_list.controller->selectPage(
			_list.container->height(),
			(e->key() == Qt::Key_PageUp) ? -1 : 1);
	} else {
		SectionWidget::keyPressEvent(e);
	}
}

void SecretSearchSection::closeSearch() {
	const auto content = controller()->content();
	if (content->firstSection() == this) {
		content->closeFirstSection(anim::type::instant);
	} else {
		controller()->showBackFromStack();
	}
}

void SecretSearchSection::jumpTo(FullMsgId id) {
	const auto secret = _history->peer->asSecretChat();
	const auto chat = session().secretChats().chatByRawId(secret->rawId());
	if (!chat) {
		return;
	}
	invalidate_weak_ptrs(&_jumpGuard);
	const auto valid = [
		guard = base::make_weak(&_jumpGuard),
		visible = chat->viewGuard()
	] {
		return guard && visible();
	};
	_jump.submit(&session(), [=]() -> SecretChats::Task<> {
		if (!valid()) {
			co_return;
		}
		const auto slice = co_await chat->materializeAround(
			id.msg,
			30,
			30,
			valid);
		if (valid()
			&& chat->recordAccessible(id.msg)
			&& ranges::contains(slice.ids, id)) {
			controller()->showSecretChat(
				_history,
				id.msg,
				Window::SectionShow(
					Window::SectionShow::Way::ClearStack,
					anim::type::instant));
		}
	});
}

class TopBar final : public Ui::RpWidget {
public:
	TopBar(
		not_null<Ui::RpWidget*> parent,
		not_null<Window::SessionController*> window,
		not_null<History*> history,
		PeerData *from,
		const QString &query);

	void setInnerFocus();
	void setQuery(const QString &query, PeerData *from);

	[[nodiscard]] rpl::producer<SearchRequest> searchRequests() const;
	[[nodiscard]] rpl::producer<PeerData*> fromValue() const;
	[[nodiscard]] rpl::producer<> queryChanges() const;
	[[nodiscard]] rpl::producer<> closeRequests() const;
	[[nodiscard]] rpl::producer<> cancelRequests() const;
	[[nodiscard]] rpl::producer<not_null<QKeyEvent*>> keyEvents() const;

	void setFrom(PeerData *peer);
	bool handleKeyPress(not_null<QKeyEvent*> e);

protected:
	void keyPressEvent(QKeyEvent *e) override;

private:
	void setupQueryChangedCallback();
	void clearItems();
	void refreshTags();
	void updateSize();
	void requestSearch(bool cache = true);
	void requestSearchDelayed();

	base::unique_qptr<Ui::IconButton> _cancel;
	std::vector<Data::ReactionId> _searchTagsSelected;
	base::unique_qptr<Ui::MultiSelect> _select;
	std::unique_ptr<Dialogs::SearchTags> _searchTags;
	base::unique_qptr<Ui::PopupMenu> _menu;
	std::optional<QPoint> _mouseGlobalPosition;

	const not_null<Window::SessionController*> _window;
	const not_null<History*> _history;
	rpl::variable<PeerData*> _from = nullptr;

	base::Timer _searchTimer;

	Api::MessagesSearchMerged::CachedRequests _typedRequests;

	rpl::event_stream<SearchRequest> _searchRequests;
	rpl::event_stream<> _queryChanges;
	rpl::event_stream<> _cancelRequests;
	rpl::event_stream<not_null<QKeyEvent*>> _keyEvents;

};

TopBar::TopBar(
	not_null<Ui::RpWidget*> parent,
	not_null<Window::SessionController*> window,
	not_null<History*> history,
	PeerData *from,
	const QString &query)
: Ui::RpWidget(parent)
, _cancel(base::make_unique_q<Ui::IconButton>(this, st::historyTopBarBack))
, _searchTagsSelected(Data::SearchTagsFromQuery(query))
, _select(base::make_unique_q<Ui::MultiSelect>(
	this,
	st::searchInChatMultiSelect,
	tr::lng_dlg_filter(),
	_searchTagsSelected.empty() ? query : QString()))
, _window(window)
, _history(history)
, _searchTimer([=] { requestSearch(); }) {
	if (from) {
		setFrom(from);
	}
	refreshTags();

	moveToLeft(0, 0);

	parent->geometryValue(
	) | rpl::on_next([=] {
		updateSize();
	}, lifetime());

	sizeValue(
	) | rpl::on_next([=](const QSize &s) {
		const auto height = st::topBarHeight;
		_cancel->moveToLeft(0, (height - _cancel->height()) / 2);

		const auto selectLeft = _cancel->x() + _cancel->width();
		_select->resizeToWidth(s.width() - selectLeft);
		_select->moveToLeft(selectLeft, (height - _select->height()) / 2);

	}, lifetime());

	paintRequest(
	) | rpl::on_next([=](const QRect &r) {
		auto p = QPainter(this);
		p.fillRect(r, st::dialogsBg);
	}, lifetime());

	setupQueryChangedCallback();

	const auto focused = lifetime().make_state<rpl::variable<bool>>();
	_select->setFocusedChangedCallback([=](bool value) { *focused = value; });
	SetupSearchResultMenuShortcut(
		_select.get(),
		window,
		focused->value(),
		queryChanges());

	_select->setSubmittedCallback([=](Qt::KeyboardModifiers) {
		requestSearch();
	});

	_select->setCancelledCallback([=] {
		_cancelRequests.fire({});
	});
}

void TopBar::keyPressEvent(QKeyEvent *e) {
	_keyEvents.fire_copy(e);
}

bool TopBar::handleKeyPress(not_null<QKeyEvent*> e) {
	return false;
}

rpl::producer<not_null<QKeyEvent*>> TopBar::keyEvents() const {
	return _keyEvents.events();
}

void TopBar::setInnerFocus() {
	if (Ui::AppInFocus() && Ui::InFocusChain(_select->window())) {
		_select->setInnerFocus();
	}
}

void TopBar::updateSize() {
	const auto height = st::topBarHeight
		+ (_searchTags ? _searchTags->height() : 0);
	resize(parentWidget()->width(), height);
}

void TopBar::setupQueryChangedCallback() {
	_select->setQueryChangedCallback([=](const QString &) {
		requestSearchDelayed();
		_queryChanges.fire({});
	});
}

void TopBar::setQuery(const QString &query, PeerData *from) {
	if (from) {
		_searchTimer.cancel();
		_select->setQueryChangedCallback(nullptr);
	}
	if (auto tags = Data::SearchTagsFromQuery(query); !tags.empty()) {
		if (_searchTagsSelected != tags) {
			_searchTagsSelected = std::move(tags);
			refreshTags();
		}
		_select->setQuery(QString());
	} else {
		_select->setQuery(query);
	}
	if (from) {
		setupQueryChangedCallback();
		_queryChanges.fire({});
		setFrom(from);
	}
}

void TopBar::clearItems() {
	_select->setItemRemovedCallback(nullptr);

	for (const auto &id : _select->getItems()) {
		_select->removeItem(id);
	}

	_select->setItemRemovedCallback([=](uint64) {
		_from = nullptr;
		requestSearchDelayed();
	});
}

void TopBar::refreshTags() {
	if (!_history->peer->isSelf()) {
		_searchTags = nullptr;
		return;
	}
	auto fullTagsList = _from.value() | rpl::map([=](PeerData *from) {
		const auto sublist = from
			? _history->owner().savedMessages().sublist(from).get()
			: nullptr;
		return _history->owner().reactions().myTagsValue(sublist);
	}) | rpl::flatten_latest();
	_searchTags = std::make_unique<Dialogs::SearchTags>(
		&_history->owner(),
		std::move(fullTagsList),
		_searchTagsSelected);

	const auto parent = _searchTags->lifetime().make_state<Ui::RpWidget>(
		this);
	const auto shadow = _searchTags->lifetime().make_state<Ui::PlainShadow>(
		parentWidget());
	parent->show();

	_searchTags->heightValue(
	) | rpl::on_next([=](int height) {
		updateSize();
		shadow->setVisible(height > 0);
	}, _searchTags->lifetime());

	geometryValue() | rpl::on_next([=](QRect geometry) {
		shadow->setGeometry(
			geometry.x(),
			geometry.y() + geometry.height(),
			geometry.width(),
			st::lineWidth);
	}, shadow->lifetime());

	_searchTags->selectedChanges(
	) | rpl::on_next([=](std::vector<Data::ReactionId> &&list) {
		_searchTagsSelected = std::move(list);
		requestSearch(false);
	}, _searchTags->lifetime());

	_searchTags->menuRequests(
	) | rpl::on_next([=](Data::ReactionId id) {
		ShowTagInListMenu(
			&_menu,
			_mouseGlobalPosition.value_or(QCursor::pos()),
			this,
			id,
			_window);
	}, _searchTags->lifetime());

	if (!_searchTagsSelected.empty()) {
		crl::on_main(this, [=] {
			requestSearch(false);
		});
	}

	const auto padding = st::searchInChatTagsPadding;
	const auto position = QPoint(padding.left(), padding.top());

	_searchTags->repaintRequests() | rpl::on_next([=] {
		parent->update();
	}, _searchTags->lifetime());

	widthValue() | rpl::on_next([=](int width) {
		width -= padding.left() + padding.right();
		_searchTags->resizeToWidth(width);
	}, _searchTags->lifetime());

	rpl::combine(
		widthValue(),
		_searchTags->heightValue()
	) | rpl::on_next([=](int width, int height) {
		height += padding.top() + padding.bottom();
		parent->setGeometry(0, st::topBarHeight, width, height);
	}, _searchTags->lifetime());

	parent->paintRequest() | rpl::on_next([=](const QRect &r) {
		auto p = QPainter(parent);
		p.fillRect(r, st::dialogsBg);
		_searchTags->paint(p, position, crl::now(), false);
	}, parent->lifetime());

	parent->setMouseTracking(true);
	parent->events() | rpl::on_next([=](not_null<QEvent*> e) {
		if (e->type() == QEvent::MouseMove) {
			const auto mouse = static_cast<QMouseEvent*>(e.get());
			_mouseGlobalPosition = mouse->globalPos();
			const auto point = mouse->pos() - position;
			const auto handler = _searchTags->lookupHandler(point);
			ClickHandler::setActive(handler);
			parent->setCursor(handler
				? style::cur_pointer
				: style::cur_default);
		} else if (e->type() == QEvent::MouseButtonPress) {
			const auto mouse = static_cast<QMouseEvent*>(e.get());
			if (mouse->button() == Qt::LeftButton) {
				ClickHandler::pressed();
			}
		} else if (e->type() == QEvent::MouseButtonRelease) {
			const auto mouse = static_cast<QMouseEvent*>(e.get());
			if (mouse->button() == Qt::LeftButton) {
				const auto handler = ClickHandler::unpressed();
				ActivateClickHandler(parent, handler, ClickContext{
					.button = mouse->button(),
					.other = QVariant::fromValue(ClickHandlerContext{
						.sessionWindow = _window,
					}),
				});
			}
		}
	}, parent->lifetime());
}

void TopBar::requestSearch(bool cache) {
	const auto search = SearchRequest{
		_select->getQuery(),
		_from.current(),
		_searchTagsSelected
	};
	if (cache) {
		_typedRequests.insert(search);
	}
	_searchRequests.fire_copy(search);
}

void TopBar::requestSearchDelayed() {
	// Check cached queries.
	const auto search = SearchRequest{
		_select->getQuery(),
		_from.current(),
		_searchTagsSelected
	};
	// Opening a cached result can destroy the field during an edit.
	const auto known = _typedRequests.contains(search);
	_searchTimer.callOnce(known ? 0 : AutoSearchTimeout);
}

rpl::producer<SearchRequest> TopBar::searchRequests() const {
	return _searchRequests.events();
}

rpl::producer<> TopBar::queryChanges() const {
	return _queryChanges.events();
}

rpl::producer<> TopBar::closeRequests() const {
	return _cancel->clicks() | rpl::to_empty;
}

rpl::producer<> TopBar::cancelRequests() const {
	return _cancelRequests.events();
}

rpl::producer<PeerData*> TopBar::fromValue() const {
	return _from.value();
}

void TopBar::setFrom(PeerData *peer) {
	clearItems();

	const auto guard = gsl::finally([&] {
		_from = peer;
		requestSearchDelayed();
	});
	if (!peer || _history->peer->isSelf()) {
		return;
	}

	_select->addItem(
		peer->id.value,
		tr::lng_dlg_search_from(tr::now, lt_user, peer->shortName()),
		st::activeButtonBg,
		PaintUserpicCallback(peer, false),
		Ui::MultiSelect::AddItemWay::Default);
}

class BottomBar final : public Ui::RpWidget {
public:
	using Index = int;
	BottomBar(not_null<Ui::RpWidget*> parent, bool fastShowChooseFrom);

	void setTotal(int total);
	void updateTotal(int total);
	void setCurrent(int current);
	void removeItem(Index index, int total);

	[[nodiscard]] rpl::producer<Index> showItemRequests() const;
	[[nodiscard]] rpl::producer<> showCalendarRequests() const;
	[[nodiscard]] rpl::producer<> showBoxFromRequests() const;
	[[nodiscard]] rpl::producer<> showListRequests() const;

	void buttonFromToggleOn(rpl::producer<bool> &&visible);
	void buttonCalendarToggleOn(rpl::producer<bool> &&visible);

	bool handleKeyPress(not_null<QKeyEvent*> e);

private:
	void updateNavigation(int current);
	void updateText(int current);

	base::unique_qptr<Ui::FlatButton> _showList;

	struct Navigation {
		base::unique_qptr<Ui::IconButton> button;
		bool enabled = false;

		Ui::IconButton *operator->() const {
			return button.get();
		}
	};

	Navigation _previous;
	Navigation _next;

	base::unique_qptr<Ui::IconButton> _jumpToDate;
	base::unique_qptr<Ui::IconButton> _chooseFromUser;
	base::unique_qptr<Ui::FlatLabel> _counter;

	int _total = -1;
	bool _currentRemoved = false;
	rpl::variable<int> _current = 0;
	rpl::event_stream<Index> _showItemRequests;
};

BottomBar::BottomBar(not_null<Ui::RpWidget*> parent, bool fastShowChooseFrom)
: Ui::RpWidget(parent)
, _showList(base::make_unique_q<Ui::FlatButton>(
	this,
	QString(),
	st::historyComposeButton))
// Icons are swaped.
, _previous({ base::make_unique_q<Ui::IconButton>(this, st::calendarNext) })
, _next({ base::make_unique_q<Ui::IconButton>(this, st::calendarPrevious) })
, _jumpToDate(base::make_unique_q<Ui::IconButton>(this, st::dialogCalendar))
, _chooseFromUser(
	base::make_unique_q<Ui::IconButton>(this, st::dialogSearchFrom))
, _counter(base::make_unique_q<Ui::FlatLabel>(
	this,
	st::defaultSettingsRightLabel)) {

	_counter->setAttribute(Qt::WA_TransparentForMouseEvents);
	_chooseFromUser->setVisible(fastShowChooseFrom);

	parent->geometryValue(
	) | rpl::on_next([=](const QRect &r) {
		const auto height = st::historyComposeButton.height;
		resize(r.width(), height);
		moveToLeft(0, r.height() - height);
	}, lifetime());

	auto mapSize = rpl::map([=] { return size(); });
	rpl::merge(
		_jumpToDate->shownValue() | mapSize,
		_chooseFromUser->shownValue() | mapSize,
		_counter->sizeValue() | mapSize,
		sizeValue()
	) | rpl::on_next([=](const QSize &s) {
		_showList->setGeometry(QRect(QPoint(), s));
		_previous->moveToRight(0, (s.height() - _previous->height()) / 2);
		_next->moveToRight(
			_previous->width(),
			(s.height() - _next->height()) / 2);

		auto left = st::topBarActionSkip;
		const auto list = std::vector<not_null<Ui::RpWidget*>>{
			_jumpToDate.get(),
			_chooseFromUser.get(),
			_counter.get() };
		for (const auto &w : list) {
			if (w->isHidden()) {
				continue;
			}
			w->moveToLeft(left, (s.height() - w->height()) / 2);
			left += w->width();
		}
	}, lifetime());

	paintRequest(
	) | rpl::on_next([=](const QRect &r) {
		auto p = QPainter(this);
		p.fillRect(r, st::dialogsBg);
	}, lifetime());

	const auto nextStep = [=] { return _currentRemoved ? 0 : 1; };
	_current.value(
	) | rpl::on_next([=](int current) {
		updateNavigation(current);
	}, lifetime());

	rpl::merge(
		_next->clicks() | rpl::map(nextStep),
		_previous->clicks() | rpl::map_to(-1)
	) | rpl::on_next([=](int way) {
		setCurrent(_current.current() + way);
	}, lifetime());
}

bool BottomBar::handleKeyPress(not_null<QKeyEvent*> e) {
	if (e->key() == Qt::Key_F3) {
		const auto modifiers = e->modifiers();
		if (modifiers == Qt::NoModifier && _next.enabled) {
			_next->clicked(Qt::KeyboardModifiers(), Qt::LeftButton);
			return true;
		} else if (modifiers == Qt::ShiftModifier && _previous.enabled) {
			_previous->clicked(Qt::KeyboardModifiers(), Qt::LeftButton);
			return true;
		}
	}
#ifdef Q_OS_MACOS
	if (e->key() == Qt::Key_G) {
		const auto modifiers = e->modifiers();
		if (modifiers.testFlag(Qt::ControlModifier)) {
			const auto &navigation = (modifiers.testFlag(Qt::ShiftModifier)
				? _previous
				: _next);
			if (navigation.enabled) {
				navigation->clicked(Qt::KeyboardModifiers(), Qt::LeftButton);
				return true;
			}
		}
	}
#endif
	return false;
}

void BottomBar::setTotal(int total) {
	_total = total;
	setCurrent(1);
}

void BottomBar::updateTotal(int total) {
	if (_total != total) {
		_total = total;
		updateNavigation(_current.current());
	}
}

void BottomBar::setCurrent(int current) {
	_currentRemoved = false;
	_current.force_assign(current);
	_showItemRequests.fire(current - 1);
}

void BottomBar::removeItem(Index index, int total) {
	_total = total;
	const auto current = _current.current();
	if (index == current - 1) {
		_currentRemoved = true;
	}
	_current.force_assign((index < current - 1) ? (current - 1) : current);
}

void BottomBar::updateNavigation(int current) {
	const auto nextStep = _currentRemoved ? 0 : 1;
	const auto nextDisabled = (current <= 0)
		|| (current + nextStep > _total);
	const auto prevDisabled = (current <= 1);
	_next.enabled = !nextDisabled;
	_previous.enabled = !prevDisabled;
	_next->setAttribute(Qt::WA_TransparentForMouseEvents, nextDisabled);
	_previous->setAttribute(
		Qt::WA_TransparentForMouseEvents,
		prevDisabled);
	_next->setIconOverride(nextDisabled
		? &st::calendarPreviousDisabled
		: nullptr);
	_previous->setIconOverride(prevDisabled
		? &st::calendarNextDisabled
		: nullptr);

	_showList->setAttribute(
		Qt::WA_TransparentForMouseEvents,
		nextDisabled && prevDisabled);
	updateText(current);
}

void BottomBar::updateText(int current) {
	if (_total < 0) {
		_counter->setText(QString());
	} else if (_total) {
		_counter->setText(tr::lng_search_messages_n_of_amount(
			tr::now,
			lt_n,
			QString::number(std::min(current, _total)),
			lt_amount,
			QString::number(_total)));
	} else {
		_counter->setText(tr::lng_search_messages_none(tr::now));
	}
}

rpl::producer<BottomBar::Index> BottomBar::showItemRequests() const {
	return _showItemRequests.events();
}

rpl::producer<> BottomBar::showCalendarRequests() const {
	return _jumpToDate->clicks() | rpl::to_empty;
}

rpl::producer<> BottomBar::showBoxFromRequests() const {
	return _chooseFromUser->clicks() | rpl::to_empty;
}

rpl::producer<> BottomBar::showListRequests() const {
	return _showList->clicks() | rpl::to_empty;
}

void BottomBar::buttonFromToggleOn(rpl::producer<bool> &&visible) {
	std::move(
		visible
	) | rpl::on_next([=](bool value) {
		_chooseFromUser->setVisible(value);
	}, _chooseFromUser->lifetime());
}

void BottomBar::buttonCalendarToggleOn(rpl::producer<bool> &&visible) {
	std::move(
		visible
	) | rpl::on_next([=](bool value) {
		_jumpToDate->setVisible(value);
	}, _jumpToDate->lifetime());
}

} // namespace

void SetupSearchResultMenuShortcut(
		not_null<Ui::RpWidget*> field,
		not_null<Window::SessionController*> window,
		rpl::producer<bool> focused,
		rpl::producer<> queryChanges) {
	auto selected = rpl::merge(
		window->activeChatEntryChanges() | rpl::map([=](
				const Dialogs::RowDescriptor &row) {
			return IsServerMsgId(row.fullId.msg) && Ui::InFocusChain(field);
		}),
		std::move(queryChanges) | rpl::map_to(false));
	rpl::combine(
		std::move(focused),
		std::move(selected),
		rpl::mappers::_1 && rpl::mappers::_2
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool enabled) {
		Shortcuts::SetHighlightedMenuShortcut(field, enabled);
	}, field->lifetime());
}

class ComposeSearch::Inner final {
public:
	Inner(
		not_null<Ui::RpWidget*> parent,
		not_null<Window::SessionController*> window,
		not_null<History*> history,
		PeerData *from,
		const QString &query);
	~Inner();

	void hideAnimated();
	void setInnerFocus();
	void setQuery(const QString &query, PeerData *from);
	void setTopMsgId(MsgId topMsgId);
	void setSearchFilter(Api::SearchFilter filter);
	void setCalendarChat(const Dialogs::Key &chat);
	void setCalendarJumpHandler(Fn<void(FullMsgId, Fn<void()>)> jump);

	[[nodiscard]] rpl::producer<Activation> activations() const;
	[[nodiscard]] rpl::producer<> destroyRequests() const;
	[[nodiscard]] rpl::lifetime &lifetime();

private:
	void showAnimated();
	void hideList();

	const not_null<Window::SessionController*> _window;
	const not_null<History*> _history;
	const base::unique_qptr<TopBar> _topBar;
	const base::unique_qptr<BottomBar> _bottomBar;
	const List _list;

	Api::MessagesSearchMerged _apiSearch;

	struct {
		struct {
			QString token;
			BottomBar::Index index = -1;
		} data;
		rpl::event_stream<BottomBar::Index> jumps;
	} _pendingJump;

	MsgId _topMsgId;
	Api::SearchFilter _searchFilter = Api::SearchFilter::NoFilter;
	rpl::variable<bool> _filterAllowsFrom = true;
	Dialogs::Key _calendarChat;
	Fn<void(FullMsgId, Fn<void()>)> _calendarJump;

	rpl::event_stream<Activation> _activations;
	rpl::event_stream<> _destroyRequests;

};

ComposeSearch::Inner::Inner(
	not_null<Ui::RpWidget*> parent,
	not_null<Window::SessionController*> window,
	not_null<History*> history,
	PeerData *from,
	const QString &query)
: _window(window)
, _history(history)
, _topBar(base::make_unique_q<TopBar>(parent, window, history, from, query))
, _bottomBar(base::make_unique_q<BottomBar>(parent, HasChooseFrom(history)))
, _list(
	CreateList(
		parent,
		history,
		_topBar->keyEvents() | rpl::filter([](not_null<QKeyEvent*> e) {
			return e->key() == Qt::Key_PageDown || e->key() == Qt::Key_PageUp;
		})))
, _apiSearch(history)
, _calendarChat(history) {
	showAnimated();

	rpl::combine(
		_topBar->geometryValue(),
		_bottomBar->geometryValue()
	) | rpl::on_next([=](const QRect &top, const QRect &bottom) {
		_list.container->setGeometry(QRect(
			top.topLeft() + QPoint(0, top.height()),
			bottom.topLeft() + QPoint(bottom.width(), 0)));
	}, _list.container->lifetime());

	_topBar->keyEvents(
	) | rpl::on_next([=](not_null<QKeyEvent*> e) {
		if (!_bottomBar->handleKeyPress(e)) {
			_topBar->handleKeyPress(e);
		}
	}, _topBar->lifetime());

	_topBar->searchRequests(
	) | rpl::on_next([=](SearchRequest search) {
		if (search.query.isEmpty() && search.tags.empty()) {
			if (!search.from || _history->peer->isSelf()) {
				return;
			}
		}
		search.topMsgId = _topMsgId;
		search.filter = _searchFilter;
		_apiSearch.clear();

		_list.controller->addItems({}, true);
		_list.controller->setQuery(search.query);
		_apiSearch.search(search);
	}, _topBar->lifetime());

	_topBar->queryChanges(
	) | rpl::on_next([=] {
		hideList();
	}, _topBar->lifetime());

	_topBar->closeRequests(
	) | rpl::on_next([=] {
		hideAnimated();
	}, _topBar->lifetime());

	_topBar->cancelRequests(
	) | rpl::on_next([=] {
		if (!_list.container->isHidden()) {
			Ui::Animations::HideWidgets({ _list.container.get() });
		} else {
			hideAnimated();
		}
	}, _topBar->lifetime());

	_apiSearch.newFounds(
	) | rpl::on_next([=] {
		const auto &apiData = _apiSearch.messages();
		if (apiData.localHasMore) {
			_pendingJump.data = {};
		}
		const auto weak = base::make_weak(_bottomBar.get());
		_bottomBar->setTotal(apiData.total);
		if (weak) {
			// Activating the first search result may switch the chat.
			_list.controller->addItems(apiData.messages, true);
		}
	}, _topBar->lifetime());

	_apiSearch.nextFounds(
	) | rpl::on_next([=](int from) {
		const auto &apiData = _apiSearch.messages();
		const auto ids = gsl::make_span(apiData.messages);
		_list.controller->addItems(
			apiData.localHasMore ? ids : ids.subspan(from),
			false);
		if (apiData.localHasMore) {
			_bottomBar->updateTotal(apiData.total);
		}
		if (_pendingJump.data.token == apiData.nextToken) {
			// Activating a search result may switch the chat.
			_pendingJump.jumps.fire_copy(_pendingJump.data.index);
		}
	}, _topBar->lifetime());

	rpl::merge(
		_pendingJump.jumps.events() | rpl::filter(rpl::mappers::_1 >= 0),
		_bottomBar->showItemRequests()
	) | rpl::on_next([=](BottomBar::Index index) {
		const auto &apiData = _apiSearch.messages();
		const auto &messages = apiData.messages;
		const auto size = int(messages.size());
		if (index >= (size - 1) && _apiSearch.canLoadMore()) {
			_apiSearch.searchMore();
		}
		if (index >= size || index < 0) {
			if (_apiSearch.canLoadMore()) {
				_pendingJump.data = { apiData.nextToken, index };
			} else {
				_pendingJump.data = {};
			}
			return;
		}
		_pendingJump.data = {};
		const auto id = messages[index];
		if (const auto item = _history->owner().message(id)) {
			const auto weak = base::make_weak(_topBar.get());
			_activations.fire_copy({ item, _apiSearch.request().query });
			if (weak) {
				hideList();
			}
		}
	}, _bottomBar->lifetime());

	_list.controller->showItemRequests(
	) | rpl::on_next([=](const FullMsgId &id) {
		const auto &messages = _apiSearch.messages().messages;
		const auto it = ranges::find(messages, id);
		if (it != end(messages)) {
			_bottomBar->setCurrent(std::distance(begin(messages), it) + 1);
		}
	}, _list.container->lifetime());

	_list.controller->searchMoreRequests(
	) | rpl::on_next([=] {
		if (_apiSearch.canLoadMore()) {
			_apiSearch.searchMore();
		}
	}, _list.container->lifetime());

	const auto migrated = history->migrateFrom();
	history->owner().itemRemoved(
	) | rpl::filter([=](not_null<const HistoryItem*> item) {
		if (const auto secret = history->peer->asSecretChat()) {
			const auto &chats = history->session().secretChats();
			if (chats.replacingHistoryWindow(secret)) {
				return false;
			}
		}
		return (item->history() == history) || (item->history() == migrated);
	}) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		const auto index = _apiSearch.removeFound(item->fullId());
		if (!index) {
			return;
		}
		auto &pending = _pendingJump.data;
		if (*index < pending.index) {
			--pending.index;
		} else if (*index == pending.index) {
			pending = {};
		}
		_bottomBar->removeItem(*index, _apiSearch.messages().total);
	}, _topBar->lifetime());

	_bottomBar->showCalendarRequests(
	) | rpl::on_next([=] {
		hideList();
		auto descriptor = Window::SessionController::ShowCalendarDescriptor();
		descriptor.chat = _calendarChat;
		descriptor.customJump = _calendarJump;
		_window->showCalendar(std::move(descriptor));
	}, _bottomBar->lifetime());

	_bottomBar->showBoxFromRequests(
	) | rpl::on_next([=] {
		const auto peer = _history->peer;
		auto box = Dialogs::SearchFromBox(
			peer,
			crl::guard(_bottomBar.get(), [=](not_null<PeerData*> from) {
				_window->hideLayer();
				_topBar->setFrom(from);
			}),
			crl::guard(_bottomBar.get(), [=] { setInnerFocus(); }));

		_window->show(std::move(box));
	}, _bottomBar->lifetime());

	_bottomBar->showListRequests(
	) | rpl::on_next([=] {
		if (_list.container->isHidden()) {
			Ui::Animations::ShowWidgets({ _list.container.get() });
		} else {
			hideList();
		}
	}, _bottomBar->lifetime());

	_bottomBar->buttonCalendarToggleOn(_topBar->fromValue(
	) | rpl::map([=](PeerData *from) {
		return !from && !_history->peer->isSecretChat();
	}));

	_bottomBar->buttonFromToggleOn(rpl::combine(
		_topBar->fromValue(),
		_filterAllowsFrom.value()
	) | rpl::map([=](PeerData *from, bool allowed) {
		return allowed && HasChooseFrom(_history) && !from;
	}));

	if (!query.isEmpty()) {
		_apiSearch.search({ query });
	}
}

void ComposeSearch::Inner::setInnerFocus() {
	if (Ui::AppInFocus() && Ui::InFocusChain(_topBar->window())) {
		_topBar->setInnerFocus();
	}
}

void ComposeSearch::Inner::setQuery(const QString &query, PeerData *from) {
	_topBar->setQuery(query, from);
}

void ComposeSearch::Inner::setTopMsgId(MsgId topMsgId) {
	if (topMsgId) {
		_apiSearch.disableMigrated();
	}
	_topMsgId = topMsgId;
}

void ComposeSearch::Inner::setSearchFilter(Api::SearchFilter filter) {
	_searchFilter = filter;
	_filterAllowsFrom = (filter != Api::SearchFilter::Pinned);
}

void ComposeSearch::Inner::setCalendarChat(const Dialogs::Key &chat) {
	_calendarChat = chat;
}

void ComposeSearch::Inner::setCalendarJumpHandler(
		Fn<void(FullMsgId, Fn<void()>)> jump) {
	_calendarJump = std::move(jump);
}

void ComposeSearch::Inner::showAnimated() {
	// Don't animate bottom bar.
	_bottomBar->show();
	Ui::Animations::ShowWidgets({ _topBar.get() });
}

void ComposeSearch::Inner::hideAnimated() {
	hideList();
	Ui::Animations::HideWidgets({ _topBar.get(), _bottomBar.get() });

	_destroyRequests.fire({});
}

void ComposeSearch::Inner::hideList() {
	if (!_list.container->isHidden()) {
		Ui::Animations::HideWidgets({ _list.container.get() });
	}
}

rpl::producer<Activation> ComposeSearch::Inner::activations() const {
	return _activations.events();
}

rpl::producer<> ComposeSearch::Inner::destroyRequests() const {
	return _destroyRequests.events();
}

rpl::lifetime &ComposeSearch::Inner::lifetime() {
	return _topBar->lifetime();
}

ComposeSearch::Inner::~Inner() {
}

ComposeSearch::ComposeSearch(
	not_null<Ui::RpWidget*> parent,
	not_null<Window::SessionController*> window,
	not_null<History*> history,
	PeerData *from,
	const QString &query)
: _inner(std::make_unique<Inner>(
	parent,
	window,
	history,
	from,
	query)) {
}

ComposeSearch::~ComposeSearch() {
}

void ComposeSearch::hideAnimated() {
	_inner->hideAnimated();
}

void ComposeSearch::setInnerFocus() {
	_inner->setInnerFocus();
}

void ComposeSearch::setQuery(const QString &query, PeerData *from) {
	_inner->setQuery(query, from);
}

void ComposeSearch::setTopMsgId(MsgId topMsgId) {
	_inner->setTopMsgId(topMsgId);
}

void ComposeSearch::setSearchFilter(Api::SearchFilter filter) {
	_inner->setSearchFilter(filter);
}

void ComposeSearch::setCalendarChat(const Dialogs::Key &chat) {
	_inner->setCalendarChat(chat);
}

void ComposeSearch::setCalendarJumpHandler(
		Fn<void(FullMsgId, Fn<void()>)> jump) {
	_inner->setCalendarJumpHandler(std::move(jump));
}

rpl::producer<ComposeSearch::Activation> ComposeSearch::activations() const {
	return _inner->activations();
}

rpl::producer<> ComposeSearch::destroyRequests() const {
	return _inner->destroyRequests();
}

rpl::lifetime &ComposeSearch::lifetime() {
	return _inner->lifetime();
}

std::shared_ptr<Window::SectionMemento> MakeSecretSearch(
		not_null<History*> history,
		const QString &query) {
	return std::make_shared<SecretSearchMemento>(history, query);
}

} // namespace HistoryView
