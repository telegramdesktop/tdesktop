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
		Fn<int()> roomAbove,
		Fn<void(bool found)> done) {
	if (showAtPositionKeptNow(position, params, roomAbove(), done)) {
		return;
	}
	showAtPosition(position, params, done);
	// a first slice held for peer settings shows this post only later
	if (auto ordinary = base::take(_overrideInitialScroll)) {
		_overrideInitialScroll = [=] {
			return showAtPositionKeptNow(position, params, roomAbove(), done)
				|| ordinary();
		};
	}
}

bool ListWidget::showAtPositionKeptNow(
		Data::MessagePosition position,
		const Window::SectionShow &params,
		int roomAbove,
		Fn<void(bool found)> done) {
	clearKeptPosition();
	if (!_inverted && (_minHeight > 0) && (width() > 0)) {
		_kept = KeptPosition{ .itemId = position.fullId };
	}
	if (!keptView()) {
		_kept = std::nullopt;
		return false;
	}
	_scrollToAnimation.stop();
	_itemRevealPending.clear();
	_itemRevealAnimations.clear();
	revealItemsCallback();
	highlightMessage(position.fullId, params.highlight);
	if (const auto view = keptView()) {
		const auto padding = countBottomPadding();
		const auto margin = view->marginTop();
		const auto free = _minHeight - padding - view->height();
		const auto y = parentWidget()->y();
		_kept->bottom = (free >= 0) && (margin + free >= roomAbove);
		_kept->shift = _kept->bottom
			? padding
			: (y + std::max(margin, roomAbove));
		if (_kept->bottom && !roomAbove) {
			_kept->handoffY = y;
		}
		_kept->holding = true;
		updateSize();
	}
	if (done) {
		done(true);
	}
	return true;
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

int ListWidget::keptTop(not_null<const Element*> view) const {
	return _kept->bottom
		? (_minHeight - _kept->shift - view->height())
		: (_kept->shift - parentWidget()->y() - view->marginTop());
}

bool ListWidget::keptHandoff() const {
	return _kept->painted
		&& loadedAtTop()
		&& (!_kept->holding || (_kept->handoffY == parentWidget()->y()));
}

int ListWidget::keptRoom() const {
	// bars and earlier messages fill this room instead of moving the post
	const auto view = (_kept && !keptHandoff()) ? keptView() : nullptr;
	return view ? std::max(keptTop(view) - view->y(), 0) : 0;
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
	const auto result = top - keptTop(view);
	if ((result < 0) && keptHandoff()) {
		return std::nullopt;
	}
	return std::clamp(result, 0, std::max(height() - _minHeight, 0));
}

bool ListWidget::applyKeptPosition() {
	auto top = keptScrollTop();
	if (!top) {
		const auto view = keepsPosition() ? keptView() : nullptr;
		if (!view) {
			_kept = std::nullopt;
			return false;
		}
		_kept->bottom = false;
		_kept->shift = parentWidget()->y()
			+ itemTop(view)
			+ view->marginTop();
		_kept->handoffY = std::nullopt;
		top = 0;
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
	if (keptHandoff()) {
		crl::on_main(this, [=] {
			if (_kept && _kept->painted) {
				updateSize();
			}
		});
	}
}

} // namespace HistoryView
