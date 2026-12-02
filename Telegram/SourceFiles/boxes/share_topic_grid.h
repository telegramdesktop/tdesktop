/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/timer.h"
#include "ui/widgets/animated_grid.h"

namespace Data {
class Forum;
class Thread;
} // namespace Data

namespace Info::Profile {
class TopicIconView;
} // namespace Info::Profile

namespace Ui {
class ScrollArea;
} // namespace Ui

class ShareTopicGrid final : public Ui::AnimatedGrid {
public:
	ShareTopicGrid(
		QWidget *parent,
		not_null<Data::Forum*> forum,
		Fn<bool(not_null<Data::Thread*>)> allowed,
		Fn<void(not_null<Data::Thread*>)> chosen,
		Fn<void()> finished);
	~ShareTopicGrid();

	void open(
		Fn<QPoint()> globalAnchor,
		Fn<void()> updateRecipients);
	void dismiss();
	void filter(const QString &query);
	void choose() override;
	bool handleKey(int key);

private:
	void refresh();
	int columns() const override;
	int rowHeight() const override;
	int itemCount() const override;
	uint64 itemKey(int index) const override;
	void paintCell(QPainter &p, int index, QRect cell) override;
	void paintEmpty(QPainter &p, QRect clip) override;

	base::weak_ptr<Data::Forum> _forum;
	Fn<bool(not_null<Data::Thread*>)> _allowed;
	Fn<void(not_null<Data::Thread*>)> _chosen;
	std::vector<MsgId> _ids;
	using Icon = std::unique_ptr<Info::Profile::TopicIconView>;
	base::flat_map<MsgId, Icon> _icons;
	QString _query;
	base::Timer _waitForTopics;

};
