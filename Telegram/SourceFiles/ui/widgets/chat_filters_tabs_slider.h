/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/widgets/chat_filters_tabs_mode.h"
#include "ui/widgets/discrete_sliders.h"
#include "ui/filter_title_icon.h"
#include "ui/unread_badge_paint.h"

namespace style {
namespace internal {
class Icon;
} // namespace internal
struct SettingsSlider;
} // namespace style

namespace Ui {

class RpWidget;
class SettingsSlider;

class ChatsFiltersTabsReorder;

struct ChatsFiltersTabMenuRequest {
	int index = 0;
	QPoint position; // Global coordinates for showing the menu.
};

class ChatsFiltersTabs final : public Ui::SettingsSlider {
public:
	ChatsFiltersTabs(
		not_null<Ui::RpWidget*> parent,
		const style::SettingsSlider &st);

	bool setSectionsAndCheckChanged(
		std::vector<TextWithEntities> &&sections,
		const Text::MarkedContext &context,
		Fn<bool()> paused);

	void fitWidthToSections() override;
	void setUnreadCount(int index, int unreadCount, bool muted);
	void setTabsMode(ChatsFiltersTabsMode mode);
	[[nodiscard]] ChatsFiltersTabsMode tabsMode() const {
		return _tabsMode;
	}
	struct SectionIcon {
		const style::internal::Icon *fallback = nullptr;
		FilterEmojiIconPaint paintEmoji;
	};
	void setSectionIcons(std::vector<SectionIcon> icons);
	void setLockedFrom(int index);
	[[nodiscard]] int lockedFrom() const {
		return _lockedFrom;
	}

	[[nodiscard]] auto contextMenuRequested() const
		-> rpl::producer<ChatsFiltersTabMenuRequest>;
	[[nodiscard]] rpl::producer<> lockedClicked() const;

	void setHorizontalShift(int index, int shift);
	void setRaised(int index);
	[[nodiscard]] int count() const;
	void reorderSections(int oldIndex, int newIndex);
	[[nodiscard]] not_null<DiscreteSlider::Section*> widgetAt(int i) const;
	void setReordering(int value);
	[[nodiscard]] int reordering() const;

	void stopAnimation();

	QString accessibilityChildName(int index) const override;
	QString accessibilityChildDescription(int index) const override;
	QAccessible::State accessibilityChildState(int index) const override;

protected:
	struct ShiftedSection {
		not_null<Ui::DiscreteSlider::Section*> section;
		int horizontalShift = 0;
		bool raise = false;
	};
	friend class ChatsFiltersTabsReorder;

	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void contextMenuEvent(QContextMenuEvent *e) override;
	void activateSectionByAccessibility(int index) override;

	std::vector<ShiftedSection> _sections;

private:
	[[nodiscard]] QImage cacheUnreadCount(int count, bool muted) const;
	[[nodiscard]] int calculateLockedFromX() const;
	[[nodiscard]] auto sectionIcon(int index) const
	-> const style::internal::Icon*;
	[[nodiscard]] int iconExtraWidth(const style::internal::Icon *icon) const;
	[[nodiscard]] int badgeExtraWidth(int index) const;
	void updateSectionsContentWidths();

	using Index = int;
	struct Unread final {
		QImage cache;
		ushort count = 0;
		bool muted = false;
	};
	base::flat_map<Index, Unread> _unreadCounts;
	const style::SettingsSlider &_st;
	const UnreadBadgeStyle _unreadSt;
	const QString _unreadMaxString;
	const int _unreadSkip;
	const int _iconSkip;
	ChatsFiltersTabsMode _tabsMode = ChatsFiltersTabsMode::TextOnly;
	std::vector<SectionIcon> _sectionIcons;
	std::vector<int> _cachedBadgeWidths;
	int _cachedBadgeHeight = 0;
	int _lockedFrom = 0;
	int _lockedFromX = 0;
	bool _lockedPressed = false;
	std::optional<Ui::RoundRect> _bar;
	std::optional<Ui::RoundRect> _barActive;
	std::optional<QImage> _lockCache;
	Fn<bool()> _emojiPaused;

	int _reordering = 0;

	rpl::lifetime _paletteLifetime;
	rpl::event_stream<ChatsFiltersTabMenuRequest> _contextMenuRequested;
	rpl::event_stream<> _lockedClicked;

};

} // namespace Ui
