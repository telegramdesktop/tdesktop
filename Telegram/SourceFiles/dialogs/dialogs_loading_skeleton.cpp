/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_loading_skeleton.h"

#include "data/data_session.h"
#include "dialogs/dialogs_main_list.h"
#include "main/main_session.h"
#include "ui/effects/animations.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/rp_widget.h"

#include "styles/style_dialogs.h"

namespace Dialogs {
namespace {

constexpr auto kDialogRows = 4;
constexpr auto kShimmerDuration = crl::time(1400);
constexpr auto kRevealDuration = crl::time(380);

class LoadingSkeleton final : public Ui::RpWidget {
public:
	explicit LoadingSkeleton(not_null<Ui::RpWidget*> parent);
	void finish();

private:
	void paintEvent(QPaintEvent *e) override;

	Ui::Animations::Basic _shimmer;
	Ui::Animations::Simple _reveal;

};

LoadingSkeleton::LoadingSkeleton(not_null<Ui::RpWidget*> parent)
: RpWidget(parent)
, _shimmer([=] { update(); }) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	parent->sizeValue() | rpl::on_next([=](QSize size) {
		const auto limit = kDialogRows * st::defaultDialogRow.height;
		resize(size.width(), std::min(size.height(), limit));
	}, lifetime());
	show();
	if (!anim::Disabled()) {
		_shimmer.start();
	}
}

void LoadingSkeleton::finish() {
	_shimmer.stop();
	if (anim::Disabled()) {
		hide();
		deleteLater();
		return;
	}
	_reveal.start([=] { update(); }, 0., 1., kRevealDuration);
	_reveal.setFinishedCallback([=] {
		hide();
		deleteLater();
	});
}

void LoadingSkeleton::paintEvent(QPaintEvent *e) {
	const auto &row = st::defaultDialogRow;
	const auto progress = _reveal.value(0.);
	const auto phase = (crl::now() % kShimmerDuration)
		/ float64(kShimmerDuration);
	auto color = st::windowSubTextFg->c;
	color.setAlphaF(.19);
	auto light = color;
	light.setAlphaF(.09);
	const auto start = width() * (2 * phase - 1);
	auto gradient = QLinearGradient(start, 0, start + width(), 0);
	gradient.setStops({ { 0., color }, { .5, light }, { 1., color } });
	auto p = QPainter(this);
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(_shimmer.animating() ? QBrush(gradient) : QBrush(color));
	if (layoutDirection() == Qt::RightToLeft) {
		p.translate(width(), 0);
		p.scale(-1., 1.);
	}
	const auto available = width() - row.nameLeft - row.padding.right();
	const auto line = st::dialogsTextFont->height / 2.;
	for (auto y = 0; y < height(); y += row.height) {
		const auto delay = .58 * y / height();
		p.setOpacity(std::clamp(1. - (progress - delay) / .42, 0., 1.));
		p.fillRect(0, y, width(), row.height, st::dialogsBg);
		const auto photo = QRect(
			row.padding.left(),
			y + row.padding.top(),
			row.photoSize,
			row.photoSize);
		p.drawEllipse(photo);
		if (available > 0) {
			const auto index = y / row.height;
			const auto bar = [&](int top, double fraction) {
				const auto rect = QRectF(
					row.nameLeft,
					y + top + line / 2,
					available * fraction,
					line);
				p.drawRoundedRect(rect, line / 2, line / 2);
			};
			bar(row.nameTop, .40 + .07 * (index % 4));
			bar(row.textTop, .84 - .08 * (index % 3));
		}
	}
}

} // namespace

void SetupLoadingSkeleton(
		not_null<Ui::RpWidget*> parent,
		not_null<Main::Session*> session,
		rpl::producer<> dismiss) {
	const auto data = &session->data();
	const auto ready = [=] {
		return !data->chatsList()->empty() || data->chatsListLoaded();
	};
	if (ready()) {
		return;
	}
	const auto skeleton = Ui::CreateChild<LoadingSkeleton>(parent);
	rpl::merge(
		data->chatsListChanges(),
		data->chatsListLoadedEvents()
	) | rpl::filter([=](Data::Folder *folder) {
		return !folder && ready();
	}) | rpl::take(1) | rpl::on_next([=] {
		skeleton->finish();
	}, skeleton->lifetime());
	std::move(dismiss) | rpl::take(1) | rpl::on_next([=] {
		skeleton->hide();
		skeleton->deleteLater();
	}, skeleton->lifetime());
}

} // namespace Dialogs
