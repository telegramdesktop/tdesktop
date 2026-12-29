/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/userpic_transition.h"

#include "ui/effects/animations.h"
#include "ui/power_saving.h"

#include <QtGui/QPainter>

namespace Ui {
namespace {

constexpr auto kMaxActive = 2;
constexpr auto kMaxSide = 256;
constexpr auto kBand = 16;
constexpr auto kFormat = QImage::Format_ARGB32_Premultiplied;

auto Active = 0;

[[nodiscard]] QImage MakeMask(const QImage &image) {
	const auto size = image.width();
	auto mask = QImage(image.size(), QImage::Format_Grayscale8);
	auto seed = uint32(7723);
	const auto random = [&] {
		seed = seed * 1664525U + 1013904223U;
		return int(seed >> 24) - 128;
	};
	constexpr auto side = 32;
	constexpr auto stride = side + 1;
	auto field = std::array<int, stride * stride>();
	for (auto grid = 4; grid <= side; grid *= 2) {
		const auto scale = side / grid;
		auto values = std::array<int, stride * stride>();
		for (auto i = 0; i < (grid + 1) * (grid + 1); ++i) {
			values[i] = random() * 4 / (grid + 8);
		}
		for (auto y = 0; y <= side; ++y) {
			const auto j = std::min(y / scale, grid - 1);
			const auto row = values.data() + j * (grid + 1);
			const auto bottom = row + grid + 1;
			const auto v = y - j * scale;
			for (auto x = 0; x <= side; ++x) {
				const auto i = std::min(x / scale, grid - 1);
				const auto u = x - i * scale;
				const auto a = row[i] * (scale - u) + row[i + 1] * u;
				const auto b = bottom[i] * (scale - u) + bottom[i + 1] * u;
				field[y * stride + x] += (a * (scale - v) + b * v)
					/ (scale * scale);
			}
		}
	}
	const auto center = (size - 1) * .5;
	for (auto y = 0; y < size; ++y) {
		const auto line = reinterpret_cast<const QRgb*>(
			image.constScanLine(y));
		const auto out = mask.scanLine(y);
		const auto v = y * side * 256 / size;
		const auto row = field.data() + (v >> 8) * stride;
		const auto bottom = row + stride;
		const auto fy = v & 255;
		const auto dy = y - center;
		for (auto x = 0; x < size; ++x) {
			const auto u = x * side * 256 / size;
			const auto i = u >> 8;
			const auto fx = u & 255;
			const auto a = row[i] * (256 - fx) + row[i + 1] * fx;
			const auto b = bottom[i] * (256 - fx) + bottom[i + 1] * fx;
			const auto noise = (a * (256 - fy) + b * fy) >> 16;
			const auto dx = x - center;
			const auto radius = std::sqrt(dx * dx + dy * dy) / size;
			const auto weight = std::max(0., 1. - std::abs(4. * radius - 1.));
			const auto value = 26
				+ 365 * radius
				+ qGray(line[x]) / 9
				+ noise * weight
				+ random() / 24;
			out[x] = std::clamp(int(value), kBand, 255 - kBand);
		}
	}
	return mask;
}

} // namespace

QImage UserpicTransition::Capture(
		UserpicTransition *transition,
		const QImage &current,
		float64 progress) {
	if (progress >= 1.) {
		return current;
	} else if (transition && transition->watercolor()) {
		return transition->frame(progress);
	}
	auto result = transition
		? std::move(transition->_previous)
		: QImage(current.size(), kFormat);
	if (!transition) {
		result.setDevicePixelRatio(current.devicePixelRatio());
		result.fill(Qt::transparent);
	}
	{
		auto p = QPainter(&result);
		p.setOpacity(progress);
		p.drawImage(QPoint(), current);
	}
	return result;
}

UserpicTransition::UserpicTransition(QImage previous)
: _previous(std::move(previous)) {
}

UserpicTransition::~UserpicTransition() {
	if (watercolor()) {
		--Active;
	}
}

void UserpicTransition::start(QImage next) {
	Expects(!watercolor());

	if (Active >= kMaxActive
		|| _previous.isNull()
		|| _previous.size() != next.size()
		|| next.width() != next.height()
		|| next.width() > kMaxSide
		|| anim::Disabled()
		|| PowerSaving::On(PowerSaving::kChatEffects)
		|| PowerSaving::On(PowerSaving::kChatUserpics)) {
		return;
	}
	_previous = std::move(_previous).convertToFormat(kFormat);
	_next = std::move(next).convertToFormat(kFormat);
	_mask = MakeMask(_previous);
	_frame = QImage(_next.size(), kFormat);
	_frame.setDevicePixelRatio(_next.devicePixelRatio());
	++Active;
}

bool UserpicTransition::watercolor() const {
	return !_mask.isNull();
}

const QImage &UserpicTransition::frame(float64 progress) {
	if (!watercolor() || progress <= 0.) {
		return _previous;
	} else if (progress >= 1.) {
		return _next;
	}
	const auto step = int(progress * 255. + .5);
	if (_step == step) {
		return _frame;
	}
	_step = step;
	constexpr auto pair = 0x00FF00FFU;
	const auto size = _frame.width();
	for (auto y = 0; y < size; ++y) {
		const auto from = reinterpret_cast<const QRgb*>(
			_previous.constScanLine(y));
		const auto to = reinterpret_cast<const QRgb*>(_next.constScanLine(y));
		const auto mask = _mask.constScanLine(y);
		const auto out = reinterpret_cast<QRgb*>(_frame.scanLine(y));
		for (auto x = 0; x < size; ++x) {
			const auto d = step - mask[x];
			if (d <= -kBand) {
				out[x] = from[x];
			} else if (d >= kBand) {
				out[x] = to[x];
			} else {
				const auto t = d + kBand;
				const auto b = uint32(t * t * (48 - t) >> 6);
				const auto a = 256 - b;
				const auto rb = ((from[x] & pair) * a + (to[x] & pair) * b);
				const auto ag = (((from[x] >> 8) & pair) * a
					+ ((to[x] >> 8) & pair) * b);
				const auto gain = 256 - (a * b >> 8);
				out[x] = (((rb >> 8) & pair) * gain >> 8 & pair)
					| (ag & 0xFF000000U)
					| (((ag >> 8) & 255) * gain & 0xFF00U);
			}
		}
	}
	return _frame;
}

} // namespace Ui
