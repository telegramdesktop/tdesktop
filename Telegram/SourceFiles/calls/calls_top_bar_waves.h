/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Ui {
class RpWidgetWrap;
namespace Paint {
class LinearBlobs;
} // namespace Paint
} // namespace Ui

namespace Calls {

inline constexpr auto kWaveSegments = std::array{ 5, 7, 8 };
inline constexpr auto kMinorBlobAlpha = 76. / 255.;

class TopBarWaves final {
public:
	[[nodiscard]] bool shown() const;
	void refresh(
		QWidget *parent,
		const Ui::Paint::LinearBlobs &blobs,
		const QBrush &brush,
		bool visible);

private:
	class Renderer;
	Renderer *_renderer = nullptr;
	std::unique_ptr<Ui::RpWidgetWrap> _overlay;
	bool _failed = false;

};

} // namespace Calls
