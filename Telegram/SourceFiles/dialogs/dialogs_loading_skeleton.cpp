/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_loading_skeleton.h"

#include "apiwrap.h"
#include "data/data_chat_filters.h"
#include "data/data_session.h"
#include "dialogs/dialogs_inner_widget.h"
#include "main/main_session.h"
#include "ui/effects/animations.h"
#include "ui/painter.h"
#include "ui/qt_object_factory.h"
#include "ui/rp_widget.h"

#include "styles/style_dialogs.h"
#include "styles/style_window.h"

namespace Dialogs {
namespace {

constexpr auto kDialogRows = 4;
constexpr auto kChatFilterRows = 3;
constexpr auto kShimmerDuration = crl::time(1400);
constexpr auto kRevealDuration = crl::time(380);

class LoadingSkeleton final : public Ui::RpWidget {
public:
	LoadingSkeleton(
		not_null<Ui::RpWidget*> parent,
		const style::SideBarButton *button = nullptr);
	void appear();
	void finish(InnerWidget *inner = nullptr);

private:
	void paintEvent(QPaintEvent *e) override;
	void paintRows(QPainter &p, QRect clip, float64 progress);

	const style::SideBarButton *const _button;
	Ui::Animations::Basic _shimmer;
	float64 _strength = 1.;
	Ui::Animations::Simple _appearance;
	Ui::Animations::Simple _reveal;
	bool _continuousReveal = false;
	QImage _fadeBand;

};

LoadingSkeleton::LoadingSkeleton(
	not_null<Ui::RpWidget*> parent,
	const style::SideBarButton *button)
: RpWidget(parent)
, _button(button)
, _shimmer([=] {
	const auto rowsHeight = _button
		? kChatFilterRows * _button->minHeight
		: kDialogRows * st::defaultDialogRow.height;
	update(0, 0, width(), std::min(height(), rowsHeight));
}) {
	setAttribute(Qt::WA_TransparentForMouseEvents);
	show();
	if (!anim::Disabled()) {
		_shimmer.start();
	}
}

void LoadingSkeleton::appear() {
	if (!anim::Disabled()) {
		_strength = 0.;
		const auto tick = [=](float64 value) {
			_strength = value;
			update();
		};
		_appearance.start(tick, 0., 1., kRevealDuration);
	}
}

void LoadingSkeleton::finish(InnerWidget *inner) {
	_appearance.stop();
	if (anim::Disabled()) {
		hide();
		deleteLater();
		return;
	}
	if (inner) {
		auto rows = rect();
		rows.setHeight(kDialogRows * st::defaultDialogRow.height);
		const auto area = rows.intersected(visibleRegion().boundingRect());
		if (!area.isEmpty()) {
			const auto global = mapToGlobal(area.topLeft());
			const auto top = inner->mapFromGlobal(global).y();
			_continuousReveal = inner->hasCustomHeightRows(
				top,
				top + area.height());
		}
	}
	_reveal.start([=] { update(); }, 0., 1., kRevealDuration);
	_reveal.setFinishedCallback([=] {
		hide();
		deleteLater();
	});
}

void LoadingSkeleton::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	const auto clip = e->rect();
	const auto progress = _reveal.value(0.);
	if (!_continuousReveal || !progress) {
		paintRows(p, clip, progress);
		return;
	}

	const auto visible = visibleRegion().boundingRect();
	const auto bandHeight = st::defaultDialogRow.height;
	const auto bottom = visible.y()
		+ anim::interpolate(0, visible.height() + bandHeight, progress);
	const auto band = QRect(0, bottom - bandHeight, width(), bandHeight);
	const auto solid = clip.intersected(rect().adjusted(0, bottom, 0, 0));
	if (!solid.isEmpty()) {
		p.save();
		p.setClipRect(solid);
		paintRows(p, solid, 0.);
		p.restore();
	}
	if (!band.intersects(clip)) {
		return;
	}

	const auto ratio = devicePixelRatioF();
	const auto size = band.size() * ratio;
	if (_fadeBand.size() != size || _fadeBand.devicePixelRatio() != ratio) {
		_fadeBand = QImage(size, QImage::Format_ARGB32_Premultiplied);
		_fadeBand.setDevicePixelRatio(ratio);
	}
	_fadeBand.fill(Qt::transparent);
	{
		auto layer = QPainter(&_fadeBand);
		layer.translate(0, -band.y());
		paintRows(layer, band.intersected(rect()), 0.);
		layer.resetTransform();
		auto mask = QLinearGradient(0, 0, 0, bandHeight);
		mask.setColorAt(0., Qt::transparent);
		mask.setColorAt(1., Qt::black);
		layer.setOpacity(1.);
		layer.setCompositionMode(QPainter::CompositionMode_DestinationIn);
		layer.fillRect(QRect(QPoint(), band.size()), mask);
	}
	p.drawImage(band.topLeft(), _fadeBand);
}

void LoadingSkeleton::paintRows(QPainter &p, QRect clip, float64 progress) {
	const auto &row = st::defaultDialogRow;
	const auto phase = (crl::now() % kShimmerDuration)
		/ float64(kShimmerDuration);
	auto color = (_button ? _button->textFg : st::windowSubTextFg)->c;
	color.setAlphaF(.19);
	auto light = color;
	light.setAlphaF(.09);
	const auto start = width() * (2 * phase - 1);
	auto gradient = QLinearGradient(start, 0, start + width(), 0);
	gradient.setStops({ { 0., color }, { .5, light }, { 1., color } });
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(_shimmer.animating() ? QBrush(gradient) : QBrush(color));
	if (layoutDirection() == Qt::RightToLeft) {
		p.translate(width(), 0);
		p.scale(-1., 1.);
	}
	const auto available = width() - row.nameLeft - row.padding.right();
	const auto line = st::dialogsTextFont->height / 2.;
	const auto step = _button ? _button->minHeight : row.height;
	const auto rowsHeight = _button
		? height()
		: std::min(height(), kDialogRows * step);
	const auto paintBottom = clip.bottom() + 1;
	const auto first = (clip.y() / step) * step;
	for (auto y = first; y < std::min(rowsHeight, paintBottom); y += step) {
		const auto delay = .58 * y / rowsHeight;
		p.setOpacity(std::clamp(1. - (progress - delay) / .42, 0., 1.));
		if (_button) {
			p.fillRect(0, y, width(), step, _button->textBg);
			if (y >= kChatFilterRows * step) {
				continue;
			}
			const auto font = _button->style.font->height;
			const auto icon = 2 * font;
			if (_button != &st::windowFiltersButtonTextOnly) {
				const auto top = (_button->iconPosition.y() < 0)
					? (step - icon) / 2
					: _button->iconPosition.y();
				const auto left = (width() - icon) / 2;
				const auto rect = QRect(left, y + top, icon, icon);
				p.drawRoundedRect(rect, font / 3., font / 3.);
			}
			if (_button != &st::windowFiltersButtonIconsOnly) {
				const auto w = width() * (.46 + .08 * ((y / step) % 3));
				const auto h = font / 2.;
				const auto top = y + _button->textTop + (font - h) / 2.;
				const auto rect = QRectF((width() - w) / 2., top, w, h);
				p.drawRoundedRect(rect, h / 2., h / 2.);
			}
			continue;
		}
		p.fillRect(0, y, width(), step, st::dialogsBg);
		p.setOpacity(p.opacity() * _strength);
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
	if (paintBottom > rowsHeight) {
		p.setOpacity(std::clamp((1. - progress) / .42, 0., 1.));
		const auto remaining = height() - rowsHeight;
		p.fillRect(0, rowsHeight, width(), remaining, st::dialogsBg);
	}
}

} // namespace

void SetupLoadingSkeleton(
		not_null<Ui::RpWidget*> parent,
		not_null<InnerWidget*> inner,
		not_null<Main::Session*> session,
		rpl::producer<> dismiss) {
	using Stage = ApiWrap::InitialDialogs;
	if (session->api().initialDialogs().current() == Stage::FirstPage) {
		return;
	}
	const auto skeleton = Ui::CreateChild<LoadingSkeleton>(parent);
	parent->sizeValue() | rpl::on_next([=](QSize size) {
		skeleton->resize(size);
	}, skeleton->lifetime());
	const auto cancel = [=](not_null<LoadingSkeleton*> overlay) {
		rpl::duplicate(dismiss) | rpl::take(1) | rpl::on_next([=] {
			overlay->hide();
			overlay->deleteLater();
		}, overlay->lifetime());
	};
	cancel(skeleton);
	session->api().initialDialogs().value() | rpl::filter([=](Stage stage) {
		return stage == Stage::FirstPage
			|| (stage == Stage::Pinned && inner->pinnedRowsBottom() > 0);
	}) | rpl::take(1) | rpl::on_next([=](Stage stage) {
		if (stage == Stage::Pinned) {
			const auto tail = Ui::CreateChild<LoadingSkeleton>(inner);
			const auto place = [=] {
				const auto top = inner->pinnedRowsBottom();
				const auto height = std::max(0, inner->height() - top);
				tail->setGeometry(0, top, inner->width(), height);
			};
			rpl::merge(
				inner->sizeValue() | rpl::to_empty,
				session->data().chatsListChanges() | rpl::to_empty
			) | rpl::on_next(place, tail->lifetime());
			tail->appear();
			cancel(tail);
			session->api().initialDialogs().value(
			) | rpl::filter([](Stage stage) {
				return stage == Stage::FirstPage;
			}) | rpl::take(1) | rpl::on_next([=] {
				tail->finish(inner);
			}, tail->lifetime());
		}
		skeleton->finish(inner);
	}, skeleton->lifetime());
}

void SetupFiltersLoadingSkeleton(
		not_null<Ui::RpWidget*> parent,
		not_null<Main::Session*> session,
		const style::SideBarButton &button,
		rpl::producer<QRect> geometry) {
	const auto filters = &session->data().chatsFilters();
	if (filters->loaded()) {
		return;
	}
	const auto skeleton = Ui::CreateChild<LoadingSkeleton>(parent, &button);
	std::move(geometry) | rpl::on_next([=](QRect rect) {
		skeleton->setGeometry(rect);
	}, skeleton->lifetime());
	filters->changed() | rpl::filter([=] {
		return filters->loaded();
	}) | rpl::take(1) | rpl::on_next([=] {
		skeleton->finish();
	}, skeleton->lifetime());
}

} // namespace Dialogs
