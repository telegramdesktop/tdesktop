/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "media/view/media_view_overlay_widget.h"

#include "data/data_story.h"
#include "history/history.h"
#include "history/history_item.h"
#include "media/stories/media_stories_view.h"
#include "media/view/media_view_group_thumbs.h"
#include "platform/platform_specific.h"
#include "ui/gl/gl_window.h"
#include "ui/widgets/rp_window.h"

#include <QtGui/QWindow>

namespace Media::View {

bool OverlayWidget::contentNeedsScreenshotProtection() const {
	if (const auto story = _stories ? _stories->story() : nullptr) {
		return story->forbidsForward();
	}
	return (_history && !_history->peer->allowsForwarding())
		|| (_message && _message->forbidsSaving());
}

void OverlayWidget::applyScreenshotProtection() {
	Platform::SetWindowScreenshotProtection(
		_window,
		_screenshotProtected
			|| _retireProtectedWindow
			|| (_history
				&& _history->peer->isSecretChat()
				&& Platform::AmbientScreenshotProtectionSupported()));
}

void OverlayWidget::refreshScreenshotProtection(bool carry) {
	const auto was = _screenshotProtected;
	_screenshotProtected = carry || contentNeedsScreenshotProtection();
	if (_screenshotProtected) {
		_retireProtectedWindow = false;
	} else if (was && Platform::ScreenshotProtectionSupported()) {
		if (isHidden()) {
			destroyProtectedWindow();
		} else {
			_retireProtectedWindow = true;
			_groupThumbs = nullptr;
			_groupThumbsRect = QRect();
			_chapterAnimation.stop();
			_chapterTimer.cancel();
			InvokeQueued(_window, [=] { replaceProtectedWindow(); });
		}
	}
	applyScreenshotProtection();
#ifdef Q_OS_MACOS
	if (!was
		&& _screenshotProtected
		&& !isHidden()
		&& _wrap->backend() == Ui::GL::Backend::OpenGL) {
		Platform::FlushWindowScreenshotProtection();
	}
#endif // Q_OS_MACOS
	if (_screenshotProtected
		&& _smtcDocument
		&& base::take(_smtcThumbnailSet)) {
		_smtcSink->videoSetThumbnail(
			static_cast<SystemMediaControlsVideoDelegate*>(this),
			QImage());
	}
}

void OverlayWidget::destroyProtectedWindow() {
	// Leaving the top level makes Qt drop the protected frame's texture.
	_widget->setParent(nullptr);
	_widget->setParent(_body);
	_widget->lower();
	_titleBugWorkaround->lower();
	window()->destroy();
}

void OverlayWidget::replaceProtectedWindow() {
	if (!_retireProtectedWindow) {
		return;
	}
	destroyProtectedWindow();
	_retireProtectedWindow = false;
	_widget->show();
	displayFinished(anim::activation::normal);
}

} // namespace Media::View
