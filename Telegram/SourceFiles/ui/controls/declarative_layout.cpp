/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/declarative_layout.h"

namespace Ui::Declarative {
namespace {

[[nodiscard]] QSize Along(QSize size, Qt::Orientation axis) {
	return (axis == Qt::Horizontal) ? size : size.transposed();
}

[[nodiscard]] QRect Along(QRect rect, Qt::Orientation axis) {
	return (axis == Qt::Horizontal)
		? rect
		: QRect(rect.topLeft().transposed(), rect.size().transposed());
}

struct LineLayout {
	Line line;
	Qt::Orientation axis = Qt::Horizontal;
	int length = 0;
	int flexible = 0;
	bool compact = false;

	void operator()(QRect rect, bool visible) const;
};

void LineLayout::operator()(QRect rect, bool visible) const {
	const auto cross = (axis == Qt::Horizontal)
		? Qt::Vertical
		: Qt::Horizontal;
	const auto outer = Along(rect, axis);
	const auto inner = Along(rect.marginsRemoved(line.padding), axis);
	auto extra = inner.width() - length;
	const auto narrow = compact && (extra < 0);
	auto remaining = flexible;
	auto offset = inner.x();
	for (const auto &child : line.children) {
		auto size = Along(child.minimum, axis);
		if (child.expand.testFlag(axis)) {
			const auto share = extra / remaining--;
			extra -= share;
			if (narrow) {
				offset += share;
			}
			size.rwidth() += std::max(share, 0);
		}
		if (child.expand.testFlag(cross)) {
			size.setHeight(std::max(inner.height(), 0));
		}
		if (child.place) {
			const auto spare = outer.width() - size.width();
			const auto x = (narrow && child.compact)
				? outer.x() + spare - spare / 2
				: offset;
			const auto y = inner.y() + (inner.height() - size.height()) / 2;
			child.place(
				Along(QRect(QPoint(x, y), size), axis),
				visible && (!narrow || child.compact));
		}
		offset += size.width() + line.spacing;
	}
}

[[nodiscard]] Item Arrange(Line line, Qt::Orientation axis) {
	auto layout = LineLayout{ std::move(line), axis };
	auto height = 0;
	for (const auto &child : layout.line.children) {
		const auto size = Along(child.minimum, axis);
		layout.length += size.width();
		height = std::max(height, size.height());
		layout.flexible += child.expand.testFlag(axis);
		Expects(!layout.compact || !child.compact);
		layout.compact |= child.compact;
	}
	const auto gaps = std::max(int(layout.line.children.size()) - 1, 0);
	layout.length += gaps * layout.line.spacing;
	const auto size = Along(QSize(layout.length, height), axis);
	return {
		.minimum = size.grownBy(layout.line.padding),
		.expand = layout.flexible
			? Qt::Orientations(axis)
			: Qt::Orientations(),
		.place = std::move(layout),
	};
}

} // namespace

Item Row(Line line) {
	return Arrange(std::move(line), Qt::Horizontal);
}

Item Column(Line line) {
	return Arrange(std::move(line), Qt::Vertical);
}

Item Stack(std::vector<Item> children) {
	auto minimum = QSize(0, 0);
	for (const auto &child : children) {
		minimum = minimum.expandedTo(child.minimum);
	}
	return {
		.minimum = minimum,
		.place = [children = std::move(children)](QRect rect, bool visible) {
			for (const auto &child : children) {
				if (!child.place) {
					continue;
				}
				auto size = child.minimum;
				if (child.expand.testFlag(Qt::Horizontal)) {
					size.setWidth(rect.width());
				}
				if (child.expand.testFlag(Qt::Vertical)) {
					size.setHeight(rect.height());
				}
				child.place(
					QRect(
						rect.x() + (rect.width() - size.width()) / 2,
						rect.y() + (rect.height() - size.height()) / 2,
						size.width(),
						size.height()),
					visible);
			}
		},
	};
}

Item Padding(QMargins padding, Item child) {
	child.minimum = child.minimum.grownBy(padding);
	if (child.place) {
		child.place = [padding, place = std::move(child.place)](
				QRect rect,
				bool visible) {
			place(rect.marginsRemoved(padding), visible);
		};
	}
	return child;
}

Item Flexible(Item child, Qt::Orientations expand) {
	child.expand = expand;
	return child;
}

Item Spacer() {
	return Flexible({});
}

Item CenterWhenNarrow(Item child) {
	child.compact = true;
	return child;
}

} // namespace Ui::Declarative
