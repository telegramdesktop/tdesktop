/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flat_map.h"
#include "base/flat_set.h"
#include "ui/effects/animations.h"

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class ThanosEffect;
struct ChatPaintContext;
} // namespace Ui

namespace HistoryView {
class Element;
} // namespace HistoryView

class HistoryItem;

namespace Ui {

struct CollapseGap {
	int absY = -1;
	int height = 0;
	int dateHeight = 0;

	friend bool operator==(const CollapseGap&, const CollapseGap&) = default;
};

[[nodiscard]] int CollapseDateShift(
	const std::vector<CollapseGap> &gaps,
	int itemTop);

class ThanosEffectController final {
public:
	struct Delegate {
		Fn<HistoryView::Element*(not_null<const HistoryItem*>)> viewForItem;
		Fn<int(not_null<const HistoryView::Element*>)> itemTop;
		Fn<int()> visibleAreaTop;
		Fn<int()> visibleAreaBottom;
		Fn<int()> contentWidth;
		Fn<int()> contentHeight;
		Fn<ChatPaintContext(QRect)> preparePaintContext;
		Fn<QWidget*()> window;
		Fn<int()> scrollTop;
		Fn<int()> scrollTopMax;
		Fn<not_null<QWidget*>()> scrollWidget;
		Fn<void(int scrollTop)> scrollToY;
		Fn<void()> collapseGapsUpdated;
	};

	ThanosEffectController(
		not_null<Main::Session*> session,
		Delegate delegate,
		rpl::lifetime &lifetime);
	~ThanosEffectController();

	void captureOnRemoval(not_null<const HistoryItem*> item);
	void commitAnnouncedRemovals(Fn<bool(FullMsgId)> removed);
	void flushRemovals(int contentHeight);
	void clearPreCaptured();
	void resetScrollBaseline();
	void pinScroll();
	void shiftGaps(int delta);
	void shiftScrollBaseline(int delta);
	void notePrependBaseline(int contentHeight);
	void applyPrependBaseline(int contentHeight);

	[[nodiscard]] const std::vector<CollapseGap> &renderGaps() const {
		return _renderGaps;
	}
private:
	struct PreCapturedView {
		QImage snapshot;
		QRect geometry;
		int height = 0;
		int top = 0;
		int dateHeight = 0;
	};

	struct PendingRemoval {
		int top = 0;
		int height = 0;
		int dateHeight = 0;
		bool below = false;
	};

	struct CollapseGapState {
		int absY = -1;
		int startHeight = 0;
		int currentHeight = 0;
		int originalHeight = 0;
		int dateHeight = 0;
	};

	void captureItemsBatch(
		const std::vector<not_null<HistoryItem*>> &items);
	[[nodiscard]] bool captureView(
		not_null<const HistoryView::Element*> view,
		int viewHeight,
		int viewTop,
		PreCapturedView *defer = nullptr);
	void dissolve(QImage snapshot, QRect geometry);
	void watchDeferredRemovals();
	void notePendingRemoval(int height, int top, int dateHeight);
	void startCollapseAnimation(int height, int itemTop, int dateHeight);
	void collapseAnimationCallback();
	void handleEffectFailure();
	void syncCollapseGapsToHost();
	void ensureScrollBaseline();

	const not_null<Main::Session*> _session;
	const Delegate _delegate;

	std::unique_ptr<ThanosEffect> _thanosEffect;
	rpl::lifetime _deferredLifetime;
	base::flat_map<FullMsgId, PreCapturedView> _preCaptured;
	base::flat_set<FullMsgId> _announcedRemoval;
	std::vector<CollapseGap> _renderGaps;

	std::vector<CollapseGapState> _collapseGaps;
	Animations::Simple _collapseAnimation;

	bool _inPinScroll = false;
	int _gapsShift = 0;
	int _prependBaseline = 0;
	bool _prependPending = false;
	std::vector<PendingRemoval> _pending;
	int _pendingContentHeight = 0;
	int _pendingAttempts = 0;

	int _savedScrollTop = 0;
	bool _restoreScrollPending = false;
	bool _wasAtBottom = false;

};

} // namespace Ui
