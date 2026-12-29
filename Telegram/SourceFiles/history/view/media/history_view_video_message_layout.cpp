/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_video_message_layout.h"

#include "data/data_session.h"
#include "history/view/media/history_view_media.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "media/player/media_player_instance.h"
#include "media/streaming/media_streaming_common.h"

#include "styles/style_chat.h"

#include <QtGui/QPainter>
#include <QtGui/QPainterPath>

namespace HistoryView {
namespace {

constexpr auto kResizeDuration = crl::time(220);

[[nodiscard]] bool Visible(not_null<Element*> view) {
	return view->history()->owner().queryItemVisibility(view->data(), view);
}

void Reveal(not_null<Element*> view) {
	const auto delegate = view->delegate();
	const auto viewport = delegate->elementViewport(view);
	if (viewport.isEmpty() || !Visible(view)) {
		return;
	}
	const auto top = view->mediaTopLeft().y();
	const auto bottom = top + view->media()->height();
	if (top < viewport.top()) {
		delegate->elementScrollToLocalY(view, top);
	} else if (bottom > viewport.top() + viewport.height()) {
		delegate->elementScrollToLocalY(view, bottom - viewport.height());
	}
}

[[nodiscard]] int SideLimit(not_null<Element*> view) {
	const auto height = view->delegate()->elementViewport(view).height();
	const auto padding = st::historyPaddingBottom + st::msgMargin.bottom();
	return (height > 0)
		? std::clamp(
			height - padding,
			st::minPhotoSize,
			st::playingVideoMessageSize)
		: st::playingVideoMessageSize;
}

} // namespace

VideoMessageLayout::VideoMessageLayout(not_null<Element*> view)
: _limit(SideLimit(view)) {
	view->history()->owner().itemVisibilitiesUpdates(
	) | rpl::on_next([=] {
		const auto limit = SideLimit(view);
		if (_limit != limit) {
			_limit = limit;
			crl::on_main(view, [=] {
				if (Active(view)) {
					view->history()->owner().requestViewResize(view);
				}
			});
		}
	}, _lifetime);

	::Media::Player::instance()->roundVideoProgress(
	) | rpl::on_next([=](float64 value) {
		repaintProgress(view, value);
	}, _lifetime);
}

bool VideoMessageLayout::Active(not_null<Element*> view) {
	switch (view->context()) {
	case Context::History:
	case Context::Replies:
	case Context::Monoforum:
	case Context::SavedSublist:
		return ::Media::Player::instance()->roundVideoActive(view->data());
	default:
		return false;
	}
}

int VideoMessageLayout::maxSide() const {
	return _limit;
}

void VideoMessageLayout::trackProgress(QRect rect, float64 value) {
	_progressRect = rect;
	_progress = value;
}

void VideoMessageLayout::repaintProgress(
		not_null<Element*> view,
		float64 value) {
	if (!_expanded || _progress == value || !Active(view)) {
		return;
	}
	const auto rect = _progressRect;
	const auto previous = std::exchange(_progress, value);
	if (rect.isEmpty() || _animation.animating()) {
		view->repaint();
		return;
	}
	view->repaint(VideoMessageProgressRect(rect, previous, value));
}

QRect VideoMessageProgressRect(QRect rect, float64 from, float64 to) {
	// Qt retessellates the last quarter of the arc as its endpoint moves.
	const auto quarter = int(from * 4);
	if (quarter != int(to * 4)) {
		return rect;
	}
	const auto start = 90. * (1 - quarter);
	const auto span = 90. * quarter - 360. * std::max(from, to);
	auto path = QPainterPath();
	path.arcMoveTo(rect, start);
	path.arcTo(rect, start, span);
	const auto skip = 3 * st::radialLine;
	return path.controlPointRect().adjusted(
		-skip,
		-skip,
		skip,
		skip).toAlignedRect().intersected(rect);
}

QSize VideoMessageLayout::frameSize() const {
	return { _target, _target };
}

bool VideoMessageLayout::collapsing(not_null<Element*> view) const {
	return (_animation.animating()
			|| (_expanded && _target > st::maxVideoMessageSize))
		&& Visible(view);
}

int VideoMessageLayout::resize(
		not_null<Element*> view,
		int previous,
		int available,
		Fn<void(int)> step) {
	const auto expanded = Active(view);
	const auto target = expanded
		? available
		: std::min(available, st::maxVideoMessageSize);
	if (_expanded == expanded && _target == target) {
		return int(base::SafeRound(_animation.value(target)));
	}
	const auto animate = (_expanded != expanded)
		&& previous > 0
		&& previous != target
		&& previous <= available
		&& Visible(view);
	_expanded = expanded;
	_target = target;
	_animation.stop();
	if (!animate) {
		return target;
	}
	_animation.start(
		[step = std::move(step)](float64 value) {
			step(int(base::SafeRound(value)));
		},
		previous,
		target,
		kResizeDuration,
		anim::easeOutCubic);
	_animation.setFinishedCallback([=] {
		if (expanded) {
			Reveal(view);
		} else {
			view->history()->owner().requestViewResize(view);
		}
	});
	return previous;
}

::Media::Streaming::FrameRequest VideoMessageCircleRequest(
		QSize frame,
		QSize outer,
		QImage mask) {
	if (mask.isNull()
		&& frame.width() == frame.height()
		&& !frame.isEmpty()
		&& frame.width() < outer.width()) {
		outer = frame;
	}
	return {
		.resize = frame.scaled(outer, Qt::KeepAspectRatioByExpanding),
		.outer = outer,
		.mask = std::move(mask),
	};
}

void PaintVideoMessageCircle(QPainter &p, QRect rect, const QImage &image) {
	p.save();
	auto path = QPainterPath();
	path.addEllipse(QRectF(rect));
	p.setRenderHint(QPainter::Antialiasing);
	p.setClipPath(path, Qt::IntersectClip);
	p.setRenderHint(QPainter::Antialiasing, false);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(rect, image);
	p.restore();
}

} // namespace HistoryView
