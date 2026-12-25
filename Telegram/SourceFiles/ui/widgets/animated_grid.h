/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "ui/rp_widget.h"

namespace Ui {

class ScrollArea;
struct GridCellMotion;

class AnimatedGrid : public RpWidget {
public:
	void setHeaderHeight(int height);
	void finishClose();
	void transformParentCell(
		QPainter &p,
		not_null<QWidget*> grid,
		QRect cell);
	[[nodiscard]] QPoint parentCellPoint(
		not_null<QWidget*> grid,
		QRect cell,
		QPoint point) const;
	void updateSelection();

protected:
	AnimatedGrid(QWidget *parent, bool list, int top, Fn<void()> closing);
	void prepareOpen(Fn<QPoint()> globalAnchor, Fn<void()> updateParent);
	void animate(bool opening);
	void finishOpen();
	void closeGrid();
	void layoutCells();
	[[nodiscard]] QRect cellRect(int index) const;
	bool navigate(int key);
	void resizeEvent(QResizeEvent *e) override;

	virtual int columns() const = 0;
	virtual int rowHeight() const = 0;
	virtual int itemCount() const = 0;
	virtual uint64 itemKey(int index) const = 0;
	virtual void choose() = 0;
	virtual void paintCell(QPainter &p, int index, QRect cell) = 0;
	virtual void paintEmpty(QPainter &p, QRect clip) = 0;
	virtual AnimatedGrid *childGrid() const;

	ScrollArea *const _scroll;
	RpWidget *const _canvas;
	const bool _list;
	int _active = -1;
	bool _closing = false;

private:
	void applyProgress(float64 progress);
	[[nodiscard]] float64 motionProgress() const;
	[[nodiscard]] GridCellMotion parentMotion(
		not_null<QWidget*> grid,
		QRect cell) const;
	[[nodiscard]] std::pair<int, int> cellsInside(QRect clip) const;
	bool eventFilter(QObject *object, QEvent *event) override;
	[[nodiscard]] int indexAt(QPoint point) const;
	void paintCells(QPainter &p, QRect clip);

	const int _top;
	int _headerHeight = 0;
	std::optional<uint64> _pressed;
	Fn<void()> _onClosing;
	Fn<QPoint()> _globalAnchor;
	Fn<void()> _updateParent;
	float64 _progress = 0.;
	float64 _paintedParentProgress = 0.;
	float64 _returnFrom = 0.;
	QPoint _anchor;
	Animations::Simple _animation;

};

} // namespace Ui
