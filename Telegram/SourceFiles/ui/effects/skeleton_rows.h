/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

template <typename Object>
class object_ptr;

namespace style {
struct TextStyle;
struct PeerListItem;
struct DialogRow;
} // namespace style

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Ui::Skeleton {

class Line final {
public:
	Line(int thickness, int skip, const QColor &color);

	[[nodiscard]] int height() const;
	void paint(QPainter &p, int width);

private:
	const int _thickness;
	const int _skip;
	const QColor _color;

};

object_ptr<Ui::RpWidget> CreateTextWidget(
	not_null<Ui::RpWidget*> parent,
	const style::TextStyle &st,
	int lines,
	rpl::producer<bool> rtl);

object_ptr<Ui::RpWidget> CreatePeerRows(
	not_null<Ui::RpWidget*> parent,
	const style::PeerListItem &st,
	int lines,
	std::optional<QColor> bgOverride);

object_ptr<Ui::RpWidget> CreateStaticPeerRows(
	not_null<Ui::RpWidget*> parent,
	const style::PeerListItem &st,
	int count);

object_ptr<Ui::RpWidget> CreateDialogRowWidget(
	not_null<Ui::RpWidget*> parent,
	const style::DialogRow &st,
	int lines);

} // namespace Ui::Skeleton
