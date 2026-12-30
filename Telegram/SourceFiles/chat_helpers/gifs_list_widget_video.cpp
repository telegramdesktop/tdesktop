/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/gifs_list_widget_video.h"

#include "chat_helpers/gifs_list_video.h"
#include "inline_bots/inline_bot_layout_internal.h"
#include "ui/gl/gl_surface.h"
#include "ui/style/style_core_scale.h"
#include "ui/rp_widget.h"

#include "styles/style_chat_helpers.h"

#include <QtGui/QPainter>

namespace ChatHelpers {

bool GifsListWidget::inlineVideoEnabled() {
	return !_videoFailed
		&& _mosaic.rowsCount() > 1
		&& Ui::GL::WidgetsRhiSupported()
		&& Ui::GL::WindowUsesRhi(this);
}

void GifsListWidget::inlineVideoFrame(
		const LayoutItem *item,
		bool repaint) {
	if (!_video) {
		if (!inlineItemVisible(item)) {
			return;
		}
		updateVideoSurface(true);
	}
	if (repaint || !_video) {
		updateInlineItems();
	} else {
		scheduleRepaint();
	}
}

void GifsListWidget::updateVideoSurface(bool create) {
	if ((!create && !_video) || _videoFailed || !isVisible()) {
		return;
	}
	const auto top = getVisibleTop();
	const auto bottom = std::min(getVisibleBottom(), _contentHeight);
	const auto area = QRect(0, top, width(), std::max(bottom - top, 0));
	if (_video) {
		_video->widget()->setGeometry(area);
		_video->widget()->update();
	} else if (create && !area.isEmpty()) {
		_video = std::make_unique<Video>(this);
		if (const auto widget = _video->widget()) {
			widget->setGeometry(area);
			widget->show();
		} else {
			_video.reset();
		}
	}
}

GifsListWidget::Video::Video(not_null<GifsListWidget*> owner)
: _owner(owner) {
	const auto failed = [=] {
		if (owner->_videoFailed) {
			return;
		}
		owner->_videoFailed = true;
		crl::on_main(owner.get(), [=] {
			owner->clearHeavyData();
			owner->update();
		});
	};
	_surface = CreateGifVideoSurface(owner, [=] { return scene(); }, failed);
	if (!_surface) {
		failed();
		return;
	}
	const auto surface = widget();
	surface->lower();
	const auto overlay = Ui::CreateChild<Ui::RpWidget>(surface);
	owner->shownValue(
	) | rpl::on_next([=] {
		owner->updateVideoSurface();
	}, overlay->lifetime());
	_surface->sizeValue(
	) | rpl::on_next([=](QSize size) {
		overlay->resize(size);
	}, overlay->lifetime());
	overlay->paintRequest(
	) | rpl::on_next([=](QRect clip) {
		auto p = QPainter(overlay);
		p.translate(-surface->pos());
		owner->paintContents(p, clip.translated(surface->pos()));
	}, overlay->lifetime());
	overlay->show();
}

QWidget *GifsListWidget::Video::widget() const {
	return _surface ? _surface->rpWidget() : nullptr;
}

GifVideoScene GifsListWidget::Video::scene() {
	using Gif = InlineBots::Layout::internal::Gif;
	const auto area = widget()->geometry();
	_paused = _owner->paused();
	const auto now = _paused ? 0 : crl::now();
	auto result = GifVideoScene{
		_owner->devicePixelRatioF(),
		qreal(style::DevicePixelRatio()),
		_owner->st().bg->c,
		st::imageBg->c,
		widget()->mapTo(_owner->window(), QPoint()),
		st::imageBgTransparent->c,
	};
	auto paint = [&](not_null<LayoutItem*> item, QPoint point) {
		const auto gif = dynamic_cast<Gif*>(item.get());
		auto scaled = QSize();
		if (auto data = gif ? gif->takeVideoFrame(now, scaled) : nullptr) {
			const auto size = QSize(item->width(), st::inlineMediaHeight);
			result.frames.push_back({
				QRect(point - area.topLeft(), size),
				scaled,
				std::move(data),
				item->position(),
			});
		}
	};
	_owner->_mosaic.paint(std::move(paint), area);
	return result;
}

} // namespace ChatHelpers
