/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/invoke_queued.h"
#include "base/timer.h"
#include "ui/effects/radial_animation.h"
#include "ui/widgets/animated_grid.h"

struct ShareCommunityCell;

namespace Data {
class Forum;
class ForumTopic;
class SavedMessages;
class CommunityInfo;
class Thread;
} // namespace Data

namespace Info::Profile {
class TopicIconView;
} // namespace Info::Profile

class ShareTopicGrid final : public Ui::AnimatedGrid {
public:
	ShareTopicGrid(
		QWidget *parent,
		not_null<PeerData*> peer,
		Fn<bool(not_null<Data::Thread*>)> allowed,
		Fn<void(QString)> setQuery,
		Fn<void(QString)> setTitle,
		Fn<Data::Thread*(not_null<PeerData*>)> selection,
		bool list,
		Fn<void(not_null<Data::Thread*>)> chosen,
		Fn<void()> closing);
	~ShareTopicGrid();

	void open(
		Fn<QPoint()> globalAnchor,
		Fn<void()> updateRecipients);
	void dismiss();
	void filter(const QString &query);
	void choose() override;
	[[nodiscard]] bool community() const;
	bool handleKey(int key);

private:
	int itemCount() const override;
	uint64 itemKey(int index) const override;
	Ui::AnimatedGrid *childGrid() const override;
	void paintEmpty(QPainter &p, QRect clip) override;
	void paintCell(QPainter &p, int index, QRect cell) override;
	void refresh();
	Info::Profile::TopicIconView *iconFor(not_null<Data::ForumTopic*> topic);
	void openForum(not_null<PeerData*> peer, QPoint anchor);
	void closeGrid();
	[[nodiscard]] int columns() const override;
	[[nodiscard]] int rowHeight() const override;
	[[nodiscard]] bool loaded() const;

	base::weak_ptr<Data::Forum> _forum;
	const not_null<PeerData*> _peer;
	Data::SavedMessages *_monoforum = nullptr;
	Data::CommunityInfo *_community = nullptr;
	ShareTopicGrid *_nested = nullptr;
	QPointer<ShareTopicGrid> _nestedGrid;
	Fn<Data::Thread*(not_null<PeerData*>)> _selection;
	Fn<bool(not_null<Data::Thread*>)> _allowed;
	Fn<void(QString)> _setQuery;
	Fn<void(QString)> _setTitle;
	Fn<void(not_null<Data::Thread*>)> _chosen;
	std::vector<not_null<Data::Thread*>> _rows;
	base::flat_map<PeerId, std::unique_ptr<ShareCommunityCell>> _cells;
	using Icon = std::unique_ptr<Info::Profile::TopicIconView>;
	base::flat_map<Data::ForumTopic*, Icon> _icons;
	QString _query;
	SingleQueuedInvokation _refreshCommunity;
	Ui::InfiniteRadialAnimation _loading;
	base::Timer _waitForTopics;

};
