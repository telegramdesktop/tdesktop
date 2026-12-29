/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/tabbed_selector_keyboard.h"

#include "base/invoke_queued.h"
#include "chat_helpers/emoji_list_widget.h"
#include "chat_helpers/stickers_list_widget.h"
#include "chat_helpers/tabbed_grid_navigation.h"
#include "chat_helpers/tabbed_selector.h"
#include "chat_helpers/tabbed_selector_shortcuts.h"
#include "core/shortcuts.h"
#include "ui/controls/keys_legend.h"
#include "ui/controls/tabbed_search.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/discrete_sliders.h"
#include "ui/widgets/scroll_area.h"

#include "styles/style_keys_legend.h"

#include <QtGui/QKeyEvent>
#include <QtGui/QPainter>
#include <QtWidgets/QApplication>
#include <QtWidgets/QTextEdit>

namespace ChatHelpers {
namespace {

constexpr auto kMoveDuration = crl::time(105);
constexpr auto kTabHintsDelay = crl::time(750);
constexpr auto kTabHintsDuration = crl::time(150);

} // namespace

void TabbedSelector::bindKeyboardShortcut(
		not_null<Ui::InputField*> field,
		Fn<void()> showPanel) {
	const auto weak = QPointer(this);
	Shortcuts::Requests(
	) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		if (weak
			&& field->rawTextEdit()->hasFocus()
			&& field->window()->isActiveWindow()
			&& !QApplication::activePopupWidget()
			&& request->check(Shortcuts::Command::ShowEmojiPanel, 1)) {
			request->handle([=] {
				showPanel();
				if (isVisible()
					|| (parentWidget() && parentWidget()->isVisible())) {
					focusKeyboard();
					return true;
				}
				return false;
			});
		}
	}, field->lifetime());
}

void TabbedSelector::setupKeyboard() {
	_tabHintsTimer.setCallback([=] { showTabHints(); });
	shownValue() | rpl::on_next([=](bool shown) {
		if (shown) {
			qApp->installEventFilter(this);
		} else {
			hideTabHints();
			qApp->removeEventFilter(this);
		}
	}, lifetime());
}

void TabbedSelector::showTabHints() {
	if (!_tabsSlider
		|| _tabsSlider->sectionsCount() < 2
		|| !keyTargets().focused()
		|| QApplication::activePopupWidget()) {
		hideTabHints();
		return;
	}
	if (!_tabHints) {
		_tabHints.create(this);
		_tabHints->setAttribute(Qt::WA_TransparentForMouseEvents);
		_tabHints->paintOn([=](QPainter &p) {
			p.setOpacity(_tabHintsOpacity.value(1.));
			p.setRenderHint(QPainter::Antialiasing);
			const auto style = Ui::KeysLegend::St{
				.capStyle = &st::keysLegendCapStyle,
				.capHeight = st::keysLegendCapHeight,
				.capMinWidth = st::keysLegendCapMinWidth,
				.capPadding = st::keysLegendCapPadding,
				.capRadius = st::keysLegendCapRadius,
				.capBg = &st::keysLegendCapBg,
				.capBorder = &st::keysLegendCapBorder,
				.capFg = &st::keysLegendCapFg,
			};
			const auto count = _tabsSlider->sectionsCount();
			const auto prefix = Ui::KeysLegend::ControlKey()
				+ ((kPanelControl == Qt::MetaModifier) ? u""_q : u"+"_q);
			for (auto i = 0; i != count; ++i) {
				const auto text = prefix + QString::number(i + 1);
				const auto cap = Ui::KeysLegend::MakeCap(text, style);
				const auto middle = _tabsSlider->centerOfSection(i);
				const auto x = middle - cap.width / 2;
				const auto left = rtl()
					? _tabHints->width() - x - cap.width
					: x;
				Ui::KeysLegend::PaintCap(p, cap, left, 0, style);
			}
		});
	}
	const auto height = st::keysLegendCapHeight;
	_tabHints->setGeometry(
		_tabsSlider->x(),
		_tabsSlider->y() + _tabsSlider->height() - height / 2,
		_tabsSlider->width(),
		height);
	_tabHints->raise();
	if (_tabHints->isHidden()) {
		_tabHintsOpacity.start(
			[=] { _tabHints->update(); },
			0.,
			1.,
			kTabHintsDuration,
			anim::easeOutCubic);
		_tabHints->show();
	}
	_tabHints->update();
}

void TabbedSelector::hideTabHints() {
	_tabHintsTimer.cancel();
	_tabHintsOpacity.stop();
	if (_tabHints) {
		_tabHints->hide();
	}
}

void TabbedSelector::focusKeyboard() {
	if (!isVisible() || isSliding()) {
		_focusAfterShown = true;
		return;
	}
	const auto inner = currentTab()->widget();
	if (const auto search = inner->searchField()
		; search && !_restrictedLabel) {
		inner->clearSelection();
		scrollToY(0);
		search->stealFocus();
	} else {
		setFocus();
	}
}

PanelKeyTargets TabbedSelector::keyTargets() {
	const auto search = currentTab()->widget()->searchField();
	return { this, search ? search->rawTextEdit().get() : nullptr };
}

bool TabbedSelector::eventFilter(QObject *object, QEvent *event) {
	const auto type = event->type();
	if (type == QEvent::KeyPress || type == QEvent::ShortcutOverride) {
		const auto count = _tabsSlider ? _tabsSlider->sectionsCount() : 0;
		const auto handle = [=](QKeyEvent *key, bool search) {
			return handleKey(key, search);
		};
		return keyTargets().filter(object, event, count, handle);
	} else if (type == QEvent::KeyRelease) {
		const auto key = static_cast<QKeyEvent*>(event);
		if (key->key() == kPanelControlKey && !key->isAutoRepeat()) {
			hideTabHints();
		}
	} else if (type == QEvent::WindowDeactivate && object == window()) {
		hideTabHints();
	} else if (type == QEvent::MouseButtonPress || type == QEvent::FocusOut) {
		if (object != this && !IsPanelDescendant(this, object)) {
			return false;
		}
		if (type == QEvent::FocusOut
			&& (_tabHintsTimer.isActive()
				|| (_tabHints && !_tabHints->isHidden()))) {
			InvokeQueued(this, [=] {
				if (!keyTargets().focused()) {
					hideTabHints();
				}
			});
		}
		const auto inner = currentTab()->widget();
		if (!inner->keyboardTarget().isEmpty()
			&& (type == QEvent::MouseButtonPress || object == this)) {
			inner->clearSelection();
		}
	}
	return false;
}

bool TabbedSelector::handleKey(QKeyEvent *event, bool searchFocused) {
	const auto key = event->key();
	const auto mods = event->modifiers() & ~Qt::KeypadModifier;
	const auto tab = key == Qt::Key_Tab || key == Qt::Key_Backtab;
	if (_tabsSlider) {
		const auto count = _tabsSlider->sectionsCount();
		if (key == kPanelControlKey && !event->isAutoRepeat() && count > 1) {
			_tabHintsTimer.callOnce(kTabHintsDelay, Qt::PreciseTimer);
		}
		const auto active = _tabsSlider->activeSection();
		const auto index = PanelTabIndex(key, mods, count, active);
		if (index >= 0) {
			if (index != active) {
				_focusAfterShown = true;
				_tabsSlider->setActiveSectionFast(index);
			}
			return true;
		}
	}
	const auto find = IsPanelFindKey(event);
	const auto typing = !event->text().isEmpty()
		&& event->text().front().isPrint();
	if (!find && mods && !((tab || typing) && mods == Qt::ShiftModifier)) {
		return false;
	}
	if (_focusAfterShown && isSliding() && key != Qt::Key_Escape) {
		finishKeyboardSlide();
		if (keyTargets().forwardToSearch(event)) {
			return true;
		}
	}
	const auto inner = currentTab()->widget();
	const auto search = inner->searchField();
	const auto current = inner->keyboardTarget();
	const auto grid = !current.isEmpty();
	if (key == Qt::Key_Escape) {
		if (grid && search) {
			focusKeyboard();
		} else if (searchFocused
			&& search
			&& !search->rawTextEdit()->document()->isEmpty()) {
			search->cancel();
			scrollToY(0);
		} else {
			_focusAfterShown = false;
			inner->beforeHiding();
			if (hasFocus()) {
				window()->setFocus();
			}
			_keyboardCancelled.fire({});
		}
		return true;
	} else if (isSliding() || _restrictedLabel) {
		return false;
	} else if ((find || (tab && hasFocus())) && search) {
		focusKeyboard();
		return true;
	} else if (grid
		&& (key == Qt::Key_Return
			|| key == Qt::Key_Enter
			|| key == Qt::Key_Space)) {
		if (!event->isAutoRepeat()) {
			inner->activateKeyboardSelection();
		}
		return true;
	}
	if (!IsGridMoveKey(key, searchFocused)) {
		const auto erase = key == Qt::Key_Backspace || key == Qt::Key_Delete;
		if (hasFocus() && search && (typing || erase)) {
			focusKeyboard();
			return keyTargets().forwardToSearch(event);
		}
		return false;
	}
	const auto cell = inner->moveKeyboardSelection(tab ? Qt::Key_Down : key);
	if (grid
		&& key == Qt::Key_Up
		&& cell == current
		&& search) {
		focusKeyboard();
	} else if (!cell.isEmpty()) {
		setFocus();
		_scroll->scrollToY(cell.top(), cell.bottom() + 1);
	}
	return true;
}

QRect KeyboardHighlight::current() const {
	const auto progress = animation.value(1.);
	if (progress >= 1.) {
		return target;
	}
	const auto mix = [&](int a, int b) {
		return anim::interpolate(a, b, progress);
	};
	return QRect(
		mix(from.x(), target.x()),
		mix(from.y(), target.y()),
		mix(from.width(), target.width()),
		mix(from.height(), target.height()));
}

void TabbedSelector::Inner::moveHighlight(QRect rect) {
	_keyboardSelection = true;
	_highlight.pointer = QCursor::pos();
	_highlight.moveTo(rect, [=](QRect area) { rtlupdate(area); });
}

void KeyboardHighlight::moveTo(QRect rect, Fn<void(QRect)> repaint) {
	if (target == rect) {
		return;
	}
	from = current();
	animation.stop();
	target = rect;
	const auto dirty = from.united(rect);
	if (!from.isEmpty()
		&& dirty.height() <= 3 * rect.height()
		&& dirty.width() <= 3 * rect.width()) {
		animation.start(
			[=] { repaint(dirty); },
			0.,
			1.,
			kMoveDuration,
			anim::easeOutCirc);
		repaint(dirty);
	} else {
		repaint(from);
		from = rect;
		repaint(rect);
	}
}

void TabbedSelector::Inner::clearHighlight() {
	if (_keyboardSelection) {
		_keyboardSelection = false;
		_highlight.animation.stop();
		rtlupdate(_highlight.from.united(_highlight.target));
		_highlight.target = {};
	}
}

void TabbedSelector::Inner::checkPointer(QMouseEvent *event) {
	if (_keyboardSelection
		&& (event->type() == QEvent::MouseButtonPress
			|| QCursor::pos() != _highlight.pointer)) {
		clearSelection();
	}
}

QRect EmojiListWidget::moveKeyboardSelection(int key) {
	const auto rows = keyboardRows();
	const auto selected = _keyboardSelection
		? std::get_if<OverEmoji>(&_selected)
		: nullptr;
	const auto current = selected
		? std::make_optional(GridCell{ selected->section, selected->index })
		: std::nullopt;
	const auto next = MoveGridSelection(
		key,
		rows,
		current,
		getVisibleTop(),
		getVisibleBottom() - getVisibleTop(),
		rtl());
	if (!next) {
		clearKeyboardSelection();
		return {};
	}
	const auto rect = emojiRect(next->section, next->index);
	moveHighlight(rect);
	setSelected(OverEmoji{ .section = next->section, .index = next->index });
	return rect;
}

bool EmojiListWidget::focusSearch() {
	if (!_search) {
		return false;
	}
	clearKeyboardSelection();
	scrollTo(0);
	_search->stealFocus();
	return true;
}

void EmojiListWidget::clearKeyboardSelection() {
	if (_keyboardSelection) {
		clearSelection();
	}
}

void EmojiListWidget::activateKeyboardSelection() {
	if (!_keyboardSelection) {
		return;
	}
	if (const auto over = std::get_if<OverEmoji>(&_selected)) {
		if (over->section < sectionsCount()) {
			const auto info = sectionInfo(over->section);
			if (over->index < info.count
				&& over->index < info.rowsCount * _columnCount) {
				ensureLoaded(over->section);
				activateEmoji(*over);
			}
		}
	}
}

QRect StickersListWidget::moveKeyboardSelection(int key) {
	const auto rows = keyboardRows();
	const auto selected = _keyboardSelection
		? std::get_if<OverSticker>(&_selected)
		: nullptr;
	const auto current = selected
		? std::make_optional(GridCell{ selected->section, selected->index })
		: std::nullopt;
	const auto next = MoveGridSelection(
		key,
		rows,
		current,
		getVisibleTop(),
		getVisibleBottom() - getVisibleTop(),
		rtl());
	if (!next) {
		clearSelection();
		return {};
	}
	const auto rect = stickerRect(next->section, next->index);
	moveHighlight(rect);
	setSelected(OverSticker{ next->section, next->index });
	return rect;
}

void StickersListWidget::activateKeyboardSelection() {
	if (const auto sticker = std::get_if<OverSticker>(&_selected)) {
		chooseSticker(*sticker);
	}
}

} // namespace ChatHelpers
