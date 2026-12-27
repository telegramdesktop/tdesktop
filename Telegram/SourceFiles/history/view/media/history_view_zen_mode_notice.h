/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "history/view/media/history_view_media.h"

namespace HistoryView {

// Shown in place of the content hidden by Zen Mode, reveals it by a click.
class ZenModeNotice final : public Media {
public:
	explicit ZenModeNotice(not_null<Element*> parent);
	ZenModeNotice(not_null<Element*> parent, HistoryItemsList items);

	void draw(QPainter &p, const PaintContext &context) const override;
	TextState textState(QPoint point, StateRequest request) const override;

	HistoryItem *itemForText() const override;
	bool hideMessageText() const override;

	bool toggleSelectionByHandlerClick(
		const ClickHandlerPtr &p) const override;
	bool dragItemByHandler(const ClickHandlerPtr &p) const override;

	bool needsBubble() const override;
	bool customInfoLayout() const override;

private:
	QSize countOptimalSize() override;
	QSize countCurrentSize(int newWidth) override;

	[[nodiscard]] int contentTop() const;

	const HistoryItemsList _items;
	const ClickHandlerPtr _link;
	const style::icon *_icon = nullptr;
	QString _text;
	int _textWidth = 0;

};

} // namespace HistoryView
