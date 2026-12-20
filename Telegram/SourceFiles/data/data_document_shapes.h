/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Data {

enum class VideoMessageShape : uchar {
	Circle,
	Heart,
	Hexagon,
	Squircle,
};

inline constexpr auto kMaxVideoMessageEvents = 1024;

struct VideoMessageShapeChange {
	crl::time position = 0;
	VideoMessageShape shape = VideoMessageShape::Circle;
};

[[nodiscard]] std::vector<VideoMessageShapeChange> CutVideoMessageShapes(
	const std::vector<VideoMessageShapeChange> &changes,
	crl::time from,
	crl::time till);

} // namespace Data
