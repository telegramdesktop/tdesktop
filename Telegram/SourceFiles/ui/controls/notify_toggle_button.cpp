/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/controls/notify_toggle_button.h"

#include "lang/lang_keys.h"
#include "lottie/lottie_icon.h"
#include "ui/effects/ripple_animation.h"
#include "ui/rect.h"

#include "styles/style_boxes.h"

namespace Ui {
namespace {

constexpr auto kNotifyRestFrame = 40;
constexpr auto kNotifyLastFrame = 79;

} // namespace

NotifyToggleButton::NotifyToggleButton(
	QWidget *parent,
	const style::IconButton &st,
	bool silent)
: RippleButton(parent, st.ripple)
, _st(st)
, _silent(silent)
, _icon(Lottie::MakeIcon({
	.path = u":/icons/notify_toggle.lottie"_q,
	.color = &st::boxTitleCloseFg,
	.sizeOverride = Size(st::scheduleNotifyIconSize),
	.frame = silent ? kNotifyLastFrame : kNotifyRestFrame,
})) {
	resize(_st.width, _st.height);
	setPointerCursor(true);
	setAccessibleName(tr::lng_send_silent_message(tr::now));
	setClickedCallback([=] {
		_silent = !_silent;
		_icon->animate(
			[=] { update(); },
			_silent ? kNotifyRestFrame : 0,
			_silent ? kNotifyLastFrame : kNotifyRestFrame);
		update();
		accessibilityStateChanged({ .checked = true });
	});
}

NotifyToggleButton::~NotifyToggleButton() = default;

bool NotifyToggleButton::silent() const {
	return _silent;
}

QAccessible::Role NotifyToggleButton::accessibilityRole() {
	return QAccessible::Role::CheckBox;
}

AccessibilityState NotifyToggleButton::accessibilityState() const {
	auto result = RippleButton::accessibilityState();
	result.checkable = true;
	result.checked = _silent;
	return result;
}

QRect NotifyToggleButton::rippleArea() const {
	const auto size = Size(_st.rippleAreaSize);
	return QRect(
		QPoint(
			(_st.width - size.width()) / 2,
			(_st.height - size.height()) / 2),
		size);
}

void NotifyToggleButton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto area = rippleArea();
	paintRipple(p, area.topLeft());
	_icon->paintInCenter(
		p,
		area,
		(isOver()
			? st::boxTitleCloseFgOver
			: st::boxTitleCloseFg)->c);
}

QImage NotifyToggleButton::prepareRippleMask() const {
	return Ui::RippleAnimation::EllipseMask(Size(_st.rippleAreaSize));
}

QPoint NotifyToggleButton::prepareRippleStartPosition() const {
	const auto result = mapFromGlobal(QCursor::pos())
		- rippleArea().topLeft();
	const auto area = Rect(Size(_st.rippleAreaSize));
	return area.contains(result)
		? result
		: DisabledRippleStartPosition();
}

} // namespace Ui
