/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/controls/history_view_compose_media_edit_manager.h"

#include "api/api_album_order.h"
#include "boxes/album_order_box.h"
#include "chat_helpers/compose/compose_show.h"
#include "chat_helpers/gif_picker_panel.h"
#include "chat_helpers/tabbed_panel.h"
#include "data/data_chat_participant_status.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_session.h"
#include "history/view/history_view_message.h"
#include "history/history.h"
#include "history/history_item.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "menu/menu_send.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/dropdown_menu.h"
#include "ui/widgets/popup_menu.h"
#include "ui/painter.h"

#include "styles/style_basic.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_menu_icons.h"

namespace HistoryView {

MediaEditManager::MediaEditManager()
: _coverUploader([=] { _updateRequests.fire({}); }) {
}

void MediaEditManager::setViewLookup(
		Fn<Element*(const HistoryItem*)> lookup) {
	_lookupView = std::move(lookup);
}

void MediaEditManager::start(
		not_null<HistoryItem*> item,
		std::optional<bool> spoilered,
		std::optional<bool> invertCaption) {
	const auto media = item->media();
	if (!media) {
		cancel();
		return;
	}
	if (_item != item) {
		_gifPanel = nullptr;
		_hoverMenu = nullptr;
		_albumOrder = nullptr;
		_replacementGif = nullptr;
	}
	resetCover();
	_item = item;
	_spoilered = spoilered.value_or(media->hasSpoiler());
	_invertCaption = invertCaption.value_or(item->invertMedia());
	_lifetime = item->history()->owner().itemRemoved(
	) | rpl::on_next([=](not_null<const HistoryItem*> removed) {
		if (removed == _item) {
			cancel();
		}
	});
	if (CanEditVideoCover(item) && media->videoCover()) {
		// Prefetch the video's own thumbnail, it was never loaded
		// if the video was always displayed with a cover, and it
		// becomes visible as soon as the cover is removed.
		media->document()->loadThumbnail(item->fullId());
	}
}

void MediaEditManager::apply(
		SendMenu::Action action,
		std::shared_ptr<ChatHelpers::Show> show) {
	using Type = SendMenu::Action::Type;
	if (action.type == Type::CaptionUp) {
		_invertCaption = true;
	} else if (action.type == Type::CaptionDown) {
		_invertCaption = false;
	} else if (action.type == Type::SpoilerOn) {
		_spoilered = true;
	} else if (action.type == Type::SpoilerOff) {
		_spoilered = false;
	} else if (action.type == Type::EditCover) {
		editVideoCover(std::move(show), action.coverSource);
		return;
	} else if (action.type == Type::RemoveCover) {
		removeVideoCover();
		return;
	}
	_updateRequests.fire({});
}

void MediaEditManager::cancel() {
	_gifPanel = nullptr;
	resetCover();
	_menu = nullptr;
	_hoverMenu = nullptr;
	_albumOrder = nullptr;
	_item = nullptr;
	_replacementGif = nullptr;
	_spoilered = false;
	_invertCaption = false;
	_lifetime.destroy();
}

void MediaEditManager::showMenu(
		not_null<Ui::RpWidget*> parent,
		bool hasCaptionText,
		std::shared_ptr<ChatHelpers::Show> show) {
	_hoverMenu = nullptr;
	_menu = base::make_unique_q<Ui::PopupMenu>(
		parent,
		st::popupMenuWithIcons);
	fillMenu(_menu.get(), hasCaptionText, std::move(show));
	if (!_menu->empty()) {
		_menu->popup(QCursor::pos());
	}
}

void MediaEditManager::setupReplaceHover(
		not_null<Ui::RpWidget*> button,
		not_null<QWidget*> panelsParent,
		Fn<bool()> hasCaptionText,
		std::shared_ptr<ChatHelpers::Show> show) {
	_hoverLifetime.destroy();
	_gifPanel = nullptr;
	_replaceButton = button.get();
	_panelsParent = panelsParent.get();
	button->events() | rpl::on_next([=](not_null<QEvent*> event) {
		if (event->type() == QEvent::Hide) {
			_gifPanel = nullptr;
		}
		if (event->type() == QEvent::Enter) {
			if (ChatHelpers::ShowPanelOnClick() || _gifPanel) {
				return;
			}
			if (_hoverMenu && _hoverMenu->isVisible()) {
				_hoverMenu->otherEnter();
				return;
			}
			_hoverMenu = base::make_unique_q<Ui::DropdownMenu>(
				panelsParent,
				st::dropdownMenuWithIcons);
			fillMenu(nullptr, hasCaptionText(), show);
			if (!_hoverMenu->empty()) {
				const auto anchor = panelsParent->mapFromGlobal(
					button->mapToGlobal(QPoint()));
				_hoverMenu->setOrigin(Ui::PanelAnimation::Origin::BottomLeft);
				_hoverMenu->otherEnter();
				const auto left = st::rtl()
					? anchor.x() + button->width() - _hoverMenu->width()
					: anchor.x();
				const auto maxLeft = panelsParent->width()
					- _hoverMenu->width();
				_hoverMenu->move(
					std::clamp(left, 0, std::max(0, maxLeft)),
					std::max(0, anchor.y() - _hoverMenu->height()));
				_hoverMenu->raise();
			}
		} else if (_hoverMenu) {
			if (event->type() == QEvent::Leave) {
				_hoverMenu->otherLeave();
			} else if (event->type() == QEvent::Hide
				|| event->type() == QEvent::MouseButtonPress) {
				_hoverMenu->hideFast();
			}
		}
	}, _hoverLifetime);
}

void MediaEditManager::fillMenu(
		Ui::PopupMenu *popup,
		bool hasCaptionText,
		std::shared_ptr<ChatHelpers::Show> show) {
	const auto media = _item ? _item->media() : nullptr;
	if (!media || media->webpage()) {
		return;
	}
	const auto menu = popup ? popup->menu() : _hoverMenu->menu();
	const auto callback = [=](SendMenu::Action action, const auto &) {
		apply(action, show);
	};
	if (show
		&& _replaceButton
		&& !_item->groupId()
		&& _item->allowsEditMedia()
		&& Data::CanSend(
			_item->history()->peer,
			ChatRestriction::SendGifs,
			false)) {
		menu->addAction(
			tr::lng_attach_replace_gif(tr::now),
			[=] { chooseGif(show); },
			&st::menuIconGif);
	}
	if (show && Api::CanReorderAlbum(_item)) {
		const auto reorder = [=] {
			if (!_item) {
				return;
			}
			if (!_albumOrder || _albumOrder->stale) {
				_albumOrder = Api::CaptureAlbumOrder(_item);
			}
			if (_albumOrder) {
				const auto leader = _item->history()->owner().message(
					_albumOrder->slots.front());
				const auto source = (_lookupView && leader)
					? dynamic_cast<Message*>(_lookupView(leader))
					: nullptr;
				const auto alignRight = source
					? source->hasRightLayout()
					: (_item->out() && !_item->isPost());
				const auto rounding = source
					? std::optional(source->countBubbleRounding())
					: std::nullopt;
				show->show(
					Box(
						AlbumOrderBox,
						_albumOrder,
						show,
						alignRight,
						rounding));
			}
		};
		menu->addAction(
			tr::lng_gift_collection_reorder(tr::now),
			reorder,
			&st::menuIconReorder);
	}
	SendMenu::FillMediaEditActions(
		menu,
		popup,
		st::defaultComposeIcons,
		sendMenuDetails(hasCaptionText),
		callback);
}

void MediaEditManager::chooseGif(std::shared_ptr<ChatHelpers::Show> show) {
	if (!_item || !_replaceButton || !_panelsParent) {
		return;
	}
	if (_hoverMenu) {
		_hoverMenu->hideFast();
	}
	_gifPanel = ChatHelpers::ShowGifPickerPanel(
		_panelsParent.data(),
		_replaceButton.data(),
		std::move(show),
		_item->history()->peer,
		[=](not_null<DocumentData*> document) {
			resetCover();
			_replacementGif = document;
			_updateRequests.fire({});
		});
}

Image *MediaEditManager::mediaPreview() {
	if (const auto picked = _coverUploader.preview()) {
		return picked;
	}
	if (const auto media = _item ? _item->media() : nullptr) {
		if (const auto photo = _replacementGif ? nullptr : media->photo()) {
			return photo->getReplyPreview(
				_item->fullId(),
				_item->history()->peer,
				_spoilered);
		}
		const auto document = _replacementGif
			? _replacementGif
			: media->document();
		if (document) {
			const auto cover = (_replacementGif || _coverCleared)
				? nullptr
				: media->videoCover();
			if (cover) {
				return cover->getReplyPreview(
					_item->fullId(),
					_item->history()->peer,
					_spoilered);
			}
			const auto result = document->getReplyPreview(
				(_replacementGif
					? document->stickerOrGifOrigin()
					: Data::FileOrigin(_item->fullId())),
				_item->history()->peer,
				_spoilered,
				_coverCleared);
			if (document->replyPreviewLoaded(_spoilered)) {
				_previewLifetime.destroy();
			} else if ((_replacementGif || _coverCleared)
				&& !_previewLifetime) {
				_item->history()->session().downloaderTaskFinished(
				) | rpl::on_next([=] {
					_updateRequests.fire({});
				}, _previewLifetime);
			}
			return result;
		}
	}
	return nullptr;
}

void MediaEditManager::PaintPreviewHover(
		QPainter &p,
		QRect rect,
		float64 opacity) {
	if (opacity <= 0.) {
		return;
	}
	const auto radius = st::roundRadiusSmall;
	auto shape = QPainterPath();
	shape.addRoundedRect(rect, radius, radius);
	auto hq = PainterHighQualityEnabler(p);
	p.setOpacity(opacity);
	p.fillPath(shape, st::historyEditMediaBg);
	st::historyEditMedia.paintInCenter(p, rect);
	p.setOpacity(1.);
}

void MediaEditManager::paintCoverUpload(QPainter &p, QRect to) {
	_coverUploader.paintUploading(p, to);
}

Api::MediaEdit MediaEditManager::mediaEdit() {
	return {
		.spoilered = _spoilered,
		.videoCover = videoCover(),
		.albumOrder = _albumOrder,
		.replacementGif = _replacementGif,
	};
}

bool MediaEditManager::hasReplacementGif() const {
	return _replacementGif != nullptr;
}

bool MediaEditManager::spoilered() const {
	return _spoilered;
}

bool MediaEditManager::invertCaption() const {
	return _invertCaption;
}

Api::VideoCoverEdit MediaEditManager::videoCover() {
	const auto photo = _coverUploader.photo();
	const auto weak = base::make_weak(&_coverUploader);
	return {
		.photo = photo,
		.cleared = _coverCleared && !photo,
		.refresh = [weak, photo](Fn<void(PhotoData*)> done) {
			const auto strong = weak.get();
			if (strong && strong->photo() == photo) {
				strong->reupload(std::move(done));
			} else {
				done(nullptr);
			}
		},
	};
}

bool MediaEditManager::videoCoverUploading() const {
	return _coverUploader.uploading();
}

SendMenu::Details MediaEditManager::sendMenuDetails(
		bool hasCaptionText) const {
	const auto media = _item ? _item->media() : nullptr;
	if (!media) {
		return {};
	}
	const auto editingMedia = media->allowsEditMedia();
	const auto editPhoto = editingMedia ? media->photo() : nullptr;
	const auto editDocument = editingMedia ? media->document() : nullptr;
	const auto canSaveSpoiler = _replacementGif || CanBeSpoilered(_item);
	const auto canMoveCaption = media->allowsEditCaption()
		&& hasCaptionText
		&& (_replacementGif
			|| editPhoto
			|| (editDocument
				&& (editDocument->isVideoFile() || editDocument->isGifv())));
	const auto canEditCover = !_replacementGif && CanEditVideoCover(_item);
	const auto hasCover = (_coverUploader.photo() != nullptr)
		|| _coverUploader.uploading()
		|| (media->videoCover() && !_coverCleared);
	return {
		.spoiler = (!canSaveSpoiler
			? SendMenu::SpoilerState::None
			: _spoilered
			? SendMenu::SpoilerState::Enabled
			: SendMenu::SpoilerState::Possible),
		.caption = (!canMoveCaption
			? SendMenu::CaptionState::None
			: _invertCaption
			? SendMenu::CaptionState::Above
			: SendMenu::CaptionState::Below),
		.cover = (!canEditCover
			? SendMenu::CoverState::None
			: hasCover
			? SendMenu::CoverState::Has
			: SendMenu::CoverState::Add),
	};
}

rpl::producer<> MediaEditManager::updateRequests() const {
	return _updateRequests.events();
}

bool MediaEditManager::CanBeSpoilered(not_null<HistoryItem*> item) {
	const auto media = item ? item->media() : nullptr;
	const auto editingMedia = media && media->allowsEditMedia();
	const auto editPhoto = editingMedia ? media->photo() : nullptr;
	const auto editDocument = editingMedia ? media->document() : nullptr;
	return (editPhoto && !editPhoto->isNull())
		|| (editDocument
			&& (editDocument->isVideoFile() || editDocument->isGifv()));
}

bool MediaEditManager::CanEditVideoCover(not_null<HistoryItem*> item) {
	const auto media = item->media();
	const auto document = (media && media->allowsEditMedia())
		? media->document()
		: nullptr;
	const auto peer = item->history()->peer;
	return document
		&& document->isVideoFile()
		&& !document->dimensions.isEmpty()
		&& (peer->isBroadcast()
			|| peer->isMegagroup()
			|| peer->isChat()
			|| peer->isSelf()
			|| peer->isBot());
}

void MediaEditManager::editVideoCover(
		std::shared_ptr<ChatHelpers::Show> show,
		Editor::CoverSource source) {
	if (!_item || !show || !CanEditVideoCover(_item)) {
		return;
	}
	_coverUploader.choose(_item, std::move(show), source);
}

void MediaEditManager::removeVideoCover() {
	_coverUploader.reset();
	const auto item = _item;
	const auto media = item ? item->media() : nullptr;
	_coverCleared = media && (media->videoCover() != nullptr);
	if (_coverCleared) {
		media->document()->loadThumbnail(item->fullId());
	}
	_updateRequests.fire({});
}

void MediaEditManager::resetCover() {
	_coverUploader.reset();
	_coverCleared = false;
	_previewLifetime.destroy();
}

} // namespace HistoryView
