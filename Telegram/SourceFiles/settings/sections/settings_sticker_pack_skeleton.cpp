/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "settings/sections/settings_sticker_pack_skeleton.h"

#include "lang/lang_keys.h"
#include "settings/sections/settings_trending_sticker_pack_row.h"
#include "ui/effects/animations.h"
#include "ui/effects/glare.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/wrap/wrap.h"
#include "ui/painter.h"

#include "styles/style_boxes.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

namespace Settings {
namespace {

class PackRowsViewport final : public Ui::Wrap<Ui::VerticalLayout> {
public:
	using Wrap::Wrap;

	[[nodiscard]] Ui::RpWidget *startLoading(PackPlaceholder shape);

	void setRevealProgress(float64 progress);

	static constexpr auto kSkeletonRows = 4;

private:
	int resizeGetHeight(int width) override;
	void wrappedSizeUpdated(QSize size) override;
	[[nodiscard]] int visibleHeight(int target) const;

	base::weak_qptr<Ui::RpWidget> _overlay;
	PackPlaceholder _shape = PackPlaceholder::Created;
	float64 _progress = 1.;

};

Ui::RpWidget *PackRowsViewport::startLoading(PackPlaceholder shape) {
	_shape = shape;
	delete _overlay.get();
	const auto overlay = Ui::CreateChild<Ui::RpWidget>(this);
	_overlay = base::make_weak(overlay);
	setRevealProgress(0.);
	return overlay;
}

void PackRowsViewport::setRevealProgress(float64 progress) {
	_progress = progress;
	resize(width(), visibleHeight(wrapped()->height()));
}

int PackRowsViewport::resizeGetHeight(int width) {
	wrapped()->resizeToWidth(width);
	return visibleHeight(wrapped()->height());
}

void PackRowsViewport::wrappedSizeUpdated(QSize size) {
	resize(size.width(), visibleHeight(size.height()));
}

int PackRowsViewport::visibleHeight(int target) const {
	const auto emoji = (_shape == PackPlaceholder::TrendingEmoji);
	const auto height = (emoji || _shape == PackPlaceholder::Search)
		? TrendingStickerPackRowHeight(wrapped()->width(), emoji)
		: st::stickersRowItem.height;
	return anim::interpolate(kSkeletonRows * height, target, _progress);
}

} // namespace

Ui::VerticalLayout *AddPackRowsViewport(
		not_null<Ui::VerticalLayout*> container) {
	return container->add(
		object_ptr<PackRowsViewport>(
			container,
			object_ptr<Ui::VerticalLayout>(container)))->wrapped();
}

Fn<void()> ShowStickerPackSkeleton(
		not_null<Ui::VerticalLayout*> rows,
		PackPlaceholder shape) {
	constexpr auto kRows = PackRowsViewport::kSkeletonRows;
	const auto &row = st::stickersRowItem;
	const auto viewport = static_cast<PackRowsViewport*>(
		rows->parentWidget());
	const auto overlay = viewport->startLoading(shape);
	overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
	struct State {
		Ui::GlareEffect glare;
		Ui::Animations::Simple fade;
		bool revealing = false;
	};
	const auto state = overlay->lifetime().make_state<State>();
	viewport->sizeValue() | rpl::on_next([=](QSize size) {
		overlay->resize(size);
	}, overlay->lifetime());
	state->glare.validate(
		st::windowBg->c,
		[=] { overlay->update(); },
		800,
		900);
	overlay->paintRequest() | rpl::on_next([=, &row](QRect clip) {
		auto p = QPainter(overlay);
		auto hq = PainterHighQualityEnabler(p);
		p.setOpacity(state->fade.value(state->revealing ? 0. : 1.));
		p.fillRect(clip, st::windowBg);
		p.setPen(Qt::NoPen);
		p.setBrush(st::windowBgOver);
		const auto width = overlay->width();
		const auto bar = std::max(1, st::contactsStatusFont->height / 2);
		const auto radius = bar / 2.;
		const auto archived = (shape == PackPlaceholder::Archived);
		const auto &add = st::stickersTrendingAdd;
		const auto label = tr::lng_stickers_featured_add(tr::now);
		const auto button = add.style.font->width(label) - add.width;
		const auto right = st::settingsButtonNoIcon.padding.right();
		const auto trailing = archived
			? button + 2 * right
			: row.namePosition.x();
		const auto available = std::max(
			width - row.namePosition.x() - trailing,
			0);
		for (auto i = 0; i != kRows; ++i) {
			const auto emoji = (shape == PackPlaceholder::TrendingEmoji);
			if (emoji || shape == PackPlaceholder::Search) {
				p.save();
				const auto h = TrendingStickerPackRowHeight(width, emoji);
				p.translate(0, i * h);
				PaintTrendingStickerPackPlaceholder(p, width, i, emoji);
				p.restore();
				continue;
			}
			const auto top = i * row.height;
			if (archived) {
				const auto pill = QRect(
					width - right - button,
					top + (row.height - add.height) / 2,
					button,
					add.height);
				p.drawRoundedRect(
					style::rtlrect(pill, width),
					add.height / 2.,
					add.height / 2.);
			}
			const auto thumb = QRect(
				row.photoPosition + QPoint(0, top),
				QSize(row.photoSize, row.photoSize));
			p.drawRoundedRect(style::rtlrect(thumb, width), radius, radius);
			const auto line = [&](QPoint position, int length, int height) {
				const auto rect = QRect(
					position.x(),
					top + position.y() + (height - bar) / 2,
					length,
					bar);
				p.drawRoundedRect(
					style::rtlrect(rect, width),
					radius,
					radius);
			};
			line(
				row.namePosition,
				available * (4 + i % 3) / 8,
				row.nameStyle.font->height);
			line(
				row.statusPosition,
				archived ? std::min(available, 3 * add.height)
					: available * (7 - i % 2) / 8,
				st::contactsStatusFont->height);
		}
		const auto &glare = state->glare;
		if (glare.glare.birthTime) {
			const auto x = -glare.width
				+ (width + glare.width) * glare.progress(crl::now());
			p.drawTiledPixmap(
				x,
				0,
				glare.width,
				overlay->height(),
				glare.pixmap);
		}
	}, overlay->lifetime());
	overlay->show();
	return [=] {
		if (anim::Disabled()) {
			viewport->setRevealProgress(1.);
			overlay->deleteLater();
			return;
		}
		overlay->raise();
		state->revealing = true;
		state->glare.animation.stop();
		const auto repaint = [=] {
			viewport->setRevealProgress(1. - state->fade.value(0.));
			overlay->update();
			if (!state->fade.animating()) {
				overlay->deleteLater();
			}
		};
		state->fade.start(repaint, 1., 0., st::fadeWrapDuration);
	};
}

} // namespace Settings
