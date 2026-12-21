/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/effects/message_sending_animation_controller.h"

#include "data/data_document.h"
#include "data/data_session.h"
#include "history/view/media/history_view_media.h"
#include "history/view/history_view_element.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/effects/animation_value.h"
#include "ui/effects/animation_value_f.h"
#include "ui/effects/animations.h"
#include "ui/effects/message_sending_text_flight.h"
#include "ui/text/text_isolated_emoji.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/rp_widget.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_style.h"

#include <QtGui/QPainter>

namespace Ui {
namespace {

[[nodiscard]] FullMsgId PendingKey(FullMsgId id) {
	return peerIsSecretChat(id.peer) ? id : FullMsgId(PeerId(), id.msg);
}

constexpr auto kSurroundingProgress = 0.5;

inline float64 OffsetMid(int value, float64 min, float64 max = 1.) {
	return ((value * max) - (value * min)) / 2.;
}

class Content final : public RpWidget {
public:
	Content(
		not_null<RpWidget*> parent,
		not_null<Window::SessionController*> controller,
		MessageSendingAnimationFrom &&fromInfo,
		MessageSendingAnimationController::SendingInfoTo &&to);

	[[nodiscard]] rpl::producer<> destroyRequests() const;

protected:
	void paintEvent(QPaintEvent *e) override;

private:
 	using Context = Ui::ChatPaintContext;

	void createSurrounding();
	void createBubble();
	HistoryView::Element *maybeView() const;
	bool checkView(HistoryView::Element *currentView) const;
	void drawContent(QPainter &p, float64 progress) const;

	const not_null<Window::SessionController*> _controller;
	const bool _crop;
	const bool _isText;
	MessageSendingAnimationController::SendingInfoTo _toInfo;
	QRect _from;
	QPoint _to;
	QRect _innerContentRect;

	Animations::Simple _animation;
	float64 _minScale = 0;

	struct {
		base::unique_qptr<Ui::RpWidget> widget;
		QPoint offsetFromContent;
	} _bubble;
	base::unique_qptr<Ui::RpWidget> _surrounding;

	rpl::event_stream<> _destroyRequests;

};

Content::Content(
	not_null<RpWidget*> parent,
	not_null<Window::SessionController*> controller,
	MessageSendingAnimationFrom &&fromInfo,
	MessageSendingAnimationController::SendingInfoTo &&to)
: RpWidget(parent)
, _controller(controller)
, _crop(fromInfo.crop)
, _isText(fromInfo.type == MessageSendingAnimationFrom::Type::Text)
, _toInfo(std::move(to))
, _from(parent->mapFromGlobal(fromInfo.globalStartGeometry))
, _innerContentRect(_isText
	? [&] {
		const auto g = maybeView()->innerGeometry();
		return Rect(g.size()) + QMargins(0, g.top(), 0, 0);
	}()
	: maybeView()->media()->contentRectForReactions())
, _minScale(!_isText
	? float64(_from.height()) / _innerContentRect.height()
	: 1.) {
	Expects(_toInfo.view != nullptr);
	Expects(_toInfo.paintContext != nullptr);

	show();
	setAttribute(Qt::WA_TransparentForMouseEvents);
	raise();

	base::take(
		_toInfo.globalEndTopLeft
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](const std::optional<QPoint> &p) {
		if (p) {
			_to = parent->mapFromGlobal(*p);
		} else {
			_destroyRequests.fire({});
		}
	}, lifetime());

	_controller->session().downloaderTaskFinished(
	) | rpl::on_next([=] {
		update();
	}, lifetime());

	resize(_innerContentRect.size());

	const auto innerGeometry = maybeView()->innerGeometry();

	auto animationCallback = [=](float64 value) {
		auto resultFrom = rect();
		if (_isText) {
			resultFrom.moveTo(
				style::RightToLeft()
					? (rect::right(_from) - resultFrom.width())
					: _from.left(),
				_from.y());
			// Calculating relative values for all possible cases
			// is too complex, so we manually set the position
			// for the simplest case.
			resultFrom.translate(st::messageSendingAnimationTextFromOffset);
		} else {
			resultFrom.moveCenter(_from.center());
		}

		const auto resultTo = _isText
			? _to + innerGeometry.topLeft()
			: _to + innerGeometry.topLeft() + _innerContentRect.topLeft();
		const auto xEase = anim::easeOutQuint(1.0, value);
		const auto x = anim::interpolate(resultFrom.x(), resultTo.x(), xEase);
		const auto y = anim::interpolate(resultFrom.y(), resultTo.y(), value);
		if (!_isText) {
			// Text-only messages are drawing only in _bubble.widget.
			moveToLeft(x, y);
			update();
		} else {
			setUpdatesEnabled(false);
		}

		if ((value > kSurroundingProgress || _isText)
			&& !_surrounding
			&& !_bubble.widget) {
			const auto currentView = maybeView();
			if (!checkView(currentView)) {
				return;
			}
			if (_isText || currentView->hasBubble()) {
				createBubble();
			} else {
				createSurrounding();
			}
		}
		if (_surrounding) {
			_surrounding->moveToLeft(
				x - _innerContentRect.x(),
				y - _innerContentRect.y());
		}
		if (_bubble.widget) {
			_bubble.widget->moveToLeft(
				x - _bubble.offsetFromContent.x(),
				y - _bubble.offsetFromContent.y());
		}

		if (value == 1.) {
			const auto currentView = maybeView();
			if (!checkView(currentView)) {
				return;
			}
			const auto controller = _controller;
			_destroyRequests.fire({});
			controller->session().data().requestViewRepaint(currentView);
		}
	};
	animationCallback(0.);
	_animation.start(
		std::move(animationCallback),
		0.,
		1.,
		st::itemRevealDuration,
		anim::easeOutQuint);
}

HistoryView::Element *Content::maybeView() const {
	return _toInfo.view();
}

bool Content::checkView(HistoryView::Element *currentView) const {
	if (!currentView) {
		_destroyRequests.fire({});
		return false;
	}
	return true;
}

void Content::paintEvent(QPaintEvent *e) {
	const auto progress = _animation.value(_animation.animating() ? 0. : 1.);

	if (!_crop) {
		auto p = QPainter(this);
		p.fillRect(e->rect(), Qt::transparent);
		drawContent(p, progress);
	} else {
		// Use QImage to make CompositionMode_Clear work.
		auto image = QImage(
			size() * style::DevicePixelRatio(),
			QImage::Format_ARGB32_Premultiplied);
		image.setDevicePixelRatio(style::DevicePixelRatio());
		image.fill(Qt::transparent);

		const auto scaledFromSize = _from.size().scaled(
			_innerContentRect.size(),
			Qt::KeepAspectRatio);
		const auto cropW = std::ceil(
			(_innerContentRect.width() - scaledFromSize.width())
				/ 2.
				* (1. - std::clamp(progress / kSurroundingProgress, 0., 1.)));

		{
			auto p = QPainter(&image);
			drawContent(p, progress);
			p.setCompositionMode(QPainter::CompositionMode_Clear);
			p.fillRect(
				QRect(0, 0, cropW, _innerContentRect.height()),
				Qt::black);
			p.fillRect(
				QRect(
					_innerContentRect.width() - cropW,
					0,
					cropW,
					_innerContentRect.height()),
				Qt::black);
		}

		auto p = QPainter(this);
		p.drawImage(QPoint(), std::move(image));
	}
}

void Content::drawContent(QPainter &p, float64 progress) const {
	const auto scale = anim::interpolateF(_minScale, 1., progress);

	p.translate(
		(1 - progress) * OffsetMid(width(), _minScale),
		(1 - progress) * OffsetMid(height(), _minScale));
	p.scale(scale, scale);

	const auto currentView = maybeView();
	if (!checkView(currentView)) {
		return;
	}

	auto context = _toInfo.paintContext();
	context.skipDrawingParts = Context::SkipDrawingParts::Surrounding;
	context.outbg = currentView->hasOutLayout();
	p.translate(-_innerContentRect.topLeft());
	currentView->media()->draw(p, context);
}

rpl::producer<> Content::destroyRequests() const {
	return _destroyRequests.events();
}

void Content::createSurrounding() {
	_surrounding = base::make_unique_q<Ui::RpWidget>(parentWidget());
	_surrounding->setAttribute(Qt::WA_TransparentForMouseEvents);

	const auto currentView = maybeView();
	if (!checkView(currentView)) {
		return;
	}
	const auto surroundingSize = currentView->innerGeometry().size();
	const auto offset = _innerContentRect.topLeft();

	_surrounding->resize(surroundingSize);
	_surrounding->show();

	// Do not raise.
	_surrounding->stackUnder(this);
	stackUnder(_surrounding.get());

	_surrounding->paintRequest(
	) | rpl::on_next([=, size = surroundingSize](const QRect &r) {
		auto p = QPainter(_surrounding);

		p.fillRect(r, Qt::transparent);

		const auto progress = _animation.value(0.);
		const auto revProgress = 1. - progress;

		const auto divider = 1. - kSurroundingProgress;
		const auto alpha = (divider - revProgress) / divider;
		p.setOpacity(alpha);

		const auto scale = anim::interpolateF(_minScale, 1., progress);

		p.translate(
			revProgress * OffsetMid(size.width() + offset.x(), _minScale),
			revProgress * OffsetMid(size.height() + offset.y(), _minScale));
		p.scale(scale, scale);

		const auto currentView = maybeView();
		if (!checkView(currentView)) {
			return;
		}

		auto context = _toInfo.paintContext();
		context.skipDrawingParts = Context::SkipDrawingParts::Content;
		context.outbg = currentView->hasOutLayout();

		currentView->media()->draw(p, context);
	}, _surrounding->lifetime());
}

void Content::createBubble() {
	_bubble.widget = base::make_unique_q<Ui::RpWidget>(parentWidget());
	_bubble.widget->setAttribute(Qt::WA_TransparentForMouseEvents);

	const auto currentView = maybeView();
	if (!checkView(currentView)) {
		return;
	}
	const auto innerGeometry = currentView->innerGeometry();

	const auto tailWidth = st::historyBubbleTailOutLeft.width();
	_bubble.offsetFromContent = QPoint(
		(currentView->hasOutLayout()
			&& (currentView->delegate()->elementChatMode()
				!= HistoryView::ElementChatMode::Wide))
			? 0
			: tailWidth,
		innerGeometry.y());

	const auto scaleOffset = QPoint(0, innerGeometry.y());
	const auto paintOffsetLeft = innerGeometry.x()
		- _bubble.offsetFromContent.x();

	const auto hasCommentsButton = currentView->data()->repliesAreComments()
		|| currentView->data()->externalReply();
	_bubble.widget->resize(innerGeometry.size()
		+ QSize(
			(currentView->hasOutLayout() ? tailWidth : 0)
				+ (_isText && currentView->data()->isPost()
					? rect::m::sum::h(st::msgPadding)
						+ st::historyFastShareSize
					: 0),
			(hasCommentsButton || _isText) ? innerGeometry.y() : 0));
	_bubble.widget->show();

	_bubble.widget->stackUnder(this);

	_bubble.widget->paintRequest(
	) | rpl::on_next([=, raw = _bubble.widget.get()](const QRect &r) {
		auto p = QPainter(raw);

		p.fillRect(r, Qt::transparent);

		const auto progress = _animation.value(0.);
		const auto revProgress = 1. - progress;

		const auto divider = 1. - (_isText ? 0. : kSurroundingProgress);
		const auto alpha = (divider - revProgress) / divider;
		p.setOpacity(alpha);

	 	const auto scale = anim::interpolateF(_minScale, 1., progress);

	 	p.translate(
	 		revProgress * OffsetMid(width() + scaleOffset.x(), _minScale),
	 		revProgress * OffsetMid(height() + scaleOffset.y(), _minScale));
	 	p.scale(scale, scale);

		const auto currentView = maybeView();
		if (!checkView(currentView)) {
			return;
		}

		auto context = _toInfo.paintContext();
		context.skipDrawingParts = Context::SkipDrawingParts::Content;
		context.outbg = currentView->hasOutLayout();

		const auto diff = context.viewport.height() - raw->height();
		auto bottom = anim::interpolate(_from.y(), _to.y(), progress);
		if (bottom > diff) {
			bottom = diff;
		}
		if (bottom < raw->height()) {
			bottom = raw->height();
		}
		context.translate(paintOffsetLeft, -context.viewport.y() - bottom);
		p.translate(-paintOffsetLeft, 0);

		currentView->draw(p, context);
		if (_isText) {
			p.setOpacity(1.);
			p.setClipRect(QRect(0, 0, 0, 0));
			context.skipDrawingParts = Context::SkipDrawingParts::Bubble;
			currentView->draw(p, context);
		}
	}, _bubble.widget->lifetime());
}

[[nodiscard]] MessageSendingAnimationController::SendingInfoTo TrackTarget(
		MessageSendingAnimationController::SendingTarget &&target) {
	const auto globalTopLeft = std::move(target.globalTopLeft);
	auto globalEndTopLeft = rpl::duplicate(
		target.changes
	) | rpl::map([=] {
		return globalTopLeft(false);
	});
	auto globalLiveTopLeft = rpl::merge(
		std::move(target.changes),
		std::move(target.revealChanges)
	) | rpl::map([=] {
		return globalTopLeft(true);
	});
	return {
		.globalEndTopLeft = std::move(globalEndTopLeft),
		.globalLiveTopLeft = std::move(globalLiveTopLeft),
		.view = std::move(target.view),
		.paintContext = std::move(target.paintContext),
	};
}

} // namespace

bool SelectionBlocksSendingAnimation(
		HistoryView::SelectionModeResult selection) {
	return selection.inSelectionMode || selection.progress > 0.;
}

MessageSendingAnimationController::MessageSendingAnimationController(
	not_null<Window::SessionController*> controller)
: _controller(controller) {
	subscribeToDestructions();

	_controller->session().data().newItemAdded(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		showPendingSnapshot(PendingKey(item->fullId()));
	}, _lifetime);
}

void MessageSendingAnimationController::subscribeToDestructions() {
	_controller->session().data().itemIdChanged(
	) | rpl::on_next([=](Data::Session::IdChange change) {
		const auto key = PendingKey({ change.newId.peer, change.oldId });
		_itemSendPending.remove(key);
	}, _lifetime);

	_controller->session().data().itemRemoved(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		_itemSendPending.remove(PendingKey(item->fullId()));
		_processing.remove(item);
	}, _lifetime);
}

void MessageSendingAnimationController::appendSending(
		MessageSendingAnimationFrom from,
		FullMsgId created) {
	if (anim::Disabled()) {
		return;
	}
	if (created) {
		const auto key = PendingKey(created);
		_itemSendPending[key].from = std::move(from);
		showPendingSnapshot(key);
	} else if (from.localId) {
		_itemSendPending[{ PeerId(), *from.localId }].from = std::move(from);
	}
}

void MessageSendingAnimationController::showPendingSnapshot(FullMsgId id) {
	const auto i = _itemSendPending.find(id);
	if (i != end(_itemSendPending) && i->second.from.fieldText) {
		i->second.snapshot = ShowSendingFieldText(
			_controller->content(),
			*i->second.from.fieldText);
	}
}

auto MessageSendingAnimationController::startAnimation(
		SendingTarget &&target,
		bool textFlightOnly)
-> std::optional<MessageSendingReveal> {
	if (anim::Disabled()
		|| PowerSaving::On(PowerSaving::Flag::kChatEffects)) {
		dropPendingSnapshot(target.view()->data());
		return std::nullopt;
	}
	const auto view = target.view();
	const auto item = view->data();

	const auto it = _itemSendPending.find(PendingKey(item->fullId()));
	if (it == end(_itemSendPending)) {
		return std::nullopt;
	}
	// The snapshot lives until return, so the text never blinks out.
	auto [from, snapshot] = std::move(it->second);
	_itemSendPending.erase(it);

	const auto selection = view->delegate()->elementInSelectionMode(nullptr);
	if (SelectionBlocksSendingAnimation(selection)
		|| view->isolatedEmoji()
		|| view->onlyCustomEmoji()) {
		return std::nullopt;
	}

	auto to = TrackTarget(std::move(target));
	const auto container = _controller->content();
	auto prepared = from.fieldText
		? MessageSendingTextFlight::Prepare(*from.fieldText, to)
		: MessageSendingTextFlight::Preparation(v::null);
	const auto ready = std::get_if<MessageSendingTextFlight::Prepared>(
		&prepared);
	if (ready) {
		auto flight = base::make_unique_q<MessageSendingTextFlight>(
			container,
			std::move(*ready),
			std::move(to));

		flight->destroyRequests(
		) | rpl::on_next([=] {
			_processing.erase(item);
		}, flight->lifetime());

		auto reveal = flight->reveal();
		_processing.emplace(item, std::move(flight));
		return reveal;
	} else if (textFlightOnly
		|| v::is<MessageSendingTextFlight::Refused>(prepared)) {
		return std::nullopt;
	}

	auto content = base::make_unique_q<Content>(
		container,
		_controller,
		std::move(from),
		std::move(to));

	content->destroyRequests(
	) | rpl::on_next([=] {
		_processing.erase(item);
	}, content->lifetime());

	_processing.emplace(item, std::move(content));
	return std::nullopt;
}

bool MessageSendingAnimationController::hasAnimatedMessage(
		not_null<HistoryItem*> item) const {
	return _processing.contains(item);
}

void MessageSendingAnimationController::startPendingFlights(
		const std::vector<not_null<HistoryView::Element*>> &views,
		Fn<void(not_null<HistoryItem*>, bool textOnly)> start) {
	for (const auto &view : views) {
		const auto item = view->data();
		const auto i = _itemSendPending.find(PendingKey(item->fullId()));
		if (i == end(_itemSendPending)) {
			continue;
		}
		const auto &from = i->second.from;
		if (from.fieldText) {
			start(item, true);
		} else if (peerIsSecretChat(item->fullId().peer)
			&& from.type != MessageSendingAnimationFrom::Type::Text) {
			start(item, false);
		}
	}
}

void MessageSendingAnimationController::dropPendingSnapshot(
		not_null<HistoryItem*> item) {
	const auto i = _itemSendPending.find(PendingKey(item->fullId()));
	if (i == end(_itemSendPending)) {
		return;
	} else if (peerIsSecretChat(item->fullId().peer)) {
		_itemSendPending.erase(i);
	} else {
		i->second.from.fieldText = std::nullopt;
		i->second.snapshot = nullptr;
	}
}

void MessageSendingAnimationController::clear() {
	_itemSendPending.clear();
	_processing.clear();
}

bool MessageSendingAnimationController::checkExpectedType(
		not_null<HistoryItem*> item) {
	const auto it = _itemSendPending.find(PendingKey(item->fullId()));
	if (it == end(_itemSendPending)) {
		return false;
	}
	const auto type = it->second.from.type;
	const auto isSticker = type == MessageSendingAnimationFrom::Type::Sticker;
	const auto isGif = type == MessageSendingAnimationFrom::Type::Gif;
	const auto isText = type == MessageSendingAnimationFrom::Type::Text;
	if (isSticker || isGif) {
		if (item->emptyText()) {
			if (const auto media = item->media()) {
				if (const auto document = media->document()) {
					if ((isGif && document->isGifv())
						|| (isSticker && document->sticker())) {
						return true;
					}
				}
			}
		}
	} else if (isText && !item->media()) {
		return true;
	}
	_itemSendPending.erase(it);
	return false;
}

} // namespace Ui
