/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/share_topic_grid.h"

#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_peer.h"
#include "dialogs/dialogs_indexed_list.h"
#include "history/history.h"
#include "info/profile/info_profile_cover.h"
#include "lang/lang_keys.h"
#include "ui/widgets/peer_picker_cell.h"
#include "ui/widgets/scroll_area.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/rect.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_share_box.h"

namespace {

constexpr auto kColumns = 4;
constexpr auto kWaitForTopics = crl::time(300);

QString BotTopicTitle(not_null<Data::Forum*> forum) {
	return Data::IsBotUserCreatesTopics(forum->peer())
		? tr::lng_forum_create_new_topic(tr::now)
		: tr::lng_forum_all_messages(tr::now);
}

} // namespace

ShareTopicGrid::ShareTopicGrid(
	QWidget *parent,
	not_null<Data::Forum*> forum,
	Fn<bool(not_null<Data::Thread*>)> allowed,
	Fn<void(not_null<Data::Thread*>)> chosen,
	Fn<void()> finished)
: AnimatedGrid(parent, st::shareRowsTop, std::move(finished))
, _forum(base::make_weak(forum.get()))
, _allowed(std::move(allowed))
, _chosen(std::move(chosen))
, _waitForTopics([=] { animate(true); }) {
	forum->chatsListChanges(
	) | rpl::on_next([=] { refresh(); }, lifetime());
	forum->topicDestroyed() | rpl::on_next([=](
			not_null<Data::ForumTopic*> topic) {
		_icons.remove(topic->rootId());
		refresh();
	}, lifetime());
	forum->destroyed() | rpl::on_next([=] {
		_forum = nullptr;
		_icons.clear();
		dismiss();
	}, lifetime());
	_scroll->scrolls() | rpl::on_next([=] {
		const auto left = _canvas->height() - _scroll->scrollTop();
		if (_forum && left < 2 * height()) {
			_forum->requestTopics();
		}
	}, lifetime());
}

ShareTopicGrid::~ShareTopicGrid() = default;

void ShareTopicGrid::open(
		Fn<QPoint()> globalAnchor,
		Fn<void()> updateRecipients) {
	prepareOpen(std::move(globalAnchor), std::move(updateRecipients));
	_waitForTopics.callOnce(kWaitForTopics);
	refresh();
}

void ShareTopicGrid::dismiss() {
	_waitForTopics.cancel();
	closeGrid();
}

void ShareTopicGrid::filter(const QString &query) {
	_query = query.trimmed();
	_scroll->scrollToY(0);
	refresh();
}

void ShareTopicGrid::refresh() {
	const auto forum = _forum.get();
	if (!forum || _closing) {
		return;
	}
	_ids.clear();
	const auto matches = [&](const QString &name) {
		return name.contains(_query, Qt::CaseInsensitive);
	};
	if (forum->bot()
		&& _allowed(forum->history())
		&& matches(BotTopicTitle(forum))) {
		_ids.emplace_back();
	}
	for (const auto &row : forum->topicsList()->indexed()->all()) {
		if (const auto topic = row->topic(); topic
			&& _allowed(topic)
			&& matches(topic->title())) {
			_ids.push_back(topic->rootId());
		}
	}
	_active = -1;
	layoutCells();
	if (_waitForTopics.isActive()
		&& (!_ids.empty() || forum->topicsList()->loaded())) {
		_waitForTopics.cancel();
		animate(true);
	}
	if (_canvas->height() - _scroll->scrollTop() < 2 * height()) {
		forum->requestTopics();
	}
}

int ShareTopicGrid::columns() const {
	return kColumns;
}

int ShareTopicGrid::rowHeight() const {
	return st::shareRowHeight;
}

int ShareTopicGrid::itemCount() const {
	return _forum ? int(_ids.size()) : 0;
}

uint64 ShareTopicGrid::itemKey(int index) const {
	return uint64(_ids[index].bare);
}

bool ShareTopicGrid::handleKey(int key) {
	if (key == Qt::Key_Escape) {
		dismiss();
		return true;
	}
	return navigate(key);
}

void ShareTopicGrid::choose() {
	if (_closing || !_forum || _ids.empty()) {
		return;
	}
	const auto id = _ids[std::max(_active, 0)];
	const auto thread = id
		? static_cast<Data::Thread*>(_forum->topicFor(id))
		: _forum->history().get();
	if (thread && _allowed(thread)) {
		_chosen(thread);
		dismiss();
	}
}

void ShareTopicGrid::paintEmpty(QPainter &p, QRect clip) {
	if (!_forum) {
		return;
	}
	if (_forum->topicsList()->loaded()) {
		p.setPen(st::windowSubTextFg);
		p.setFont(st::normalFont);
		const auto empty = tr::lng_topics_not_found(tr::now);
		p.drawText(clip, Qt::AlignCenter, empty);
	}
}

void ShareTopicGrid::paintCell(QPainter &p, int index, QRect cell) {
	const auto id = _ids[index];
	const auto topic = id ? _forum->topicFor(id) : nullptr;
	if (id && !topic) {
		return;
	}
	const auto paintIcon = [&](QRect icon) {
		if (topic) {
			auto &view = _icons[id];
			if (!view) {
				using View = Info::Profile::TopicIconView;
				view = std::make_unique<View>(
					topic,
					[] { return anim::Disabled(); },
					[=] { _canvas->update(); });
			}
			view->paintInRect(p, icon);
		} else {
			const auto peer = _forum->peer();
			const auto &glyph = Data::IsBotUserCreatesTopics(peer)
				? st::menuIconDiscussion
				: st::menuIconChats;
			glyph.paintInCenter(p, icon);
		}
	};
	const auto title = topic ? topic->title() : BotTopicTitle(_forum.get());
	Ui::PaintPickerTile(
		p,
		st::sharePickerCell,
		cell,
		title,
		index == _active,
		paintIcon);
}
