/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "chat_helpers/ttl_media_layer_widget.h"

#include "base/event_filter.h"
#include "core/application.h"
#include "core/core_screenshot_protection.h"
#include "data/data_document.h"
#include "data/data_session.h"
#include "editor/editor_layer_widget.h"
#include "history/view/media/history_view_document.h"
#include "history/view/history_view_element.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "platform/platform_specific.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/effects/path_shift_gradient.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/tooltip.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "window/themes/window_theme.h"
#include "window/section_widget.h" // Window::ChatThemeValueFromPeer.
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_dialogs.h"

#include <QtGui/QPainter>

namespace ChatHelpers {
namespace {

class PreviewDelegate final : public HistoryView::DefaultElementDelegate {
public:
	PreviewDelegate(
		not_null<QWidget*> parent,
		not_null<Ui::ChatStyle*> st,
		rpl::producer<bool> chatWideValue,
		Fn<void()> update);

	bool elementAnimationsPaused() override;
	not_null<Ui::PathShiftGradient*> elementPathShiftGradient() override;
	HistoryView::Context elementContext() override;
	HistoryView::ElementChatMode elementChatMode() override;

private:
	const not_null<QWidget*> _parent;
	const std::unique_ptr<Ui::PathShiftGradient> _pathGradient;
	rpl::variable<bool> _chatWide;

};

PreviewDelegate::PreviewDelegate(
	not_null<QWidget*> parent,
	not_null<Ui::ChatStyle*> st,
	rpl::producer<bool> chatWideValue,
	Fn<void()> update)
: _parent(parent)
, _pathGradient(HistoryView::MakePathShiftGradient(st, update))
, _chatWide(std::move(chatWideValue)) {
}

bool PreviewDelegate::elementAnimationsPaused() {
	return _parent->window()->isActiveWindow();
}

not_null<Ui::PathShiftGradient*> PreviewDelegate::elementPathShiftGradient() {
	return _pathGradient.get();
}

HistoryView::Context PreviewDelegate::elementContext() {
	return HistoryView::Context::TTLViewer;
}

HistoryView::ElementChatMode PreviewDelegate::elementChatMode() {
	using Mode = HistoryView::ElementChatMode;
	return _chatWide.current() ? Mode::Wide : Mode::Default;
}

class PreviewWrap final : public Ui::RpWidget {
public:
	PreviewWrap(
		not_null<Ui::RpWidget*> parent,
		not_null<HistoryItem*> item,
		rpl::producer<QRect> viewportValue,
		rpl::producer<bool> chatWideValue,
		rpl::producer<std::shared_ptr<Ui::ChatTheme>> theme);
	~PreviewWrap();

	[[nodiscard]] rpl::producer<> closeRequests() const;

private:
	void paintEvent(QPaintEvent *e) override;
	void paintElement(QPainter &p);
	void createView();
	[[nodiscard]] bool goodItem() const;
	void clear();
	void repaintElement();
	void setupPresenter();
	void placePresenter();
	void paintPresenter();
	[[nodiscard]] QRect presenterCrop() const;

	const not_null<HistoryItem*> _item;
	const std::unique_ptr<Ui::ChatStyle> _style;
	const std::unique_ptr<PreviewDelegate> _delegate;
	rpl::variable<QRect> _globalViewport;
	rpl::variable<bool> _chatWide;
	std::shared_ptr<Ui::ChatTheme> _theme;
	std::unique_ptr<HistoryView::Element> _element;
	QRect _viewport;
	QRect _elementGeometry;
	rpl::variable<QRect> _elementInner;
	rpl::lifetime _elementLifetime;

	QImage _lastFrameCache;

	rpl::event_stream<> _closeRequests;

	bool _shown = false;
	base::unique_qptr<Ui::RpWidget> _presenter;

};

PreviewWrap::PreviewWrap(
	not_null<Ui::RpWidget*> parent,
	not_null<HistoryItem*> item,
	rpl::producer<QRect> viewportValue,
	rpl::producer<bool> chatWideValue,
	rpl::producer<std::shared_ptr<Ui::ChatTheme>> theme)
: RpWidget(parent)
, _item(item)
, _style(std::make_unique<Ui::ChatStyle>(
	item->history()->session().colorIndicesValue()))
, _delegate(std::make_unique<PreviewDelegate>(
	parent,
	_style.get(),
	std::move(chatWideValue),
	[=] { repaintElement(); }))
, _globalViewport(std::move(viewportValue)) {
	const auto closeCallback = [=] { _closeRequests.fire({}); };
	const auto isRound = _item
		&& _item->media()
		&& _item->media()->document()
		&& _item->media()->document()->isVideoMessage();

	HistoryView::TTLVoiceStops(
		item->fullId()
	) | rpl::on_next([=] {
		if (isRound && !_item->out()) {
			clear();
		} else if (!_presenter) {
			_lastFrameCache = Ui::GrabWidgetToImage(this, _elementGeometry);
		}
		closeCallback();
	}, lifetime());

	std::move(
		theme
	) | rpl::on_next([=](std::shared_ptr<Ui::ChatTheme> theme) {
		_theme = std::move(theme);
		_style->apply(_theme.get());
	}, lifetime());

	const auto session = &_item->history()->session();
	session->data().viewRepaintRequest(
	) | rpl::on_next([=](Data::RequestViewRepaint data) {
		if (data.view == _element.get()) {
			repaintElement();
		}
	}, lifetime());
	session->data().peerDecorationsUpdated(
	) | rpl::on_next([=] {
		repaintElement();
	}, lifetime());
	session->data().itemViewRefreshRequest(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		if (item == _item) {
			if (goodItem()) {
				createView();
				update();
			} else {
				clear();
				_closeRequests.fire({});
			}
		}
	}, lifetime());
	session->data().itemDataChanges(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		if (item == _item) {
			_element->itemDataChanged();
		}
	}, lifetime());
	session->data().itemRemoved(
	) | rpl::on_next([=](not_null<const HistoryItem*> item) {
		if (item == _item) {
			_closeRequests.fire({});
		}
	}, lifetime());

	{
		const auto close = Ui::CreateChild<Ui::RoundButton>(
			this,
			item->out()
				? tr::lng_close()
				: tr::lng_ttl_voice_close_in(),
			st::ttlMediaButton);
		close->setFullRadius(true);
		close->setClickedCallback(closeCallback);

		rpl::combine(
			sizeValue(),
			_elementInner.value()
		) | rpl::on_next([=](QSize size, QRect inner) {
			close->moveToLeft(
				inner.x() + (inner.width() - close->width()) / 2,
				(size.height()
					- close->height()
					- st::ttlMediaButtonBottomSkip));
		}, close->lifetime());
	}

	QWidget::setAttribute(Qt::WA_OpaquePaintEvent, false);
	if (isRound && Platform::ScreenshotProtectionSupported()) {
		setupPresenter();
	}
	createView();

	{
		auto text = item->out()
			? (isRound
				? tr::lng_ttl_round_tooltip_out
				: tr::lng_ttl_voice_tooltip_out)(
					lt_user,
					rpl::single(
						item->history()->peer->shortName()
					) | rpl::map(tr::rich),
					tr::rich)
			: (isRound
				? tr::lng_ttl_round_tooltip_in
				: tr::lng_ttl_voice_tooltip_in)(tr::rich);
		const auto tooltip = Ui::CreateChild<Ui::ImportantTooltip>(
			this,
			object_ptr<Ui::PaddingWrap<Ui::FlatLabel>>(
				this,
				Ui::MakeNiceTooltipLabel(
					parent,
					std::move(text),
					st::dialogsStoriesTooltipMaxWidth,
					st::ttlMediaImportantTooltipLabel),
				st::defaultImportantTooltip.padding),
			st::dialogsStoriesTooltip);
		tooltip->toggleFast(true);
		_elementInner.value(
		) | rpl::filter([](const QRect &inner) {
			return !inner.isEmpty();
		}) | rpl::on_next([=](const QRect &inner) {
			tooltip->pointAt(inner, RectPart::Top, [=](QSize size) {
				return QPoint{
					inner.x() + (inner.width() - size.width()) / 2,
					(inner.y()
						- st::normalFont->height
						- size.height()
						- st::defaultImportantTooltip.padding.top()),
				};
			});
		}, tooltip->lifetime());
	}
}

rpl::producer<> PreviewWrap::closeRequests() const {
	return _closeRequests.events();
}

bool PreviewWrap::goodItem() const {
	const auto media = _item->media();
	if (!media || !media->ttlSeconds()) {
		return false;
	}
	const auto document = media->document();
	return document
		&& (document->isVoiceMessage() || document->isVideoMessage());
}

void PreviewWrap::createView() {
	clear();
	_element = _item->createView(_delegate.get());
	_element->initDimensions();
	rpl::combine(
		sizeValue(),
		_globalViewport.value()
	) | rpl::on_next([=](QSize outer, QRect globalViewport) {
		_viewport = globalViewport.isEmpty()
			? rect()
			: mapFromGlobal(globalViewport);
		if (_viewport.width() < st::msgMinWidth) {
			_elementGeometry = QRect();
		} else {
			_element->resizeGetHeight(_viewport.width());
			_elementGeometry = QRect(
				(_viewport.width() - _element->width()) / 2,
				(_viewport.height() - _element->height()) / 2,
				_element->width(),
				_element->height()
			).translated(_viewport.topLeft());
			_elementInner = _element->innerGeometry().translated(
				_elementGeometry.topLeft());
		}
		update();
		if (_presenter) {
			placePresenter();
		}
	}, _elementLifetime);
}

void PreviewWrap::clear() {
	_elementLifetime.destroy();
	_element = nullptr;
}

PreviewWrap::~PreviewWrap() {
	clear();
}

void PreviewWrap::repaintElement() {
	if (_presenter) {
		_presenter->update();
	} else {
		update(_elementGeometry);
	}
}

void PreviewWrap::setupPresenter() {
	_presenter = base::make_unique_q<Ui::RpWidget>(this);
	const auto presenter = _presenter.get();
	presenter->setWindowFlags(Qt::Dialog
		| Qt::FramelessWindowHint
		| Qt::NoDropShadowWindowHint
		| Qt::WindowDoesNotAcceptFocus
		| Qt::WindowTransparentForInput);
	presenter->setAttribute(Qt::WA_ShowWithoutActivating);
	presenter->hide();

	presenter->winIdValue(
	) | rpl::on_next([=](WId) {
		Platform::SetWindowScreenshotProtection(presenter, true);
	}, presenter->lifetime());

#ifdef Q_OS_MACOS
	presenter->events(
	) | rpl::filter([](not_null<QEvent*> e) {
		return (e->type() == QEvent::Show);
	}) | rpl::on_next([=] {
		Platform::AttachChildWindow(presenter, window());
	}, presenter->lifetime());
#endif // Q_OS_MACOS

	events(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Show) {
			_shown = true;
			placePresenter();
		} else if (type == QEvent::Hide) {
			_shown = false;
			presenter->hide();
		} else if (type == QEvent::Move) {
			placePresenter();
		}
	}, presenter->lifetime());

	base::install_event_filter(presenter, window(), [=](
			not_null<QEvent*> e) {
		const auto type = e->type();
		if (type == QEvent::Move || type == QEvent::WindowStateChange) {
			placePresenter();
		}
		return base::EventFilterResult::Continue;
	});

	presenter->paintRequest(
	) | rpl::on_next([=] {
		paintPresenter();
	}, presenter->lifetime());
}

QRect PreviewWrap::presenterCrop() const {
	return _elementGeometry.intersected(rect());
}

void PreviewWrap::placePresenter() {
	const auto crop = presenterCrop();
	if (!_shown
		|| !_element
		|| crop.isEmpty()
		|| window()->isMinimized()) {
		_presenter->hide();
		return;
	}
	_presenter->setGeometry(mapToGlobal(crop));
	_presenter->show();
	_presenter->update();
}

void PreviewWrap::paintPresenter() {
	const auto crop = presenterCrop();
	auto p = QPainter(_presenter.get());
	Ui::RenderWidget(
		p,
		parentWidget(),
		QPoint(),
		crop.translated(pos()),
		QWidget::DrawWindowBackground);
	if (_element) {
		p.save();
		p.translate(_elementGeometry.topLeft() - crop.topLeft());
		paintElement(p);
		p.restore();
	}
	Ui::RenderWidget(p, this, QPoint(), crop, QWidget::DrawChildren);
}

void PreviewWrap::paintElement(QPainter &p) {
	auto context = _theme->preparePaintContext(
		_style.get(),
		Rect(_element->currentSize()),
		Rect(_element->currentSize()),
		Rect(_element->currentSize()),
		!window()->isActiveWindow());
	context.outbg = _element->hasOutLayout();
	const auto media = _item->media();
	const auto document = media ? media->document() : nullptr;
	if (document
		&& document->isVideoMessage()
		&& _item->isIncomingUnreadMedia()) {
		context.skipDrawingParts
			= Ui::ChatPaintContext::SkipDrawingParts::Content;
	}
	_element->draw(p, context);
}

void PreviewWrap::paintEvent(QPaintEvent *e) {
	if (_presenter) {
		if (!sharedPainter()) {
			const auto crop = presenterCrop();
			const auto damage = e->rect().intersected(crop);
			if (!damage.isEmpty()) {
				_presenter->update(damage.translated(-crop.topLeft()));
			}
		}
		return;
	} else if (!_element || _elementGeometry.isEmpty()) {
		return;
	}

	auto p = QPainter(this);
	p.translate(_elementGeometry.topLeft());
	if (!_lastFrameCache.isNull()) {
		p.drawImage(0, 0, _lastFrameCache);
	} else {
		paintElement(p);
	}
}

rpl::producer<QRect> GlobalViewportForWindow(
		not_null<Window::SessionController*> controller) {
	const auto delegate = controller->window().floatPlayerDelegate();
	return rpl::single(rpl::empty) | rpl::then(
		delegate->floatPlayerAreaUpdates()
	) | rpl::map([=] {
		auto section = (Media::Player::FloatSectionDelegate*)nullptr;
		delegate->floatPlayerEnumerateSections([&](
				not_null<Media::Player::FloatSectionDelegate*> check,
				Window::Column column) {
			if ((column == Window::Column::First && !section)
				|| column == Window::Column::Second) {
				section = check;
			}
		});
		if (section) {
			const auto rect = section->floatPlayerAvailableRect();
			if (rect.width() >= st::msgMinWidth) {
				return rect;
			}
		}
		return QRect();
	});
}

} // namespace

void ShowTTLMediaLayerWidget(
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> item) {
	const auto parent = controller->content();
	const auto show = controller->uiShow();
	auto stops = rpl::lifetime();
	const auto media = item->media();
	const auto document = media ? media->document() : nullptr;
	const auto fullId = item->fullId();
	if (!item->out()
		&& document
		&& (document->isVoiceMessage() || document->isVideoMessage())) {
		const auto data = &item->history()->owner();
		const auto isRound = document->isVideoMessage();
		const auto streamable = document->supportsStreaming();
		const auto failed = stops.make_state<bool>(false);
		const auto failedState = [=](
				const ::Media::Player::TrackState &state) {
			return (state.state == ::Media::Player::State::StoppedAtError)
				&& (state.id.audio() == document)
				&& (state.id.contextId() == fullId);
		};
		if (isRound) {
			::Media::Player::instance()->updatedNotifier(
			) | rpl::filter(
				failedState
			) | rpl::on_next([=] {
				const auto item = data->message(fullId);
				if (!item || !item->isIncomingUnreadMedia() || *failed) {
					return;
				}
				*failed = true;
				::Media::Player::instance()->stop(AudioMsgId::Type::Voice);
			}, stops);
		}
		HistoryView::TTLVoiceStops(
			fullId
		) | rpl::on_next([=] {
			const auto item = data->message(fullId);
			if (!item) {
				return;
			}
			if (isRound) {
				const auto player = ::Media::Player::instance();
				if (failedState(player->getState(AudioMsgId::Type::Voice))) {
					*failed = true;
				}
				const auto streamFailed = streamable
					&& !document->supportsStreaming();
				if (item->isIncomingUnreadMedia()
					&& (*failed
						|| streamFailed
						|| document->inappPlaybackFailed()
						|| Core::Quitting())) {
					return;
				}
				data->markMediaRead(document);
			}
			item->clearMediaAsExpired();
		}, stops);
	}
	auto preview = base::make_unique_q<PreviewWrap>(
		parent,
		item,
		GlobalViewportForWindow(controller),
		controller->adaptive().chatWideValue(),
		Window::ChatThemeValueFromPeer(
			controller,
			item->history()->peer));
	preview->closeRequests(
	) | rpl::on_next([=] {
		show->hideLayer();
	}, preview->lifetime());
	auto layer = std::make_unique<Editor::LayerWidget>(
		parent,
		std::move(preview));
	layer->lifetime().add(std::move(stops));
	layer->lifetime().add([=] {
		const auto player = ::Media::Player::instance();
		const auto current = player->current(AudioMsgId::Type::Voice);
		if (current.contextId() == fullId) {
			player->stop(AudioMsgId::Type::Voice);
		}
	});
	Core::App().screenshotProtection().addContentReason(
		controller->widget(),
		rpl::single(true),
		layer->lifetime());
	base::install_event_filter(layer.get(), [=](not_null<QEvent*> e) {
		if (e->type() == QEvent::KeyPress) {
			const auto k = static_cast<QKeyEvent*>(e.get());
			if (k->key() == Qt::Key_Escape) {
				show->hideLayer();
			}
			return base::EventFilterResult::Cancel;
		}
		return base::EventFilterResult::Continue;
	});
	controller->showLayer(std::move(layer), Ui::LayerOption::KeepOther);
}

} // namespace ChatHelpers
