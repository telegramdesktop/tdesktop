/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/media/history_view_location.h"

#include "base/unixtime.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "data/data_cloud_file.h"
#include "data/data_file_origin.h"
#include "data/data_session.h"
#include "history/view/media/history_view_location_placeholder.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_message.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_location_manager.h"
#include "lang/lang_keys.h"
#include "ui/chat/chat_style.h"
#include "ui/image/image.h"
#include "ui/text/text_options.h"
#include "ui/widgets/shadow.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/effects/ttl_icon.h"
#include "ui/painter.h"
#include "ui/rect.h"

#include "styles/style_chat.h"

namespace HistoryView {
namespace {

constexpr auto kUntilOffPeriod = std::numeric_limits<TimeId>::max();
constexpr auto kLiveElapsedPartOpacity = 0.2;

[[nodiscard]] bool IsHostedInstantViewMedia(not_null<const Element*> parent) {
	return parent->Get<InstantViewMediaRuntime>() != nullptr;
}

[[nodiscard]] TimeId ResolveUpdateDate(not_null<Element*> view) {
	const auto item = view->data();
	const auto edited = item->Get<HistoryMessageEdited>();
	return edited ? edited->date : item->date();
}

[[nodiscard]] QString RemainingTimeText(
		not_null<Element*> view,
		TimeId period) {
	if (period == kUntilOffPeriod) {
		return QString(1, QChar(0x221E));
	}
	const auto elapsed = base::unixtime::now() - view->data()->date();
	const auto remaining = std::clamp(period - elapsed, 0, period);
	if (remaining < 10) {
		return tr::lng_seconds_tiny(tr::now, lt_count, remaining);
	} else if (remaining < 600) {
		return tr::lng_minutes_tiny(tr::now, lt_count, remaining / 60);
	} else if (remaining < 3600) {
		return QString::number(remaining / 60);
	} else if (remaining < 86400) {
		return tr::lng_hours_tiny(tr::now, lt_count, remaining / 3600);
	}
	return tr::lng_days_tiny(tr::now, lt_count, remaining / 86400);
}

[[nodiscard]] float64 RemainingTimeProgress(
		not_null<Element*> view,
		TimeId period) {
	if (period == kUntilOffPeriod) {
		return 1.;
	} else if (period < 1) {
		return 0.;
	}
	const auto elapsed = base::unixtime::now() - view->data()->date();
	return std::clamp(period - elapsed, 0, period) / float64(period);
}

} // namespace

struct Location::Live {
	explicit Live(TimeId period) : period(period) {
	}

	base::Timer updateStatusTimer;
	base::Timer updateRemainingTimer;
	QImage previous;
	QImage previousCache;
	Ui::BubbleRounding previousRounding;
	Ui::Animations::Simple crossfade;
	TimeId period = 0;
	int thumbnailHeight = 0;
};

Location::Location(
	not_null<Element*> parent,
	std::shared_ptr<Data::CloudImage> data,
	Data::LocationPoint point,
	Element *replacing,
	TimeId livePeriod,
	QSize sizeOverride)
: Media(parent)
, _data(std::move(data))
, _live(CreateLiveTracker(parent, livePeriod))
, _title(st::msgMinWidth)
, _description(st::msgMinWidth)
, _link(std::make_shared<LocationClickHandler>(point))
, _sizeOverride(sizeOverride)
, _liveLocation(livePeriod > 0) {
	if (peerIsSecretChat(parent->data()->fullId().peer)) {
		if (!Core::App().settings().secretMapPreviews()) {
			_placeholder = std::make_unique<LocationPlaceholder>(parent);
		}
		Core::App().settings().secretMapPreviewsValue(
		) | rpl::skip(1) | rpl::on_next([=](bool enabled) {
			if (enabled) {
				_placeholder = nullptr;
			} else {
				_placeholder = std::make_unique<LocationPlaceholder>(_parent);
				unloadHeavyPart();
				_parent->checkHeavyPart();
			}
			history()->owner().requestViewResize(_parent);
			_parent->repaint();
		}, _previewLifetime);
	}
	if (_live) {
		_title.setText(
			st::webPageTitleStyle,
			tr::lng_live_location(tr::now),
			Ui::WebpageTextTitleOptions());
		_live->updateStatusTimer.setCallback([=] {
			updateLiveStatus();
			checkLiveFinish();
		});
		_live->updateRemainingTimer.setCallback([=] {
			checkLiveFinish();
		});
		updateLiveStatus();
		if (const auto media = replacing ? replacing->media() : nullptr) {
			_live->previous = media->locationTakeImage();
			if (!_live->previous.isNull()) {
				history()->owner().registerHeavyViewPart(_parent);
			}
		}
	}
}

Location::Location(
	not_null<Element*> parent,
	std::shared_ptr<Data::CloudImage> data,
	Data::LocationPoint point,
	const QString &title,
	const QString &description)
: Location(parent, std::move(data), point) {
	if (!title.isEmpty()) {
		_title.setText(
			st::webPageTitleStyle,
			title,
			Ui::WebpageTextTitleOptions());
	}
	if (!description.isEmpty()) {
		_description.setMarkedText(
			st::webPageDescriptionStyle,
			TextUtilities::ParseEntities(
				description,
				TextParseLinks | TextParseMultiline),
			Ui::WebpageTextDescriptionOptions());
	}
}

Location::~Location() {
	if (hasHeavyPart()) {
		unloadHeavyPart();
		_parent->checkHeavyPart();
	}
}

void Location::checkLiveFinish() {
	Expects(_live != nullptr);

	const auto now = base::unixtime::now();
	const auto item = _parent->data();
	const auto start = item->date();
	if (_live->period != kUntilOffPeriod && now - start >= _live->period) {
		const auto had = hasHeavyPart();
		_title.clear();
		_description.clear();
		_live = nullptr;
		if (had && !hasHeavyPart()) {
			_parent->checkHeavyPart();
		}
		item->history()->owner().requestViewResize(_parent);
	} else {
		_parent->repaint();
	}
}

std::unique_ptr<Location::Live> Location::CreateLiveTracker(
		not_null<Element*> parent,
		TimeId period) {
	if (!period) {
		return nullptr;
	}
	const auto now = base::unixtime::now();
	const auto date = parent->data()->date();
	return (now < date || now - date < period)
		? std::make_unique<Live>(period)
		: nullptr;
}

void Location::updateLiveStatus() {
	const auto date = ResolveUpdateDate(_parent);
	const auto now = base::unixtime::now();
	const auto elapsed = now - date;
	auto next = TimeId();
	const auto text = [&] {
		if (elapsed < 60) {
			next = 60 - elapsed;
			return tr::lng_live_location_now(tr::now);
		} else if (const auto minutes = elapsed / 60; minutes < 60) {
			next = 60 - (elapsed % 60);
			return tr::lng_live_location_minutes(tr::now, lt_count, minutes);
		} else if (const auto hours = elapsed / 3600; hours < 12) {
			next = 3600 - (elapsed % 3600);
			return tr::lng_live_location_hours(tr::now, lt_count, hours);
		}
		const auto dateFull = base::unixtime::parse(date);
		const auto nowFull = base::unixtime::parse(now);
		const auto nextTomorrow = [&] {
			const auto tomorrow = nowFull.date().addDays(1);
			next = nowFull.secsTo(QDateTime(tomorrow, QTime(0, 0)));
		};
		const auto locale = QLocale();
		const auto format = QLocale::ShortFormat;
		if (dateFull.date() == nowFull.date()) {
			nextTomorrow();
			const auto time = locale.toString(dateFull.time(), format);
			return tr::lng_live_location_today(tr::now, lt_time, time);
		} else if (dateFull.date().addDays(1) == nowFull.date()) {
			nextTomorrow();
			const auto time = locale.toString(dateFull.time(), format);
			return tr::lng_live_location_yesterday(tr::now, lt_time, time);
		}
		return tr::lng_live_location_date_time(
			tr::now,
			lt_date,
			locale.toString(dateFull.date(), format),
			lt_time,
			locale.toString(dateFull.time(), format));
	}();
	_description.setMarkedText(
		st::webPageDescriptionStyle,
		{ text },
		Ui::WebpageTextDescriptionOptions());
	if (next > 0 && next < 86400) {
		_live->updateStatusTimer.callOnce(next * crl::time(1000));
	}
}

QImage Location::locationTakeImage() {
	if (_media && !_media->isNull()) {
		return *_media;
	} else if (_live && !_live->previous.isNull()) {
		return _live->previous;
	}
	return {};
}

void Location::unloadHeavyPart() {
	if (peerIsSecretChat(_parent->data()->fullId().peer)) {
		if (_placeholder || _media.use_count() == 1) {
			_data->cancel();
		}
		_imageCache = QImage();
	}
	_media = nullptr;
	_imageCache = QImage();
	if (_userpic) {
		_userpic->subscribeToUpdates(nullptr);
		_userpic = nullptr;
	}
	if (_live) {
		_live->previous = QImage();
		_live->previousCache = QImage();
	}
}

bool Location::hasHeavyPart() const {
	return (_media != nullptr)
		|| (_userpic != nullptr)
		|| (_live && !_live->previous.isNull());
}

void Location::ensureMediaCreated() const {
	if (_media) {
		return;
	}
	_media = _data->createView();
	_data->load(&history()->session(), _parent->data()->fullId());
	history()->owner().registerHeavyViewPart(_parent);
}

void Location::ensureUserpicCreated() const {
	if (_userpic) {
		return;
	}
	const auto peer = _parent->data()->from();
	_userpic = Ui::MakeUserpicThumbnail(peer, true);
	_userpic->subscribeToUpdates([parent = _parent] {
		parent->repaint();
	});
	history()->owner().registerHeavyViewPart(_parent);
}

QSize Location::countOptimalSize() {
	const auto hostedInstantView = IsHostedInstantViewMedia(_parent);
	auto tw = fullWidth();
	auto th = fullHeight();
	if (!hostedInstantView && tw > st::maxMediaSize) {
		th = (st::maxMediaSize * th) / tw;
		tw = st::maxMediaSize;
	}
	auto minWidth = hostedInstantView
		? std::max(_parent->minWidthForMedia(), 1)
		: std::clamp(
			_parent->minWidthForMedia(),
			st::minPhotoSize,
			st::maxMediaSize);
	auto maxWidth = std::max(tw, minWidth);
	auto minHeight = std::max(th, st::minPhotoSize);
	if (_placeholder) {
		accumulate_max(minHeight, _placeholder->minHeight(hasTextForCopy()));
	}

	if (_parent->hasBubble()) {
		const auto &padding = _parent->bubblePadding();
		const auto textw = maxWidth - rect::m::sum::h(padding);
		if (!_title.isEmpty()) {
			minHeight += std::min(
				_title.countHeight(textw),
				2 * st::webPageTitleFont->height);
		}
		if (!_description.isEmpty()) {
			minHeight += std::min(
				_description.countHeight(textw),
				3 * st::webPageDescriptionFont->height);
		}
		if (!_title.isEmpty() || !_description.isEmpty()) {
			minHeight += st::mediaInBubbleSkip;
			if (isBubbleBottom()) {
				minHeight += padding.bottom();
			}
		}
	}
	return { maxWidth, minHeight };
}

QSize Location::countCurrentSize(int newWidth) {
	accumulate_min(newWidth, maxWidth());

	const auto hostedInstantView = IsHostedInstantViewMedia(_parent);
	auto tw = fullWidth();
	auto th = fullHeight();
	if (!hostedInstantView && tw > st::maxMediaSize) {
		th = (st::maxMediaSize * th) / tw;
		tw = st::maxMediaSize;
	}
	auto newHeight = th;
	if (tw > newWidth) {
		newHeight = (newWidth * newHeight / tw);
	} else {
		newWidth = tw;
	}
	auto minWidth = hostedInstantView
		? std::max(_parent->minWidthForMedia(), 1)
		: std::clamp(
			_parent->minWidthForMedia(),
			st::minPhotoSize,
			std::min(newWidth, st::maxMediaSize));
	accumulate_max(newWidth, minWidth);
	accumulate_max(newHeight, st::minPhotoSize);
	if (_placeholder) {
		accumulate_max(newHeight, _placeholder->minHeight(hasTextForCopy()));
	}
	_thumbnailHeight = newHeight;
	if (_live) {
		_live->thumbnailHeight = newHeight;
	}
	if (_parent->hasBubble()) {
		const auto &padding = _parent->bubblePadding();
		const auto textw = newWidth - rect::m::sum::h(padding);
		if (!_title.isEmpty()) {
			newHeight += std::min(
				_title.countHeight(textw),
				st::webPageTitleFont->height * 2);
		}
		if (!_description.isEmpty()) {
			newHeight += std::min(
				_description.countHeight(textw),
				st::webPageDescriptionFont->height * 3);
		}
		if (!_title.isEmpty() || !_description.isEmpty()) {
			newHeight += st::mediaInBubbleSkip;
			if (isBubbleBottom()) {
				newHeight += padding.bottom();
			}
		}
	}
	return { newWidth, newHeight };
}

TextSelection Location::toDescriptionSelection(
		TextSelection selection) const {
	return UnshiftItemSelection(selection, _title);
}

TextSelection Location::fromDescriptionSelection(
		TextSelection selection) const {
	return ShiftItemSelection(selection, _title);
}

void Location::draw(QPainter &p, const PaintContext &context) const {
	if (tooNarrowToPaint()) {
		return;
	}
	auto paintx = 0, painty = 0, paintw = width(), painth = height();
	const auto hostedInstantView = IsHostedInstantViewMedia(_parent);
	bool bubble = _parent->hasBubble();
	const auto st = context.st;
	const auto stm = context.messageStyle();

	const auto hasText = !_title.isEmpty() || !_description.isEmpty();
	const auto square = hasText ? RectPart::FullBottom : RectPart();
	const auto rounding = adjustedBubbleRounding(square);
	const auto paintText = [&] {
		if (!hasText && !_live) {
			return;
		}
		painty += st::mediaInBubbleSkip;

		const auto &padding = _parent->bubblePadding();
		auto textw = width() - rect::m::sum::h(padding);

		p.setPen(stm->historyTextFg);
		if (!_title.isEmpty()) {
			_title.draw(
				p,
				{
					.position = style::rtlpoint(
						paintx + padding.left(),
						painty,
						width() - textw),
					.availableWidth = textw,
					.palette = context.textPalette,
					.paused = context.paused,
					.selection = context.selection,
					.elisionLines = 2,
				});
			painty += std::min(
				_title.countHeight(textw),
				2 * st::webPageTitleFont->height);
		}
		if (!_description.isEmpty()) {
			if (_live) {
				p.setPen(stm->msgDateFg);
			}
			_description.draw(
				p,
				{
					.position = style::rtlpoint(
						paintx + padding.left(),
						painty,
						width() - textw),
					.availableWidth = textw,
					.palette = context.textPalette,
					.paused = context.paused,
					.selection = toDescriptionSelection(context.selection),
					.elisionLines = 3,
				});
			painty += std::min(
				_description.countHeight(textw),
				3 * st::webPageDescriptionFont->height);
		}
	};
	const auto thumbh = _thumbnailHeight;
	auto rthumb = QRect(paintx, painty, paintw, thumbh);
	if (!bubble && !hostedInstantView) {
		fillImageShadow(p, rthumb, rounding, context);
	}

	if (!_placeholder) {
		ensureMediaCreated();
		validateImageCache(rthumb.size(), rounding);
	}
	const auto mediaEditor = (_parent->context() == Context::MediaEditor);
	const auto paintPrevious = !mediaEditor
		&& _live
		&& !_live->previous.isNull();
	auto opacity = _imageCache.isNull() ? 0. : 1.;
	if (paintPrevious) {
		opacity = _live->crossfade.value(opacity);
		if (opacity < 1.) {
			p.drawImage(rthumb.topLeft(), _live->previousCache);
			if (opacity > 0.) {
				p.setOpacity(opacity);
			}
		}
	}
	if (_placeholder) {
		_placeholder->paint(p, rthumb, rounding, *st, hasText);
	} else if (!_imageCache.isNull() && opacity > 0.) {
		p.drawImage(rthumb.topLeft(), _imageCache);
		if (opacity < 1.) {
			p.setOpacity(1.);
		}
	} else if (!bubble && !paintPrevious) {
		Ui::PaintBubble(
			p,
			Ui::SimpleBubble{
				.st = context.st,
				.geometry = rthumb,
				.pattern = context.bubblesPattern,
				.patternViewport = context.viewport,
				.outerWidth = width(),
				.selected = context.selected(),
				.shadowed = !_parent->bubbleless(),
				.outbg = context.outbg,
				.rounding = rounding,
			});
	}
	if (_liveLocation) {
		ensureUserpicCreated();

		const auto pinRadius = st::historyMapPinRadius;
		const auto userpicSize = st::historyMapPinUserpicSize;
		const auto tailHeight = st::historyMapPinTailHeight;
		const auto tailHalfWidth = st::historyMapPinTailHalfWidth;

		const auto cx = float64(rthumb.x() + rthumb.width() / 2);
		const auto tipY = float64(rthumb.y() + rthumb.height() / 2);
		const auto circleY = tipY - tailHeight - pinRadius;

		const auto r = float64(pinRadius);
		const auto w = float64(tailHalfWidth);
		const auto attachAngle = std::asin(w / r) * 180.0 / M_PI;

		const auto circleRect = QRectF(cx - r, circleY - r, 2.0 * r, 2.0 * r);

		auto pin = QPainterPath();
		pin.arcMoveTo(circleRect, 270.0 - attachAngle);
		pin.arcTo(
			circleRect,
			270.0 - attachAngle,
			-(360.0 - 2.0 * attachAngle));
		pin.lineTo(cx, tipY);
		pin.closeSubpath();

		if (!_pinShadow) {
			_pinShadow = std::make_unique<Ui::BoxShadow>(
				st::historyMapPinShadow);
		}
		_pinShadow->paint(
			p,
			circleRect.toAlignedRect(),
			pinRadius);

		auto hq = PainterHighQualityEnabler(p);
		p.setPen(Qt::NoPen);

		const auto dotRadius = st::historyMapPinDotRadius;
		const auto dotStroke = st::historyMapPinDotStroke;
		p.setBrush(st::mapPointDot);
		p.drawEllipse(
			QPointF(cx, tipY + dotRadius + dotStroke),
			dotRadius + dotStroke,
			dotRadius + dotStroke);
		p.setBrush(st::mapPointDrop);
		p.drawEllipse(
			QPointF(cx, tipY + dotRadius + dotStroke),
			dotRadius,
			dotRadius);

		p.setBrush(st::mapPointDot);
		p.drawPath(pin);

		const auto userpicImage = _userpic->image(userpicSize);
		p.drawImage(
			QRectF(
				cx - userpicSize / 2.0,
				circleY - userpicSize / 2.0,
				userpicSize,
				userpicSize),
			userpicImage);
	} else if (!_placeholder) {
		const auto paintMarker = [&](const style::icon &icon) {
			icon.paint(
				p,
				rthumb.x() + ((rthumb.width() - icon.width()) / 2),
				rthumb.y() + (rthumb.height() / 2) - icon.height(),
				width());
		};
		paintMarker(st->historyMapPoint());
		paintMarker(st->historyMapPointInner());
	}
	if (context.selected()) {
		fillImageOverlay(p, rthumb, rounding, context);
	}
	painty += thumbh;
	if (_live) {
		painth -= thumbh;
		if (!mediaEditor) {
			paintLiveRemaining(
				p,
				context,
				{ paintx, painty, paintw, painth });
		}
	}
	paintText();
	if (!_live && !hasText && isBubbleBottom() && _parent->media() == this) {
		auto fullRight = paintx + paintw;
		auto fullBottom = height();
		_parent->drawInfo(
			p,
			context,
			fullRight,
			fullBottom,
			paintx * 2 + paintw,
			InfoDisplayType::Image);
		if (const auto size = bubble ? std::nullopt : _parent->rightActionSize()) {
			auto fastShareLeft = _parent->hasRightLayout()
				? (paintx - size->width() - st::historyFastShareLeft)
				: (fullRight + st::historyFastShareLeft);
			auto fastShareTop = (fullBottom - st::historyFastShareBottom - size->height());
			_parent->drawRightAction(p, context, fastShareLeft, fastShareTop, 2 * paintx + paintw);
		}
	}
}

void Location::paintLiveRemaining(
		QPainter &p,
		const PaintContext &context,
		QRect bottom) const {
	const auto size = st::liveLocationRemainingSize;
	const auto skip = (bottom.height() - size) / 2;
	const auto right = _parent->bubbleless()
		? _parent->bubblePadding().right()
		: skip;
	const auto rect = QRect(
		bottom.x() + bottom.width() - size - right,
		bottom.y() + skip,
		size,
		size);
	auto hq = PainterHighQualityEnabler(p);
	const auto stm = context.messageStyle();
	const auto color = stm->msgServiceFg->c;
	const auto untiloff = (_live->period == kUntilOffPeriod);
	const auto progress = RemainingTimeProgress(_parent, _live->period);
	const auto part = 1. / 360;
	const auto full = (progress >= 1. - part);
	auto elapsed = color;
	if (!full) {
		elapsed.setAlphaF(elapsed.alphaF() * kLiveElapsedPartOpacity);
	}
	auto pen = QPen(elapsed);
	const auto stroke = style::ConvertScaleExact(2.);
	pen.setWidthF(stroke);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	p.drawEllipse(rect);

	if (untiloff) {
		stm->liveLocationLongIcon.paintInCenter(p, rect);
	} else {
		if (!full && progress > part) {
			auto pen = QPen(color);
			pen.setWidthF(stroke);
			p.setPen(pen);
			p.drawArc(
				rect,
				arc::kQuarterLength,
				int(base::SafeRound(arc::kFullLength * progress)));
		}

		p.setPen(stm->msgServiceFg);
		const auto half = stroke / 2.;
		Ui::PaintRingText(
			p,
			QRectF(rect).marginsRemoved({ half, half, half, half }),
			RemainingTimeText(_parent, _live->period),
			st::semiboldFont);
		const auto each = std::clamp(_live->period / 360, 1, 86400);
		_live->updateRemainingTimer.callOnce(each * crl::time(1000));
	}
}

void Location::validateImageCache(
		QSize outer,
		Ui::BubbleRounding rounding) const {
	Expects(_media != nullptr);

	if (_live && !_live->previous.isNull()) {
		validateImageCache(
			_live->previous,
			_live->previousCache,
			_live->previousRounding,
			outer,
			rounding);
	}
	validateImageCache(
		*_media,
		_imageCache,
		_imageCacheRounding,
		outer,
		rounding);
	checkLiveCrossfadeStart();
}

void Location::checkLiveCrossfadeStart() const {
	if (!_live
		|| _live->previous.isNull()
		|| !_media
		|| _media->isNull()
		|| _live->crossfade.animating()) {
		return;
	}
	_live->crossfade.start([=] {
		if (!_live->crossfade.animating()) {
			_live->previous = QImage();
			_live->previousCache = QImage();
		}
		_parent->repaint();
	}, 0., 1., st::fadeWrapDuration);
}

void Location::validateImageCache(
		const QImage &source,
		QImage &cache,
		Ui::BubbleRounding &cacheRounding,
		QSize outer,
		Ui::BubbleRounding rounding) const {
	if (source.isNull()) {
		return;
	}
	const auto ratio = style::DevicePixelRatio();
	if (cache.size() == (outer * ratio) && cacheRounding == rounding) {
		return;
	}
	cache = Images::Round(
		source.scaled(
			outer * ratio,
			Qt::IgnoreAspectRatio,
			Qt::SmoothTransformation),
		MediaRoundingMask(rounding));
	cache.setDevicePixelRatio(ratio);
	cacheRounding = rounding;
}

void Location::clickHandlerPressedChanged(
		const ClickHandlerPtr &handler,
		bool pressed) {
	if (_placeholder && handler == _link) {
		_placeholder->pressedChanged(_lastPoint, pressed);
	}
}

TextState Location::textState(QPoint point, StateRequest request) const {
	_lastPoint = point;
	auto result = TextState(_parent);
	auto symbolAdd = 0;

	if (tooNarrowToPaint()) {
		return result;
	}
	auto paintx = 0, painty = 0, paintw = width();
	bool bubble = _parent->hasBubble();

	const auto hasText = !_title.isEmpty() || !_description.isEmpty();
	auto checkText = [&] {
		if (!hasText && !_live) {
			return false;
		}
		painty += st::mediaInBubbleSkip;

		const auto &padding = _parent->bubblePadding();
		auto textw = width() - rect::m::sum::h(padding);

		if (!_title.isEmpty()) {
			auto titleh = std::min(
				_title.countHeight(textw),
				2 * st::webPageTitleFont->height);
			if (point.y() >= painty && point.y() < painty + titleh) {
				result = TextState(_parent, _title.getStateLeft(
					point - QPoint(paintx + padding.left(), painty),
					textw,
					width(),
					request.forText()));
				return true;
			} else if (point.y() >= painty + titleh) {
				symbolAdd += _title.length();
			}
			painty += titleh;
		}
		if (!_description.isEmpty()) {
			auto descriptionh = std::min(
				_description.countHeight(textw),
				3 * st::webPageDescriptionFont->height);
			if (point.y() >= painty && point.y() < painty + descriptionh) {
				result = TextState(_parent, _description.getStateLeft(
					point - QPoint(paintx + padding.left(), painty),
					textw,
					width(),
					request.forText()));
				result.symbol += symbolAdd;
				return true;
			} else if (point.y() >= painty + descriptionh) {
				symbolAdd += _description.length();
			}
			painty += descriptionh;
		}
		return false;
	};
	const auto thumbh = _thumbnailHeight;
	if (_placeholder
		? _placeholder->buttonContains(point)
		: QRect(paintx, painty, paintw, thumbh).contains(point)) {
		result.link = _link;
	}
	painty += thumbh;
	if (checkText()) {
		return result;
	}
	if (!_live && !hasText && isBubbleBottom() && _parent->media() == this) {
		auto fullRight = paintx + paintw;
		auto fullBottom = height();
		const auto bottomInfoResult = _parent->bottomInfoTextState(
			fullRight,
			fullBottom,
			point,
			InfoDisplayType::Image);
		if (bottomInfoResult.link
			|| bottomInfoResult.cursor != CursorState::None
			|| bottomInfoResult.customTooltip) {
			return bottomInfoResult;
		}
		if (const auto size = bubble ? std::nullopt : _parent->rightActionSize()) {
			auto fastShareLeft = _parent->hasRightLayout()
				? (paintx - size->width() - st::historyFastShareLeft)
				: (fullRight + st::historyFastShareLeft);
			auto fastShareTop = (fullBottom - st::historyFastShareBottom - size->height());
			if (QRect(fastShareLeft, fastShareTop, size->width(), size->height()).contains(point)) {
				result.link = _parent->rightActionLink(point
					- QPoint(fastShareLeft, fastShareTop));
			}
		}
	}
	result.symbol += symbolAdd;
	return result;
}

TextSelection Location::adjustSelection(TextSelection selection, TextSelectType type) const {
	if (_description.isEmpty() || selection.to <= _title.length()) {
		return _title.adjustSelection(selection, type);
	}
	auto descriptionSelection = _description.adjustSelection(toDescriptionSelection(selection), type);
	if (selection.from >= _title.length()) {
		return fromDescriptionSelection(descriptionSelection);
	}
	auto titleSelection = _title.adjustSelection(selection, type);
	return { titleSelection.from, fromDescriptionSelection(descriptionSelection).to };
}

TextForMimeData Location::selectedText(TextSelection selection) const {
	auto titleResult = _title.toTextForMimeData(selection);
	auto descriptionResult = _description.toTextForMimeData(
		toDescriptionSelection(selection));
	if (titleResult.empty()) {
		return descriptionResult;
	} else if (descriptionResult.empty()) {
		return titleResult;
	}
	return titleResult.append('\n').append(std::move(descriptionResult));
}

bool Location::hideMessageText() const {
	return !peerIsSecretChat(_parent->data()->fullId().peer);
}

bool Location::needsBubble() const {
	if (!_title.isEmpty() || !_description.isEmpty()) {
		return true;
	}
	const auto item = _parent->data();
	return _parent->hasCommentsButton()
		|| item->viaBot()
		|| _parent->displayReply()
		|| _parent->displayForwardedFrom()
		|| _parent->displayFromName()
		|| _parent->displayedTopicButton();
}

QPoint Location::resolveCustomInfoRightBottom() const {
	const auto skipx = (st::msgDateImgDelta + st::msgDateImgPadding.x());
	const auto skipy = (st::msgDateImgDelta + st::msgDateImgPadding.y());
	return QPoint(width() - skipx, height() - skipy);
}

int Location::fullWidth() const {
	return (_sizeOverride.width() > 0)
		? _sizeOverride.width()
		: st::locationSize.width();
}

int Location::fullHeight() const {
	return (_sizeOverride.height() > 0)
		? _sizeOverride.height()
		: st::locationSize.height();
}

} // namespace HistoryView
