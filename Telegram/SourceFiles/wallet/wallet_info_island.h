/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/widgets/buttons.h"
#include "ui/widgets/shadow.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"

namespace Ui::Text {
struct MarkedContext;
} // namespace Ui::Text

namespace Wallet {

class InfoIslandEntry final : public Ui::SettingsButton {
public:
	InfoIslandEntry(
		QWidget *parent,
		rpl::producer<QString> text,
		const style::SettingsButton &st);
	InfoIslandEntry(
		QWidget *parent,
		std::nullptr_t,
		const style::SettingsButton &st);

	void setRounding(RectParts corners, int radius);
	void setMinimalHeight(int height);

protected:
	int resizeGetHeight(int newWidth) override;
	QImage prepareRippleMask() const override;

private:
	RectParts _corners;
	int _radius = 0;
	int _minimalHeight = 0;

};

class InfoIsland final : public Ui::VerticalLayout {
public:
	explicit InfoIsland(QWidget *parent);

	not_null<Ui::SlideWrap<InfoIslandEntry>*> add(
		object_ptr<InfoIslandEntry> entry);
	[[nodiscard]] rpl::producer<bool> anyShownValue() const;

protected:
	int resizeGetHeight(int newWidth) override;

private:
	void refreshRounding();
	void paintPill(QPainter &p);
	[[nodiscard]] QRect pillRect() const;

	std::vector<Ui::SlideWrap<InfoIslandEntry>*> _entries;
	Ui::MultiSlideTracker _tracker;
	Ui::BoxShadow _shadow;
	QMargins _extend;

};

not_null<Ui::IconButton*> AddRowChevron(not_null<Ui::RpWidget*> button);

void AddIslandRowLabel(
	not_null<InfoIslandEntry*> button,
	rpl::producer<TextWithEntities> text,
	Ui::Text::MarkedContext context);

} // namespace Wallet
