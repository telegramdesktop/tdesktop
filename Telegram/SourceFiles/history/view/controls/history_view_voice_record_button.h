/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "ui/effects/animations.h"
#include "ui/abstract_button.h"
#include "ui/rp_widget.h"

namespace style {
struct RecordBar;
} // namespace style

namespace Lottie {
class Icon;
} // namespace Lottie

namespace Ui::Paint {
class Blobs;
} // namespace Ui::Paint

namespace HistoryView::Controls {

[[nodiscard]] std::unique_ptr<Ui::Paint::Blobs> MakeVoiceRecordBlobs(
	float maxLevel);

struct RecordBubbleFrame;

class VoiceRecordButton final : public Ui::AbstractButton {
public:
	VoiceRecordButton(
		not_null<Ui::RpWidget*> parent,
		const style::RecordBar &st);
	~VoiceRecordButton();

	enum class Type {
		Send,
		Record,
		Round,
	};

	void setType(Type state);

	void requestPaintColor(float64 progress);
	void requestPaintProgress(float64 progress);
	void requestPaintLevel(quint16 level);
	[[nodiscard]] float64 currentLevel() const;

	[[nodiscard]] rpl::producer<bool> actives() const;
	[[nodiscard]] rpl::producer<> clicks() const;

	[[nodiscard]] bool inCircle(const QPoint &localPos) const;

private:
	void init();
	void refreshBubble(bool iconChanged);
	[[nodiscard]] RecordBubbleFrame bubbleFrame() const;
	void initVoiceRoundIcon(int index);

	std::unique_ptr<Ui::Paint::Blobs> _blobs;
	std::unique_ptr<Ui::RpWidgetWrap> _overlay;
	bool _overlayShown = false;
	bool _overlayFailed = false;
	std::array<std::unique_ptr<Lottie::Icon>, 2> _voiceRoundIcons;

	crl::time _lastUpdateTime = 0;
	crl::time _blobsHideLastTime = 0;
	const int _center;

	rpl::variable<float64> _showProgress = 0.;
	float64 _colorProgress = 0.;
	rpl::variable<Type> _state = Type::Record;

	// This can animate for a very long time (like in music playing),
	// so it should be a Basic, not a Simple animation.
	Ui::Animations::Basic _animation;
	Ui::Animations::Simple _stateChangedAnimation;

};

} // namespace HistoryView::Controls
