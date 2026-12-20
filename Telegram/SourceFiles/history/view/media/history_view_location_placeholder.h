#pragma once

#include "ui/chat/message_bubble.h"

namespace Ui {
class RippleAnimation;
} // namespace Ui

namespace HistoryView {

class Element;

class LocationPlaceholder final {
public:
	explicit LocationPlaceholder(not_null<Element*> parent);
	~LocationPlaceholder();

	[[nodiscard]] int minHeight(bool hasText) const;
	void paint(
		QPainter &p,
		QRect area,
		Ui::BubbleRounding rounding,
		const Ui::ChatStyle &style,
		bool hasText);
	[[nodiscard]] bool buttonContains(QPoint point) const {
		return _button.contains(point);
	}
	void pressedChanged(QPoint point, bool pressed);

private:
	const not_null<Element*> _parent;
	QRect _button;
	std::unique_ptr<Ui::RippleAnimation> _ripple;

};

} // namespace HistoryView
