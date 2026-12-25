/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/edit_caption_box.h"

#include "api/api_editing.h"
#include "api/api_text_entities.h"
#include "apiwrap.h"
#include "base/event_filter.h"
#include "boxes/message_video_edit.h"
#include "boxes/premium_limits_box.h"
#include "boxes/premium_preview_box.h"
#include "boxes/send_files_box.h"
#include "chat_helpers/emoji_suggestions_widget.h"
#include "chat_helpers/field_autocomplete.h"
#include "chat_helpers/message_field.h"
#include "chat_helpers/tabbed_panel.h"
#include "chat_helpers/tabbed_selector.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "core/mime_type.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/stickers/data_stickers.h"
#include "data/data_document.h"
#include "data/data_photo_media.h"
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "editor/video/video_editor_layer.h"
#include "editor/editor_layer_widget.h"
#include "editor/photo_editor.h"
#include "editor/photo_editor_layer_widget.h"
#include "history/view/controls/history_view_compose_ai_button.h"
#include "history/history.h"
#include "history/history_drag_area.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwidget.h" // controller->content() -> QWidget*
#include "menu/menu_checked_action.h"
#include "menu/menu_send.h"
#include "storage/localimageloader.h" // SendMediaType
#include "storage/storage_media_prepare.h"
#include "ui/chat/attach/attach_item_single_file_preview.h"
#include "ui/chat/attach/attach_item_single_media_preview.h"
#include "ui/chat/attach/attach_single_file_preview.h"
#include "ui/chat/attach/attach_single_media_preview.h"
#include "ui/controls/compose_ai_button_factory.h"
#include "ui/controls/emoji_button.h"
#include "ui/effects/scroll_content_shadow.h"
#include "ui/image/image.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

#include <QtCore/QMimeData>

namespace {

constexpr auto kChangesDebounceTimeout = crl::time(1000);

[[nodiscard]] Ui::PreparedList ListFromMimeData(
		not_null<const QMimeData*> data,
		bool premium) {
	using Error = Ui::PreparedList::Error;
	const auto list = Core::ReadMimeUrls(data);
	auto result = !list.isEmpty()
		? Storage::PrepareMediaList(
			list.mid(0, 1), // When we edit media, we need only 1 file.
			st::sendMediaPreviewSize,
			premium)
		: Ui::PreparedList(Error::EmptyFile, QString());
	if (result.error == Error::None) {
		return result;
	} else if (auto read = Core::ReadMimeImage(data)) {
		return Storage::PrepareMediaFromImage(
			std::move(read.image),
			std::move(read.content),
			st::sendMediaPreviewSize);
	}
	return result;
}

[[nodiscard]] Ui::AlbumType ComputeAlbumType(not_null<HistoryItem*> item) {
	if (item->groupId().empty()) {
		return Ui::AlbumType();
	}
	const auto media = item->media();

	if (media->photo()) {
		return Ui::AlbumType::PhotoVideo;
	} else if (const auto document = media->document()) {
		if (document->isVideoFile()) {
			return Ui::AlbumType::PhotoVideo;
		} else if (document->isSong()) {
			return Ui::AlbumType::Music;
		} else {
			return Ui::AlbumType::File;
		}
	}
	return Ui::AlbumType();
}

[[nodiscard]] bool CanToggleCompressed(Ui::AlbumType type) {
	return (type == Ui::AlbumType::None);
}

[[nodiscard]] bool AlbumTypeCompressed(Ui::AlbumType type) {
	return (type == Ui::AlbumType::None)
		|| (type == Ui::AlbumType::PhotoVideo);
}

void ChooseReplacement(
		not_null<Window::SessionController*> controller,
		Ui::AlbumType type,
		Fn<void(Ui::PreparedList&&)> chosen) {
	const auto weak = base::make_weak(controller);
	const auto callback = [=](FileDialog::OpenResult &&result) {
		const auto strong = weak.get();
		if (!strong) {
			return;
		}
		const auto showError = [=](tr::phrase<> t) {
			if (const auto strong = weak.get()) {
				strong->showToast(t(tr::now));
			}
		};

		const auto checkResult = [=](const Ui::PreparedList &list) {
			if (list.files.size() != 1) {
				return false;
			}
			const auto &file = list.files.front();
			const auto mime = file.information->filemime;
			if (Core::IsMimeSticker(mime)) {
				showError(tr::lng_edit_media_invalid_file);
				return false;
			} else if (type != Ui::AlbumType::None
				&& !file.canBeInAlbumType(type)) {
				showError(tr::lng_edit_media_album_error);
				return false;
			}
			return true;
		};
		const auto premium = strong->session().premium();
		auto list = Storage::PreparedFileFromFilesDialog(
			std::move(result),
			checkResult,
			showError,
			st::sendMediaPreviewSize,
			premium);

		if (list) {
			chosen(std::move(*list));
		}
	};

	const auto filters = (type == Ui::AlbumType::PhotoVideo)
		? FileDialog::PhotoVideoFilesFilter()
		: FileDialog::AllFilesFilter();
	FileDialog::GetOpenPath(
		controller->content().get(),
		tr::lng_choose_file(tr::now),
		filters,
		crl::guard(controller, callback));
}

void EditPhotoImage(
		not_null<Window::SessionController*> controller,
		std::shared_ptr<Data::PhotoMedia> media,
		bool spoilered,
		int sideLimit,
		Fn<void(Ui::PreparedList)> done) {
	const auto large = media
		? media->image(Data::PhotoSize::Large)
		: nullptr;
	const auto parent = controller->content();
	const auto previewWidth = st::sendMediaPreviewSize;
	auto callback = [=](const Editor::PhotoModifications &mods) {
		if (!mods) {
			return;
		}
		const auto large = media->image(Data::PhotoSize::Large);
		if (!large) {
			return;
		}
		auto copy = large->original();
		auto list = Storage::PrepareMediaFromImage(
			std::move(copy),
			QByteArray(),
			previewWidth);

		using ImageInfo = Ui::PreparedFileInformation::Image;
		auto &file = list.files.front();
		file.spoiler = spoilered;
		const auto image = std::get_if<ImageInfo>(&file.information->media);

		image->modifications = mods;
		Storage::UpdateImageDetails(file, previewWidth, sideLimit);
		done(std::move(list));
	};
	if (!large) {
		return;
	}
	const auto fileImage = std::make_shared<Image>(*large);
	auto editor = base::make_unique_q<Editor::PhotoEditor>(
		parent,
		&controller->window(),
		fileImage,
		Editor::PhotoModifications());
	const auto raw = editor.get();
	auto layer = std::make_unique<Editor::LayerWidget>(
		parent,
		std::move(editor));
	Editor::InitEditorLayer(layer.get(), raw, std::move(callback));
	controller->showLayer(std::move(layer), Ui::LayerOption::KeepOther);
}

} // namespace

EditCaptionBox::EditCaptionBox(
	QWidget*,
	not_null<Window::SessionController*> controller,
	not_null<HistoryItem*> item,
	TextWithTags &&text,
	SuggestOptions suggest,
	bool spoilered,
	bool invertCaption,
	Ui::PreparedList &&list,
	Fn<void()> saved)
: _controller(controller)
, _historyItem(item)
, _suggest(suggest)
, _isAllowedEditMedia(item->allowsEditMedia())
, _albumType(ComputeAlbumType(item))
, _controls(base::make_unique_q<Ui::VerticalLayout>(this))
, _scroll(base::make_unique_q<Ui::ScrollArea>(this, st::boxScroll))
, _field(base::make_unique_q<Ui::InputField>(
	this,
	st::defaultComposeFiles.caption,
	Ui::InputField::Mode::MultiLine,
	tr::lng_photo_caption()))
, _emojiToggle(base::make_unique_q<Ui::EmojiButton>(
	this,
	st::defaultComposeFiles.emoji))
, _initialText(std::move(text))
, _initialList(std::move(list))
, _saved(std::move(saved)) {
	Expects(!_initialList.files.empty());
	Expects(item->allowsEditMedia());

	_asFile = !AlbumTypeCompressed(_albumType);
	_sendLargePhotos = Core::App().settings().sendFilesWay().sendLargePhotos();

	_mediaEditManager.start(item, spoilered, invertCaption);

	_controller->session().data().itemRemoved(
		_historyItem->fullId()
	) | rpl::on_next([=] {
		closeBox();
	}, lifetime());
}

EditCaptionBox::~EditCaptionBox() = default;

void EditCaptionBox::StartMediaReplace(
		not_null<Window::SessionController*> controller,
		FullMsgId itemId,
		TextWithTags text,
		SuggestOptions suggest,
		bool spoilered,
		bool invertCaption,
		Fn<void()> saved) {
	const auto session = &controller->session();
	const auto item = session->data().message(itemId);
	if (!item) {
		return;
	}
	const auto show = [=](Ui::PreparedList &&list) mutable {
		const auto item = session->data().message(itemId);
		if (!item || !item->allowsEditMedia()) {
			return;
		}
		controller->show(Box<EditCaptionBox>(
			controller,
			item,
			std::move(text),
			suggest,
			spoilered,
			invertCaption,
			std::move(list),
			std::move(saved)));
	};
	ChooseReplacement(
		controller,
		ComputeAlbumType(item),
		crl::guard(controller, show));
}

void EditCaptionBox::StartMediaReplace(
		not_null<Window::SessionController*> controller,
		FullMsgId itemId,
		Ui::PreparedList &&list,
		TextWithTags text,
		SuggestOptions suggest,
		bool spoilered,
		bool invertCaption,
		Fn<void()> saved) {
	const auto session = &controller->session();
	const auto item = session->data().message(itemId);
	if (!item) {
		return;
	}
	const auto type = ComputeAlbumType(item);
	const auto showError = [=](tr::phrase<> t) {
		controller->showToast(t(tr::now));
	};
	const auto checkResult = [=](const Ui::PreparedList &list) {
		if (list.files.size() != 1) {
			return false;
		}
		const auto &file = list.files.front();
		const auto mime = file.information->filemime;
		if (Core::IsMimeSticker(mime)) {
			showError(tr::lng_edit_media_invalid_file);
			return false;
		} else if (type != Ui::AlbumType::None
			&& !file.canBeInAlbumType(type)) {
			showError(tr::lng_edit_media_album_error);
			return false;
		}
		return true;
	};
	if (list.error != Ui::PreparedList::Error::None) {
		showError(tr::lng_send_media_invalid_files);
	} else if (checkResult(list)) {
		controller->show(Box<EditCaptionBox>(
			controller,
			item,
			std::move(text),
			suggest,
			spoilered,
			invertCaption,
			std::move(list),
			std::move(saved)));
	}
}

void EditCaptionBox::StartMediaEdit(
		not_null<Window::SessionController*> controller,
		std::shared_ptr<Data::PhotoMedia> media,
		FullMsgId itemId,
		TextWithTags text,
		SuggestOptions suggest,
		bool spoilered,
		bool invertCaption,
		Fn<void()> saved) {
	const auto session = &controller->session();
	const auto item = session->data().message(itemId);
	if (!item) {
		return;
	}
	const auto done = crl::guard(
		controller,
		[=](Ui::PreparedList &&list) mutable {
			const auto item = session->data().message(itemId);
			if (!item || !item->allowsEditMedia()) {
				return;
			}
			controller->show(
				Box<EditCaptionBox>(
					controller,
					item,
					std::move(text),
					suggest,
					spoilered,
					invertCaption,
					std::move(list),
					std::move(saved)));
		});
	if (media) {
		EditPhotoImage(
			controller,
			std::move(media),
			spoilered,
			PhotoSideLimit(true),
			done);
	} else {
		EditMessageVideo(controller, itemId, done);
	}
}

void EditCaptionBox::showFinished() {
	if (const auto raw = _autocomplete.get()) {
		InvokeQueued(raw, [=] {
			raw->raise();
		});
	}
}

void EditCaptionBox::prepare() {
	const auto button = addButton(tr::lng_settings_save(), [=] { save(); });
	addButton(tr::lng_cancel(), [=] { closeBox(); });

	const auto details = crl::guard(this, [=] {
		auto result = SendMenu::Details();
		const auto allWithSpoilers = ranges::all_of(
			_preparedList.files,
			&Ui::PreparedFile::spoiler);
		result.spoiler = !_preparedList.hasSpoilerMenu(!_asFile)
			? SendMenu::SpoilerState::None
			: allWithSpoilers
			? SendMenu::SpoilerState::Enabled
			: SendMenu::SpoilerState::Possible;
		const auto canMoveCaption = _preparedList.canMoveCaption(
			false,
			!_asFile
		) && _field && HasSendText(_field);
		result.caption = !canMoveCaption
			? SendMenu::CaptionState::None
			: _mediaEditManager.invertCaption()
			? SendMenu::CaptionState::Above
			: SendMenu::CaptionState::Below;
		result.photoQuality = !hasSendLargePhotosOption()
			? SendMenu::PhotoQualityState::None
			: _sendLargePhotos
			? SendMenu::PhotoQualityState::High
			: SendMenu::PhotoQualityState::Standard;
		return result;
	});
	const auto callback = [=](SendMenu::Action action, const auto &) {
		using Type = SendMenu::ActionType;
		switch (action.type) {
		case Type::PhotoQualityOn: _sendLargePhotos = true; break;
		case Type::PhotoQualityOff: _sendLargePhotos = false; break;
		default: _mediaEditManager.apply(action); break;
		}
		rebuildPreview();
	};
	SendMenu::SetupMenuAndShortcuts(
		button,
		nullptr,
		details,
		crl::guard(this, callback));

	updateBoxSize();

	setupField();
	setupEmojiPanel();
	setInitialText();

	if (!setPreparedList(std::move(_initialList))) {
		crl::on_main(this, [=] { closeBox(); });
		return;
	}
	setupEditEventHandler();
	SetupShadowsToScrollContent(this, _scroll, _contentHeight.events());

	setupControls();
	setupPhotoEditorEventHandler();

	setupDragArea();

	captionResized();
}

void EditCaptionBox::rebuildPreview() {
	const auto gifPaused = [controller = _controller] {
		return controller->isGifPausedAtLeastFor(
			Window::GifPauseReason::Layer);
	};

	applyChanges();

	if (_preparedList.files.empty()) {
		const auto media = _historyItem->media();
		const auto photo = media->photo();
		const auto document = media->document();
		_isPhoto = (photo != nullptr);
		_isVideo = (document != nullptr) && document->isVideoFile();
		if (_isPhoto || _isVideo || document->isAnimation()) {
			const auto media = Ui::CreateChild<Ui::ItemSingleMediaPreview>(
				this,
				st::defaultComposeControls,
				gifPaused,
				_historyItem,
				Ui::AttachControls::Type::EditOnly);
			_photoMedia = media->sharedPhotoMedia();
			_content.reset(media);
		} else {
			_content.reset(Ui::CreateChild<Ui::ItemSingleFilePreview>(
				this,
				st::defaultComposeControls,
				_historyItem,
				Ui::AttachControls::Type::EditOnly));
		}
	} else {
		const auto &file = _preparedList.files.front();
		_isVideo = file.isVideoFile();
		const auto media = Ui::SingleMediaPreview::Create(
			this,
			st::defaultComposeControls,
			gifPaused,
			file,
			Ui::AttachControls::Type::EditOnly);
		_isPhoto = (media && media->isPhoto());
		if (media && !_asFile) {
			media->setSendWay(currentSendWay());
			media->setCanShowHighQualityBadge(file.canUseHighQualityPhoto());
			media->setCanShowAnimatedBadge(false);
			_content.reset(media);
		} else {
			_content.reset(Ui::CreateChild<Ui::SingleFilePreview>(
				this,
				st::defaultComposeControls,
				file,
				Ui::AttachControls::Type::EditOnly));
		}
	}
	Assert(_content != nullptr);

	rpl::combine(
		_content->heightValue(),
		_footerHeight.value(),
		rpl::single(st::boxPhotoPadding.top()),
		rpl::mappers::_1 + rpl::mappers::_2 + rpl::mappers::_3
	) | rpl::on_next([=](int height) {
		setDimensions(
			st::boxWideWidth,
			std::min(st::sendMediaPreviewHeightMax, height),
			true);
	}, _content->lifetime());

	_content->editRequests(
	) | rpl::start_to_stream(_editMediaClicks, _content->lifetime());

	_content->modifyRequests(
	) | rpl::start_to_stream(_photoEditorOpens, _content->lifetime());

	_content->heightValue(
	) | rpl::start_to_stream(_contentHeight, _content->lifetime());

	if (const auto file = dynamic_cast<Ui::AbstractSingleFilePreview*>(
			_content.get())) {
		file->setRenameEnabled(!_preparedList.files.empty());
		file->renameRequests(
		) | rpl::on_next([=] {
			renameCurrentFile();
		}, _content->lifetime());
	}

	base::install_event_filter(_content.get(), [=](not_null<QEvent*> e) {
		if (e->type() == QEvent::ContextMenu) {
			const auto mouse = static_cast<QContextMenuEvent*>(e.get());
			showMenu(mouse->globalPos(), false);
			return base::EventFilterResult::Cancel;
		}
		return base::EventFilterResult::Continue;
	}, _content->lifetime());

	_scroll->setOwnedWidget(
		object_ptr<Ui::RpWidget>::fromRaw(_content.get()));

	_previewRebuilds.fire({});

	captionResized();
}

void EditCaptionBox::setupField() {
	const auto peer = _historyItem->history()->peer;
	const auto allow = [=](not_null<DocumentData*> emoji) {
		return Data::AllowEmojiWithoutPremium(peer, emoji);
	};
	const auto chatStyle = InitMessageFieldHandlers({
		.session = &_controller->session(),
		.show = _controller->uiShow(),
		.field = _field.get(),
		.customEmojiPaused = [=] {
			return _controller->isGifPausedAtLeastFor(
				Window::GifPauseReason::Layer);
		},
		.allowPremiumEmoji = allow,
	});
	setupFieldAutocomplete();
	Ui::Emoji::SuggestionsController::Init(
		getDelegate()->outerContainer(),
		_field,
		&_controller->session(),
		{ .suggestCustomEmoji = true, .allowCustomWithoutPremium = allow });

	_field->setSubmitSettings(
		Core::App().settings().sendSubmitWay());
	_field->setMaxHeight(st::defaultComposeFiles.caption.heightMax);

	_field->submits(
	) | rpl::on_next([=] { save(); }, _field->lifetime());
	_field->cancelled(
	) | rpl::on_next([=] {
		closeBox();
	}, _field->lifetime());
	_field->heightChanges(
	) | rpl::on_next([=] {
		captionResized();
	}, _field->lifetime());
	_field->setMimeDataHook([=](
			not_null<const QMimeData*> data,
			Ui::InputField::MimeAction action) {
		if (action == Ui::InputField::MimeAction::Check) {
			if (!data->hasText() && !_isAllowedEditMedia) {
				return false;
			} else if (Storage::ValidateEditMediaDragData(data, _albumType)) {
				return true;
			}
			return data->hasText();
		} else if (action == Ui::InputField::MimeAction::Insert) {
			return fileFromClipboard(data);
		}
		Unexpected("Action in MimeData hook.");
	});

	_aiButton = Ui::SetupCaptionAiButton({
		.parent = this,
		.field = _field.get(),
		.session = &_controller->session(),
		.show = _controller->uiShow(),
		.chatStyle = chatStyle,
	});
}

void EditCaptionBox::setupFieldAutocomplete() {
	const auto parent = getDelegate()->outerContainer();
	ChatHelpers::InitFieldAutocomplete(_autocomplete, {
		.parent = parent,
		.show = _controller->uiShow(),
		.field = _field.get(),
		.peer = _historyItem->history()->peer,
		.features = [=] {
			auto result = ChatHelpers::ComposeFeatures();
			result.autocompleteCommands = false;
			result.suggestStickersByEmoji = false;
			return result;
		},
	});
	const auto raw = _autocomplete.get();
	const auto scheduled = std::make_shared<bool>();
	const auto recountPostponed = [=] {
		if (*scheduled) {
			return;
		}
		*scheduled = true;
		Ui::PostponeCall(raw, [=] {
			*scheduled = false;

			auto field = Ui::MapFrom(parent, this, _field->geometry());
			_autocomplete->setBoundings(QRect(
				field.x() - _field->x(),
				st::defaultBox.margin.top(),
				width(),
				(field.y()
					+ st::defaultComposeFiles.caption.textMargins.top()
					+ st::defaultComposeFiles.caption.placeholderShift
					+ st::defaultComposeFiles.caption.placeholderFont->height
					- st::defaultBox.margin.top())));
		});
	};
	for (auto w = (QWidget*)_field.get(); w; w = w->parentWidget()) {
		base::install_event_filter(raw, w, [=](not_null<QEvent*> e) {
			if (e->type() == QEvent::Move || e->type() == QEvent::Resize) {
				recountPostponed();
			}
			return base::EventFilterResult::Continue;
		});
		if (w == parent) {
			break;
		}
	}
}

void EditCaptionBox::setInitialText() {
	_field->setTextWithTags(
		_initialText,
		Ui::InputField::HistoryAction::Clear);
	auto cursor = _field->textCursor();
	cursor.movePosition(QTextCursor::End);
	_field->setTextCursor(cursor);

	_checkChangedTimer.setCallback([=] {
		if (_field->getTextWithAppliedMarkdown() == _initialText
			&& _preparedList.files.empty()) {
			setCloseByOutsideClick(true);
		}
	});
	_field->changes(
	) | rpl::on_next([=] {
		_checkChangedTimer.callOnce(kChangesDebounceTimeout);
		setCloseByOutsideClick(false);
	}, _field->lifetime());
}

void EditCaptionBox::setupControls() {
	const auto hint = _controls->add(
		object_ptr<Ui::SlideWrap<Ui::FlatLabel>>(
			this,
			object_ptr<Ui::FlatLabel>(this, st::editMediaHintLabel),
			st::editMediaLabelMargins));
	_previewRebuilds.events_starting_with({}) | rpl::on_next([=] {
		const auto session = &_controller->session();
		const auto text = _asFile
			? QString()
			: (_isPhoto && session->settings().photoEditorHintShown())
			? tr::lng_edit_photo_editor_hint(tr::now)
			: _videoEditorHint.text(session, _preparedList);
		hint->entity()->setText(text);
		hint->toggle(!text.isEmpty(), anim::type::instant);
	}, hint->lifetime());

	_controls->add(object_ptr<Ui::SlideWrap<Ui::Checkbox>>(
		this,
		object_ptr<Ui::Checkbox>(
			this,
			tr::lng_send_as_documents_one(tr::now),
			_asFile,
			st::defaultBoxCheckbox),
		st::editMediaCheckboxMargins)
	)->toggleOn(
		_previewRebuilds.events_starting_with({}) | rpl::map([=] {
			return (_isPhoto || _isVideo)
				&& CanToggleCompressed(_albumType)
				&& !_preparedList.files.empty();
		}),
		anim::type::instant
	)->entity()->checkedChanges(
	) | rpl::on_next([&](bool checked) {
		applyChanges();
		_asFile = checked;
		rebuildPreview();
	}, _controls->lifetime());

	_controls->resizeToWidth(st::sendMediaPreviewSize);
}

void EditCaptionBox::setupEditEventHandler() {
	_editMediaClicks.events(
	) | rpl::on_next([=] {
		showMenu(QCursor::pos(), true);
	}, lifetime());
}

void EditCaptionBox::showMenu(QPoint globalPos, bool forceTopRight) {
	_previewMenu = base::make_unique_q<Ui::PopupMenu>(
		this,
		st::popupMenuWithIcons);
	if (forceTopRight) {
		_previewMenu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
	}
	if (_isAllowedEditMedia) {
		_previewMenu->addAction(tr::lng_attach_replace(tr::now), [=] {
			ChooseReplacement(
				_controller,
				_albumType,
				crl::guard(this, [=](Ui::PreparedList &&list) {
					setPreparedList(std::move(list));
				}));
		}, &st::menuIconReplace);
	}
	if (dynamic_cast<Ui::AbstractSingleFilePreview*>(_content.get())
		&& !_preparedList.files.empty()) {
		_previewMenu->addAction(tr::lng_rename_file(tr::now), [=] {
			renameCurrentFile();
		}, &st::menuIconEdit);
	}
	using Type = Ui::PreparedFile::Type;
	const auto canDraw = !_preparedList.files.empty()
		? (_preparedList.files.front().type == Type::Photo)
		: (_isPhoto && !_asFile);
	const auto canEditVideo = !_asFile
		&& !_preparedList.files.empty()
		&& _preparedList.files.front().canEditVideo();
	if (canDraw) {
		_previewMenu->addAction(tr::lng_context_draw(tr::now), [=] {
			_photoEditorOpens.fire({});
		}, &st::menuIconDraw);
	} else if (canEditVideo) {
		_previewMenu->addAction(tr::lng_context_edit_video(tr::now), [=] {
			_photoEditorOpens.fire({});
		}, &st::menuIconDraw);
	}
	if (!_asFile && (_isPhoto || _isVideo)) {
		if (hasSendLargePhotosOption()) {
			const auto enabled = _sendLargePhotos;
			Menu::AddCheckedAction(
				_previewMenu.get(),
				tr::lng_send_high_quality(tr::now),
				[=] {
					_sendLargePhotos = !enabled;
					rebuildPreview();
				},
				&st::menuIconQualityHigh,
				enabled);
		}
		if (_preparedList.hasSpoilerMenu(!_asFile)) {
			const auto spoilered = hasSpoiler();
			Menu::AddCheckedAction(
				_previewMenu.get(),
				tr::lng_context_spoiler_effect(tr::now),
				[=] {
					_mediaEditManager.apply({ .type = spoilered
						? SendMenu::ActionType::SpoilerOff
						: SendMenu::ActionType::SpoilerOn
					});
					rebuildPreview();
				},
				&st::menuIconSpoiler,
				spoilered);
		}
		if (_isVideo && !_preparedList.files.empty()) {
			_previewMenu->addAction(tr::lng_context_edit_cover(tr::now), [=] {
				setupEditCoverHandler();
			}, &st::menuIconEdit);
			if (_preparedList.files.front().videoCover != nullptr) {
				_previewMenu->addAction(
					tr::lng_context_clear_cover(tr::now),
					[=] { setupClearCoverHandler(); },
					&st::menuIconCancel);
			}
		}
	}
	if (_previewMenu->empty()) {
		_previewMenu = nullptr;
	} else {
		_previewMenu->popup(globalPos);
	}
}

void EditCaptionBox::renameCurrentFile() {
	if (_preparedList.files.empty()) {
		return;
	}
	const auto &file = _preparedList.files.front();
	const auto allowExtensionEdit = file.path.isEmpty();
	_controller->show(Box(
		RenameFileBox,
		file.displayName,
		allowExtensionEdit,
		crl::guard(this, [=](QString displayName) {
			_preparedList.files.front().displayName = displayName;
			if (const auto filePreview
				= dynamic_cast<Ui::AbstractSingleFilePreview*>(
					_content.get())) {
				filePreview->setDisplayName(displayName);
			} else {
				rebuildPreview();
			}
		})));
}

void EditCaptionBox::setupPhotoEditorEventHandler() {
	const auto openedOnce = lifetime().make_state<bool>(false);
	_photoEditorOpens.events(
	) | rpl::on_next([=, controller = _controller] {
		if (_preparedList.files.empty()
			&& (!_photoMedia
				|| !_photoMedia->image(Data::PhotoSize::Large))) {
			return;
		}
		if (!_preparedList.files.empty()
			&& _preparedList.files.front().canEditVideo()) {
			_videoEditorHint.opened(&controller->session());
			Editor::OpenWithPreparedVideoFile(
				this,
				controller->uiShow(),
				&_preparedList,
				0,
				st::sendMediaPreviewSize,
				[=](bool ok) {
					if (ok) {
						rebuildPreview();
					}
				},
				PhotoSideLimit(true));
			return;
		}
		if (!*openedOnce) {
			*openedOnce = true;
			controller->session().settings().incrementPhotoEditorHintShown();
			controller->session().saveSettings();
		}
		if (!_error.isEmpty()) {
			_error = QString();
			update();
		}
		if (!_preparedList.files.empty()) {
			Editor::OpenWithPreparedFile(
				this,
				controller->uiShow(),
				&_preparedList.files.front(),
				st::sendMediaPreviewSize,
				[=](bool ok) {
					if (ok) {
						rebuildPreview();
					}
				},
				PhotoSideLimit(true));
		} else {
			EditPhotoImage(
				_controller,
				_photoMedia,
				hasSpoiler(),
				PhotoSideLimit(true),
				[=](Ui::PreparedList &&list) {
					setPreparedList(std::move(list));
				});
		}
	}, lifetime());
}

void EditCaptionBox::setupEditCoverHandler() {
	if (_preparedList.files.empty()) {
		return;
	}
	const auto &file = _preparedList.files.front();
	if (!file.isVideoFile()) {
		return;
	}
	const auto show = _controller->uiShow();
	const auto replace = [=](Ui::PreparedList list) {
		if (list.files.empty()) {
			return;
		}
		auto &entry = _preparedList.files.front();
		const auto video = entry.information
			? std::get_if<Ui::PreparedFileInformation::Video>(
				&entry.information->media)
			: nullptr;
		if (!video) {
			return;
		}
		auto old = std::shared_ptr<Ui::PreparedFile>(
			std::move(entry.videoCover));
		entry.videoCover = std::make_unique<Ui::PreparedFile>(
			std::move(list.files.front()));
		Editor::OpenWithPreparedFile(
			this,
			show,
			entry.videoCover.get(),
			st::sendMediaPreviewSize,
			crl::guard(this, [=](bool ok) {
				if (!ok) {
					_preparedList.files.front().videoCover = old
						? std::make_unique<Ui::PreparedFile>(
							std::move(*old))
						: nullptr;
				}
				rebuildPreview();
			}),
			PhotoSideLimit(true),
			video->thumbnail.size());
	};
	const auto checkResult = [=](const Ui::PreparedList &list) {
		if (list.files.empty()) {
			return true;
		}
		if (list.files.front().type != Ui::PreparedFile::Type::Photo) {
			show->showToast(tr::lng_choose_cover_bad(tr::now));
			return false;
		}
		return true;
	};
	const auto callback = [=](FileDialog::OpenResult &&result) {
		const auto premium = show->session().premium();
		const auto showError = [=](tr::phrase<> t) {
			show->showToast(t(tr::now));
		};
		auto list = Storage::PreparedFileFromFilesDialog(
			std::move(result),
			checkResult,
			showError,
			st::sendMediaPreviewSize,
			premium);
		if (list) {
			replace(std::move(*list));
		}
	};

	FileDialog::GetOpenPath(
		this,
		tr::lng_choose_cover(tr::now),
		FileDialog::ImagesFilter(),
		crl::guard(this, callback));
}

void EditCaptionBox::setupClearCoverHandler() {
	if (_preparedList.files.empty()) {
		return;
	}
	auto &entry = _preparedList.files.front();
	entry.videoCover = nullptr;
	rebuildPreview();
}

void EditCaptionBox::setupDragArea() {
	auto enterFilter = [=](not_null<const QMimeData*> data) {
		return !_isAllowedEditMedia
			? false
			: Storage::ValidateEditMediaDragData(data, _albumType);
	};
	// Avoid both drag areas appearing at one time.
	auto computeState = [=](const QMimeData *data) {
		using DragState = Storage::MimeDataState;
		const auto state = Storage::ComputeMimeDataState(data);
		return (state == DragState::PhotoFiles
			|| state == DragState::Image
			|| state == DragState::MediaFiles)
			? (_asFile ? DragState::Files : DragState::Image)
			: (state == DragState::Folder
				|| state == DragState::FilesArchive)
			? DragState::None
			: state;
	};
	const auto areas = DragArea::SetupDragAreaToContainer(
		this,
		std::move(enterFilter),
		[=](bool f) { _field->setAcceptDrops(f); },
		nullptr,
		std::move(computeState));

	const auto droppedCallback = [=](bool compress) {
		return [=](const QMimeData *data) {
			fileFromClipboard(data);
			Window::ActivateWindow(_controller);
		};
	};
	areas.document->setDroppedCallback(droppedCallback(false));
	areas.photo->setDroppedCallback(droppedCallback(true));
}

void EditCaptionBox::setupEmojiPanel() {
	const auto container = getDelegate()->outerContainer();
	using Selector = ChatHelpers::TabbedSelector;
	_emojiPanel = base::make_unique_q<ChatHelpers::TabbedPanel>(
		container,
		_controller,
		object_ptr<Selector>(
			nullptr,
			_controller->uiShow(),
			Window::GifPauseReason::Layer,
			Selector::Mode::EmojiOnly));
	_emojiPanel->setDesiredHeightValues(
		1.,
		st::emojiPanMinHeight / 2,
		st::emojiPanMinHeight);
	_emojiPanel->hide();
	_emojiPanel->selector()->setCurrentPeer(_historyItem->history()->peer);
	_emojiPanel->selector()->emojiChosen(
	) | rpl::on_next([=](ChatHelpers::EmojiChosen data) {
		Ui::InsertEmojiAtCursor(_field->textCursor(), data.emoji);
	}, lifetime());
	_emojiPanel->selector()->customEmojiChosen(
	) | rpl::on_next([=](ChatHelpers::FileChosen data) {
		const auto info = data.document->sticker();
		if (info
			&& info->setType == Data::StickersType::Emoji
			&& !_controller->session().premium()) {
			ShowPremiumPreviewBox(
				_controller,
				PremiumFeature::AnimatedEmoji);
		} else {
			Data::InsertCustomEmoji(_field.get(), data.document);
		}
	}, lifetime());

	const auto filterCallback = [=](not_null<QEvent*> event) {
		emojiFilterForGeometry(event);
		return base::EventFilterResult::Continue;
	};
	_emojiFilter.reset(base::install_event_filter(container, filterCallback));

	_emojiToggle->installEventFilter(_emojiPanel);
	_emojiToggle->addClickHandler([=] {
		_emojiPanel->toggleAnimated();
	});
}

void EditCaptionBox::emojiFilterForGeometry(not_null<QEvent*> event) {
	const auto type = event->type();
	if (type == QEvent::Move || type == QEvent::Resize) {
		// updateEmojiPanelGeometry uses not only container geometry, but
		// also container children geometries that will be updated later.
		crl::on_main(this, [=] { updateEmojiPanelGeometry(); });
	}
}

void EditCaptionBox::updateEmojiPanelGeometry() {
	const auto parent = _emojiPanel->parentWidget();
	const auto global = _emojiToggle->mapToGlobal({ 0, 0 });
	const auto local = parent->mapFromGlobal(global);
	_emojiPanel->moveBottomRight(
		local.y(),
		local.x() + _emojiToggle->width() * 3);
}

bool EditCaptionBox::fileFromClipboard(not_null<const QMimeData*> data) {
	const auto premium = _controller->session().premium();
	return setPreparedList(ListFromMimeData(data, premium));
}

bool EditCaptionBox::setPreparedList(Ui::PreparedList &&list) {
	if (!_isAllowedEditMedia) {
		return false;
	}
	using Error = Ui::PreparedList::Error;
	if (list.error != Error::None || list.files.empty()) {
		return false;
	}
	auto file = &list.files.front();
	const auto invalidForAlbum = (_albumType != Ui::AlbumType::None)
		&& !file->canBeInAlbumType(_albumType);
	if (_albumType == Ui::AlbumType::PhotoVideo) {
		using Video = Ui::PreparedFileInformation::Video;
		if (const auto video = std::get_if<Video>(
				&file->information->media)) {
			video->isGifv = false;
			video->modifications.gif = false;
		}
	}
	if (invalidForAlbum) {
		showToast(tr::lng_edit_media_album_error(tr::now));
		return false;
	}
	const auto wasSpoiler = hasSpoiler();
	_preparedList = std::move(list);
	_preparedList.files.front().spoiler = wasSpoiler;
	setCloseByOutsideClick(false);
	rebuildPreview();
	return true;
}

bool EditCaptionBox::hasSpoiler() const {
	return _mediaEditManager.spoilered();
}

bool EditCaptionBox::hasSendLargePhotosOption() const {
	const auto compressed = CanToggleCompressed(_albumType)
		? (!_asFile)
		: AlbumTypeCompressed(_albumType);
	return compressed
		&& !_preparedList.files.empty()
		&& _preparedList.hasSendLargePhotosOption(compressed);
}

Ui::SendFilesWay EditCaptionBox::currentSendWay() const {
	auto way = Core::App().settings().sendFilesWay();
	way.setSendImagesAsPhotos(!_asFile);
	way.setSendLargePhotos(_sendLargePhotos);
	return way;
}

void EditCaptionBox::saveSendWaySettings() {
	auto way = Core::App().settings().sendFilesWay();
	if (way.sendLargePhotos() == _sendLargePhotos) {
		return;
	}
	way.setSendLargePhotos(_sendLargePhotos);
	Core::App().settings().setSendFilesWay(way);
	Core::App().saveSettingsDelayed();
}

void EditCaptionBox::captionResized() {
	updateBoxSize();
	resizeEvent(0);
	updateEmojiPanelGeometry();
	update();
}

void EditCaptionBox::updateBoxSize() {
	auto footerHeight = 0;
	footerHeight += st::normalFont->height + errorTopSkip();
	if (_field) {
		footerHeight += st::boxPhotoCaptionSkip + _field->height();
	}
	if (_controls && !_controls->isHidden()) {
		footerHeight += _controls->heightNoMargins();
	}
	_footerHeight = footerHeight;
}

int EditCaptionBox::errorTopSkip() const {
	return (st::defaultBox.buttonPadding.top() / 2);
}

void EditCaptionBox::paintEvent(QPaintEvent *e) {
	BoxContent::paintEvent(e);

	auto p = QPainter(this);

	if (!_error.isEmpty()) {
		p.setFont(st::normalFont);
		p.setPen(st::boxTextFgError);
		Ui::DrawTextLeft(
			p,
			_field->x(),
			_field->y() + _field->height() + errorTopSkip(),
			width(),
			_error);
	}

}

void EditCaptionBox::resizeEvent(QResizeEvent *e) {
	BoxContent::resizeEvent(e);

	const auto errorHeight = st::normalFont->height + errorTopSkip();
	auto bottom = height();
	{
		const auto resultScrollHeight = bottom
			- _field->height()
			- st::boxPhotoCaptionSkip
			- (_controls->isHidden() ? 0 : _controls->heightNoMargins())
			- st::boxPhotoPadding.top()
			- errorHeight;
		const auto minThumbH = st::sendBoxAlbumGroupSize.height()
			+ st::sendBoxAlbumGroupSkipTop * 2;
		const auto diff = resultScrollHeight - minThumbH;
		if (diff < 0) {
			bottom -= diff;
		}
	}

	bottom -= errorHeight;
	_field->resize(st::sendMediaPreviewSize, _field->height());
	_field->moveToLeft(
		st::boxPhotoPadding.left(),
		bottom - _field->height());
	bottom -= st::boxPhotoCaptionSkip + _field->height();

	_emojiToggle->moveToLeft(
		(st::boxPhotoPadding.left()
			+ st::sendMediaPreviewSize
			- _emojiToggle->width()),
		_field->y() + st::boxAttachEmojiTop);
	_emojiToggle->update();

	if (_aiButton) {
		Ui::UpdateCaptionAiButtonGeometry(_aiButton, _field.get());
		_aiButton->raise();
	}

	if (!_controls->isHidden()) {
		_controls->resizeToWidth(width());
		_controls->moveToLeft(
			st::boxPhotoPadding.left(),
			bottom - _controls->heightNoMargins());
		bottom -= _controls->heightNoMargins();
	}
	_scroll->resize(width(), bottom - st::boxPhotoPadding.top());
	_scroll->move(0, st::boxPhotoPadding.top());

	if (_content) {
		_content->resize(_scroll->width(), _content->height());
	}
}

void EditCaptionBox::setInnerFocus() {
	_field->setFocusFast();
}

bool EditCaptionBox::validateLength(const QString &text) const {
	const auto session = &_controller->session();
	const auto limit = Data::PremiumLimits(session).captionLengthCurrent();
	const auto remove = int(text.size()) - limit;
	if (remove <= 0) {
		return true;
	}
	_controller->show(
		Box(CaptionLimitReachedBox, session, remove, nullptr));
	return false;
}

void EditCaptionBox::applyChanges() {
	if (!_preparedList.files.empty()) {
		_preparedList.files.front().spoiler = _mediaEditManager.spoilered();
		_preparedList.files.front().sendLargePhotos = _sendLargePhotos;
	}
}

void EditCaptionBox::save(int starsApproved) {
	if (_saveRequestId) {
		return;
	}

	const auto item = _controller->session().data().message(
		_historyItem->fullId());
	if (!item) {
		_error = tr::lng_edit_deleted(tr::now);
		update();
		return;
	}

	const auto textWithTags = _field->getTextWithAppliedMarkdown();
	if (!validateLength(textWithTags.text)) {
		return;
	}
	const auto sending = TextWithEntities{
		textWithTags.text,
		TextUtilities::ConvertTextTagsToEntities(textWithTags.tags)
	};

	auto options = Api::SendOptions();
	options.suggest = _suggest;
	options.scheduled = item->isScheduled() ? item->date() : 0;
	options.shortcutId = item->shortcutId();
	options.invertCaption = _mediaEditManager.invertCaption();

	if (!_preparedList.files.empty()) {
		if ((_albumType != Ui::AlbumType::None)
				&& !_preparedList.files.front().canBeInAlbumType(
					_albumType)) {
			_error = tr::lng_edit_media_album_error(tr::now);
			update();
			return;
		}
		options.starsApproved = starsApproved;
		if (item->computeSuggestionActions()
				== SuggestionActions::AcceptAndDecline) {
			const auto checked = _sendPayment.check(
				_controller,
				item->history()->peer,
				options,
				1,
				crl::guard(this, [=](int approved) { save(approved); }));
			if (!checked) {
				return;
			}
		}
		auto action = Api::SendAction(item->history(), options);
		action.replaceMediaOf = item->fullId().msg;

		Storage::ApplyModifications(_preparedList);
		if (!_preparedList.files.empty()) {
			_preparedList.files.front().spoiler = false;
			applyChanges();
		}

		const auto compressed = CanToggleCompressed(_albumType)
			? (!_asFile)
			: AlbumTypeCompressed(_albumType);
		saveSendWaySettings();
		_controller->session().api().editMedia(
			std::move(_preparedList),
			(compressed ? SendMediaType::Photo : SendMediaType::File),
			_field->getTextWithAppliedMarkdown(),
			action);
		closeAfterSave();
		return;
	}

	const auto done = crl::guard(this, [=] {
		_saveRequestId = 0;
		closeAfterSave();
	});

	const auto fail = crl::guard(this, [=](const QString &error) {
		_saveRequestId = 0;
		if (ranges::contains(Api::kDefaultEditMessagesErrors, error)) {
			_error = tr::lng_edit_error(tr::now);
			update();
		} else if (error == u"MESSAGE_NOT_MODIFIED"_q) {
			closeAfterSave();
		} else if (error == u"MESSAGE_EMPTY"_q) {
			_field->setFocus();
			_field->showError();
			update();
		} else {
			_error = tr::lng_edit_error(tr::now);
			update();
		}
	});

	lifetime().add([=] {
		if (_saveRequestId) {
			auto &session = _controller->session();
			session.api().request(base::take(_saveRequestId)).cancel();
		}
	});

	_saveRequestId = Api::EditCaption(item, sending, options, done, fail);
}

void EditCaptionBox::closeAfterSave() {
	const auto weak = base::make_weak(this);
	if (_saved) {
		_saved();
	}
	if (weak) {
		closeBox();
	}
}

void EditCaptionBox::keyPressEvent(QKeyEvent *e) {
	const auto ctrl = e->modifiers().testFlag(Qt::ControlModifier);
	if ((e->key() == Qt::Key_E) && ctrl) {
		_photoEditorOpens.fire({});
	} else if ((e->key() == Qt::Key_O) && ctrl) {
		_editMediaClicks.fire({});
	} else {
		e->ignore();
	}
}
