/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_drag_area.h"

#include "apiwrap.h"
#include "base/event_filter.h"
#include "boxes/sticker_set_box.h"
#include "core/application.h"
#include "core/local_url_handlers.h"
#include "core/mime_type.h"
#include "dialogs/ui/dialogs_layout.h"
#include "history/history_widget.h"
#include "inline_bots/inline_bot_layout_item.h"
#include "inline_bots/inline_bot_result.h"
#include "lang/lang_keys.h"
#include "mainwidget.h"
#include "mainwindow.h"
#include "storage/localstorage.h"
#include "storage/storage_media_prepare.h"
#include "ui/boxes/confirm_box.h"
#include "ui/widgets/shadow.h"
#include "ui/cached_round_corners.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_window.h"

#include <QtGui/QGuiApplication>

namespace {

constexpr auto kDragAreaEvents = {
	QEvent::DragEnter,
	QEvent::DragMove,
	QEvent::DragLeave,
	QEvent::Drop,
	QEvent::MouseButtonRelease,
	QEvent::Leave,
};

[[nodiscard]] Storage::MimeDataState ArchiveDragState(
		Storage::MimeDataState state,
		Qt::KeyboardModifiers modifiers,
		bool archiveOnly) {
	using DragState = Storage::MimeDataState;
	if (archiveOnly) {
		if (state == DragState::Folder) {
			return DragState::FolderArchiveOnly;
		} else if (state == DragState::FilesArchive) {
			return DragState::FilesArchiveOnly;
		}
	}
	if (!modifiers) {
		return (state == DragState::FilesArchive)
			? DragState::Files
			: state;
	}
	return (state == DragState::PhotoFiles)
		? DragState::PhotoFilesArchive
		: (state == DragState::MediaFiles)
		? DragState::MediaFilesArchive
		: state;
}

[[nodiscard]] bool IsPromotedToArchive(Storage::MimeDataState state) {
	using DragState = Storage::MimeDataState;
	return (state == DragState::FilesArchive)
		|| (state == DragState::FilesArchiveOnly)
		|| (state == DragState::PhotoFilesArchive)
		|| (state == DragState::MediaFilesArchive);
}

[[nodiscard]] bool PhotoAreaSendsMedia(Storage::MimeDataState state) {
	using DragState = Storage::MimeDataState;
	return (state == DragState::PhotoFiles)
		|| (state == DragState::MediaFiles)
		|| (state == DragState::Image)
		|| (state == DragState::Media);
}

[[nodiscard]] QString DetectProxyLink(const QMimeData *data) {
	if (!data) {
		return QString();
	}
	const auto check = [](const QString &text) -> QString {
		const auto local = Core::TryConvertUrlToLocal(text.trimmed());
		const auto proxy = [&](const QString &prefix) {
			return local.startsWith(prefix, Qt::CaseInsensitive)
				&& (local.size() > prefix.size());
		};
		return (proxy(u"tg://proxy?"_q)
			|| proxy(u"tg://socks?"_q)
			|| proxy(u"tg://webproxy?"_q))
			? local
			: QString();
	};
	for (const auto &url : Core::ReadMimeUrls(data)) {
		if (auto result = check(url.toString()); !result.isEmpty()) {
			return result;
		}
	}
	if (const auto text = Core::ReadMimeText(data); !text.isEmpty()) {
		if (auto result = check(text); !result.isEmpty()) {
			return result;
		}
	}
	return QString();
}

} // namespace

DragArea::Areas DragArea::SetupDragAreaToContainer(
		not_null<Ui::RpWidget*> container,
		Fn<bool(not_null<const QMimeData*>)> &&dragEnterFilter,
		Fn<void(bool)> &&setAcceptDropsField,
		Fn<void()> &&updateControlsGeometry,
		DragArea::CallbackComputeState &&computeState,
		Fn<bool()> &&archiveOnly,
		bool hideSubtext) {

	using DragState = Storage::MimeDataState;

	auto &lifetime = container->lifetime();
	container->setAcceptDrops(true);

	const auto attachDragDocument
		= Ui::CreateChild<DragArea>(container.get());
	const auto attachDragPhoto = Ui::CreateChild<DragArea>(container.get());

	attachDragDocument->hide();
	attachDragPhoto->hide();

	attachDragDocument->setIcon(&st::dragIconFiles);

	attachDragDocument->raise();
	attachDragPhoto->raise();

	const auto attachDragState
		= lifetime.make_state<DragState>(DragState::None);
	const auto attachDragBaseState
		= lifetime.make_state<DragState>(DragState::None);

	const auto width = [=] {
		return container->width();
	};
	const auto height = [=] {
		return container->height();
	};

	const auto horizontalMargins = st::dragMargin.left()
		+ st::dragMargin.right();
	const auto verticalMargins = st::dragMargin.top()
		+ st::dragMargin.bottom();
	const auto resizeToFull = [=](not_null<DragArea*> w) {
		w->resize(width() - horizontalMargins, height() - verticalMargins);
	};
	const auto moveToTop = [=](not_null<DragArea*> w) {
		w->move(st::dragMargin.left(), st::dragMargin.top());
	};
	const auto documentHeight = [=](int full) {
		const auto smaller = full / 3;
		const auto mediaPreferred
			= Core::App().settings().sendFilesWay().sendImagesAsPhotos();
		const auto &smallerIcon = mediaPreferred
			? st::dragIconFiles
			: st::dragIconMedia;
		if (!PhotoAreaSendsMedia(*attachDragBaseState)
			|| (smaller < DragArea::MinimalHeight()
				+ smallerIcon.height()
				+ st::dragIconSkip)) {
			return full / 2;
		}
		return mediaPreferred ? smaller : (full - smaller);
	};
	// Relayouting the container can synthesize a mouse move, and Qt
	// re-dispatches Enter/Leave for it before qt_last_mouse_receiver is
	// updated, so the container gets the same Leave again. That comes back
	// here and keeps firing while the areas play their hide animation,
	// until the recursion overflows the stack.
	const auto updatingGeometry = lifetime.make_state<bool>(false);
	const auto updateAttachGeometry = crl::guard(container, [=] {
		if (updateControlsGeometry && !*updatingGeometry) {
			*updatingGeometry = true;
			updateControlsGeometry();
			*updatingGeometry = false;
		}

		switch (*attachDragState) {
		case DragState::Files:
			resizeToFull(attachDragDocument);
			moveToTop(attachDragDocument);
		break;
		case DragState::PhotoFiles:
		case DragState::PhotoFilesArchive:
		case DragState::MediaFiles:
		case DragState::MediaFilesArchive:
		case DragState::Folder:
		case DragState::FilesArchive: {
			const auto full = height() - verticalMargins;
			attachDragDocument->resize(
				width() - horizontalMargins,
				documentHeight(full));
			moveToTop(attachDragDocument);
			attachDragPhoto->resize(
				attachDragDocument->width(),
				full - attachDragDocument->height());
			attachDragPhoto->move(
				st::dragMargin.left(),
				height()
					- attachDragPhoto->height()
					- st::dragMargin.bottom());
		} break;
		case DragState::FilesArchiveOnly:
		case DragState::FolderArchiveOnly:
		case DragState::Image:
		case DragState::Media:
			resizeToFull(attachDragPhoto);
			moveToTop(attachDragPhoto);
		break;
		}
	});

	const auto updateDragAreas = [=] {
		if (setAcceptDropsField) {
			setAcceptDropsField(*attachDragState == DragState::None);
		}
		updateAttachGeometry();
		if (*attachDragState != DragState::None) {
			attachDragPhoto->setIcon(PhotoAreaSendsMedia(*attachDragState)
				? &st::dragIconMedia
				: &st::dragIconArchive);
		}

		switch (*attachDragState) {
		case DragState::None:
			attachDragDocument->otherLeave();
			attachDragPhoto->otherLeave();
		break;
		case DragState::Files:
			attachDragDocument->setText(
				tr::lng_drag_files_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_files(tr::now));
			attachDragDocument->otherEnter();
			attachDragPhoto->hideFast();
		break;
		case DragState::Folder:
			attachDragDocument->setText(
				tr::lng_drag_folder_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_folder_files(tr::now));
			attachDragPhoto->setText(
				tr::lng_drag_folder_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_folder(tr::now));
			attachDragDocument->otherEnter();
			attachDragPhoto->otherEnter();
		break;
		case DragState::FilesArchive:
		case DragState::MediaFilesArchive:
			attachDragDocument->setText(
				tr::lng_drag_files_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_files(tr::now));
			attachDragPhoto->setText(
				tr::lng_drag_files_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_files_archive(tr::now));
			attachDragDocument->otherEnter();
			attachDragPhoto->otherEnter();
		break;
		case DragState::PhotoFiles:
			attachDragDocument->setText(
				tr::lng_drag_images_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_no_compression(tr::now));
			attachDragPhoto->setText(
				tr::lng_drag_photos_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_quick(tr::now));
			attachDragDocument->otherEnter();
			attachDragPhoto->otherEnter();
		break;
		case DragState::PhotoFilesArchive:
			attachDragDocument->setText(
				tr::lng_drag_images_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_no_compression(tr::now));
			attachDragPhoto->setText(
				tr::lng_drag_files_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_files_archive(tr::now));
			attachDragDocument->otherEnter();
			attachDragPhoto->otherEnter();
		break;
		case DragState::MediaFiles:
			attachDragDocument->setText(
				tr::lng_drag_files_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_files(tr::now));
			attachDragPhoto->setText(
				tr::lng_drag_media_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_media(tr::now));
			attachDragDocument->otherEnter();
			attachDragPhoto->otherEnter();
		break;
		case DragState::FilesArchiveOnly:
			attachDragPhoto->setText(
				tr::lng_drag_files_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_files_archive(tr::now));
			attachDragDocument->hideFast();
			attachDragPhoto->otherEnter();
		break;
		case DragState::FolderArchiveOnly:
			attachDragPhoto->setText(
				tr::lng_drag_folder_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_folder(tr::now));
			attachDragDocument->hideFast();
			attachDragPhoto->otherEnter();
		break;
		case DragState::Image:
			attachDragPhoto->setText(
				tr::lng_drag_images_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_quick(tr::now));
			attachDragDocument->hideFast();
			attachDragPhoto->otherEnter();
		break;
		case DragState::Media:
			attachDragPhoto->setText(
				tr::lng_drag_media_here(tr::now),
				hideSubtext
					? QString()
					: tr::lng_drag_to_send_quick(tr::now));
			attachDragDocument->hideFast();
			attachDragPhoto->otherEnter();
		break;
		};
	};

	container->sizeValue(
	) | rpl::on_next(updateAttachGeometry, lifetime);

	const auto resetDragStateIfNeeded = [=] {
		if (*attachDragState != DragState::None
			|| !attachDragPhoto->isHidden()
			|| !attachDragDocument->isHidden()) {
			*attachDragState = DragState::None;
			*attachDragBaseState = DragState::None;
			updateDragAreas();
		}
	};

	const auto resolveDragState = [=](DragState state) {
		return ArchiveDragState(
			state,
			QGuiApplication::queryKeyboardModifiers(),
			archiveOnly && archiveOnly());
	};

	const auto applyDragModifiers = [=] {
		const auto resolved = resolveDragState(*attachDragBaseState);
		if (*attachDragState != resolved) {
			*attachDragState = resolved;
			updateDragAreas();
		}
	};

	const auto dragEnterEvent = [=](QDragEnterEvent *e) {
		if (dragEnterFilter && !dragEnterFilter(e->mimeData())) {
			return;
		}

		*attachDragBaseState = computeState
			? computeState(e->mimeData())
			: Storage::ComputeMimeDataState(e->mimeData());
		*attachDragState = resolveDragState(*attachDragBaseState);
		updateDragAreas();

		if (*attachDragState != DragState::None) {
			e->setDropAction(Qt::IgnoreAction);
			e->accept();
		}
	};

	const auto dragLeaveEvent = [=](QDragLeaveEvent *e) {
		resetDragStateIfNeeded();
	};

	const auto dropEvent = [=](QDropEvent *e) {
		// Dropped callback is called later, so save the mode.
		attachDragPhoto->_archiveDropped = IsPromotedToArchive(
			*attachDragState);

		// Hide fast to avoid visual bugs in resizable boxes.
		attachDragDocument->hideFast();
		attachDragPhoto->hideFast();

		*attachDragState = DragState::None;
		*attachDragBaseState = DragState::None;
		updateDragAreas();
		e->setDropAction(Qt::CopyAction);
		e->accept();
	};

	const auto processDragEvents = [=](not_null<QEvent*> event) {
		switch (event->type()) {
		case QEvent::DragEnter:
			dragEnterEvent(static_cast<QDragEnterEvent*>(event.get()));
			return true;
		case QEvent::DragMove:
			applyDragModifiers();
			return true;
		case QEvent::DragLeave:
			dragLeaveEvent(static_cast<QDragLeaveEvent*>(event.get()));
			return true;
		case QEvent::Drop:
			dropEvent(static_cast<QDropEvent*>(event.get()));
			return true;
		};
		return false;
	};

	container->events(
	) | rpl::filter([=](not_null<QEvent*> event) {
		return ranges::contains(kDragAreaEvents, event->type());
	}) | rpl::on_next([=](not_null<QEvent*> event) {
		const auto type = event->type();

		if (processDragEvents(event)) {
			return;
		} else if (type == QEvent::Leave
			|| type == QEvent::MouseButtonRelease) {
			resetDragStateIfNeeded();
		}
	}, lifetime);

	const auto eventFilter = [=](not_null<QEvent*> event) {
		processDragEvents(event);
		return base::EventFilterResult::Continue;
	};
	base::install_event_filter(attachDragDocument, eventFilter);
	base::install_event_filter(attachDragPhoto, eventFilter);

	updateDragAreas();

	return {
		.document = attachDragDocument,
		.photo = attachDragPhoto,
	};
}

void DragArea::SetupProxyDropArea(
		not_null<Ui::RpWidget*> container,
		Fn<void(const QString &localUrl)> connectProxy) {
	auto &lifetime = container->lifetime();
	container->setAcceptDrops(true);

	const auto area = Ui::CreateChild<DragArea>(container.get());
	area->hide();
	area->raise();
	area->setText(
		tr::lng_drag_proxy_here(tr::now),
		tr::lng_drag_proxy_about(tr::now));

	const auto updateGeometry = [=] {
		const auto margin = st::dragMargin;
		const auto width = st::windowMinWidth
			- margin.left()
			- margin.right();
		area->setGeometry(
			(container->width() - width) / 2,
			margin.top(),
			width,
			container->height() / 3 - margin.top());
	};
	container->sizeValue(
	) | rpl::on_next([=](QSize) {
		updateGeometry();
	}, lifetime);

	const auto reset = [=] {
		if (!area->isHidden()) {
			area->otherLeave();
		}
	};

	const auto dragEnterEvent = [=](QDragEnterEvent *e) {
		if (Core::App().passcodeLocked()
			|| DetectProxyLink(e->mimeData()).isEmpty()) {
			reset();
			return;
		}
		updateGeometry();
		area->raise();
		area->otherEnter();
		e->setDropAction(Qt::IgnoreAction);
		e->accept();
	};

	const auto dropEvent = [=](QDropEvent *e) {
		area->hideFast();
		e->setDropAction(Qt::IgnoreAction);
		e->accept();
	};

	const auto processDragEvents = [=](not_null<QEvent*> event) {
		switch (event->type()) {
		case QEvent::DragEnter:
			dragEnterEvent(static_cast<QDragEnterEvent*>(event.get()));
			return true;
		case QEvent::DragLeave:
			reset();
			return true;
		case QEvent::Drop:
			dropEvent(static_cast<QDropEvent*>(event.get()));
			return true;
		}
		return false;
	};

	container->events(
	) | rpl::filter([=](not_null<QEvent*> event) {
		return ranges::contains(kDragAreaEvents, event->type());
	}) | rpl::on_next([=](not_null<QEvent*> event) {
		const auto type = event->type();
		if (processDragEvents(event)) {
			return;
		} else if (type == QEvent::Leave
			|| type == QEvent::MouseButtonRelease) {
			reset();
		}
	}, lifetime);

	base::install_event_filter(area, [=](not_null<QEvent*> event) {
		processDragEvents(event);
		return base::EventFilterResult::Continue;
	});

	area->setDroppedCallback([=](const QMimeData *data) {
		if (const auto local = DetectProxyLink(data); !local.isEmpty()) {
			connectProxy(local);
		}
	});
}

int DragArea::MinimalHeight() {
	return st::dragHeight + 2 * std::max(
		st::dragPadding.top(),
		st::dragSubfont->height + st::dragPadding.bottom());
}

DragArea::DragArea(QWidget *parent) : Ui::RpWidget(parent) {
	setMouseTracking(true);
	setAcceptDrops(true);
}

bool DragArea::overlaps(const QRect &globalRect) {
	if (isHidden() || _a_opacity.animating()) {
		return false;
	}

	const auto inner = rect() - st::dragPadding;
	const auto testRect = QRect(
		mapFromGlobal(globalRect.topLeft()),
		globalRect.size());
	const auto h = QMargins(st::boxRadius, 0, st::boxRadius, 0);
	const auto v = QMargins(0, st::boxRadius, 0, st::boxRadius);
	return inner.marginsRemoved(h).contains(testRect)
		|| inner.marginsRemoved(v).contains(testRect);
}


void DragArea::mouseMoveEvent(QMouseEvent *e) {
	if (_hiding) {
		return;
	}

	setIn((rect() - st::dragPadding).contains(e->pos()));
}

void DragArea::dragMoveEvent(QDragMoveEvent *e) {
	setIn((rect() - st::dragPadding).contains(e->pos()));
	e->setDropAction(_in ? Qt::CopyAction : Qt::IgnoreAction);
	e->accept();
}

void DragArea::setIn(bool in) {
	if (_in != in) {
		_in = in;
		_a_in.start(
			[=] { update(); },
			_in ? 0. : 1.,
			_in ? 1. : 0.,
			st::boxDuration);
	}
}

void DragArea::setText(const QString &text, const QString &subtext) {
	_text = text;
	_subtext = subtext;
	update();
}

void DragArea::setIcon(const style::icon *icon) {
	_icon = icon;
	update();
}

void DragArea::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto opacity = _a_opacity.value(_hiding ? 0. : 1.);
	if (!_a_opacity.animating() && _hiding) {
		return;
	}
	p.setOpacity(opacity);
	const auto inner = rect() - st::dragPadding;

	if (!_cache.isNull()) {
		Ui::DrawPixmapLeft(
			p,
			inner.x() - st::boxRoundShadow.extend.left(),
			inner.y() - st::boxRoundShadow.extend.top(),
			width(),
			_cache);
		return;
	}

	Ui::Shadow::paint(p, inner, width(), st::boxRoundShadow);
	Ui::FillRoundRect(p, inner, st::boxBg, Ui::BoxCorners);

	const auto color = anim::color(
		st::dragColor,
		st::dragDropColor,
		_a_in.value(_in ? 1. : 0.));
	p.setPen(color);

	const auto icon = (_icon
		&& (height() >= MinimalHeight() + _icon->height() + st::dragIconSkip))
		? _icon
		: nullptr;
	const auto shift = icon ? ((icon->height() + st::dragIconSkip) / 2) : 0;
	const auto textTop = (height() - st::dragHeight) / 2 + shift;
	if (icon) {
		icon->paint(
			p,
			(width() - icon->width()) / 2,
			textTop - st::dragIconSkip - icon->height(),
			width(),
			color);
	}

	p.setFont(st::dragFont);
	const auto rText = QRect(
		0,
		textTop,
		width(),
		st::dragFont->height);
	p.drawText(rText, _text, QTextOption(style::al_top));

	p.setFont(st::dragSubfont);
	const auto rSubtext = QRect(
		0,
		textTop + st::dragHeight - st::dragSubfont->height,
		width(),
		st::dragSubfont->height * 2);
	p.drawText(rSubtext, _subtext, QTextOption(style::al_top));
}

void DragArea::dragEnterEvent(QDragEnterEvent *e) {
	e->setDropAction(Qt::IgnoreAction);
	e->accept();
}

void DragArea::dragLeaveEvent(QDragLeaveEvent *e) {
	setIn(false);
}

void DragArea::dropEvent(QDropEvent *e) {
	const auto &callback = (_archiveDropped && _archiveDroppedCallback)
		? _archiveDroppedCallback
		: _droppedCallback;
	if (e->isAccepted() && callback) {
		callback(e->mimeData());
	}
}

void DragArea::otherEnter() {
	showStart();
}

void DragArea::otherLeave() {
	hideStart();
}

void DragArea::hideFast() {
	_a_opacity.stop();
	hide();
}

void DragArea::hideStart() {
	if (_hiding || isHidden()) {
		return;
	}
	if (_cache.isNull()) {
		_cache = Ui::GrabWidget(
			this,
			rect() - st::dragPadding + st::boxRoundShadow.extend);
	}
	_hiding = true;
	setIn(false);
	_a_opacity.start(
		[=] { opacityAnimationCallback(); },
		1.,
		0.,
		st::boxDuration);
}

void DragArea::hideFinish() {
	hide();
	_in = false;
	_a_in.stop();
}

void DragArea::showStart() {
	if (!_hiding && !isHidden()) {
		return;
	}
	_hiding = false;
	if (_cache.isNull()) {
		_cache = Ui::GrabWidget(
			this,
			rect() - st::dragPadding + st::boxRoundShadow.extend);
	}
	show();
	_a_opacity.start(
		[=] { opacityAnimationCallback(); },
		0.,
		1.,
		st::boxDuration);
}

void DragArea::opacityAnimationCallback() {
	update();
	if (!_a_opacity.animating()) {
		_cache = QPixmap();
		if (_hiding) {
			hideFinish();
		}
	}
}
