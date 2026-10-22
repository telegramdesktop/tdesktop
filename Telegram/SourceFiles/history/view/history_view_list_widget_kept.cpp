/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_list_widget.h"

#include "data/data_groups.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "window/window_session_controller.h"

namespace HistoryView {

bool ListWidget::keepsPosition() const {
	return _kept && _kept->holding;
}

void ListWidget::showAtPositionKept(
		Data::MessagePosition position,
		const Window::SectionShow &params,
		Fn<void(bool found)> done) {
	clearKeptPosition();
	if (!_inverted && (_minHeight > 0) && (width() > 0)) {
		_kept = KeptPosition{ .itemId = position.fullId };
	}
	if (!keptView()) {
		_kept = std::nullopt;
		showAtPosition(position, params, std::move(done));
		return;
	}
	_scrollToAnimation.stop();
	_itemRevealPending.clear();
	_itemRevealAnimations.clear();
	revealItemsCallback();
	highlightMessage(position.fullId, params.highlight);
	if (const auto view = keptView()) {
		const auto padding = countBottomPadding();
		_kept->bottom = (view->height() + padding <= _minHeight);
		_kept->shift = _kept->bottom ? padding : view->marginTop();
		_kept->holding = true;
		updateSize();
	}
	if (done) {
		done(true);
	}
}

Element *ListWidget::keptView() const {
	const auto view = _kept ? viewForItem(_kept->itemId) : nullptr;
	if (!view || !view->isHiddenByGroup()) {
		return view;
	}
	const auto group = session().data().groups().find(view->data());
	const auto leader = group
		? viewForItem(group->items.front())
		: nullptr;
	return (leader && !leader->isHiddenByGroup()) ? leader : nullptr;
}

int ListWidget::keptRoom() const {
	// WHY: until the first frame is painted and the slice proves the history
	// start, a post kept at the bottom needs the area above it reserved, so
	// earlier messages loading in pieces fill this room instead of moving it.
	const auto view = (_kept
		&& _kept->bottom
		&& (!_kept->painted || !loadedAtTop()))
		? keptView()
		: nullptr;
	return view
		? std::max(
			_minHeight - _kept->shift - view->y() - view->height(),
			0)
		: 0;
}

std::optional<int> ListWidget::keptScrollTop() const {
	const auto view = keptView();
	if (!view) {
		return std::nullopt;
	}
	const auto logicalTop = itemTop(view);
	auto top = logicalTop;
	// collapse scrolls keep the painted top still, so the hold aims there
	for (const auto &gap : collapseGaps()) {
		if (gap.absY > logicalTop) {
			break;
		}
		top += gap.height;
	}
	const auto result = _kept->bottom
		? (top + view->height() + _kept->shift - _minHeight)
		: (top + view->marginTop() - _kept->shift);
	if (_kept->bottom
		&& (result < 0)
		&& _kept->painted
		&& loadedAtTop()) {
		return std::nullopt;
	}
	return std::clamp(result, 0, std::max(height() - _minHeight, 0));
}

bool ListWidget::applyKeptPosition() {
	const auto top = keptScrollTop();
	if (!top) {
		_kept = std::nullopt;
		return false;
	} else if (!_kept->holding) {
		return false;
	}
	const auto ownScroll = std::exchange(_ownScroll, true);
	_delegate->listScrollTo(*top);
	_ownScroll = ownScroll;
	return true;
}

void ListWidget::clearKeptPosition() {
	if (base::take(_kept) && (countItemsTop() != _itemsTop)) {
		updateSize();
	}
}

void ListWidget::markKeptPainted() {
	_kept->painted = true;
	if (_kept->bottom && loadedAtTop()) {
		crl::on_main(this, [=] {
			if (_kept && _kept->painted) {
				updateSize();
			}
		});
	}
}

} // namespace HistoryView
