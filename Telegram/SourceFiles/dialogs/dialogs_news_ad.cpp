/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "dialogs/dialogs_news_ad.h"

#include "data/data_document.h"
#include "data/data_session.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_sponsored.h"
#include "ui/text/text_options.h"
#include "ui/widgets/menu/menu_add_action_callback.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/popup_menu.h"
#include "ui/basic_click_handlers.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/empty_userpic.h"
#include "ui/painter.h"
#include "window/window_session_controller.h"

#include "styles/style_basic.h"
#include "styles/style_dialogs.h"

namespace Dialogs {

NewsAd::NewsAd(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	Data::SponsoredMessage ad)
: RippleButton(parent, st::dialogsRipple)
, _session(&controller->session())
, _controller(controller)
, _ad(std::move(ad))
, _pill(Ui::CreateChild<Ui::RoundButton>(
	this,
	tr::lng_search_sponsored_button(),
	st::defaultTableSmallButton))
, _text(0) {
	setAttribute(Qt::WA_OpaquePaintEvent);
	setAccessibleName(_ad.from.title);
	setAcceptBoth();

	const auto &from = _ad.from;
	const auto owner = &_session->data();
	if (from.photoId) {
		_userpic = Ui::MakePhotoThumbnail(
			owner->photo(from.photoId),
			FullMsgId(),
			true);
	} else {
		_emptyUserpic = std::make_unique<Ui::EmptyUserpic>(
			Ui::EmptyUserpic::UserpicColor(from.colorIndex),
			from.title);
	}
	if (from.mediaDocumentId) {
		const auto document = owner->document(from.mediaDocumentId);
		_media = Ui::MakeDocumentThumbnailCenterCrop(document, FullMsgId());
		_preview = {
			.document = document.get(),
			.duration = !document->isAnimation(),
		};
	} else if (from.mediaPhotoId) {
		const auto photo = owner->photo(from.mediaPhotoId);
		_media = Ui::MakePhotoThumbnailCenterCrop(photo, FullMsgId());
		_preview = { .photo = photo.get() };
	}
	_name.setText(st::semiboldTextStyle, from.title, Ui::NameTextOptions());
	prepareText();

	addClickHandler([=](Qt::MouseButton button) {
		if (button == Qt::LeftButton) {
			openLink();
		} else if (button == Qt::RightButton) {
			showMenu();
		}
	});
	_pill->setAcceptBoth();
	_pill->addClickHandler([=](Qt::MouseButton button) {
		if (button == Qt::LeftButton || button == Qt::RightButton) {
			showMenu();
		}
	});
	_pill->naturalWidthValue(
	) | rpl::skip(1) | rpl::on_next([=] {
		updateHeader(width());
		update();
	}, lifetime());
}

NewsAd::~NewsAd() = default;

void NewsAd::setController(Window::SessionController *controller) {
	_controller = controller;
	_menu = nullptr;
	clearState();
	_pill->clearState();
}

void NewsAd::setExpanded(bool expanded) {
	if (_expanded == expanded) {
		return;
	}
	_expanded = expanded;
	_layoutWidth = 0;
	finishAnimating();
	_loading.destroy();
	_lineCache = QImage();
	if (_heavy) {
		subscribeToImages([=] { update(); });
	}
	prepareText();
	update();
}

bool NewsAd::expanded() const {
	return _expanded;
}

void NewsAd::setSeparator(bool separator) {
	if (_separator == separator) {
		return;
	}
	_separator = separator;
	update();
}

void NewsAd::markViewed() {
	if (_viewed) {
		return;
	}
	_viewed = true;
	_session->sponsoredMessages().view(_ad.randomId);
}

void NewsAd::unloadHeavyPart() {
	if (!base::take(_heavy)) {
		return;
	}
	if (_userpic) {
		_userpic = _userpic->clone();
	}
	if (_media) {
		_media = _media->clone();
	}
	_photoMedia = nullptr;
	_documentMedia = nullptr;
	_loading.destroy();
	_lineCache = QImage();
	_text.unloadPersistentAnimation();
}

rpl::producer<> NewsAd::removeRequests() const {
	return _removeRequests.events();
}

int NewsAd::resizeGetHeight(int newWidth) {
	const auto metrics = Ui::CountNewsRowMetrics();
	if (newWidth > 0 && _layoutWidth == newWidth && _metrics == metrics) {
		return _expanded ? _expandedLayout.height : _layout.height;
	}
	_metrics = metrics;
	if (_expanded) {
		_expandedLayout = Ui::CountNewsExpandedLayout(
			_text,
			_metrics,
			newWidth,
			_preview);
	} else {
		_layout = Ui::CountNewsShortLayout(
			_text,
			_metrics,
			newWidth,
			(_media != nullptr));
	}
	_layoutWidth = newWidth;
	updateHeader(newWidth);
	return _expanded ? _expandedLayout.height : _layout.height;
}

void NewsAd::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);

	const auto clip = e->rect();
	const auto over = isOver();
	p.fillRect(clip, over ? st::dialogsBgOver : st::dialogsBg);
	paintRipple(p, 0, 0);

	const auto &padding = st::newsRowPadding;
	if (_separator) {
		Ui::PaintNewsSeparator(
			p,
			_expanded ? st::defaultDialogRow.nameLeft : padding.left(),
			height(),
			width());
	}
	if (!_heavy) {
		_heavy = true;
		subscribeToImages([=] { update(); });
	}
	const auto size = _expanded
		? _expandedLayout.userpic.width()
		: _metrics.userpic;
	const auto userpic = _expanded
		? style::rtlrect(_expandedLayout.userpic, width())
		: style::rtlrect(
			padding.left(),
			padding.top() + (_metrics.header - size) / 2,
			size,
			size,
			width());
	if (_userpic) {
		p.drawImage(userpic.topLeft(), _userpic->image(size));
	} else {
		p.translate(userpic.topLeft());
		_emptyUserpic->paintCircle(p, 0, 0, size, size);
		p.translate(-userpic.topLeft());
	}
	if (_header.nameWidth > 0) {
		const auto nameHeight = st::semiboldFont->height;
		const auto name = style::rtlrect(
			_header.nameLeft,
			padding.top() + (_metrics.header - nameHeight) / 2,
			_header.nameWidth,
			nameHeight,
			width());
		p.setPen(over ? st::dialogsNameFgOver : st::dialogsNameFg);
		_name.draw(p, {
			.position = name.topLeft(),
			.availableWidth = _header.nameWidth,
			.elisionLines = 1,
		});
	}
	const auto now = crl::now();
	const auto paused = _controller->isGifPausedAtLeastFor(
		Window::GifPauseReason::Any);
	if (_expanded) {
		Ui::PaintNewsExpandedText(p, _text, _expandedLayout.text, {
			.chatStyle = _controller->chatStyle(),
			.now = now,
			.clip = clip,
			.width = width(),
			.colorIndex = _ad.from.colorIndex,
			.paused = paused,
		});
		validateLoading(Ui::PaintNewsExpandedPreview(
			p,
			_preview,
			_photoMedia,
			_documentMedia,
			_expandedLayout,
			_metrics,
			width(),
			clip));
		return;
	}
	Ui::PaintNewsShortText(p, _text, _metrics, _layout, _direction, {
		.lineCache = &_lineCache,
		.now = now,
		.width = width(),
		.paused = paused,
	});
	if (_media) {
		Ui::PaintNewsShortPreview(
			p,
			_metrics,
			width(),
			_media->image(_metrics.thumb),
			_preview.duration ? _preview.document : nullptr);
	}
}

QPoint NewsAd::prepareRippleStartPosition() const {
	return _expanded
		? DisabledRippleStartPosition()
		: RippleButton::prepareRippleStartPosition();
}

void NewsAd::prepareText() {
	if (!_expanded) {
		_direction = Ui::SetNewsShortText(
			_text,
			Ui::NewsPreviewText(_ad.textWithEntities),
			[=] { update(); });
		return;
	}
	Ui::SetNewsExpandedText(
		_text,
		Ui::NewsExpandedText(&_session->data(), _ad.textWithEntities),
		_session,
		[=] { update(); });
}

void NewsAd::updateHeader(int outerWidth) {
	const auto pill = _pill->width();
	_header = Ui::CountNewsLabelHeader(
		_metrics,
		_expanded ? _expandedLayout.text.width() : _layout.column,
		_name.maxWidth(),
		pill,
		_expanded);
	_pill->setVisible(_header.labelLeft + pill <= _header.right);
	_pill->moveToLeft(
		_header.labelLeft,
		st::newsRowPadding.top() + (_metrics.header - _pill->height()) / 2,
		outerWidth);
}

void NewsAd::subscribeToImages(Fn<void()> callback) {
	if (_userpic) {
		_userpic->subscribeToUpdates(callback);
	}
	if (_media && !_expanded) {
		_media->subscribeToUpdates(callback);
	}
}

void NewsAd::validateLoading(bool loading) {
	if (!loading) {
		_loading.destroy();
	} else if (!_loading) {
		_session->downloaderTaskFinished(
		) | rpl::on_next([=] {
			update();
		}, _loading);
	}
}

void NewsAd::openLink() {
	const auto link = _ad.link;
	_session->sponsoredMessages().clicked(
		_ad.randomId,
		false,
		false);
	UrlClickHandler::Open(link);
}

void NewsAd::showMenu() {
	_menu = base::make_unique_q<Ui::PopupMenu>(this, st::popupMenuWithIcons);
	auto &sponsored = _session->sponsoredMessages();
	Menu::FillSponsored(
		Ui::Menu::CreateAddActionCallback(_menu),
		_controller->uiShow(),
		Menu::SponsoredPhrases::News,
		sponsored.lookupDetails(_ad),
		sponsored.createReportCallback(
			_ad.randomId,
			crl::guard(this, [=] { _removeRequests.fire({}); }),
			true));
	_menu->popup(QCursor::pos());
}

} // namespace Dialogs
