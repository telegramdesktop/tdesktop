/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_top_bar_action_button.h"

#include "lottie/lottie_icon.h"
#include "ui/effects/animation_value.h"
#include "ui/effects/ripple_animation.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"

#include "styles/style_info.h"
#include "styles/style_layers.h"

namespace Info::Profile {
namespace {

constexpr auto kIconFadeStart = 0.4;
constexpr auto kIconFadeRange = 1.0 - kIconFadeStart;

// A label shrinks before it gets elided.
[[nodiscard]] style::font FittingFont(const QString &text, int width) {
	const auto &font = st::infoProfileTopBarActionButtonFont;
	if (font->width(text) <= width) {
		return font;
	}
	const auto min = st::infoProfileTopBarActionButtonMinFontSize;
	for (auto size = font->size() - 1; size > min; --size) {
		auto smaller = style::font(size, font->flags(), font->family());
		if (smaller->width(text) <= width) {
			return smaller;
		}
	}
	return style::font(min, font->flags(), font->family());
}

} // namespace

TopBarActionButton::TopBarActionButton(
	not_null<QWidget*> parent,
	const QString &text,
	const QString &lottieName)
: RippleButton(parent, st::universalRippleAnimation)
, _text(text) {
	setupLottie(lottieName);
	_lottie->animate([=] { update(); }, 0, _lottie->framesCount() - 1);
}

TopBarActionButton::TopBarActionButton(
	not_null<QWidget*> parent,
	const QString &text,
	const style::icon &icon)
: RippleButton(parent, st::universalRippleAnimation)
, _text(text)
, _icon(&icon) {
}

TopBarActionButton::~TopBarActionButton() = default;

void TopBarActionButton::setupLottie(const QString &lottieName) {
	_lottie = std::make_unique<Lottie::Icon>(Lottie::IconDescriptor{
		.name = lottieName,
		.color = _lottieColor,
		.sizeOverride = Size(st::infoProfileTopBarActionButtonLottieSize),
	});
}

void TopBarActionButton::convertToToggle(
		const style::icon &offIcon,
		const style::icon &onIcon,
		const QString &offLottie,
		const QString &onLottie) {
	_isToggle = true;
	_offIcon = &offIcon;
	_onIcon = &onIcon;
	_offLottie = offLottie;
	_onLottie = onLottie;
	_icon = _offIcon;
	_lottie.reset();
}

void TopBarActionButton::toggle(bool state) {
	if (!_isToggle || _toggleState == state) {
		return;
	}
	const auto initial = !_toggleState.has_value();
	_toggleState = state;
	_icon = state ? _onIcon : _offIcon;
	if (initial) {
		update();
		return;
	}
	setupLottie(state ? _onLottie : _offLottie);
	_lottie->animate([=] {
		if (_lottie->frameIndex() == _lottie->framesCount() - 1) {
			// The icon still uses itself after this callback.
			Ui::PostponeCall(_lottie.get(), [=] { finishAnimating(); });
		} else {
			update();
		}
	}, 0, _lottie->framesCount() - 1);
}

void TopBarActionButton::finishAnimating() {
	if (_lottie) {
		_lottie.reset();
		update();
	}
}

void TopBarActionButton::setText(const QString &text) {
	if (_text == text) {
		return;
	}
	_text = text;
	_labelFont = {};
	update();
}

void TopBarActionButton::setLottieColor(const style::color *color) {
	_lottieColor = color;
	_lottie.reset();
	update();
}

void TopBarActionButton::setStyle(const TopBarActionButtonStyle &style) {
	_bgColor = style.bgColor;
	_fgColor = style.fgColor;
	_rippleColor = _fgColor
		? std::make_optional(
			anim::with_alpha(
				*_fgColor,
				st::infoProfileTopBarBackdropRippleOpacity))
		: std::nullopt;
	update();
}

void TopBarActionButton::setDragHover(bool hover) {
	if (_dragHover == hover) {
		return;
	}
	_dragHover = hover;
	_overAnimation.start(
		[=] { update(); },
		_dragHover ? 0. : 1.,
		_dragHover ? 1. : 0.,
		st::universalDuration);
}

void TopBarActionButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto progress = float64(height())
		/ st::infoProfileTopBarActionButtonSize;
	p.setOpacity(progress);

	p.setPen(Qt::NoPen);
	p.setBrush(_bgColor);
	{
		auto hq = PainterHighQualityEnabler(p);
		p.drawRoundedRect(rect(), st::boxRadius, st::boxRadius);

		const auto hovered = _rippleColor
			? _overAnimation.value((isOver() || _dragHover) ? 1. : 0.)
			: 0.;
		if (hovered > 0.) {
			p.setOpacity(progress * hovered);
			p.setBrush(*_rippleColor);
			p.drawRoundedRect(rect(), st::boxRadius, st::boxRadius);
			p.setOpacity(progress);
		}
		if (_dragHover) {
			const auto border = st::infoProfileTopBarActionButtonDragBorder;
			const auto half = border / 2.;
			p.setPen(QPen(
				_fgColor ? *_fgColor : st::windowBoldFg->c,
				border));
			p.setBrush(Qt::NoBrush);
			p.drawRoundedRect(
				QRectF(rect()).marginsRemoved(
					{ half, half, half, half }),
				st::boxRadius - half,
				st::boxRadius - half);
		}
	}

	paintRipple(p, 0, 0, _rippleColor ? &*_rippleColor : nullptr);

	const auto iconSize = st::infoProfileTopBarActionButtonIconSize;
	const auto iconTop = st::infoProfileTopBarActionButtonIconTop;

	if (_lottie || _icon) {
		const auto iconScale = (progress > kIconFadeStart)
			? (progress - kIconFadeStart) / kIconFadeRange
			: 0.0;
		p.setOpacity(iconScale);
		p.save();
		const auto iconLeft = (width() - iconSize) / 2.;
		const auto half = iconSize / 2.;
		const auto iconCenter = QPointF(iconLeft + half, iconTop + half);
		p.translate(iconCenter);
		p.scale(iconScale, iconScale);
		p.translate(-iconCenter);
		p.translate(iconLeft, iconTop);
		if (_lottie) {
			_lottie->paint(p, 0, 0, _fgColor);
		} else if (_icon) {
			if (_fgColor) {
				_icon->paint(p, 0, 0, width(), *_fgColor);
			} else {
				_icon->paint(p, 0, 0, width());
			}
		}
		p.restore();
		p.setOpacity(progress);
	}

	const auto skip = st::infoProfileTopBarActionButtonTextSkip;

	p.setClipRect(0, 0, width(), height() - skip);

	if (_fgColor.has_value()) {
		p.setPen(*_fgColor);
	} else {
		p.setPen(st::windowBoldFg);
	}

	const auto textScale = std::max(kIconFadeStart, progress);
	const auto textRect = rect()
		- QMargins(0, st::infoProfileTopBarActionButtonTextTop, 0, 0);
	const auto textCenter = rect::center(textRect);
	p.translate(textCenter);
	p.scale(textScale, textScale);
	p.translate(-textCenter);

	const auto available = textRect.width()
		- 2 * st::infoProfileTopBarActionButtonTextPadding;
	if (!_labelFont || _labelWidth != available) {
		_labelWidth = available;
		_labelFont = FittingFont(_text, available);
		_elidedText = _labelFont->elided(_text, available, Qt::ElideMiddle);
	}
	p.setFont(_labelFont);
	p.drawText(textRect, _elidedText, style::al_top);
}

void TopBarActionButton::onStateChanged(
		State was,
		StateChangeSource source) {
	RippleButton::onStateChanged(was, source);

	const auto over = isOver();
	if (over != ((was & StateFlag::Over) != 0)) {
		_overAnimation.start(
			[=] { update(); },
			over ? 0. : 1.,
			over ? 1. : 0.,
			st::universalDuration);
	}
}

QImage TopBarActionButton::prepareRippleMask() const {
	return Ui::RippleAnimation::RoundRectMask(size(), st::boxRadius);
}

QPoint TopBarActionButton::prepareRippleStartPosition() const {
	return mapFromGlobal(QCursor::pos());
}

} // namespace Info::Profile
