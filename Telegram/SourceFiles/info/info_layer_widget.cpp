/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/info_layer_widget.h"

#include "core/application.h"
#include "info/info_content_widget.h"
#include "info/info_memento.h"
#include "info/info_settings_transition.h"
#include "info/info_wide_settings.h"
#include "main/main_session.h"
#include "ui/widgets/buttons.h"
#include "ui/cached_round_corners.h"
#include "ui/focus_persister.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "window/main_window.h"
#include "window/section_widget.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_info.h"
#include "styles/style_layers.h"

namespace Info {

LayerWidget::LayerWidget(
	not_null<Window::SessionController*> controller,
	not_null<Memento*> memento)
: _controller(controller)
, _contentWrap(this, controller, Wrap::Layer, memento) {
	controller->registerActiveLayerSection(_contentWrap.data());
	setupHeightConsumers();
	controller->window().replaceFloatPlayerDelegate(floatPlayerDelegate());
}

LayerWidget::LayerWidget(
	not_null<Window::SessionController*> controller,
	not_null<MoveMemento*> memento)
: _controller(controller)
, _contentWrap(memento->takeContent(this, Wrap::Layer)) {
	controller->registerActiveLayerSection(_contentWrap.data());
	setupHeightConsumers();
	controller->window().replaceFloatPlayerDelegate(floatPlayerDelegate());
}

auto LayerWidget::floatPlayerDelegate()
-> not_null<::Media::Player::FloatDelegate*> {
	return static_cast<::Media::Player::FloatDelegate*>(this);
}

not_null<Ui::RpWidget*> LayerWidget::floatPlayerWidget() {
	return this;
}

void LayerWidget::floatPlayerToggleGifsPaused(bool paused) {
	_controller->setRoundPlayingGifsPaused(paused);
}

auto LayerWidget::floatPlayerGetSection(Window::Column column)
-> not_null<::Media::Player::FloatSectionDelegate*> {
	Expects(_contentWrap != nullptr);

	return _contentWrap;
}

void LayerWidget::floatPlayerEnumerateSections(Fn<void(
		not_null<::Media::Player::FloatSectionDelegate*> widget,
		Window::Column widgetColumn)> callback) {
	Expects(_contentWrap != nullptr);

	callback(_contentWrap, Window::Column::Second);
}

bool LayerWidget::floatPlayerIsVisible(not_null<HistoryItem*> item) {
	return false;
}

void LayerWidget::floatPlayerDoubleClickEvent(
		not_null<const HistoryItem*> item) {
	_controller->showMessage(item);
}

void LayerWidget::setupHeightConsumers() {
	Expects(_contentWrap != nullptr);

	_contentWrap->scrollTillBottomChanges(
	) | rpl::filter([this] {
		if (!_inResize) {
			return true;
		}
		_pendingResize = true;
		return false;
	}) | rpl::on_next([this] { resizeToWidth(width()); }, _heightLifetime);

	_contentWrap->grabbingForExpanding(
	) | rpl::on_next([=](bool grabbing) {
		if (grabbing) {
			_savedHeight = _contentWrapHeight;
			_savedHeightAnimation = base::take(_heightAnimation);
			setContentHeight(_desiredHeight);
		} else {
			_heightAnimation = base::take(_savedHeightAnimation);
			setContentHeight(_savedHeight);
		}
	}, _heightLifetime);

	_contentWrap->desiredHeightValue(
	) | rpl::on_next([this](int height) {
		if (!height) {
			// New content arrived.
			_heightAnimated = _heightAnimation.animating();
			return;
		}
		std::swap(_desiredHeight, height);
		if (!height
			|| (_heightAnimated && !_heightAnimation.animating())) {
			_heightAnimated = true;
			setContentHeight(_desiredHeight);
		} else {
			_heightAnimated = true;
			_heightAnimation.start([=] {
				setContentHeight(_heightAnimation.value(_desiredHeight));
			}, _contentWrapHeight, _desiredHeight, st::slideDuration);
			if (_inResize) {
				_pendingResize = true;
			} else {
				resizeToWidth(width());
			}
		}
	}, _heightLifetime);
}

void LayerWidget::setContentHeight(int height) {
	if (_contentWrapHeight == height) {
		return;
	}
	_contentWrapHeight = height;
	if (_inResize) {
		_pendingResize = true;
	} else if (_contentWrap) {
		resizeToWidth(width());
	}
}

void LayerWidget::showFinished() {
	if (!_contentWrap) {
		// parentResized() may have moved the content out into a
		// MoveMemento and only queued hideSpecialLayer(), so we stay
		// alive with no content for at least one event loop turn.
		return;
	}
	floatPlayerShowVisible();
	if (_wide) {
		_wide->showFinished();
	}
	_contentWrap->showFast();
}

void LayerWidget::parentResized() {
	if (!_contentWrap) {
		return;
	}

	const auto parentSize = parentWidget()->size();
	const auto parentWidth = parentSize.width();
	const auto wide = WideSettings::Fits(parentWidth)
		&& (_wide || WideSettings::Applies(_contentWrap));
	if (wide != bool(_wide)) {
		const auto animate = isVisible()
			&& !anim::Disabled()
			&& parentWidth >= MinimalSupportedWidth();
		_transition = animate
			? std::make_unique<SettingsTransition>(
				this,
				_contentWrap->geometry())
			: nullptr;
		const auto fromMenu = wide && WideSettings::MenuVisible(_contentWrap);
		if (wide) {
			_heightLifetime.destroy();
			_heightAnimation.stop();
			_desiredHeight = 0;
			_wide = std::make_unique<WideSettings>(_contentWrap);
		} else {
			_wide->collapse();
			_wide = nullptr;
			setupHeightConsumers();
		}
		if (_transition) {
			_transition->start(
				wide ? fromMenu : WideSettings::MenuVisible(_contentWrap),
				wide ? st::settingsSheetInset : 0);
		}
	}
	if (parentWidth < MinimalSupportedWidth()) {
		_transition = nullptr;
		Ui::FocusPersister persister(this);
		restoreFloatPlayerDelegate();
		unregisterActiveLayerSection();

		auto memento = std::make_shared<MoveMemento>(std::move(_contentWrap));

		// We want to call hideSpecialLayer synchronously to avoid glitches,
		// but we can't destroy LayerStackWidget from its' resizeEvent,
		// because QWidget has such code for resizing:
		//
		// QResizeEvent e(r.size(), olds);
		// QApplication::sendEvent(q, &e);
		// if (q->windowHandle())
		//   q->update();
		//
		// So we call it queued. It would be cool to call it 'right after'
		// the resize event handling was finished.
		InvokeQueued(this, [=] {
			_controller->hideSpecialLayer(anim::type::instant);
		});
		_controller->showSection(
			std::move(memento),
			Window::SectionShow(
				Window::SectionShow::Way::Forward,
				anim::type::instant,
				anim::activation::background));
	//
	// There was a layout logic which caused layer info to become a
	// third column info if the window size allows, but it was decided
	// to keep layer info and third column info separated.
	//
	//} else if (_controller->canShowThirdSectionWithoutResize()) {
	//	takeToThirdSection();
	} else {
		const auto target = _wide
			? WideSettings::WidthFor(parentSize)
			: MaxVisibleSize(parentSize).width();
		if (_transition && !_transition->advance()) {
			_transition = nullptr;
		}
		resizeToWidth(_transition ? _transition->widthFor(target) : target);
	}
}

bool LayerWidget::takeToThirdSection() {
	return false;
	//
	// There was a layout logic which caused layer info to become a
	// third column info if the window size allows, but it was decided
	// to keep layer info and third column info separated.
	//
	//Ui::FocusPersister persister(this);
	//auto localCopy = _controller;
	//auto memento = MoveMemento(std::move(_contentWrap));
	//localCopy->hideSpecialLayer(anim::type::instant);

	//// When creating third section in response to the window
	//// size allowing it to fit without window resize we want
	//// to save that we didn't extend the window while showing
	//// the third section, so that when we close it we won't
	//// shrink the window size.
	////
	//// See https://github.com/telegramdesktop/tdesktop/issues/4091
	//localCopy->session()().settings().setThirdSectionExtendedBy(0);

	//localCopy->session()().settings().setThirdSectionInfoEnabled(true);
	//localCopy->session()().saveSettingsDelayed();
	//localCopy->showSection(
	//	std::move(memento),
	//	Window::SectionShow(
	//		Window::SectionShow::Way::ClearStack,
	//		anim::type::instant,
	//		anim::activation::background));
	//return true;
}

bool LayerWidget::showSectionInternal(
		not_null<Window::SectionMemento*> memento,
		const Window::SectionShow &params) {
	if (!_contentWrap) {
		return false;
	}
	const auto menu = WideSettings::IsMenuRequest(memento);
	if (menu && !_wide && !WideSettings::Applies(_contentWrap)) {
		return false;
	}
	if (!(_wide && menu) && !_contentWrap->showInternal(memento, params)) {
		return false;
	}
	if (params.activation != anim::activation::background) {
		_controller->parentController()->hideLayer();
	}
	return true;
}

bool LayerWidget::closeByOutsideClick() const {
	return _contentWrap ? _contentWrap->closeByOutsideClick() : true;
}

bool LayerWidget::closeByBackButton() {
	if (_wide) {
		return _wide->back();
	}
	return _contentWrap
		? _contentWrap->closeByBackButton()
		: Ui::LayerWidget::closeByBackButton();
}

int LayerWidget::MinimalSupportedWidth() {
	const auto minimalMargins = 2 * st::infoMinimalLayerMargin;
	return st::infoMinimalWidth + minimalMargins;
}

QSize LayerWidget::MaxVisibleSize(QSize parent) {
	const auto top = std::clamp(
		parent.height() / 24,
		st::infoLayerTopMinimal,
		st::infoLayerTopMaximal);
	return QSize(
		std::min(
			parent.width() - 2 * st::infoMinimalLayerMargin,
			st::infoDesiredWidth),
		parent.height() - top);
}

int LayerWidget::resizeGetHeight(int newWidth) {
	if (!parentWidget() || !_contentWrap || !newWidth) {
		return 0;
	}
	constexpr auto kMaxAttempts = 16;
	auto attempts = 0;
	while (true) {
		_inResize = true;
		const auto newGeometry = countGeometry(newWidth);
		_inResize = false;
		if (!_pendingResize) {
			const auto oldGeometry = geometry();
			if (newGeometry != oldGeometry) {
				_contentWrap->forceContentRepaint();
			}
			if (newGeometry.topLeft() != oldGeometry.topLeft()) {
				move(newGeometry.topLeft());
			}
			floatPlayerUpdatePositions();
			return newGeometry.height();
		}
		_pendingResize = false;
		Assert(attempts++ < kMaxAttempts);
	}
}

QRect LayerWidget::countGeometry(int newWidth) {
	const auto parentSize = parentWidget()->size();
	if (_wide) {
		return _wide->layout(parentSize, newWidth, _transition.get());
	}
	const auto windowWidth = parentSize.width();
	const auto windowHeight = parentSize.height();
	const auto maxVisibleHeight = MaxVisibleSize(parentSize).height();
	const auto newLeft = (windowWidth - newWidth) / 2;
	const auto newTop = windowHeight - maxVisibleHeight;
	const auto newBottom = newTop;

	const auto bottomRadius = st::boxRadius;
	// Top rounding is included in _contentWrapHeight.
	auto desiredHeight = _contentWrapHeight + bottomRadius;
	accumulate_min(desiredHeight, maxVisibleHeight - newBottom);

	// First resize content to new width and get the new desired height.
	const auto contentWidth = _transition
		? MaxVisibleSize(parentSize).width()
		: newWidth;
	const auto position = _transition
		? _transition->offset(newWidth, contentWidth)
		: QPoint();
	const auto contentBottom = bottomRadius;
	auto contentHeight = desiredHeight - contentBottom;
	const auto scrollTillBottom = _contentWrap->scrollTillBottom(
		contentHeight);
	auto additionalScroll = std::min(scrollTillBottom, newBottom);

	const auto expanding = (_desiredHeight > _contentWrapHeight);

	desiredHeight += additionalScroll;
	contentHeight += additionalScroll;
	_tillBottom = (desiredHeight >= maxVisibleHeight);
	if (_tillBottom) {
		additionalScroll += contentBottom;
	}
	_contentTillBottom = _tillBottom && !_contentWrap->scrollBottomSkip();
	if (_contentTillBottom) {
		contentHeight += contentBottom;
	}
	if (_transition) {
		contentHeight = _transition->contentHeightFor(contentHeight);
	}
	_contentWrap->updateGeometry(
		{ position, QSize(contentWidth, contentHeight) },
		expanding,
		_contentTillBottom,
		additionalScroll,
		maxVisibleHeight);

	return QRect(
		newLeft,
		_transition ? _transition->topFor(newTop) : newTop,
		newWidth,
		_transition ? _transition->heightFor(desiredHeight) : desiredHeight);
}

void LayerWidget::doSetInnerFocus() {
	if (_contentWrap) {
		_contentWrap->setInnerFocus();
	}
}

void LayerWidget::paintEvent(QPaintEvent *e) {
	if (!_contentWrap) {
		// parentResized() may have moved the content out into a MoveMemento
		// and only queued hideSpecialLayer(), and LayerStackWidget renders
		// us synchronously through Ui::Shadow::grab() during transitions.
		return;
	}
	auto p = QPainter(this);
	if (_wide) {
		_wide->paint(p, rect());
		return;
	}

	const auto clip = e->rect();
	const auto radius = st::boxRadius;
	if (_transition) {
		const auto hq = PainterHighQualityEnabler(p);
		p.setBrush(st::boxBg);
		p.setPen(Qt::NoPen);
		p.drawRoundedRect(rect(), radius, radius);
	}
	const auto &corners = Ui::CachedCornerPixmaps(Ui::BoxCorners);
	if (!_tillBottom) {
		const auto bottom = QRect{ 0, height() - radius, width(), radius };
		if (clip.intersects(bottom)) {
			if (const auto rounding = _contentWrap->bottomSkipRounding()) {
				rounding->paint(p, rect(), RectPart::FullBottom);
			} else {
				Ui::FillRoundRect(p, bottom, st::boxBg, {
					.p = { QPixmap(), QPixmap(), corners.p[2], corners.p[3] }
				});
			}
		}
	} else if (!_contentTillBottom) {
		const auto rounding = _contentWrap->bottomSkipRounding();
		const auto &color = rounding ? rounding->color() : st::boxBg;
		p.fillRect(0, height() - radius, width(), radius, color);
	}
	if (_contentWrap->animatingShow()) {
		const auto top = QRect{ 0, 0, width(), radius };
		if (clip.intersects(top)) {
			Ui::FillRoundRect(p, top, st::boxBg, {
				.p = { corners.p[0], corners.p[1], QPixmap(), QPixmap() }
			});
		}
		p.fillRect(0, radius, width(), height() - 2 * radius, st::boxBg);
	}
}

void LayerWidget::restoreFloatPlayerDelegate() {
	if (!_floatPlayerDelegateRestored) {
		_floatPlayerDelegateRestored = true;
		_controller->window().restoreFloatPlayerDelegate(
			floatPlayerDelegate());
	}
}

void LayerWidget::unregisterActiveLayerSection() {
	if (_contentWrap) {
		_controller->unregisterActiveLayerSection(_contentWrap.data());
	}
}

void LayerWidget::closeHook() {
	unregisterActiveLayerSection();
	restoreFloatPlayerDelegate();
}

LayerWidget::~LayerWidget() {
	unregisterActiveLayerSection();
	if (!Core::Quitting()) {
		restoreFloatPlayerDelegate();
	}
}

} // namespace Info
