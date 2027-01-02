/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/widgets/chat_filters_tabs_slider.h"

#include "lang/lang_keys.h"
#include "ui/effects/ripple_animation.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/side_bar_button.h"

#include "styles/style_dialogs.h"
#include "styles/style_widgets.h"

#include <QScrollBar>

namespace Ui {

ChatsFiltersTabs::ChatsFiltersTabs(
	not_null<Ui::RpWidget*> parent,
	const style::SettingsSlider &st)
: Ui::SettingsSlider(parent, st)
, _st(st)
, _unreadSt([&] {
	auto st = Ui::UnreadBadgeStyle();
	st.align = style::al_left;
	return st;
}())
, _unreadMaxString(u"99+"_q)
, _unreadSkip(st::lineWidth * 5)
, _iconSkip(st::dialogsFiltersTabsIconSkip) {
	Expects(_st.barSnapToLabel && _st.strictSkip);
	if (_st.barRadius > 0) {
		_bar.emplace(_st.barRadius, _st.barFg);
		_barActive.emplace(_st.barRadius, _st.barFgActive);
	}
	{
		const auto one = Ui::CountUnreadBadgeSize(u"9"_q, _unreadSt, 1);
		_cachedBadgeWidths = {
			one.width(),
			Ui::CountUnreadBadgeSize(u"99"_q, _unreadSt, 2).width(),
			Ui::CountUnreadBadgeSize(u"999"_q, _unreadSt, 2).width(),
		};
		_cachedBadgeHeight = one.height();
	}
	style::PaletteChanged(
	) | rpl::on_next([=] {
		for (auto &[index, unread] : _unreadCounts) {
			unread.cache = cacheUnreadCount(unread.count, unread.muted);
		}
		update();
	}, lifetime());
	Ui::DiscreteSlider::setSelectOnPress(false);
}

bool ChatsFiltersTabs::setSectionsAndCheckChanged(
		std::vector<TextWithEntities> &&sections,
		const Text::MarkedContext &context,
		Fn<bool()> paused) {
	const auto &was = sectionsRef();
	const auto changed = [&] {
		if (was.size() != sections.size()) {
			return true;
		}
		for (auto i = 0; i < sections.size(); i++) {
			if (was[i].label.toTextWithEntities() != sections[i]) {
				return true;
			}
		}
		return false;
	}();
	if (changed) {
		Ui::DiscreteSlider::setSections(std::move(sections), context);
		updateSectionsContentWidths();
	}
	_emojiPaused = std::move(paused);
	return changed;
}

void ChatsFiltersTabs::setTabsMode(ChatsFiltersTabsMode mode) {
	if (_tabsMode == mode) {
		return;
	}
	_tabsMode = mode;
	updateSectionsContentWidths();
	fitWidthToSections();
	update();
}

void ChatsFiltersTabs::setSectionIcons(
		std::vector<SectionIcon> icons) {
	_sectionIcons = std::move(icons);
	if (_tabsMode != ChatsFiltersTabsMode::TextOnly) {
		updateSectionsContentWidths();
		fitWidthToSections();
		update();
	}
}

auto ChatsFiltersTabs::sectionIcon(int index) const
-> const style::internal::Icon* {
	return (_tabsMode == ChatsFiltersTabsMode::TextOnly
		|| index < 0
		|| index >= int(_sectionIcons.size()))
		? nullptr
		: _sectionIcons[index].fallback;
}

int ChatsFiltersTabs::iconExtraWidth(
		const style::internal::Icon *icon) const {
	return !icon
		? 0
		: (_tabsMode == ChatsFiltersTabsMode::TextAndIcons)
		? (icon->width() + _iconSkip)
		: icon->width();
}

int ChatsFiltersTabs::badgeExtraWidth(int index) const {
	const auto it = _unreadCounts.find(index);
	if (it == _unreadCounts.end()) {
		return 0;
	}
	const auto count = int(it->second.count);
	const auto widthIndex = (count < 10) ? 0 : (count < 100) ? 1 : 2;
	return _cachedBadgeWidths[widthIndex] + _unreadSkip;
}

void ChatsFiltersTabs::updateSectionsContentWidths() {
	auto index = 0;
	enumerateSections([&](Section &section) {
		const auto labelWidth = (_tabsMode == ChatsFiltersTabsMode::IconsOnly)
			? 0
			: section.label.maxWidth();
		section.contentWidth = iconExtraWidth(sectionIcon(index))
			+ labelWidth
			+ badgeExtraWidth(index);
		++index;
		return true;
	});
}

void ChatsFiltersTabs::fitWidthToSections() {
	SettingsSlider::fitWidthToSections();

	_lockedFromX = calculateLockedFromX();

	{
		_sections.clear();
		enumerateSections([&](Section &section) {
			_sections.push_back({ not_null{ &section }, 0, false });
			return true;
		});
	}
}

void ChatsFiltersTabs::setUnreadCount(int index, int unreadCount, bool mute) {
	const auto it = _unreadCounts.find(index);
	if (it == _unreadCounts.end()) {
		if (unreadCount) {
			_unreadCounts.emplace(index, Unread{
				.cache = cacheUnreadCount(unreadCount, mute),
				.count = ushort(std::clamp(
					unreadCount,
					0,
					int(std::numeric_limits<ushort>::max()))),
				.muted = mute,
			});
			update();
			accessibilityChildNameChanged(index);
		}
	} else if (!unreadCount) {
		_unreadCounts.erase(it);
		update();
		accessibilityChildNameChanged(index);
	} else if (it->second.count != unreadCount || it->second.muted != mute) {
		it->second.count = unreadCount;
		it->second.muted = mute;
		it->second.cache = cacheUnreadCount(unreadCount, mute);
		update();
		accessibilityChildNameChanged(index);
	}
	updateSectionsContentWidths();
}

int ChatsFiltersTabs::calculateLockedFromX() const {
	if (!_lockedFrom) {
		return std::numeric_limits<int>::max();
	}
	auto left = 0;
	auto index = 0;
	enumerateSections([&](const Section &section) {
		const auto currentRight = section.left + section.width;
		if (index == _lockedFrom) {
			return false;
		}
		left = currentRight;
		index++;
		return true;
	});
	return left ? left : std::numeric_limits<int>::max();
}

void ChatsFiltersTabs::setLockedFrom(int index) {
	if (_lockedFrom == index) {
		return;
	}
	_lockedFrom = index;
	_lockedFromX = calculateLockedFromX();
	update();
	if (!index) {
		_paletteLifetime.destroy();
		return;
	}
	_paletteLifetime = style::PaletteChanged(
	) | rpl::on_next([this] {
		_lockCache.emplace(Ui::SideBarLockIcon(_st.labelFg));
	});
}

QImage ChatsFiltersTabs::cacheUnreadCount(int count, bool muted) const {
	const auto widthIndex = (count < 10) ? 0 : (count < 100) ? 1 : 2;
	auto image = QImage(
		QSize(_cachedBadgeWidths[widthIndex], _cachedBadgeHeight)
			* style::DevicePixelRatio(),
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(style::DevicePixelRatio());
	image.fill(Qt::transparent);
	const auto string = (count > 999)
		? _unreadMaxString
		: QString::number(count);
	{
		auto p = QPainter(&image);
		if (muted) {
			auto copy = _unreadSt;
			copy.muted = muted;
			Ui::PaintUnreadBadge(p, string, 0, 0, copy, 0);
		} else {
			Ui::PaintUnreadBadge(p, string, 0, 0, _unreadSt, 0);
		}
	}
	return image;
}

void ChatsFiltersTabs::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto clip = e->rect();
	const auto range = getCurrentActiveRange();
	const auto activeIndex = activeSection();
	const auto now = crl::now();

	auto index = 0;
	auto raisedIndex = -1;
	auto activeHorizontalShift = 0;
	const auto drawSection = [&](Section &section) {
		// const auto activeWidth = _st.barSnapToLabel
		// 	? section.contentWidth
		// 	: section.width;

		const auto horizontalShift = _sections[index].horizontalShift;
		const auto shiftedLeft = section.left + horizontalShift;
		if (_sections[index].raise) {
			raisedIndex = index;
		}
		if (index == activeIndex) {
			activeHorizontalShift = horizontalShift;
		}

		// const auto activeLeft = shiftedLeft
		// 	+ (section.width - activeWidth) / 2;
		// const auto active = 1.
		// 	- std::clamp(
		// 		std::abs(range.left - activeLeft) / float64(range.width),
		// 		0.,
		// 		1.);
		const auto active = (index == activeIndex) ? 1. : 0.;
		if (section.ripple) {
			const auto color = anim::color(
				_st.rippleBg,
				_st.rippleBgActive,
				active);
			section.ripple->paint(p, shiftedLeft, 0, width(), &color);
			if (section.ripple->empty()) {
				section.ripple.reset();
			}
		}
		const auto labelLeft = shiftedLeft
			+ (section.width - section.contentWidth) / 2;
		const auto fontHeight = _st.labelStyle.font->height;
		const auto rect = myrtlrect(
			labelLeft,
			_st.labelTop,
			section.contentWidth,
			fontHeight);
		if (rect.intersects(clip)) {
			const auto locked = (_lockedFrom && (index >= _lockedFrom));
			if (locked) {
				constexpr auto kPremiumLockedOpacity = 0.6;
				p.setOpacity(kPremiumLockedOpacity);
			}
			const auto icon = sectionIcon(index);
			const auto iconExtra = iconExtraWidth(icon);
			const auto labelWidth = (_tabsMode
				== ChatsFiltersTabsMode::IconsOnly)
				? 0
				: section.label.maxWidth();
			p.setPen(anim::pen(_st.labelFg, _st.labelFgActive, active));
			if (icon) {
				const auto size = icon->size();
				const auto top = _st.labelTop
					+ (fontHeight - size.height()) / 2;
				const auto pos = QPoint(labelLeft, top);
				const auto color = anim::color(
					_st.labelFg,
					_st.labelFgActive,
					active);
				const auto &entry = _sectionIcons[index];
				const auto &paintEmoji = entry.paintEmoji;
				const auto rect = myrtlrect(QRect(pos, size));
				if (!paintEmoji
					|| !paintEmoji(p, rect, color)) {
					icon->paint(p, pos, width(), color);
				}
			}
			if (labelWidth > 0) {
				section.label.draw(p, {
					.position = QPoint(labelLeft + iconExtra, _st.labelTop),
					.outerWidth = width(),
					.availableWidth = section.label.maxWidth(),
					.spoiler = Text::DefaultSpoilerCache(),
					.now = now,
					.pausedEmoji = _emojiPaused && _emojiPaused(),
					.pausedSpoiler = true,
				});
			}
			{
				const auto it = _unreadCounts.find(index);
				if (it != _unreadCounts.end()) {
					p.drawImage(
						labelLeft
							+ iconExtra
							+ labelWidth
							+ _unreadSkip,
						_st.labelTop,
						it->second.cache);
				}
			}
			if (locked) {
				if (!_lockCache) {
					_lockCache.emplace(Ui::SideBarLockIcon(_st.labelFg));
				}
				const auto size = _lockCache->size()
					/ style::DevicePixelRatio();
				p.drawImage(
					labelLeft + (iconExtra + labelWidth - size.width()) / 2,
					height() - size.height() - st::lineWidth,
					*_lockCache);
				p.setOpacity(1.0);
			}
		}
		index++;
		return true;
	};
	enumerateSections(drawSection);
	if (raisedIndex >= 0) {
		index = raisedIndex;
		drawSection(*_sections[raisedIndex].section);
	}
	if (_st.barSnapToLabel) {
		const auto drawRect = [&](QRect rect, bool active) {
			const auto &bar = active ? _barActive : _bar;
			if (bar) {
				bar->paint(p, rect);
			} else {
				p.fillRect(rect, active ? _st.barFgActive : _st.barFg);
			}
		};
		const auto add = _st.barStroke / 2;
		const auto from = std::max(range.left - add, 0);
		const auto till = std::min(range.left + range.width + add, width());
		if (from < till) {
			drawRect(
				myrtlrect(
					from,
					_st.barTop,
					till - from,
					_st.barStroke).translated(activeHorizontalShift, 0),
				true);
		}
	}
}

void ChatsFiltersTabs::mousePressEvent(QMouseEvent *e) {
	const auto mouseButton = e->button();
	if (mouseButton == Qt::MouseButton::LeftButton) {
		_lockedPressed = (e->pos().x() >= _lockedFromX);
		if (_lockedPressed) {
			Ui::RpWidget::mousePressEvent(e);
		} else {
			Ui::SettingsSlider::mousePressEvent(e);
		}
	} else {
		Ui::RpWidget::mousePressEvent(e);
	}
}

void ChatsFiltersTabs::mouseMoveEvent(QMouseEvent *e) {
	if (_reordering) {
		Ui::RpWidget::mouseMoveEvent(e);
	} else {
		Ui::SettingsSlider::mouseMoveEvent(e);
	}
}

void ChatsFiltersTabs::mouseReleaseEvent(QMouseEvent *e) {
	const auto mouseButton = e->button();
	if (mouseButton == Qt::MouseButton::LeftButton) {
		if (base::take(_lockedPressed)) {
			_lockedPressed = false;
			_lockedClicked.fire({});
		} else {
			if (_reordering) {
				for (const auto &section : _sections) {
					if (section.section->ripple) {
						section.section->ripple->lastStop();
					}
				}
			} else {
				Ui::SettingsSlider::mouseReleaseEvent(e);
			}
		}
	} else {
		Ui::RpWidget::mouseReleaseEvent(e);
	}
}

void ChatsFiltersTabs::contextMenuEvent(QContextMenuEvent *e) {
	if (e->reason() == QContextMenuEvent::Keyboard) {
		// A menu asked for from the keyboard comes with the center of an
		// empty input method rect instead of a position over a tab, so the
		// lookup below would land outside of them all - take the tab the
		// browse position is on, or the active one when it is on none.
		const auto browsed = accessibilityBrowsedSection();
		const auto index = (browsed >= 0) ? browsed : activeSection();
		if (!_lockedFrom || index < _lockedFrom) {
			_contextMenuRequested.fire({
				.index = index,
				.position = ContextMenuPosition(
					this,
					e,
					accessibilityChildRect(index)),
			});
		}
		return;
	}
	const auto pos = e->pos();
	if (pos.x() >= _lockedFromX) {
		return;
	}
	auto left = 0;
	auto index = 0;
	enumerateSections([&](const Section &section) {
		const auto currentRight = section.left + section.width;
		if (pos.x() > left && pos.x() < currentRight) {
			return false;
		}
		left = currentRight;
		index++;
		return true;
	});
	_contextMenuRequested.fire({
		.index = index,
		.position = QCursor::pos(),
	});
}

QString ChatsFiltersTabs::accessibilityChildName(int index) const {
	const auto title = Ui::SettingsSlider::accessibilityChildName(index);
	if (_lockedFrom > 0 && index >= _lockedFrom) {
		// Surface a locked folder's premium-gated status, which the visual
		// lock glyph alone can't convey to a screen reader.
		return tr::lng_sr_folder_locked(tr::now, lt_text, title);
	}
	const auto it = _unreadCounts.find(index);
	return (it != _unreadCounts.end())
		? tr::lng_filter_unread_chats(
			tr::now,
			lt_count,
			it->second.count,
			lt_text,
			title)
		: title;
}

QString ChatsFiltersTabs::accessibilityChildDescription(int index) const {
	return (_lockedFrom > 0 && index >= _lockedFrom)
		? tr::lng_sr_folder_locked_about(tr::now)
		: QString();
}

QAccessible::State ChatsFiltersTabs::accessibilityChildState(int index) const {
	auto state = Ui::SettingsSlider::accessibilityChildState(index);
	// A locked folder can be browsed, read and pressed - that opens the
	// premium promo - but never becomes the active one, so a selection
	// request must not be accepted for it.
	if (_lockedFrom > 0 && index >= _lockedFrom) {
		state.selectable = false;
	}
	return state;
}

void ChatsFiltersTabs::activateSectionByAccessibility(int index) {
	// Keyboard or screen reader activation of a locked (premium) folder
	// behaves like a click on it: show the premium promo instead of
	// switching to a folder the user can't use.
	if (_lockedFrom > 0 && index >= _lockedFrom) {
		_lockedClicked.fire({});
	} else {
		Ui::SettingsSlider::activateSectionByAccessibility(index);
	}
}

auto ChatsFiltersTabs::contextMenuRequested() const
-> rpl::producer<ChatsFiltersTabMenuRequest> {
	return _contextMenuRequested.events();
}

rpl::producer<> ChatsFiltersTabs::lockedClicked() const {
	return _lockedClicked.events();
}

int ChatsFiltersTabs::count() const {
	return _sections.size();
}

void ChatsFiltersTabs::setHorizontalShift(int index, int shift) {
	Expects(index >= 0 && index < _sections.size());

	auto &section = _sections[index];
	if (shift - section.horizontalShift) {
		section.horizontalShift = shift;
		update();
	}
}

void ChatsFiltersTabs::setRaised(int index) {
	_sections[index].raise = true;
	update();
}

void ChatsFiltersTabs::reorderSections(int oldIndex, int newIndex) {
	Expects(oldIndex >= 0 && oldIndex < _sections.size());
	Expects(newIndex >= 0 && newIndex < _sections.size());
	// Expects(!_inResize);
	auto lefts = std::vector<int>();
	enumerateSections([&](Section &section) {
		lefts.emplace_back(section.left);
		return true;
	});
	const auto wasActive = activeSection();

	{
		auto unreadCounts = base::flat_map<Index, Unread>();
		for (auto &[index, unread] : _unreadCounts) {
			unreadCounts.emplace(
				base::reorder_index(index, oldIndex, newIndex),
				std::move(unread));
		}
		_unreadCounts = std::move(unreadCounts);
	}
	if (oldIndex < _sectionIcons.size() && newIndex < _sectionIcons.size()) {
		base::reorder(_sectionIcons, oldIndex, newIndex);
	}

	base::reorder(sectionsRef(), oldIndex, newIndex);
	Ui::DiscreteSlider::setActiveSectionFast(
		base::reorder_index(wasActive, oldIndex, newIndex));
	Ui::DiscreteSlider::stopAnimation();

	{
		_sections.clear();
		auto left = 0;
		enumerateSections([&](Section &section) {
			_sections.push_back({ not_null{ &section }, 0, false });
			section.left = left;
			left += section.width;
			return true;
		});
	}
	update();
}

not_null<Ui::DiscreteSlider::Section*> ChatsFiltersTabs::widgetAt(
		int index) const {
	Expects(index >= 0 && index < count());

	return _sections[index].section;
}

void ChatsFiltersTabs::setReordering(int value) {
	_reordering = value;
}

int ChatsFiltersTabs::reordering() const {
	return _reordering;
}

void ChatsFiltersTabs::stopAnimation() {
	Ui::DiscreteSlider::stopAnimation();
}

} // namespace Ui
