/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "statistics/segment_tree.h"

namespace Statistic {
namespace {

constexpr auto kMinArraySize = size_t(30);

} // namespace

SegmentTree::SegmentTree(std::vector<ChartValue> array)
: _array(std::move(array)) {
	if (_array.size() < kMinArraySize) {
		return;
	}

	// The max size of this array is about 2 * 2 ^ log2(n) + 1.
	const auto size = 2 * std::pow(
		2.,
		std::floor((std::log(_array.size()) / std::log(2.)) + 1));
	_heap.resize(int(size));
	build(1, 0, _array.size());
}

void SegmentTree::build(ChartValue v, int from, int size) {
	_heap[v].from = from;
	_heap[v].to = (from + size - 1);

	if (size == 1) {
		_heap[v].max = _array[from];
		_heap[v].min = _array[from];
	} else {
		// Build children.
		build(2 * v, from, size / 2);
		build(2 * v + 1, from + size / 2, size - size / 2);

		// max = max of the children.
		_heap[v].max = std::max(_heap[2 * v].max, _heap[2 * v + 1].max);
		_heap[v].min = std::min(_heap[2 * v].min, _heap[2 * v + 1].min);
	}
}

ChartValue SegmentTree::rMaxQ(int from, int to) const {
	if (_array.size() < kMinArraySize) {
		auto max = ChartValue(0);
		from = std::max(from, 0);
		to = std::min(to, int(_array.size() - 1));
		for (auto i = from; i <= to; i++) {
			max = std::max(max, _array[i]);
		}
		return max;
	}
	return rMaxQ(1, from, to);
}

ChartValue SegmentTree::rMaxQ(ChartValue v, int from, int to) const {
	const auto &n = _heap[v];

	if (contains(from, to, n.from, n.to)) {
		return n.max;
	}

	if (intersects(from, to, n.from, n.to)) {
		const auto leftMax = rMaxQ(2 * v, from, to);
		const auto rightMax = rMaxQ(2 * v + 1, from, to);

		return std::max(leftMax, rightMax);
	}

	return 0;
}

ChartValue SegmentTree::rMinQ(int from, int to) const {
	if (_array.size() < kMinArraySize) {
		auto min = std::numeric_limits<ChartValue>::max();
		from = std::max(from, 0);
		to = std::min(to, int(_array.size() - 1));
		for (auto i = from; i <= to; i++) {
			min = std::min(min, _array[i]);
		}
		return min;
	}
	return rMinQ(1, from, to);
}

ChartValue SegmentTree::rMinQ(ChartValue v, int from, int to) const {
	const auto &n = _heap[v];

	if (contains(from, to, n.from, n.to)) {
		return n.min;
	}

	if (intersects(from, to, n.from, n.to)) {
		const auto leftMin = rMinQ(2 * v, from, to);
		const auto rightMin = rMinQ(2 * v + 1, from, to);

		return std::min(leftMin, rightMin);
	}

	return std::numeric_limits<ChartValue>::max();
}

bool SegmentTree::contains(int from1, int to1, int from2, int to2) const {
	return (from2 >= from1) && (to2 <= to1);
}

bool SegmentTree::intersects(int from1, int to1, int from2, int to2) const {
	return ((from1 <= from2) && (to1 >= from2)) // (.[..)..] or (.[...]..)
		|| ((from1 >= from2) && (from1 <= to2)); // [.(..]..) or [..(..)..
}

} // namespace Statistic
