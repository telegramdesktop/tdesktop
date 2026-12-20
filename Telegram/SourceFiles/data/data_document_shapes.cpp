/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/data_document_shapes.h"

namespace Data {

std::vector<VideoMessageShapeChange> CutVideoMessageShapes(
		const std::vector<VideoMessageShapeChange> &changes,
		crl::time from,
		crl::time till) {
	auto result = std::vector<VideoMessageShapeChange>();
	auto shape = VideoMessageShape::Circle;
	auto i = begin(changes);
	for (; i != end(changes) && i->position <= from; ++i) {
		shape = i->shape;
	}
	if (shape != VideoMessageShape::Circle) {
		result.push_back({ .shape = shape });
	}
	for (; i != end(changes) && i->position < till; ++i) {
		result.push_back({
			.position = i->position - from,
			.shape = i->shape,
		});
	}
	return result;
}

} // namespace Data
