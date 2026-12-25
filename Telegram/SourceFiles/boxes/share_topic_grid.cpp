/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/share_topic_grid.h"

#include "apiwrap.h"
#include "boxes/share_community_cells.h"
#include "data/data_channel.h"
#include "data/data_community.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_peer.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "data/data_session.h"
#include "dialogs/dialogs_indexed_list.h"
#include "history/history.h"
#include "history/history_item.h"
#include "info/profile/info_profile_cover.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/text/text_entity.h"
#include "ui/widgets/scroll_area.h"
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
	not_null<PeerData*> peer,
	Fn<bool(not_null<Data::Thread*>)> allowed,
	Fn<void(QString)> setQuery,
	Fn<void(QString)> setTitle,
	Fn<Data::Thread*(not_null<PeerData*>)> selection,
	bool list,
	Fn<void(not_null<Data::Thread*>)> chosen,
	Fn<void()> closing)
: AnimatedGrid(
	parent,
	list && !peer->forum() && !peer->monoforum(),
	st::shareRowsTop,
	std::move(closing))
, _forum(base::make_weak(peer->forum()))
, _peer(peer)
, _monoforum(peer->monoforum())
, _selection(std::move(selection))
, _allowed(std::move(allowed))
, _setQuery(std::move(setQuery))
, _setTitle(std::move(setTitle))
, _chosen(std::move(chosen))
, _refreshCommunity([=] { refresh(); })
, _loading([=] { _canvas->update(); }, st::defaultInfiniteRadialAnimation)
, _waitForTopics([=] { animate(true); }) {
	if (const auto forum = _forum.get()) {
		forum->chatsListChanges(
		) | rpl::on_next([=] { refresh(); }, lifetime());
		forum->topicDestroyed() | rpl::on_next([=](
				not_null<Data::ForumTopic*> topic) {
			std::erase(_rows, topic);
			refresh();
		}, lifetime());
		forum->destroyed() | rpl::on_next([=] {
			_forum = nullptr;
			_icons.clear();
			closeGrid();
		}, lifetime());
	} else if (_monoforum) {
		_monoforum->chatsListChanges(
		) | rpl::on_next([=] { refresh(); }, lifetime());
		_monoforum->sublistDestroyed() | rpl::on_next([=](
				not_null<Data::SavedSublist*> sublist) {
			std::erase(_rows, sublist);
			_active = -1;
			layoutCells();
		}, lifetime());
		_monoforum->destroyed() | rpl::on_next([=] {
			_monoforum = nullptr;
			closeGrid();
		}, lifetime());
	} else {
		const auto channel = peer->asChannel();
		_community = channel->ensuredCommunityInfo();
		peer->session().api().requestFullPeer(channel);
		_community->refreshed() | rpl::on_next([=] {
			_refreshCommunity.call();
		}, lifetime());
		channel->flagsValue() | rpl::on_next([=] {
			if (!channel->communityInfo() || !channel->isCommunity()) {
				_community = nullptr;
				closeGrid();
			}
		}, lifetime());
		peer->session().downloaderTaskFinished(
		) | rpl::on_next([=] { _canvas->update(); }, lifetime());
	}
	_scroll->scrolls() | rpl::on_next([=] {
		const auto left = _canvas->height() - _scroll->scrollTop();
		if (_forum && left < 2 * height()) {
			_forum->requestTopics();
		} else if (_monoforum && left < 2 * height()) {
			_monoforum->loadMore();
		}
	}, lifetime());
}

ShareTopicGrid::~ShareTopicGrid() = default;

void ShareTopicGrid::open(
		Fn<QPoint()> globalAnchor,
		Fn<void()> updateRecipients) {
	_setTitle(_peer->name());
	prepareOpen(std::move(globalAnchor), std::move(updateRecipients));
	_waitForTopics.callOnce(kWaitForTopics);
	refresh();
}

void ShareTopicGrid::dismiss() {
	if (_nested) {
		_nested->dismiss();
	} else {
		closeGrid();
	}
}

void ShareTopicGrid::closeGrid() {
	_waitForTopics.cancel();
	AnimatedGrid::closeGrid();
}

void ShareTopicGrid::filter(const QString &query) {
	if (_nested) {
		_nested->filter(query);
		return;
	}
	_query = query;
	_scroll->scrollToY(0);
	refresh();
}

void ShareTopicGrid::refresh() {
	const auto forum = _forum.get();
	if ((!forum && !_community && !_monoforum) || _closing) {
		return;
	}
	_rows.clear();
	const auto query = _query.trimmed();
	const auto matches = [&](const QString &name) {
		return name.contains(query, Qt::CaseInsensitive);
	};
	if (_community) {
		for (const auto &linked : _community->linkedPeers()) {
			const auto peer = linked.peer;
			if (peer->isUser() || !Data::CommunityChatJoined(peer)) {
				continue;
			}
			const auto history = peer->owner().history(peer);
			if ((_allowed(history) || history->asForum() || peer->monoforum())
				&& matches(peer->name())) {
				_rows.push_back(history);
			}
		}
		const auto date = [](auto thread) {
			const auto item = thread->owningHistory()->chatListMessage();
			return item ? item->date() : TimeId();
		};
		ranges::stable_sort(_rows, std::greater<>(), date);
	} else if (_monoforum) {
		for (const auto &row : _monoforum->chatsList()->indexed()->all()) {
			if (const auto sub = row->sublist(); sub
				&& _allowed(sub)
				&& matches(sub->sublistPeer()->name())) {
				_rows.push_back(sub);
			}
		}
	} else {
		if (forum->bot()
			&& _allowed(forum->history())
			&& matches(BotTopicTitle(forum))) {
			_rows.push_back(forum->history());
		}
		const auto words = TextUtilities::PrepareSearchWords(query);
		for (const auto &row : forum->topicsList()->indexed()->all()) {
			if (const auto topic = row->topic(); topic
				&& _allowed(topic)
				&& (matches(topic->title())
					|| (!words.isEmpty()
						&& Dialogs::MatchesNameWords(topic, words)))) {
				_rows.push_back(topic);
			}
		}
	}
	if (_rows.empty() && !loaded()) {
		if (!_loading.animating()) {
			_loading.start();
		}
	} else {
		_loading.stop(anim::type::instant);
	}
	_active = -1;
	layoutCells();
	if (_waitForTopics.isActive()
		&& (!_rows.empty() || _community || loaded())) {
		_waitForTopics.cancel();
		animate(true);
	}
	if (forum && _canvas->height() - _scroll->scrollTop() < 2 * height()) {
		forum->requestTopics();
	} else if (_monoforum && _canvas->height() < 2 * height()) {
		_monoforum->loadMore();
	}
}

Ui::AnimatedGrid *ShareTopicGrid::childGrid() const {
	return _nestedGrid;
}

int ShareTopicGrid::itemCount() const {
	return (_forum || _monoforum || _community) ? int(_rows.size()) : 0;
}

uint64 ShareTopicGrid::itemKey(int index) const {
	const auto thread = _rows[index];
	if (_forum) {
		return uint64(thread->topicRootId().bare);
	} else if (const auto sub = thread->asSublist()) {
		return sub->sublistPeer()->id.value;
	}
	return thread->peer()->id.value;
}

bool ShareTopicGrid::community() const {
	return _community != nullptr;
}

bool ShareTopicGrid::loaded() const {
	return _community ? _peer->wasFullUpdated()
		: _monoforum ? _monoforum->chatsList()->loaded()
		: _forum && _forum->topicsList()->loaded();
}

int ShareTopicGrid::columns() const {
	return _list ? 1 : _community
		? std::max(3, width() / st::shareCommunityColumnWidth)
		: kColumns;
}

int ShareTopicGrid::rowHeight() const {
	return _list ? st::shareCommunityListRowHeight
		: _community ? st::shareCommunityGridRowHeight
		: st::shareRowHeight;
}

bool ShareTopicGrid::handleKey(int key) {
	if (_nested) {
		return _nested->handleKey(key);
	}
	if (key == Qt::Key_Escape) {
		dismiss();
		return true;
	}
	return navigate(key);
}

void ShareTopicGrid::choose() {
	if (_closing) {
		return;
	}
	if (_nested) {
		_nested->choose();
		return;
	}
	if (_rows.empty() || (!_community && !_forum && !_monoforum)) {
		return;
	}
	const auto index = std::max(_active, 0);
	const auto thread = _rows[index];
	const auto nested = thread->asForum() || thread->peer()->monoforum();
	if (_community && nested && !_selection(thread->peer())) {
		const auto center = rect::center(cellRect(index));
		openForum(thread->peer(), _canvas->mapToGlobal(center));
	} else if (_allowed(thread) || (_community && nested)) {
		_chosen(thread);
		if (!_community) {
			closeGrid();
		} else {
			_canvas->update();
		}
	}
}

void ShareTopicGrid::openForum(not_null<PeerData*> peer, QPoint anchor) {
	if (_nestedGrid) {
		_nestedGrid->finishClose();
	}
	finishOpen();
	_nested = Ui::CreateChild<ShareTopicGrid>(
		this,
		peer,
		_allowed,
		_setQuery,
		_setTitle,
		_selection,
		false,
		[=](not_null<Data::Thread*> thread) {
			const auto history = thread->owningHistory();
			if (_closing
				|| !_community
				|| !_community->histories().contains(history)) {
				return;
			}
			_chosen(thread);
		},
		[=] {
			_nested = nullptr;
			_setTitle(_peer->name());
			_setQuery(_query);
			_canvas->update();
		});
	_nestedGrid = _nested;
	_nested->setGeometry(rect());
	_setQuery({});
	_nested->open([=] { return anchor; }, [=] { _canvas->update(); });
}

auto ShareTopicGrid::iconFor(not_null<Data::ForumTopic*> topic)
-> Info::Profile::TopicIconView* {
	auto &icon = _icons[topic.get()];
	if (!icon) {
		icon = std::make_unique<Info::Profile::TopicIconView>(
			topic,
			[=] { return anim::Disabled() || !isActiveWindow(); },
			[=] { _canvas->update(); });
		topic->destroyed() | rpl::on_next([=] {
			_icons.remove(topic.get());
		}, lifetime());
	}
	return icon.get();
}

void ShareTopicGrid::paintEmpty(QPainter &p, QRect clip) {
	if (!_forum && !_community && !_monoforum) {
		return;
	}
	if (!loaded()) {
		const auto size = st::defaultInfiniteRadialAnimation.size;
		const auto half = QPoint(size.width(), size.height()) / 2;
		_loading.draw(p, rect::center(clip) - half, width());
	} else {
		p.setPen(st::windowSubTextFg);
		p.setFont(st::normalFont);
		const auto empty = _community
			? tr::lng_bot_chats_not_found(tr::now)
			: tr::lng_topics_not_found(tr::now);
		p.drawText(clip, Qt::AlignCenter, empty);
	}
}

void ShareTopicGrid::paintCell(QPainter &p, int i, QRect cell) {
	const auto thread = _rows[i];
	const auto topic = thread->asTopic();
	const auto sublist = thread->asSublist();
	if (_community || sublist) {
		const auto peer = sublist
			? sublist->sublistPeer()
			: thread->peer();
		const auto selected = sublist ? nullptr : _selection(peer);
		const auto topic = selected ? selected->asTopic() : nullptr;
		auto &state = _cells[peer->id];
		if (!state) {
			state = std::make_unique<ShareCommunityCell>([=] {
				_canvas->update();
			});
		}
		PaintCommunityRecipient(
			p,
			peer,
			selected,
			topic ? iconFor(topic) : nullptr,
			*state,
			cell,
			_list);
		return;
	}
	const auto title = topic ? topic->title() : BotTopicTitle(_forum.get());
	const auto paintIcon = [&](QRect icon) {
		if (topic) {
			iconFor(topic)->paintInRect(p, icon);
		} else {
			const auto &glyph = Data::IsBotUserCreatesTopics(_forum->peer())
				? st::menuIconDiscussion
				: st::menuIconChats;
			glyph.paintInCenter(p, icon);
		}
	};
	Ui::PaintPickerTile(
		p,
		st::sharePickerCell,
		cell,
		title,
		i == _active,
		paintIcon);
}
