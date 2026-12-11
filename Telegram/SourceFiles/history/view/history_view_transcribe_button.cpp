/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_transcribe_button.h"

#include "api/api_transcribes.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "boxes/premium_preview_box.h"
#include "core/click_handler_types.h" // ClickHandlerContext
#include "data/data_document.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "settings/sections/settings_premium.h"
#include "ui/chat/chat_style.h"
#include "ui/effects/radial_animation.h"
#include "ui/effects/ripple_animation.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"

namespace HistoryView {
namespace {

constexpr auto kInNonChosenOpacity = 0.12;
constexpr auto kOutNonChosenOpacity = 0.18;
constexpr auto kArrowPivotNear = 0.349;
constexpr auto kArrowPivotFar = 1. - kArrowPivotNear;

void ClipPainterForLock(QPainter &p, bool roundview, const QRect &r) {
	const auto &pos = roundview
		? st::historyFastTranscribeLockOverlayPos
		: st::historyTranscribeLockOverlayPos;
	const auto &size = roundview
		? st::historyFastTranscribeLockOverlaySize
		: st::historyTranscribeLockOverlaySize;

	auto clipPath = QPainterPath();
	clipPath.addRect(r);
	const auto clear = QRect(pos + r.topLeft(), size);
	clipPath.addRoundedRect(clear, clear.width() * 0.5, clear.height() * 0.5);
	p.setClipPath(clipPath);
}

[[nodiscard]] bool HasLock(not_null<HistoryItem*> item, bool summarize) {
	const auto session = &item->history()->session();
	if (session->premium()) {
		return false;
	}
	const auto transcribes = &session->api().transcribes();
	if (summarize) {
		return transcribes->summary(item).premiumRequired;
	}
	if (transcribes->onDevice(item)
		|| transcribes->freeFor(item)
		|| transcribes->trialsCount()) {
		return false;
	}
	const auto until = transcribes->trialsRefreshAt();
	if (!until || base::unixtime::now() >= until) {
		return false;
	}
	return true;
}

[[nodiscard]] QColor TranscribeButtonBg(const PaintContext &context) {
	auto result = context.messageStyle()->msgFileBg->c;
	result.setAlphaF(result.alphaF() * (context.outbg
		? kOutNonChosenOpacity
		: kInNonChosenOpacity));
	return result;
}

} // namespace

TranscribeButton::TranscribeButton(
	not_null<HistoryItem*> item,
	bool roundview,
	bool summarize)
: _item(item)
, _roundview(roundview)
, _summarize(summarize)
, _size(!roundview && !_summarize
	? st::historyTranscribeSize
	: QSize(st::historyFastShareSize, st::historyFastShareSize)) {
}

TranscribeButton::~TranscribeButton() = default;

QSize TranscribeButton::size() const {
	return _size;
}

void TranscribeButton::setLoading(bool loading) {
	if (_loading == loading) {
		return;
	}
	_loading = loading;
	if (_loading) {
		const auto session = &_item->history()->session();
		_animation = std::make_unique<Ui::InfiniteRadialAnimation>(
			[=, itemId = _item->fullId()] {
				if (const auto item = session->data().message(itemId)) {
					session->data().requestItemRepaint(
						item,
						_lastPaintedPoint.isNull()
							? QRect()
							: (QRect(_lastPaintedPoint, size()))
								+ Margins(st::lineWidth));
				}
			},
			st::historyTranscribeRadialAnimation);
		_animation->start();
	} else if (_animation) {
		_animation->stopWithFade();
	}
}

bool TranscribeButton::loading() const {
	return _loading;
}

void TranscribeButton::paint(
		QPainter &p,
		int x,
		int y,
		const PaintContext &context) {
	auto hq = PainterHighQualityEnabler(p);
	const auto opened = _openedAnimation.value(_opened ? 1. : 0.);
	const auto stm = context.messageStyle();
	if (_roundview || _summarize) {
		_lastPaintedPoint = { x, y };
		const auto r = QRect(QPoint(x, y), size());

		if (_ripple) {
			const auto colorOverride = &stm->msgWaveformInactive->c;
			_ripple->paint(
				p,
				x,
				y,
				r.width(),
				colorOverride);
			if (_ripple->empty()) {
				_ripple.reset();
			}
		}

		const auto state = _animation
			? _animation->computeState()
			: Ui::RadialState();
		const auto staticLoading = anim::Disabled() && state.shown > 0;

		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);
		p.setBrush(context.st->msgServiceBg());

		p.drawEllipse(r);
		if (_summarize) {
			if (HasLock(_item, _summarize)) {
				context.st->historyFastTranscribeLock().paint(
					p,
					r.topLeft() + st::historyFastSummaryLockPos,
					r.width());
			}
			if (!staticLoading) [[likely]] {
				const auto shown = _item->history()
					->session().api().transcribes().summary(_item).shown;
				if (_summaryShown != shown) {
					_summaryShown = shown;
					const auto session = &_item->history()->session();
					_openedAnimation.start(
						[=, itemId = _item->fullId()] {
							if (const auto i = session->data().message(
									itemId)) {
								session->data().requestItemRepaint(i);
							}
						},
						shown ? 0. : 1.,
						shown ? 1. : 0.,
						st::fadeWrapDuration);
				}
				const auto t
					= _openedAnimation.value(_summaryShown ? 1. : 0.);

				const auto fg = context.st->msgServiceFg()->c;
				st::historySummaryStars.paintInCenter(p, r, fg);

				const auto &arrow = st::historySummaryArrows;
				const auto sz = r.width();
				const auto cx = r.x() + sz / 2.;
				const auto cy = r.y() + sz / 2.;

				// First arrow.
				{
					p.save();
					if (t < 0.5) {
						const auto s = std::abs(t - 0.5) + 0.5;
						p.translate(cx, cy);
						p.scale(s, s);
						p.translate(-cx, -cy);
					}
					if (t > 0.5) {
						const auto s = std::abs(t - 0.5) + 0.5;
						const auto px = r.x() + sz * kArrowPivotNear;
						const auto py = r.y() + sz * kArrowPivotFar;
						p.translate(px, py);
						p.scale(-s, -s);
						p.translate(-px, -py);
						p.translate(
							-sz * (1. - s) * 0.4,
							sz * (1. - s) * 0.4);
					}
					arrow.paintInCenter(p, QRectF(r), fg);
					p.restore();
				}

				// Second arrow (rotated 180 degrees).
				{
					p.save();
					if (t < 0.5) {
						const auto s = std::abs(t - 0.5) + 0.5;
						p.translate(cx, cy);
						p.scale(s, s);
						p.translate(-cx, -cy);
					}
					if (t > 0.5) {
						const auto s = std::abs(t - 0.5) + 0.5;
						const auto px = r.x() + sz * kArrowPivotFar;
						const auto py = r.y() + sz * kArrowPivotNear;
						p.translate(px, py);
						p.scale(-s, -s);
						p.translate(-px, -py);
					}
					p.translate(cx, cy);
					p.rotate(180.);
					p.translate(-cx, -cy);
					if (t > 0.5) {
						const auto s = std::abs(t - 0.5) + 0.5;
						p.translate(
							-sz * (1. - s) * 0.4,
							sz * (1. - s) * 0.4);
					}
					arrow.paintInCenter(p, QRectF(r), fg);
					p.restore();
				}
			}
		} else if (!_loading && HasLock(_item, _summarize)) {
			ClipPainterForLock(p, true, r);
			context.st->historyFastTranscribeIcon().paintInCenter(p, r);
			p.setClipping(false);
			context.st->historyFastTranscribeLock().paint(
				p,
				r.topLeft() + st::historyFastTranscribeLockPos,
				r.width());
		} else {
			context.st->historyFastTranscribeIcon().paintInCenter(p, r);
		}

		auto pen = QPen(context.st->msgServiceFg());
		pen.setCapStyle(Qt::RoundCap);
		p.setPen(pen);
		if (staticLoading) [[unlikely]] {
			const auto _st = &st::defaultRadio;
			anim::DrawStaticLoading(
				p,
				r,
				_st->thickness,
				pen.color(),
				_st->bg);
		} else if (state.arcLength < arc::kFullLength) {
			const auto opacity = p.opacity();
			p.setOpacity(state.shown * (1. - opened));
			p.drawArc(r, state.arcFrom, state.arcLength);
			p.setOpacity(opacity);
		}

		return;
	}
	p.setBrush(TranscribeButtonBg(context));
	const auto radius = st::historyTranscribeRadius;
	const auto state = _animation
		? _animation->computeState()
		: Ui::RadialState();
	if (state.shown > 0.) {
		auto fg = stm->msgWaveformActive->c;
		fg.setAlphaF(fg.alphaF() * state.shown * (1. - opened));
		auto pen = QPen(fg);
		const auto thickness = style::ConvertScaleExact(2.);
		const auto widthNoRadius = size().width() - 2 * radius;
		const auto heightNoRadius = size().height() - 2 * radius;
		const auto length = 2 * (widthNoRadius + heightNoRadius)
			+ 2 * M_PI * radius;
		pen.setWidthF(thickness);
		pen.setCapStyle(Qt::RoundCap);
		const auto ratio = length / (Ui::RadialState::kFull * thickness);
		const auto filled = ratio * state.arcLength;
		pen.setDashPattern({ filled, (length / thickness) - filled });
		pen.setDashOffset(ratio * (state.arcFrom + state.arcLength));
		p.setPen(pen);
	} else {
		p.setPen(Qt::NoPen);
		if (!_loading) {
			_animation = nullptr;
		}
	}
	const auto r = QRect{ QPoint(x, y), size() };
	p.drawRoundedRect(r, radius, radius);
	if (opened > 0.) {
		if (opened != 1.) {
			p.save();
			p.setOpacity(opened);
			p.translate(r.center());
			p.scale(opened, opened);
			p.translate(-r.center());
		}
		stm->historyTranscribeHide.paintInCenter(p, r);
		if (opened != 1.) {
			p.restore();
		}
	}
	if (opened < 1.) {
		if (opened != 0.) {
			p.save();
			p.setOpacity(1. - opened);
			p.translate(r.center());
			p.scale(1. - opened, 1. - opened);
			p.translate(-r.center());
		}

		if (!_loading && HasLock(_item, _summarize)) {
			ClipPainterForLock(p, false, r);
			stm->historyTranscribeIcon.paintInCenter(p, r);
			p.setClipping(false);
			stm->historyTranscribeLock.paint(
				p,
				r.topLeft() + st::historyTranscribeLockPos,
				r.width());
		} else {
			stm->historyTranscribeIcon.paintInCenter(p, r);
		}

		if (opened != 0.) {
			p.restore();
		}
	}
	p.setOpacity(1.);
}

void TranscribeButton::setOpened(bool opened, Fn<void()> update) {
	if (_opened == opened) {
		return;
	}
	_opened = opened;
	if (update) {
		_openedAnimation.start(
			std::move(update),
			_opened ? 0. : 1.,
			_opened ? 1. : 0.,
			st::fadeWrapDuration);
	} else {
		_openedAnimation.stop();
	}
}

ClickHandlerPtr TranscribeButton::link() {
	const auto saved = !_summarize
		&& _item->Has<HistoryMessageTranscription>();
	if (_item->isLocal() || (!saved && !_item->isHistoryEntry())) {
		return nullptr;
	} else if (_link) {
		return _link;
	}
	const auto session = &_item->history()->session();
	const auto id = _item->fullId();
	const auto summarize = _summarize;
	_link = std::make_shared<LambdaClickHandler>([=](ClickContext context) {
		const auto item = session->data().message(id);
		if (!item) {
			return;
		}
		auto &transcribes = session->api().transcribes();
		if (!summarize && item->Has<HistoryMessageTranscription>()) {
			return transcribes.toggle(item);
		} else if (session->premium()
			|| (!summarize && transcribes.onDevice(item))) {
			return summarize
				? transcribes.toggleSummary(item)
				: transcribes.toggle(item);
		}
		const auto my = context.other.value<ClickHandlerContext>();
		if (HasLock(item, summarize)) {
			if (const auto controller = my.sessionWindow.get()) {
				if (summarize) {
					Settings::ShowPremium(controller, u"summary"_q);
				} else {
					ShowPremiumPreviewBox(
						controller,
						PremiumFeature::VoiceToText);
				}
			}
		} else {
			const auto max = session->api().transcribes().trialsMaxLengthMs();
			const auto doc = item->media()
				? item->media()->document()
				: nullptr;
			if (doc && (doc->isVoiceMessage() || doc->isVideoMessage())) {
				if (doc->duration() > max) {
					if (const auto controller = my.sessionWindow.get()) {
						controller->uiShow()->showToast(
							tr::lng_audio_transcribe_long(tr::now));
						return;
					}
				}
			}
			if (summarize) {
				session->api().transcribes().toggleSummary(item);
			} else {
				session->api().transcribes().toggle(item);
			}
		}
	});
	return _link;
}

bool TranscribeButton::contains(const QPoint &p) {
	_lastStatePoint = p - _lastPaintedPoint;
	if (_summarize) {
		_summarizeHovered = QRect(_lastPaintedPoint, size()).contains(p);
		return _summarizeHovered;
	} else {
		return QRect(_lastPaintedPoint, size()).contains(p);
	}
}

void TranscribeButton::addRipple(Fn<void()> callback) {
	if (!_ripple) {
		_ripple = std::make_unique<Ui::RippleAnimation>(
			st::defaultRippleAnimation,
			Ui::RippleAnimation::EllipseMask(size()),
			std::move(callback));
	}
	_ripple->add(_lastStatePoint);
}

void TranscribeButton::stopRipple() const {
	if (_ripple) {
		_ripple->lastStop();
	}
}

void PaintTranscribePill(
		QPainter &p,
		const PaintContext &context,
		QRect rect) {
	const auto stm = context.messageStyle();
	{
		auto hq = PainterHighQualityEnabler(p);
		const auto radius = rect.height() / 2.;
		p.setPen(Qt::NoPen);
		p.setBrush(TranscribeButtonBg(context));
		p.drawRoundedRect(rect, radius, radius);
	}
	const auto &icon = stm->historyTranscribeIcon;
	const auto &padding = st::historyTranscribePillPadding;
	const auto &font = st::historyTranscribePillFont;
	const auto outer = rect.width();
	const auto left = padding.left()
		+ icon.width()
		+ st::historyTranscribePillSkip;
	const auto available = outer - left - padding.right();
	p.translate(rect.topLeft());
	icon.paint(p, padding.left(), (rect.height() - icon.height()) / 2, outer);
	p.setFont(font);
	p.setPen(stm->msgFileBg);
	Ui::DrawTextLeft(
		p,
		left,
		(rect.height() - font->height) / 2,
		outer,
		font->elided(tr::lng_audio_transcribe_show(tr::now), available));
	p.translate(-rect.topLeft());
}

} // namespace HistoryView
