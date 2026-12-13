/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_voice_record_button.h"

#include "history/view/controls/voice_record/bubble.h"
#include "lang/lang_keys.h"
#include "lottie/lottie_icon.h"
#include "ui/controls/rhi_overlay.h"
#include "ui/paint/blobs.h"
#include "ui/painter.h"

#include "styles/style_chat_helpers.h"

#include <QtMath>

namespace HistoryView::Controls {

namespace {

constexpr auto kMaxLevel = 1800.;
constexpr auto kBlobAlpha = 76. / 255.;
constexpr auto kBlobMaxSpeed = 5.0;
constexpr auto kLevelDuration = 100. + 500. * 0.33;
constexpr auto kBlobsScaleEnterDuration = crl::time(250);
constexpr auto kVoiceIconIndex = 0;
constexpr auto kRoundIconIndex = 1;

auto Blobs() {
	return std::vector<Ui::Paint::Blobs::BlobData>{
		{
			.segmentsCount = kRecordMinorSegments,
			.minScale = 0.605229,
			.minRadius = (float)st::historyRecordMinorBlobMinRadius,
			.maxRadius = (float)st::historyRecordMinorBlobMaxRadius,
			.speedScale = 1.,
			.alpha = kBlobAlpha,
			.maxSpeed = kBlobMaxSpeed,
		},
		{
			.segmentsCount = kRecordMajorSegments,
			.minScale = 0.553943,
			.minRadius = (float)st::historyRecordMajorBlobMinRadius,
			.maxRadius = (float)st::historyRecordMajorBlobMaxRadius,
			.speedScale = 1.,
			.alpha = kBlobAlpha,
			.maxSpeed = kBlobMaxSpeed,
		},
	};
}

} // namespace

std::unique_ptr<Ui::Paint::Blobs> MakeVoiceRecordBlobs(float maxLevel) {
	return std::make_unique<Ui::Paint::Blobs>(
		Blobs(),
		kLevelDuration,
		maxLevel);
}

VoiceRecordButton::VoiceRecordButton(
	not_null<Ui::RpWidget*> parent,
	const style::RecordBar &st)
: AbstractButton(parent)
, _blobs(MakeVoiceRecordBlobs(kMaxLevel))
, _center(_blobs->maxRadius()) {
	resize(_center * 2, _center * 2);
	init();
}

VoiceRecordButton::~VoiceRecordButton() = default;

void VoiceRecordButton::requestPaintLevel(quint16 level) {
	if (_blobsHideLastTime) {
		return;
	}
	_blobs->setLevel(level);
}

float64 VoiceRecordButton::currentLevel() const {
	return _blobs->currentLevel();
}

RecordBubbleFrame VoiceRecordButton::bubbleFrame() const {
	const auto show = _showProgress.current();
	const auto hidden = _blobsHideLastTime
		? std::clamp(
			(crl::now() - _blobsHideLastTime)
				/ float64(kBlobsScaleEnterDuration),
			0.,
			1.)
		: 0.;
	const auto min = st::historyRecordMainBlobMinRadius;
	const auto max = st::historyRecordMainBlobMaxRadius;
	return {
		.color = anim::color(
			st::historyRecordVoiceFgInactive,
			st::historyRecordVoiceFgActive,
			_colorProgress),
		.outerScale = float(show * (1. - hidden)),
		.radius = float((min + (max - min) * currentLevel()) * show),
		.center = float(_center),
		.iconRadius = float(min),
	};
}

void VoiceRecordButton::refreshBubble(bool iconChanged) {
	const auto eligible = !_overlayFailed
		&& isVisible()
		&& _showProgress.current() == 1.
		&& !_blobsHideLastTime
		&& bubbleFrame().color.alpha() == 255
		&& (Ui::RhiOverlayRect(this) == rect());
	if (eligible && !_overlay) {
		const auto failed = [=] {
			crl::on_main(this, [=] {
				_overlayFailed = true;
				refreshBubble(true);
			});
		};
		_overlay = CreateRecordBubbleOverlay(
			this,
			*_blobs,
			[=] { return bubbleFrame(); },
			failed);
	}
	const auto show = eligible && (_overlay != nullptr);
	if (show != _overlayShown) {
		_overlayShown = show;
		_overlay->rpWidget()->setVisible(show);
		iconChanged = true;
	}
	if (show) {
		_overlay->rpWidget()->update();
	}
	if (!show || iconChanged) {
		update();
	}
}

void VoiceRecordButton::init() {
	const auto currentState = lifetime().make_state<Type>(_state.current());

	rpl::single(
		anim::Disabled()
	) | rpl::then(
		anim::Disables()
	) | rpl::on_next([=](bool hide) {
		if (hide) {
			_blobs->setLevel(0.);
		}
		_blobsHideLastTime = hide ? crl::now() : 0;
		if (hide && _overlayShown) {
			refreshBubble(true);
		}
		if (!hide && !_animation.animating() && isVisible()) {
			_animation.start();
		}
	}, lifetime());

	paintRequest(
	) | rpl::on_next([=](const QRect &clip) {
		auto p = QPainter(this);
		const auto showProgress = _showProgress.current();
		const auto complete = (showProgress == 1.);
		p.translate(_center, _center);
		auto hq = PainterHighQualityEnabler(p);
		PaintRecordBubble(p, *_blobs, bubbleFrame(), _overlayShown);

		if (!complete) {
			p.setOpacity(showProgress);
		}

		// Paint icon.
		{
			const auto stateProgress = _stateChangedAnimation.value(0.);
			const auto scale = (std::cos(M_PI * 2 * stateProgress) + 1.) * .5;
			if (scale < 1.) {
				p.scale(scale, scale);
			}
			const auto state = *currentState;
			if (state == Type::Send) {
				const auto icon = st::historySendIcon;
				const auto position = st::historyRecordSendIconPosition;
				icon.paint(
					p,
					-icon.width() / 2 + position.x(),
					-icon.height() / 2 + position.y(),
					0,
					st::historyRecordVoiceFgActiveIcon->c);
			} else {
				const auto index = (state == Type::Record)
					? kVoiceIconIndex
					: kRoundIconIndex;
				const auto &icon = _voiceRoundIcons[index];
				if (!icon) {
					initVoiceRoundIcon(index);
				}
				icon->paintInCenter(
					p,
					rect().translated(-_center, -_center),
					st::historyRecordVoiceFgActiveIcon->c);
			}
		}
	}, lifetime());

	_animation.init([=](crl::time now) {
		if (const auto &last = _blobsHideLastTime; (last > 0)
			&& (now - last >= kBlobsScaleEnterDuration)) {
			_animation.stop();
			return false;
		}
		_blobs->updateLevel(now - _lastUpdateTime);
		_lastUpdateTime = now;
		refreshBubble(false);
		return true;
	});

	rpl::merge(
		shownValue(),
		_showProgress.value(
		) | rpl::map(rpl::mappers::_1 != 0.) | rpl::distinct_until_changed()
	) | rpl::on_next([=](bool show) {
		setVisible(show);
		setMouseTracking(show);
		if (!show) {
			_animation.stop();
			if (_overlayShown) {
				refreshBubble(true);
			}
			_showProgress = 0.;
			_blobs->resetLevel();
			_state = Type::Record;
		} else {
			if (!_animation.animating()) {
				_animation.start();
			}
		}
	}, lifetime());

	actives(
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool active) {
		setPointerCursor(active);
	}, lifetime());

	_state.changes(
	) | rpl::on_next([=](Type newState) {
		if (_showProgress.current() == 0.) {
			_stateChangedAnimation.stop();
			*currentState = newState;
			update();
			return;
		}
		const auto to = 1.;
		auto callback = [=](float64 value) {
			if (value >= (to * .5)) {
				*currentState = newState;
			}
			update();
		};
		constexpr auto kDuration = st::universalDuration * 2;
		_stateChangedAnimation.start(std::move(callback), 0., to, kDuration);
	}, lifetime());
}

void VoiceRecordButton::initVoiceRoundIcon(int index) {
	Expects(index >= 0 && index < 2);

	_voiceRoundIcons[index] = Lottie::MakeIcon({
		.path = ((index == kVoiceIconIndex)
			? u":/animations/chat/voice_to_video.tgs"_q
			: u":/animations/chat/video_to_voice.tgs"_q),
		.sizeOverride = st::historySend.recordSize,
		.colorizeUsingAlpha = true,
	});
}

rpl::producer<bool> VoiceRecordButton::actives() const {
	return events(
	) | rpl::filter([=](not_null<QEvent*> e) {
		return (e->type() == QEvent::MouseMove
			|| e->type() == QEvent::Leave
			|| e->type() == QEvent::Enter);
	}) | rpl::map([=](not_null<QEvent*> e) {
		switch(e->type()) {
		case QEvent::MouseMove:
			return inCircle((static_cast<QMouseEvent*>(e.get()))->pos());
		case QEvent::Leave: return false;
		case QEvent::Enter: return inCircle(mapFromGlobal(QCursor::pos()));
		default: return false;
		}
	});
}

rpl::producer<> VoiceRecordButton::clicks() const {
	return Ui::AbstractButton::clicks(
	) | rpl::to_empty | rpl::filter([=] {
		return inCircle(mapFromGlobal(QCursor::pos()));
	});
}

bool VoiceRecordButton::inCircle(const QPoint &localPos) const {
	const auto &radii = st::historyRecordMainBlobMaxRadius;
	const auto dx = std::abs(localPos.x() - _center);
	if (dx > radii) {
		return false;
	}
	const auto dy = std::abs(localPos.y() - _center);
	if (dy > radii) {
		return false;
	} else if (dx + dy <= radii) {
		return true;
	}
	return ((dx * dx + dy * dy) <= (radii * radii));
}

void VoiceRecordButton::requestPaintProgress(float64 progress) {
	_showProgress = progress;
	refreshBubble(true);
}

void VoiceRecordButton::requestPaintColor(float64 progress) {
	if (_colorProgress == progress) {
		return;
	}
	_colorProgress = progress;
	refreshBubble(true);
}

void VoiceRecordButton::setType(Type state) {
	_state = state;

	setAccessibleName([&] {
		switch (state) {
		case Type::Send:
			return tr::lng_send_button(tr::now);
		case Type::Record:
			return tr::lng_send_action_record_round(tr::now);
		case Type::Round:
			return tr::lng_send_action_record_round(tr::now);
		}
		Unexpected("Voice record button type.");
	}());

}

} // namespace HistoryView::Controls
