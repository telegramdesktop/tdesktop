/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "boxes/send_files_box.h"

#include "base/call_delayed.h"
#include "base/event_filter.h"
#include "boxes/premium_limits_box.h"
#include "boxes/premium_preview_box.h"
#include "boxes/secret_chat_ttl_box.h"
#include "boxes/send_credits_box.h"
#include "boxes/send_files_box_reply_header.h"
#include "boxes/send_files_box_undo.h"
#include "boxes/send_gif_with_caption_box.h"
#include "chat_helpers/emoji_pack_source.h"
#include "chat_helpers/emoji_suggestions_widget.h"
#include "chat_helpers/field_autocomplete.h"
#include "chat_helpers/message_field.h"
#include "chat_helpers/tabbed_panel.h"
#include "chat_helpers/tabbed_selector.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/core_settings.h"
#include "core/mime_type.h"
#include "core/shortcuts.h"
#include "core/ui_integration.h"
#include "data/components/ephemeral_messages.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/stickers/data_stickers.h"
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_media_types.h"
#include "data/data_peer_values.h" // Data::AmPremiumValue.
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "editor/video/video_editor_layer.h"
#include "editor/photo_editor_layer_widget.h"
#include "editor/video_cover.h"
#include "history/view/controls/history_view_characters_limit.h"
#include "history/view/controls/history_view_compose_ai_button.h"
#include "history/view/history_view_schedule_box.h"
#include "history/history_drag_area.h"
#include "history/history_item_helpers.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwidget.h"
#include "menu/menu_checked_action.h"
#include "menu/menu_send.h"
#include "storage/localimageloader.h"
#include "storage/storage_folder_archive.h"
#include "storage/storage_media_prepare.h"
#include "ui/boxes/time_picker_box.h"
#include "ui/chat/attach/attach_album_preview.h"
#include "ui/chat/attach/attach_single_file_preview.h"
#include "ui/chat/attach/attach_single_media_preview.h"
#include "ui/controls/compose_ai_button_factory.h"
#include "ui/controls/emoji_button.h"
#include "ui/effects/scroll_content_shadow.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/fields/number_input.h"
#include "ui/widgets/menu/menu_multiline_action.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/popup_menu.h"
#include "ui/widgets/scroll_area.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/vertical_list.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"
#include "window/window_undo_toast.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_layers.h"
#include "styles/style_media_player.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <QtCore/QMimeData>

namespace {

constexpr auto kMaxMessageLength = 4096;
constexpr auto kMaxDisplayNameLength = 64;
constexpr auto kStashFilesLimit = 100;
constexpr auto kStashFilesMemoryLimit = int64(256) * 1024 * 1024;

using Ui::SendFilesWay;

[[nodiscard]] inline bool CanAddUrls(const QList<QUrl> &urls) {
	return !urls.isEmpty() && ranges::all_of(urls, &QUrl::isLocalFile);
}

[[nodiscard]] bool CanAddFiles(not_null<const QMimeData*> data) {
	return data->hasImage() || CanAddUrls(Core::ReadMimeUrls(data));
}

void FileDialogCallback(
		FileDialog::OpenResult &&result,
		Fn<bool(const Ui::PreparedList&)> checkResult,
		Fn<void(Ui::PreparedList)> callback,
		bool premium,
		std::shared_ptr<Ui::Show> show) {
	auto showError = [=](tr::phrase<> text) {
		show->showToast(text(tr::now));
	};

	auto list = Storage::PreparedFileFromFilesDialog(
		std::move(result),
		checkResult,
		showError,
		st::sendMediaPreviewSize,
		premium);

	if (!list) {
		return;
	}

	callback(std::move(*list));
}

} // namespace

void RenameFileBox(
		not_null<Ui::GenericBox*> box,
		const QString &currentName,
		bool allowExtensionEdit,
		Fn<void(QString)> apply) {
	box->setTitle(tr::lng_rename_file());
	const auto field = box->addRow(object_ptr<Ui::InputField>(
		box,
		st::settingsDeviceName,
		rpl::single(QString()),
		currentName));
	QString extension;
	if (allowExtensionEdit) {
		field->setMaxLength(kMaxDisplayNameLength);
		field->setText(currentName);
	} else {
		extension = [&] {
			if (currentName.isEmpty()) {
				return u".png"_q;
			}
			const auto dot = currentName.lastIndexOf('.');
			return (dot >= 0) ? currentName.mid(dot) : QString();
		}();
		const auto nameWithoutExt = extension.isEmpty()
			? currentName
			: currentName.left(currentName.size() - extension.size());
		const auto maxNameLength = kMaxDisplayNameLength - extension.size();
		field->setMaxLength((maxNameLength > 0) ? maxNameLength : 0);
		field->setText(nameWithoutExt);
	}
	field->selectAll();
	box->setFocusCallback([=] {
		field->setFocusFast();
	});
	const auto save = [=] {
		auto newName = field->getLastText().trimmed();
		if (!extension.isEmpty()
			&& newName.endsWith(extension, Qt::CaseInsensitive)) {
			newName.chop(extension.size());
		}
		if (newName.isEmpty()) {
			field->showError();
			return;
		}
		if (allowExtensionEdit) {
			if (newName.size() > kMaxDisplayNameLength) {
				field->showError();
				return;
			}
		} else if ((newName.size() + extension.size())
			> kMaxDisplayNameLength) {
			field->showError();
			return;
		}
		const auto weak = base::make_weak(box);
		apply(allowExtensionEdit ? newName : (newName + extension));
		if (const auto strong = weak.get()) {
			strong->closeBox();
		}
	};
	field->submits() | rpl::on_next([=] {
		save();
	}, box->lifetime());
	box->addButton(tr::lng_settings_save(), save);
	box->addButton(tr::lng_cancel(), [=] {
		box->closeBox();
	});
}

namespace {

void EditFileCaptionBox(
		not_null<Ui::GenericBox*> box,
		const style::ComposeControls &st,
		PeerData *captionToPeer,
		TextWithTags currentCaption,
		Fn<bool(TextWithTags)> apply) {
	box->setTitle(tr::lng_context_upload_edit_caption());
	const auto window = Core::App().findWindow(box);
	const auto controller = window ? window->sessionController() : nullptr;
	const auto maxCaptionLength = [&] {
		if (captionToPeer) {
			return Data::PremiumLimits(
				&captionToPeer->session()).captionLengthCurrent();
		} else if (controller) {
			return Data::PremiumLimits(
				&controller->session()).captionLengthCurrent();
		}
		return kMaxMessageLength;
	}();
	const auto wrap = box->addRow(
		object_ptr<Ui::RpWidget>(box),
		st::boxRowPadding);
	const auto field = Ui::CreateChild<Ui::InputField>(
		wrap,
		st.files.caption,
		Ui::InputField::Mode::MultiLine,
		tr::lng_photo_caption());
	const auto length = int(currentCaption.text.size());
	field->setMaxLength(std::max(maxCaptionLength, length));
	field->setSubmitSettings(Core::App().settings().sendSubmitWay());
	Ui::ResizeFitChild(wrap, field);
	if (window) {
		const auto allow = [=](not_null<DocumentData*> emoji) {
			return captionToPeer
				&& Data::AllowEmojiWithoutPremium(captionToPeer, emoji);
		};
		Ui::SetupCaptionFieldInBox(
			box,
			controller,
			field,
			captionToPeer,
			allow,
			PremiumFeature::EmojiStatus);
		if (controller) {
			const auto chatStyle = InitMessageFieldHandlers({
				.session = &controller->session(),
				.show = controller->uiShow(),
				.field = field,
				.customEmojiPaused = [=] {
					return controller->isGifPausedAtLeastFor(
						Window::GifPauseReason::Layer);
				},
				.allowPremiumEmoji = allow,
				.fieldStyle = &st.files.caption,
			});
			if (!captionToPeer || !captionToPeer->isSecretChat()) {
				const auto aiButton = Ui::SetupCaptionAiButton({
					.parent = field->parentWidget(),
					.field = field,
					.session = &controller->session(),
					.show = controller->uiShow(),
					.chatStyle = chatStyle,
				});
				rpl::combine(
					box->sizeValue(),
					field->geometryValue()
				) | rpl::on_next([=](QSize, QRect) {
					Ui::UpdateCaptionAiButtonGeometry(aiButton, field);
					aiButton->raise();
				}, aiButton->lifetime());
			}
		}
	}
	field->setTextWithTags(std::move(currentCaption));

	box->setFocusCallback([=] {
		field->setFocusFast();
	});
	const auto save = [=] {
		const auto text = field->getTextWithAppliedMarkdown();
		if (!apply(text)) {
			return;
		}
		box->closeBox();
	};
	field->submits() | rpl::on_next([=] {
		save();
	}, box->lifetime());
	box->addButton(tr::lng_settings_save(), save);
	box->addButton(tr::lng_cancel(), [=] {
		box->closeBox();
	});
}

void EditPriceBox(
		not_null<Ui::GenericBox*> box,
		not_null<Main::Session*> session,
		uint64 price,
		Fn<void(uint64)> apply) {
	box->setTitle(tr::lng_paid_title());
	AddSubsectionTitle(
		box->verticalLayout(),
		tr::lng_paid_enter_cost(),
		(st::boxRowPadding - QMargins(
			st::defaultSubsectionTitlePadding.left(),
			0,
			st::defaultSubsectionTitlePadding.right(),
			0)));
	const auto limit = session->appConfig().get<int>(
		u"stars_paid_post_amount_max"_q,
		10'000);
	const auto wrap = box->addRow(object_ptr<Ui::FixedHeightWidget>(
		box,
		st::editTagField.heightMin));
	auto owned = object_ptr<Ui::NumberInput>(
		wrap,
		st::editTagField,
		tr::lng_paid_cost_placeholder(),
		price ? QString::number(price) : QString(),
		limit);
	const auto field = owned.data();
	wrap->widthValue() | rpl::on_next([=](int width) {
		field->move(0, 0);
		field->resize(width, field->height());
		wrap->resize(width, field->height());
	}, wrap->lifetime());
	field->paintRequest() | rpl::on_next([=](QRect clip) {
		auto p = QPainter(field);
		st::paidStarIcon.paint(p, 0, st::paidStarIconTop, field->width());
	}, field->lifetime());
	field->selectAll();
	box->setFocusCallback([=] {
		field->setFocusFast();
	});
	const auto about = box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_paid_about(
				lt_link,
				tr::lng_paid_about_link(tr::link),
				tr::marked),
			st::paidAmountAbout),
		st::boxRowPadding + QMargins(0, st::sendMediaRowSkip, 0, 0));
	about->setClickHandlerFilter([=](const auto &...) {
		HiddenUrlClickHandler::OpenTranslatedWithIv(
			session,
			tr::lng_paid_about_link_url,
			QVariant::fromValue(ClickHandlerContext{
				.show = box->uiShow(),
			}));
		return false;
	});

	const auto save = [=] {
		const auto now = field->getLastText().toULongLong();
		if (now > limit) {
			field->showError();
			return;
		}
		const auto weak = base::make_weak(box);
		apply(now);
		if (const auto strong = weak.get()) {
			strong->closeBox();
		}
	};

	QObject::connect(field, &Ui::NumberInput::submitted, box, save);

	box->addButton(tr::lng_settings_save(), save);
	box->addButton(tr::lng_cancel(), [=] {
		box->closeBox();
	});
}

[[nodiscard]] bool SkipCaption(
		const Ui::PreparedFile &file,
		const Ui::SendFilesWay &way) {
	return way.sendImagesAsPhotos()
		? (file.type == Ui::PreparedFile::Type::Photo
			|| file.type == Ui::PreparedFile::Type::Video)
		: file.isSticker();
}

[[nodiscard]] bool SkipFieldCaption(
		const Ui::PreparedFile &captioned,
		const Ui::SendFilesWay &way) {
	return captioned.isSticker() && !way.sendImagesAsPhotos();
}

} // namespace

SendFilesLimits DefaultLimitsForPeer(not_null<PeerData*> peer) {
	using Flag = SendFilesAllow;
	using Restriction = ChatRestriction;
	const auto allowByRestriction = [&](Restriction check, Flag allow) {
		return Data::RestrictionError(peer, check) ? Flag() : allow;
	};
	return Flag()
		| (peer->slowmodeApplied() ? Flag::OnlyOne : Flag())
		| (Data::AllowEmojiWithoutPremium(peer)
			? Flag::EmojiWithoutPremium
			: Flag())
		| allowByRestriction(Restriction::SendPhotos, Flag::Photos)
		| allowByRestriction(Restriction::SendVideos, Flag::Videos)
		| allowByRestriction(Restriction::SendMusic, Flag::Music)
		| allowByRestriction(
			Restriction::SendVoiceMessages,
			Flag::Voice)
		| allowByRestriction(Restriction::SendFiles, Flag::Files)
		| allowByRestriction(Restriction::SendStickers, Flag::Stickers)
		| allowByRestriction(Restriction::SendGifs, Flag::Gifs)
		| allowByRestriction(Restriction::SendOther, Flag::Texts);
}

SendFilesCheck DefaultCheckForPeer(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	return DefaultCheckForPeer(controller->uiShow(), peer);
}

SendFilesCheck DefaultCheckForPeer(
		std::shared_ptr<ChatHelpers::Show> show,
		not_null<PeerData*> peer) {
	return [=](
			const Ui::PreparedFile &file,
			bool compress,
			bool silent) {
		const auto error = Data::FileRestrictionError(peer, file, compress);
		if (error && !silent) {
			Data::ShowSendErrorToast(show, peer, error);
		}
		return !error.has_value();
	};
}

SendFilesBox::Block::Block(
	not_null<QWidget*> parent,
	const style::ComposeControls &st,
	not_null<std::vector<Ui::PreparedFile>*> items,
	int from,
	int till,
	const Ui::Text::MarkedContext &captionContext,
	Fn<bool()> gifPaused,
	SendFilesWay way)
: _items(items)
, _from(from)
, _till(till) {
	Expects(from >= 0);
	Expects(till > from);
	Expects(till <= items->size());

	const auto count = till - from;
	const auto my = gsl::make_span(*items).subspan(from, count);
	const auto &first = my.front();
	_isAlbum = (my.size() > 1);
	if (_isAlbum) {
		const auto preview = Ui::CreateChild<Ui::AlbumPreview>(
			parent.get(),
			st,
			my,
			captionContext,
			way);
		_preview.reset(preview);
	} else {
		const auto media = way.sendImagesAsPhotos()
			? Ui::SingleMediaPreview::Create(
				parent,
				st,
				gifPaused,
				first)
			: nullptr;
		if (media) {
			_isSingleMedia = true;
			media->setSendWay(way);
			media->setCanShowHighQualityBadge(first.canUseHighQualityPhoto());
			media->setTtlSeconds(first.ttlSeconds);
			_preview.reset(media);
		} else {
			const auto single = Ui::CreateChild<Ui::SingleFilePreview>(
				parent.get(),
				st,
				first,
				captionContext);
			single->setRenameEnabled(!SkipCaption(first, way));
			_preview.reset(single);
		}
	}
	_preview->show();
}

int SendFilesBox::Block::fromIndex() const {
	return _from;
}

bool SendFilesBox::Block::isSingleFile() const {
	return !_isAlbum && !_isSingleMedia;
}

int SendFilesBox::Block::tillIndex() const {
	return _till;
}

object_ptr<Ui::RpWidget> SendFilesBox::Block::takeWidget() {
	return object_ptr<Ui::RpWidget>::fromRaw(_preview.get());
}

rpl::producer<int> SendFilesBox::Block::itemDeleteRequest() const {
	using namespace rpl::mappers;

	const auto preview = _preview.get();
	const auto from = _from;
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(_preview.get());
		return album->thumbDeleted() | rpl::map(_1 + from);
	} else if (_isSingleMedia) {
		const auto media = static_cast<Ui::SingleMediaPreview*>(preview);
		return media->deleteRequests() | rpl::map([from] { return from; });
	} else {
		const auto single = static_cast<Ui::SingleFilePreview*>(preview);
		return single->deleteRequests() | rpl::map([from] { return from; });
	}
}

rpl::producer<int> SendFilesBox::Block::itemReplaceRequest() const {
	using namespace rpl::mappers;

	const auto preview = _preview.get();
	const auto from = _from;
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(preview);
		return album->thumbChanged() | rpl::map(_1 + from);
	} else if (_isSingleMedia) {
		const auto media = static_cast<Ui::SingleMediaPreview*>(preview);
		return media->editRequests() | rpl::map([from] { return from; });
	} else {
		const auto single = static_cast<Ui::SingleFilePreview*>(preview);
		return single->editRequests() | rpl::map([from] { return from; });
	}
}

rpl::producer<int> SendFilesBox::Block::itemModifyRequest() const {
	using namespace rpl::mappers;

	const auto preview = _preview.get();
	const auto from = _from;
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(preview);
		return album->thumbModified() | rpl::map(_1 + from);
	} else if (_isSingleMedia) {
		const auto media = static_cast<Ui::SingleMediaPreview*>(preview);
		return media->modifyRequests() | rpl::map_to(from);
	} else {
		return rpl::never<int>();
	}
}

rpl::producer<int> SendFilesBox::Block::itemRenameRequest() const {
	using namespace rpl::mappers;

	const auto preview = _preview.get();
	const auto from = _from;
	if (_isAlbum || _isSingleMedia) {
		return rpl::never<int>();
	} else {
		const auto single = static_cast<Ui::SingleFilePreview*>(preview);
		return single->renameRequests() | rpl::map_to(from);
	}
}

rpl::producer<int> SendFilesBox::Block::itemSelectRequest() const {
	using namespace rpl::mappers;

	const auto preview = _preview.get();
	const auto from = _from;
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(preview);
		return album->thumbSelected() | rpl::map(_1 + from);
	} else if (_isSingleMedia) {
		return rpl::never<int>();
	}
	const auto single = static_cast<Ui::SingleFilePreview*>(preview);
	return single->selectRequests() | rpl::map_to(from);
}

rpl::producer<> SendFilesBox::Block::orderUpdated() const {
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(_preview.get());
		return album->orderUpdated();
	}
	return rpl::never<>();
}

void SendFilesBox::Block::setSendWay(Ui::SendFilesWay way) {
	if (!_isAlbum) {
		if (_isSingleMedia) {
			const auto media = static_cast<Ui::SingleMediaPreview*>(
				_preview.get());
			media->setSendWay(way);
		} else {
			const auto single = static_cast<Ui::SingleFilePreview*>(
				_preview.get());
			single->setRenameEnabled(!SkipCaption((*_items)[_from], way));
		}
		return;
	}
	applyChanges();
	const auto album = static_cast<Ui::AlbumPreview*>(_preview.get());
	album->setSendWay(way);
}

void SendFilesBox::Block::toggleSpoilers(bool enabled) {
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(_preview.get());
		album->toggleSpoilers(enabled);
	} else if (_isSingleMedia) {
		const auto media = static_cast<Ui::SingleMediaPreview*>(
			_preview.get());
		media->setSpoiler(enabled);
	}
}

void SendFilesBox::Block::setSelectionMode(bool enabled) {
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(_preview.get());
		album->setSelectionMode(enabled);
	} else if (!_isSingleMedia) {
		const auto single = static_cast<Ui::SingleFilePreview*>(
			_preview.get());
		single->setSelectionMode(enabled);
	}
}

void SendFilesBox::Block::setSelected(int index, bool selected) {
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(_preview.get());
		album->setSelected(index - _from, selected);
	} else if (!_isSingleMedia) {
		const auto single = static_cast<Ui::SingleFilePreview*>(
			_preview.get());
		single->setSelected(selected);
	}
}

void SendFilesBox::Block::applyChanges() {
	if (!_isAlbum) {
		if (_isSingleMedia) {
			const auto media = static_cast<Ui::SingleMediaPreview*>(
				_preview.get());
			if (media->canHaveSpoiler()) {
				(*_items)[_from].spoiler = media->hasSpoiler();
			}
		}
		return;
	}
	const auto album = static_cast<Ui::AlbumPreview*>(_preview.get());
	const auto order = album->takeOrder();
	const auto guard = gsl::finally([&] {
		const auto spoilered = album->collectSpoileredIndices();
		for (auto i = 0, count = int(order.size()); i != count; ++i) {
			if (album->canHaveSpoiler(i)) {
				(*_items)[_from + i].spoiler = spoilered.contains(i);
			}
		}
	});
	const auto isIdentity = [&] {
		for (auto i = 0, count = int(order.size()); i != count; ++i) {
			if (order[i] != i) {
				return false;
			}
		}
		return true;
	}();
	if (isIdentity) {
		return;
	}

	auto elements = std::vector<Ui::PreparedFile>();
	elements.reserve(order.size());
	for (const auto index : order) {
		elements.push_back(std::move((*_items)[_from + index]));
	}
	for (auto i = 0, count = int(order.size()); i != count; ++i) {
		(*_items)[_from + i] = std::move(elements[i]);
	}
}

QImage SendFilesBox::Block::generatePriceTagBackground() const {
	const auto preview = _preview.get();
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(preview);
		return album->generatePriceTagBackground();
	} else if (_isSingleMedia) {
		const auto media = static_cast<Ui::SingleMediaPreview*>(preview);
		return media->generatePriceTagBackground();
	}
	return QImage();
}

bool SendFilesBox::Block::setSingleFileDisplayName(
		const QString &displayName) {
	if (_isAlbum || _isSingleMedia) {
		return false;
	}
	const auto single = static_cast<Ui::SingleFilePreview*>(_preview.get());
	single->setDisplayName(displayName);
	return true;
}

bool SendFilesBox::Block::setSingleFileCaption(
		int index,
		const TextWithTags &caption) {
	if (_isSingleMedia || index < _from || index >= _till) {
		return false;
	}
	if (_isAlbum) {
		const auto album = static_cast<Ui::AlbumPreview*>(_preview.get());
		album->setCaption(index - _from, caption);
		return true;
	}
	const auto single = static_cast<Ui::SingleFilePreview*>(_preview.get());
	single->setCaption(caption);
	return true;
}

SendFilesBox::SendFilesBox(
	QWidget*,
	not_null<Window::SessionController*> controller,
	Ui::PreparedList &&list,
	const TextWithTags &caption,
	not_null<PeerData*> toPeer,
	Api::SendType sendType,
	SendMenu::Details sendMenuDetails)
: SendFilesBox(nullptr, {
	.show = controller->uiShow(),
	.list = std::move(list),
	.caption = caption,
	.toPeer = toPeer,
	.limits = DefaultLimitsForPeer(toPeer),
	.check = DefaultCheckForPeer(controller, toPeer),
	.sendType = sendType,
	.sendMenuDetails = [=] { return sendMenuDetails; },
}) {
}

SendFilesBox::SendFilesBox(QWidget*, SendFilesBoxDescriptor &&descriptor)
: _show(std::move(descriptor.show))
, _st(descriptor.stOverride
	? *descriptor.stOverride
	: st::defaultComposeControls)
, _sendType(descriptor.sendType)
, _titleHeight(st::boxTitleHeight)
, _list(std::move(descriptor.list))
, _limits(descriptor.limits)
, _sendMenuDetails(prepareSendMenuDetails(descriptor))
, _sendMenuCallback(prepareSendMenuCallback())
, _toPeer(descriptor.toPeer)
, _check(std::move(descriptor.check))
, _confirmedCallback(std::move(descriptor.confirmed))
, _cancelledCallback(std::move(descriptor.cancelled))
, _price(_list.price)
, _priceOnHide(_list.price)
, _invertCaption(_list.invertCaption)
, _caption(
	this,
	_st.files.caption,
	Ui::InputField::Mode::MultiLine,
	tr::lng_photo_caption())
, _prefilledCaptionText(std::move(descriptor.caption))
, _scroll(this, st::boxScroll)
, _inner(
	_scroll->setOwnedWidget(
		object_ptr<Ui::VerticalLayout>(_scroll.data()))) {
	setReplyTo(descriptor.replyTo);
	enqueueNextPrepare();
}

void SendFilesBox::setReplyTo(FullReplyTo replyTo) {
	if (_replyTo == replyTo) {
		return;
	} else if (!replyTo.messageId || !replyTo.messageId.peer) {
		_replyTo = {};
		if (_replyHeader) {
			_replyHeader->hideAnimated();
		}
		return;
	}
	_replyTo = replyTo;
	_dismissedReplyId = FullMsgId();
	_privateReplyHiding = false;
	if (_replyHeader) {
		_replyHeader = nullptr;
		_replyHeaderHeight = 0;
	}
	const auto privatePill = (_toPeer->isChat() || _toPeer->isMegagroup())
		&& _show->session().ephemeralMessages().isEphemeralBotReply(
			_replyTo.messageId);
	_replyHeader = std::make_unique<SendFiles::ReplyPillHeader>(
		this,
		_show,
		std::move(replyTo));
	_replyHeader->setRoundedShapeBelow(
		!_blocks.empty() && !_blocks.front().isSingleFile());
	_replyHeader->show();
	_replyHeader->desiredHeight(
	) | rpl::on_next([=](int height) {
		if (_replyHeaderHeight.current() != height) {
			_replyHeaderHeight = height;
			updateBoxSize();
			updateControlsGeometry();
		}
	}, _replyHeader->lifetime());
	_replyHeader->closeRequests(
	) | rpl::on_next([=](bool dismissed) {
		if (dismissed) {
			_dismissedReplyId = _replyTo.messageId;
		} else if (privatePill) {
			_closedPrivateReplyId = _replyTo.messageId;
		}
		_privateReplyHiding = privatePill && !dismissed;
		_replyTo = {};
		if (dismissed || !_privateReplyFromStash) {
			_privateReplyId = FullMsgId();
		}
		if (_replyHeader) {
			_replyHeader->hideAnimated();
		}
		if (_send) {
			refreshButtons();
		}
	}, _replyHeader->lifetime());
	_replyHeader->hideFinished(
	) | rpl::on_next([=] {
		if (_privateReplyHiding && _send && _send->isDown()) {
			_send->clearState();
		}
		_privateReplyHiding = false;
		InvokeQueued(this, [=] {
			_replyHeader = nullptr;
			_replyHeaderHeight = 0;
			updateBoxSize();
			updateControlsGeometry();
		});
	}, _replyHeader->lifetime());
	if (_send) {
		refreshButtons();
	}
}

void SendFilesBox::setComposerReplyTo(
		Fn<SendFilesComposerReply()> replyTo) {
	_composerReplyTo = std::move(replyTo);
	if (!_composerReplyTo
		|| !(_toPeer->isChat() || _toPeer->isMegagroup())) {
		return;
	}
	const auto sendReply = _composerReplyTo().sendReply;
	if (_show->session().ephemeralMessages().isEphemeralBotReply(
			sendReply)) {
		_privateReplyId = sendReply;
	}
}

void SendFilesBox::setStashedPrivateReplyId(FullMsgId id) {
	_privateReplyId = id;
	_privateReplyFromStash = true;
}

Fn<SendMenu::Details()> SendFilesBox::prepareSendMenuDetails(
		const SendFilesBoxDescriptor &descriptor) {
	auto initial = descriptor.sendMenuDetails;
	return crl::guard(this, [=] {
		auto result = initial ? initial() : SendMenu::Details();
		if ((result.type == SendMenu::Type::Scheduled
			|| result.type == SendMenu::Type::ScheduledToUser)
			&& ranges::any_of(
				_list.files,
				&Ui::PreparedFile::ttlSeconds)) {
			result.type = SendMenu::Type::SilentOnly;
		}
		result.spoiler = !hasSpoilerMenu()
			? SendMenu::SpoilerState::None
			: allWithSpoilers()
			? SendMenu::SpoilerState::Enabled
			: SendMenu::SpoilerState::Possible;
		const auto way = _sendWay.current();
		const auto canMoveCaption = canMoveCaptionInCurrentSendWay()
			&& HasSendText(_caption);
		result.caption = !canMoveCaption
			? SendMenu::CaptionState::None
			: _invertCaption
			? SendMenu::CaptionState::Above
			: SendMenu::CaptionState::Below;
		result.photoQuality = !hasSendLargePhotosOption()
			? SendMenu::PhotoQualityState::None
			: way.sendLargePhotos()
			? SendMenu::PhotoQualityState::High
			: SendMenu::PhotoQualityState::Standard;
		result.price = canChangePrice()
			? tagPrice()
			: std::optional<uint64>();
		return result;
	});
}

auto SendFilesBox::prepareSendMenuCallback()
-> Fn<void(MenuAction, MenuDetails)> {
	return crl::guard(this, [=](MenuAction action, MenuDetails details) {
		using Type = SendMenu::ActionType;
		switch (action.type) {
		case Type::CaptionDown: _invertCaption = false; break;
		case Type::CaptionUp: _invertCaption = true; break;
		case Type::PhotoQualityOn: setSendLargePhotos(true); break;
		case Type::PhotoQualityOff: setSendLargePhotos(false); break;
		case Type::SpoilerOn: toggleSpoilers(true); break;
		case Type::SpoilerOff: toggleSpoilers(false); break;
		case Type::ChangePrice: changePrice(); break;
		default:
			SendMenu::DefaultCallback(
				_show,
				sendCallback())(
					action,
					details);
			break;
		}
	});
}

void SendFilesBox::initPreview() {
	using namespace rpl::mappers;

	refreshControls(true);

	updateBoxSize();

	_dimensionsLifetime.destroy();
	_inner->resizeToWidth(st::boxWideWidth);

	rpl::combine(
		_inner->heightValue(),
		_footerHeight.value(),
		_titleHeight.value(),
		_1 + _2 + _3
	) | rpl::on_next([=](int height) {
		setDimensions(
			st::boxWideWidth,
			std::min(st::sendMediaPreviewHeightMax, height),
			true);
	}, _dimensionsLifetime);
}

void SendFilesBox::enqueueNextPrepare() {
	if (_preparing) {
		return;
	}
	while (!_list.filesToProcess.empty()
		&& _list.filesToProcess.front().information) {
		auto file = std::move(_list.filesToProcess.front());
		_list.filesToProcess.pop_front();
		addFile(std::move(file));
	}
	if (_list.filesToProcess.empty()) {
		return;
	}
	auto file = std::move(_list.filesToProcess.front());
	_list.filesToProcess.pop_front();
	const auto weak = base::make_weak(this);
	_preparing.emplace(file.path);
	_preparing->size = file.size;
	const auto sideLimit = PhotoSideLimit(_sendWay.current().sendLargePhotos());
	crl::async([weak, sideLimit, file = std::move(file)]() mutable {
		Storage::PrepareDetails(file, st::sendMediaPreviewSize, sideLimit);
		crl::on_main([weak, file = std::move(file)]() mutable {
			if (weak) {
				weak->addPreparedAsyncFile(std::move(file));
			}
		});
	});
}

void SendFilesBox::prepare() {
	initSendWay();
	setupCaption();
	setupSendWayControls();
	preparePreview();
	initPreview();
	SetupShadowsToScrollContent(this, _scroll, _inner->heightValue());
	setCloseByOutsideClick(false);

	boxClosing() | rpl::on_next([=] {
		if (!_confirmed
			&& !_stashed
			&& !_textTaken
			&& _cancelledCallback) {
			_cancelledCallback();
		}
	}, lifetime());

	Core::App().passcodeLockChanges(
	) | rpl::filter([=](bool locked) {
		return locked && !_confirmed && !_stashed && !_textTaken;
	}) | rpl::on_next([=] {
		stash();
	}, lifetime());

	Shortcuts::Requests(
	) | rpl::filter([=] {
		return _stashCallback
			&& isVisible()
			&& Ui::AppInFocus()
			&& window()->isActiveWindow();
	}) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		using Command = Shortcuts::Command;
		request->check(Command::StashMessage, 2) && request->handle([=] {
			stash();
			return true;
		});
	}, lifetime());

	setupDragArea();
}

void SendFilesBox::setupDragArea() {
	// Avoid both drag areas appearing at one time.
	auto computeState = [=](const QMimeData *data) {
		using DragState = Storage::MimeDataState;
		const auto state = Storage::ComputeMimeDataState(data);
		return (state == DragState::PhotoFiles
			|| state == DragState::Image
			|| state == DragState::MediaFiles)
			? (_sendWay.current().sendImagesAsPhotos()
				? DragState::Image
				: DragState::Files)
			: (state == DragState::FilesArchive)
			? DragState::Files
			: state;
	};
	const auto archiveOnly = [=] {
		const auto margins = st::dragMargin.top() + st::dragMargin.bottom();
		return ((height() - margins) / 2) < DragArea::MinimalHeight();
	};
	const auto areas = DragArea::SetupDragAreaToContainer(
		this,
		CanAddFiles,
		[=](bool f) { _caption->setAcceptDrops(f); },
		[=] { updateControlsGeometry(); },
		std::move(computeState),
		archiveOnly);

	const auto droppedCallback = [=](bool compress) {
		return [=](const QMimeData *data) {
			addFiles(data, compress);
			_show->activate();
		};
	};
	areas.document->setDroppedCallback(droppedCallback(false));
	areas.photo->setDroppedCallback(droppedCallback(true));
}

void SendFilesBox::refreshAllAfterChanges(int fromItem, Fn<void()> perform) {
	auto fromBlock = 0;
	for (auto count = int(_blocks.size()); fromBlock != count; ++fromBlock) {
		if (_blocks[fromBlock].tillIndex() >= fromItem) {
			break;
		}
	}
	for (auto index = fromBlock; index < _blocks.size(); ++index) {
		_blocks[index].applyChanges();
	}
	if (perform) {
		perform();
	}
	generatePreviewFrom(fromBlock);
	{
		auto sendWay = _sendWay.current();
		sendWay.setHasCompressedStickers(_list.hasSticker());
		if (_limits & SendFilesAllow::OnlyOne) {
			if (_list.files.size() > 1) {
				sendWay.setGroupFiles(true);
			}
		}
		_sendWay = sendWay;
	}
	_inner->resizeToWidth(st::boxWideWidth);
	refreshControls();
	captionResized();
	updateSelectionMode();
}

void SendFilesBox::removeFileWithUndo(int index) {
	auto removed = std::make_shared<SendFiles::RemovedFile>();
	refreshAllAfterChanges(index, [&] {
		removed->take(_list, index, _caption.data());
	});
	const auto restore = crl::guard(this, [=] {
		if (_confirmed || _stashed || _whenReadySend || isHidden()) {
			return;
		}
		const auto &added = removed->files();
		if (!checkWith(added, _sendWay.current())) {
			return;
		} else if (_limits & SendFilesAllow::OnlyOne) {
			auto queued = base::take(_list.filesToProcess);
			const auto allowed = _list.canBeSentInSlowmodeWith(added);
			_list.filesToProcess = std::move(queued);
			if (!allowed) {
				showToast(tr::lng_slowmode_no_many(tr::now));
				return;
			}
		}
		const auto at = std::min(index, int(_list.files.size()));
		refreshAllAfterChanges(at, [&] {
			removed->restore(_list, at, _caption.data());
		});
	});
	auto action = Window::UndoAction{
		.text = removed->text(),
		.undo = restore,
	};
	Window::ShowUndoToast(
		&_show->session(),
		std::move(action),
		_scroll.data());
}

void SendFilesBox::unpackArchive(int index) {
	if (_preparing || index < 0 || index >= _list.files.size()) {
		return;
	}
	const auto archive = _list.files[index].archive;
	if (!archive) {
		return;
	}
	const auto paths = archive->folder.isEmpty()
		? archive->paths
		: Storage::FolderFilesForSending(archive->folder);
	auto list = Storage::PrepareMediaList(
		paths,
		st::sendMediaPreviewSize,
		_show->session().premium());
	if (list.error != Ui::PreparedList::Error::None
		|| list.files.empty()) {
		showToast(tr::lng_send_media_invalid_files(tr::now));
		return;
	} else if (!checkWith(list, _sendWay.current())) {
		return;
	} else if (_limits & SendFilesAllow::OnlyOne) {
		auto removing = std::move(_list.files[index]);
		std::swap(_list.files[index], _list.files.back());
		_list.files.pop_back();
		const auto ok = _list.canBeSentInSlowmodeWith(list);
		_list.files.push_back(std::move(removing));
		std::swap(_list.files[index], _list.files.back());
		if (!ok) {
			showToast(tr::lng_slowmode_no_many(tr::now));
			return;
		}
	}
	for (auto i = 0; i != archive->names.size(); ++i) {
		if (archive->names[i].isEmpty()) {
			continue;
		}
		for (auto &file : list.files) {
			if (file.path == archive->paths[i]) {
				file.displayName = archive->names[i];
			}
		}
	}
	refreshAllAfterChanges(index, [&] {
		_list.files.erase(_list.files.begin() + index);
		_list.files.insert(
			_list.files.begin() + index,
			std::make_move_iterator(list.files.begin()),
			std::make_move_iterator(list.files.end()));
	});
	_list.filesToProcess.insert(
		_list.filesToProcess.end(),
		std::make_move_iterator(list.filesToProcess.begin()),
		std::make_move_iterator(list.filesToProcess.end()));
	enqueueNextPrepare();
}

std::vector<int> SendFilesBox::archivableIndices(bool selectedOnly) const {
	auto result = std::vector<int>();
	for (auto i = 0, count = int(_list.files.size()); i != count; ++i) {
		const auto &file = _list.files[i];
		if (!file.archive
			&& !file.path.isEmpty()
			&& (!selectedOnly || file.selected)) {
			result.push_back(i);
		}
	}
	return result;
}

bool SendFilesBox::canArchiveAll() const {
	const auto count = int(_list.files.size());
	return !_preparing
		&& (count > 0)
		&& (archivableIndices(false).size() == count);
}

bool SendFilesBox::hasArchives() const {
	return !_preparing && ranges::any_of(_list.files, [](const auto &file) {
		return file.archive != nullptr;
	});
}

void SendFilesBox::unpackArchives() {
	for (auto i = int(_list.files.size()); i != 0;) {
		--i;
		if (_list.files[i].archive) {
			unpackArchive(i);
		}
	}
}

bool SendFilesBox::hasSelection() const {
	return ranges::any_of(_list.files, &Ui::PreparedFile::selected);
}

void SendFilesBox::toggleSelection(int index) {
	applyBlockChanges();
	if (index < 0 || index >= _list.files.size()) {
		return;
	}
	auto &file = _list.files[index];
	file.selected = !file.selected;
	for (auto &block : _blocks) {
		if (index >= block.fromIndex() && index < block.tillIndex()) {
			block.setSelected(index, file.selected);
		}
	}
	updateSelectionMode();
}

bool SendFilesBox::clearSelection() {
	if (!hasSelection()) {
		return false;
	}
	for (auto i = 0, count = int(_list.files.size()); i != count; ++i) {
		auto &file = _list.files[i];
		if (!file.selected) {
			continue;
		}
		file.selected = false;
		for (auto &block : _blocks) {
			if (i >= block.fromIndex() && i < block.tillIndex()) {
				block.setSelected(i, false);
			}
		}
	}
	updateSelectionMode();
	return true;
}

void SendFilesBox::updateSelectionMode() {
	const auto enabled = hasSelection();
	for (auto &block : _blocks) {
		block.setSelectionMode(enabled);
	}
}

void SendFilesBox::archiveFiles(const std::vector<int> &indices) {
	if (_preparing || indices.empty()) {
		return;
	}
	auto paths = QStringList();
	auto names = QStringList();
	for (const auto index : indices) {
		const auto &file = _list.files[index];
		paths.push_back(file.path);
		names.push_back(file.displayName);
	}
	auto list = Ui::PreparedList();
	list.files.push_back(Storage::PrepareFilesArchive(paths, names));
	if (!checkWith(list, _sendWay.current())) {
		return;
	}
	refreshAllAfterChanges(indices.front(), [&] {
		for (const auto index : ranges::views::reverse(indices)) {
			_list.files.erase(_list.files.begin() + index);
		}
		_list.files.insert(
			_list.files.begin() + indices.front(),
			std::move(list.files.front()));
	});
}

bool SendFilesBox::setDisplayNameInSingleFilePreview(
		int fileIndex,
		const QString &displayName) {
	for (auto &block : _blocks) {
		if (fileIndex < block.fromIndex() || fileIndex >= block.tillIndex()) {
			continue;
		}
		return block.setSingleFileDisplayName(displayName);
	}
	return false;
}

bool SendFilesBox::setCaptionInSingleFilePreview(
		int fileIndex,
		const TextWithTags &caption) {
	for (auto &block : _blocks) {
		if (fileIndex < block.fromIndex() || fileIndex >= block.tillIndex()) {
			continue;
		}
		return block.setSingleFileCaption(fileIndex, caption);
	}
	return false;
}

void SendFilesBox::openDialogToAddFileToAlbum() {
	const auto show = uiShow();
	const auto checkResult = [=](const Ui::PreparedList &list) {
		if (!(_limits & SendFilesAllow::OnlyOne)) {
			return true;
		} else if (!_list.canBeSentInSlowmodeWith(list)) {
			showToast(tr::lng_slowmode_no_many(tr::now));
			return false;
		}
		return true;
	};
	const auto callback = [=](FileDialog::OpenResult &&result) {
		const auto premium = _show->session().premium();
		FileDialogCallback(
			std::move(result),
			checkResult,
			[=](Ui::PreparedList list) { addFiles(std::move(list)); },
			premium,
			show);
	};

	FileDialog::GetOpenPaths(
		this,
		tr::lng_choose_file(tr::now),
		FileDialog::AllOrImagesFilter(),
		crl::guard(this, callback));
}

void SendFilesBox::refreshMessagesCount() {
	_messagesCount = _list.files.size();
}

void SendFilesBox::refreshButtons() {
	clearButtons();

	_send = addButton(
		(_sendType == Api::SendType::Normal
			? tr::lng_send_button()
			: tr::lng_create_group_next()),
		[=] { send({}); });
	refreshMessagesCount();

	const auto ephemeralReply = _show->session().ephemeralMessages()
		.isEphemeralBotReply(_replyTo.messageId);
	const auto perMessage = ephemeralReply
		? 0
		: _toPeer->starsPerMessageChecked();
	if (perMessage > 0) {
		_send->setText(PaidSendButtonText(_messagesCount.value(
		) | rpl::map(rpl::mappers::_1 * perMessage)));
	}
	if (_sendType == Api::SendType::Normal) {
		SendMenu::SetupMenuAndShortcuts(
			_send,
			_show,
			crl::guard(this, [=] {
				if (!isVisible()) {
					return MenuDetails();
				}
				auto result = _sendMenuDetails();
				if (_privateReplyHiding) {
					result.type = SendMenu::Type::Disabled;
				}
				return result;
			}),
			_sendMenuCallback,
			&_st.tabbed.menu,
			&_st.tabbed.icons);
	}
	addButton(tr::lng_cancel(), [=] {
		requestToTakeTextWithTags();
		closeBox();
	});
	_addFile = addLeftButton(
		tr::lng_stickers_featured_add(),
		base::fn_delayed(st::historyAttach.ripple.hideDuration, this, [=] {
			openDialogToAddFileToAlbum();
		}));

	addMenuButton();
}

bool SendFilesBox::hasSendMenu(const MenuDetails &details) const {
	return (details.type != SendMenu::Type::Disabled)
		|| (details.spoiler != SendMenu::SpoilerState::None)
		|| (details.caption != SendMenu::CaptionState::None)
		|| (details.photoQuality != SendMenu::PhotoQualityState::None)
		|| details.price.has_value();
}

bool SendFilesBox::hasSpoilerMenu() const {
	return !_toPeer->isSecretChat()
		&& !hasPrice()
		&& _list.hasSpoilerMenu(_sendWay.current().sendImagesAsPhotos());
}

bool SendFilesBox::hasSendLargePhotosOption() const {
	return _list.hasSendLargePhotosOption(
		_sendWay.current().sendImagesAsPhotos());
}

bool SendFilesBox::canMoveCaptionInCurrentSendWay() const {
	const auto way = _sendWay.current();
	if (_toPeer->isSecretChat()
		|| !way.sendImagesAsPhotos()
		|| !_list.canAddCaption(true)) {
		return false;
	}
	const auto count = int(_list.files.size());
	if (count < 1 || count > Ui::MaxAlbumItems()) {
		return false;
	}
	const auto isPhotoOrVideo = [](const Ui::PreparedFile &file) {
		return file.type == Ui::PreparedFile::Type::Photo
			|| file.type == Ui::PreparedFile::Type::Video;
	};
	return (count == 1 || way.groupFiles())
		&& ranges::all_of(_list.files, isPhotoOrVideo);
}

bool SendFilesBox::canChangePrice() const {
	const auto way = _sendWay.current();
	const auto broadcast = _toPeer->asBroadcast();
	return broadcast
		&& broadcast->canPostPaidMedia()
		&& _list.canChangePrice(
			way.groupFiles() && way.sendImagesAsPhotos(),
			way.sendImagesAsPhotos());
}

void SendFilesBox::applyBlockChanges() {
	for (auto &block : _blocks) {
		block.applyChanges();
	}
}

bool SendFilesBox::allWithSpoilers() {
	applyBlockChanges();
	return ranges::all_of(_list.files, &Ui::PreparedFile::spoiler);
}

void SendFilesBox::toggleSpoilers(bool enabled) {
	for (auto &file : _list.files) {
		file.spoiler = enabled;
	}
	for (auto &block : _blocks) {
		block.toggleSpoilers(enabled);
	}
}

void SendFilesBox::setSendLargePhotos(bool enabled) {
	auto way = _sendWay.current();
	if (way.sendLargePhotos() == enabled) {
		return;
	}
	way.setSendLargePhotos(enabled);
	_sendWay = way;
}

void SendFilesBox::changePrice() {
	const auto weak = base::make_weak(this);
	const auto session = &_show->session();
	const auto now = tagPrice();
	_show->show(Box(EditPriceBox, session, now, [=](uint64 price) {
		if (!weak) {
			return;
		} else if (price != _price.current()) {
			_whenReadySend = nullptr;
		}
		_price = price;
		refreshPriceTag();
	}));
}

bool SendFilesBox::hasPrice() const {
	return (_price.current() > 0) && canChangePrice();
}

uint64 SendFilesBox::tagPrice() const {
	return _priceTag ? _price.current() : 0;
}

void SendFilesBox::refreshPriceTag() {
	const auto priced = hasPrice();
	if ((_priceTag != nullptr) != priced) {
		_whenReadySend = nullptr;
	}
	const auto resetSpoilers = priced || _priceTag;
	if (resetSpoilers) {
		for (auto &file : _list.files) {
			file.spoiler = false;
		}
		for (auto &block : _blocks) {
			block.toggleSpoilers(priced);
		}
	}
	if (!priced) {
		_priceTag = nullptr;
		_priceTagBg = QImage();
	} else if (!_priceTag) {
		_priceTag = std::make_unique<Ui::RpWidget>(_inner.data());
		const auto raw = _priceTag.get();

		raw->show();
		raw->paintRequest() | rpl::on_next([=] {
			if (_priceTagBg.isNull()) {
				_priceTagBg = preparePriceTagBg(raw->size());
			}
			QPainter(raw).drawImage(0, 0, _priceTagBg);
		}, raw->lifetime());

		auto price = _price.value() | rpl::map([=](uint64 amount) {
			auto result = Ui::Text::Colorized(Ui::CreditsEmoji());
			result.append(Lang::FormatCountDecimal(amount));
			return result;
		});
		auto text = tr::lng_paid_price(
			lt_price,
			std::move(price),
			tr::marked);
		const auto label = Ui::CreateChild<Ui::FlatLabel>(
			raw,
			QString(),
			st::paidTagLabel);
		std::move(
			text
		) | rpl::on_next([=](const TextWithEntities &text) {
			label->setMarkedText(text);
		}, label->lifetime());
		label->show();
		label->sizeValue() | rpl::on_next([=](QSize size) {
			const auto inner = QRect(QPoint(), size);
			const auto rect = inner.marginsAdded(st::paidTagPadding);
			raw->resize(rect.size());
			label->move(-rect.topLeft());
		}, label->lifetime());
		_inner->sizeValue() | rpl::on_next([=](QSize size) {
			raw->move(
				(size.width() - raw->width()) / 2,
				(size.height() - raw->height()) / 2);
		}, raw->lifetime());
	} else {
		_priceTag->raise();
		_priceTag->update();
		_priceTagBg = QImage();
	}
}

QImage SendFilesBox::preparePriceTagBg(QSize size) const {
	const auto ratio = style::DevicePixelRatio();
	const auto outer = _blocks.empty()
		? size
		: _inner->widgetAt(0)->geometry().size();
	auto bg = _blocks.empty()
		? QImage()
		: _blocks.front().generatePriceTagBackground();
	if (bg.isNull()) {
		bg = QImage(ratio, ratio, QImage::Format_ARGB32_Premultiplied);
		bg.fill(Qt::black);
	}

	auto result = QImage(size * ratio, QImage::Format_ARGB32_Premultiplied);
	result.setDevicePixelRatio(ratio);
	result.fill(Qt::black);
	auto p = QPainter(&result);
	auto hq = PainterHighQualityEnabler(p);
	p.drawImage(
		QRect(
			(size.width() - outer.width()) / 2,
			(size.height() - outer.height()) / 2,
			outer.width(),
			outer.height()),
		bg);
	p.fillRect(QRect(QPoint(), size), st::msgDateImgBg);
	p.end();

	const auto radius = std::min(size.width(), size.height()) / 2;
	return Images::Round(std::move(result), Images::CornersMask(radius));
}

void SendFilesBox::addMenuButton() {
	const auto details = _sendMenuDetails();
	if (!hasSendMenu(details)
		&& !_toPeer->isSecretChat()
		&& !canArchiveAll()
		&& !hasArchives()) {
		return;
	}

	const auto top = addTopButton(_st.files.menu);
	top->setClickedCallback(
		[=] {
		const auto &tabbed = _st.tabbed;
		_menu = base::make_unique_q<Ui::PopupMenu>(top, tabbed.menu);
		_menu->setForcedOrigin(Ui::PanelAnimation::Origin::TopRight);
		const auto position = QCursor::pos();
		if (canArchiveAll()) {
			_menu->addAction(
				tr::lng_folder_archive_pack(tr::now),
				[=] { archiveFiles(archivableIndices(false)); },
				&st::menuIconArchive);
		}
		if (hasArchives()) {
			_menu->addAction(
				tr::lng_folder_archive_unpack(tr::now),
				[=] { unpackArchives(); },
				&st::menuIconUnarchive);
		}
		const auto result = SendMenu::FillSendMenu(
			_menu.get(),
			_show,
			_sendMenuDetails(),
			_sendMenuCallback,
			&_st.tabbed.icons,
			position);
		if (!_toPeer->isSecretChat()) {
			if (result == SendMenu::FillMenuResult::Failed
				|| _menu->empty(
			)) {
				_menu = nullptr;
				return true;
			}
		} else {
			_menu->addAction(
				(_secretTtl
					? tr::lng_secret_chat_send_ttl_set(
						tr::now,
						lt_duration,
						Ui::FormatTTLTiny(_secretTtl))
					: tr::lng_secret_chat_send_ttl(
						tr::now)),
				[=] { editSecretTtl(); },
				&st::menuIconTimer);
		}
		_menu->popup(position);
		return true;
	});
}

void SendFilesBox::editSecretTtl() {
	_show->showBox(
		Box(
			SecretChatSendTtlBox,
			_secretTtl,
			crl::guard(
			this,
			[=](TimeId ttl) { _secretTtl = ttl; })));
}

void SendFilesBox::initSendWay() {
	_sendWay = [&] {
		auto result = Core::App().settings().sendFilesWay();
		result.setHasCompressedStickers(_list.hasSticker());
		if (_list.overrideGroupFiles) {
			result.setGroupFiles(*_list.overrideGroupFiles);
		}
		if ((_limits & SendFilesAllow::OnlyOne)
			&& (_list.files.size() > 1)) {
			result.setGroupFiles(true);
		}
		if (_list.overrideSendImagesAsPhotos == false) {
			if (!(_limits & SendFilesAllow::OnlyOne)
				|| !_list.hasSticker()) {
				result.setSendImagesAsPhotos(false);
			}
			return result;
		} else if (_list.overrideSendImagesAsPhotos == true) {
			result.setSendImagesAsPhotos(true);
			const auto silent = true;
			if (!checkWithWay(result, silent)) {
				result.setSendImagesAsPhotos(false);
			}
			return result;
		}
		const auto silent = true;
		if (!checkWithWay(result, silent)) {
			result.setSendImagesAsPhotos(!result.sendImagesAsPhotos());
		}
		return result;
	}();
	_sendWay.changes(
	) | rpl::on_next([=](SendFilesWay value) {
		const auto hidden = [&] {
			return _caption->isHidden();
		};
		const auto was = hidden();
		updateCaptionVisibility();
		updateEmojiPanelGeometry();
		applyBlockChanges();
		generatePreviewFrom(0);
		_inner->resizeToWidth(st::boxWideWidth);
		refreshControls();
		captionResized();
		if (was != hidden()) {
			updateBoxSize();
			updateControlsGeometry();
		}
		setInnerFocus();
	}, lifetime());
}

void SendFilesBox::updateCaptionVisibility() {
	const auto way = _sendWay.current();
	const auto can = _list.canAddCaption(way.sendImagesAsPhotos());
	_caption->setVisible(can);
	if (_emojiToggle) {
		_emojiToggle->setVisible(can);
	}
	if (_aiButton) {
		_aiButton->setVisible(can
			&& Ui::HasEnoughLinesForAi(&_show->session(), _caption.data()));
	}
}

void SendFilesBox::preparePreview() {
	generatePreviewFrom(0);
}

void SendFilesBox::generatePreviewFrom(int fromBlock) {
	Expects(fromBlock <= _blocks.size());

	using Type = Ui::PreparedFile::Type;

	_blocks.erase(_blocks.begin() + fromBlock, _blocks.end());

	const auto fromItem = _blocks.empty() ? 0 : _blocks.back().tillIndex();
	Assert(fromItem <= _list.files.size());

	auto albumStart = -1;
	for (auto i = fromItem, till = int(_list.files.size()); i != till; ++i) {
		const auto type = _list.files[i].type;
		// A video turned into a GIF leaves the album when it is sent.
		const auto separate = _list.files[i].sendsVideoAsGif();
		if (albumStart >= 0) {
			const auto albumCount = (i - albumStart);
			if ((type == Type::File)
				|| (type == Type::None)
				|| (type == Type::Music)
				|| separate
				|| (albumCount == Ui::MaxAlbumItems())) {
				pushBlock(std::exchange(albumStart, -1), i);
			} else {
				continue;
			}
		}
		if (type != Type::File
			&& type != Type::Music
			&& type != Type::None
			&& !separate) {
			if (albumStart < 0) {
				albumStart = i;
			}
			continue;
		}
		pushBlock(i, i + 1);
	}
	if (albumStart >= 0) {
		pushBlock(albumStart, _list.files.size());
	}
	if (_replyHeader) {
		_replyHeader->setRoundedShapeBelow(
			!_blocks.empty() && !_blocks.front().isSingleFile());
	}
}

void SendFilesBox::pushBlock(int from, int till) {
	const auto gifPaused = [show = _show] {
		return show->paused(Window::GifPauseReason::Layer);
	};
	const auto captionContext = Core::TextContext({
		.session = &_show->session(),
	});
	_blocks.emplace_back(
		_inner.data(),
		_st,
		&_list.files,
		from,
		till,
		captionContext,
		gifPaused,
		_sendWay.current());
	auto &block = _blocks.back();
	block.setSelectionMode(hasSelection());
	const auto widget = _inner->add(
		block.takeWidget(),
		QMargins(0, _inner->count() ? st::sendMediaRowSkip : 0, 0, 0));
	struct State {
		base::unique_qptr<Ui::PopupMenu> menu;
	};
	const auto state = widget->lifetime().make_state<State>();
	const auto openedOnce = widget->lifetime().make_state<bool>(false);
	const auto openInEditor = [=, show = _show](int index) {
		applyBlockChanges();

		auto done = [=](bool ok) {
			if (ok) {
				refreshAllAfterChanges(from);
			}
		};
		if (_list.files[index].canEditVideo()) {
			if (!_sendWay.current().sendImagesAsPhotos()) {
				return;
			}
			_videoEditorHint.opened(&show->session());
			Editor::OpenWithPreparedVideoFile(
				this,
				show,
				&_list,
				index,
				st::sendMediaPreviewSize,
				std::move(done),
				PhotoSideLimit(true));
			return;
		}
		if (!(*openedOnce)) {
			show->session().settings().incrementPhotoEditorHintShown();
			show->session().saveSettings();
		}
		*openedOnce = true;
		const auto videos = (_limits & SendFilesAllow::Videos);
		const auto animated = videos || (_limits & SendFilesAllow::Gifs);
		Editor::OpenWithPreparedFile(
			this,
			show,
			&_list.files[index],
			st::sendMediaPreviewSize,
			std::move(done),
			PhotoSideLimit(true),
			QSize(),
			animated,
			videos,
			[=] { return &_list.files[index]; });
	};
	const auto replaceAttachment = [=, show = _show](int index) {
		applyBlockChanges();

		const auto replace = [=](Ui::PreparedList list) {
			if (list.files.empty()) {
				return;
			}
			refreshAllAfterChanges(from, [&] {
				_list.files[index] = std::move(list.files.front());
			});
		};
		const auto checkSlowmode = [=](const Ui::PreparedList &list) {
			if (list.files.empty() || !(_limits & SendFilesAllow::OnlyOne)) {
				return true;
			}
			auto removing = std::move(_list.files[index]);
			std::swap(_list.files[index], _list.files.back());
			_list.files.pop_back();
			const auto result = _list.canBeSentInSlowmodeWith(list);
			_list.files.push_back(std::move(removing));
			std::swap(_list.files[index], _list.files.back());
			if (!result) {
				show->showToast(tr::lng_slowmode_no_many(tr::now));
				return false;
			}
			return true;
		};
		const auto checkRights = [=](const Ui::PreparedList &list) {
			if (list.files.empty()) {
				return true;
			}
			auto removing = std::move(_list.files[index]);
			std::swap(_list.files[index], _list.files.back());
			_list.files.pop_back();
			auto way = _sendWay.current();
			const auto has = _list.hasSticker()
				|| list.files.front().isSticker();
			way.setHasCompressedStickers(has);
			if (_limits & SendFilesAllow::OnlyOne) {
				way.setGroupFiles(true);
			}
			const auto silent = true;
			if (!checkWith(list, way, silent)
				&& (!(_limits & SendFilesAllow::OnlyOne) || !has)) {
				way.setSendImagesAsPhotos(!way.sendImagesAsPhotos());
			}
			const auto result = checkWith(list, way);
			_list.files.push_back(std::move(removing));
			std::swap(_list.files[index], _list.files.back());
			if (!result) {
				return false;
			}
			_sendWay = way;
			return true;
		};
		const auto checkResult = [=](const Ui::PreparedList &list) {
			return checkSlowmode(list) && checkRights(list);
		};
		const auto callback = [=](FileDialog::OpenResult &&result) {
			const auto premium = _show->session().premium();
			FileDialogCallback(
				std::move(result),
				checkResult,
				replace,
				premium,
				show);
		};

		FileDialog::GetOpenPath(
			this,
			tr::lng_choose_file(tr::now),
			FileDialog::AllOrImagesFilter(),
			crl::guard(this, callback));
	};
	const auto clearCover = [=](int index) {
		applyBlockChanges();
		refreshAllAfterChanges(from, [&] {
			auto &entry = _list.files[index];
			entry.videoCover = nullptr;
		});
	};
	const auto renameFile = [=](int fileIndex) {
		if (fileIndex < 0 || fileIndex >= _list.files.size()) {
			return;
		}
		const auto &file = _list.files[fileIndex];
		const auto canEditFileData = !SkipCaption(
			file,
			_sendWay.current());
		if (!canEditFileData) {
			return;
		}
		const auto allowExtensionEdit = file.path.isEmpty() && !file.archive;
		_show->show(Box(
			RenameFileBox,
			file.displayName,
			allowExtensionEdit,
			crl::guard(this, [=](QString newName) {
				const auto displayName = std::move(newName);
				_list.files[fileIndex].displayName = displayName;
				if (!setDisplayNameInSingleFilePreview(
						fileIndex,
						displayName)) {
					refreshAllAfterChanges(from);
				}
			})));
	};
	const auto showContextMenu = [=](
			int fileIndex,
			QPoint globalPosition,
			bool forceToLeft = false) {
		if (from >= till
			|| fileIndex < from
			|| fileIndex >= till
			|| fileIndex >= _list.files.size()) {
			return false;
		}
		state->menu = base::make_unique_q<Ui::PopupMenu>(
			widget,
			_st.tabbed.menu);
		if (forceToLeft) {
			using Origin = Ui::PanelAnimation::Origin;
			state->menu->setForcedOrigin(Origin::TopRight);
		}
		const auto &file = _list.files[fileIndex];
		state->menu->addAction(tr::lng_attach_replace(tr::now), [=] {
			replaceAttachment(fileIndex);
		}, &st::menuIconReplace);
		const auto onlyOne = (_limits & SendFilesAllow::OnlyOne);
		const auto allowsSingleVoice = !onlyOne
			|| (_list.files.size() == 1 && !_preparing);
		using Restriction = ChatRestriction;
		const auto canEnableVoice = (_limits & SendFilesAllow::Voice)
			&& allowsSingleVoice
			&& !Data::RestrictionError(
				_toPeer,
				Restriction::SendVoiceMessages);
		const auto canToggleVoice = file.canSendAsVoice()
			&& (file.sendAsVoice || canEnableVoice);
		if (canToggleVoice) {
			const auto wasVoice = file.sendAsVoice;
			const auto toggle = [=] {
				refreshAllAfterChanges(fileIndex, [&] {
					auto &item = _list.files[fileIndex];
					item.sendAsVoice = !wasVoice;
				});
			};
			Menu::AddCheckedAction(
				state->menu.get(),
				tr::lng_send_as_voice_message(tr::now),
				toggle,
				&st::menuIconSoundOn,
				wasVoice);
		}
		const auto compressed = _sendWay.current().sendImagesAsPhotos();
		const auto canOpenPhotoEditor = compressed
			&& (file.type == Ui::PreparedFile::Type::Photo);
		const auto canOpenVideoEditor = compressed && file.canEditVideo();
		if (canOpenPhotoEditor) {
			state->menu->addAction(tr::lng_context_draw(tr::now), [=] {
				openInEditor(fileIndex);
			}, &st::menuIconDraw);
		} else if (canOpenVideoEditor) {
			state->menu->addAction(tr::lng_context_edit_video(tr::now), [=] {
				openInEditor(fileIndex);
			}, &st::menuIconDraw);
		}
		const auto canEditFileData = !SkipCaption(
			file,
			_sendWay.current());
		if (canEditFileData) {
			state->menu->addAction(tr::lng_rename_file(tr::now), [=] {
				renameFile(fileIndex);
			}, &st::menuIconEdit);
			state->menu->addAction(
				tr::lng_context_upload_edit_caption(tr::now),
				[=] {
					const auto &file = _list.files[fileIndex];
					const auto count = int(_list.files.size());
					const auto sync = (fileIndex + 1 == count);
					const auto weak = base::make_weak(this);
					_show->show(Box(
						EditFileCaptionBox,
						_st,
						_toPeer,
						sync ? fieldText() : file.caption,
						[=](TextWithTags text) {
							if (!weak) {
								return true;
							} else if (!validateLength(text.text)) {
								return false;
							}
							if (fileIndex + 1 == int(_list.files.size())) {
								_caption->setTextWithTags(
									base::take(text));
							}
							_list.files[fileIndex].caption = text;
							if (!setCaptionInSingleFilePreview(
									fileIndex,
									text)) {
								refreshAllAfterChanges(from);
							}
							return true;
						}));
				},
					&st::menuIconCaptionShow);
		}
		const auto canToggleSpoiler = !_toPeer->isSecretChat()
			&& !hasPrice()
			&& _sendWay.current().sendImagesAsPhotos()
			&& (file.type == Ui::PreparedFile::Type::Photo
				|| file.type == Ui::PreparedFile::Type::Video);
		if (canToggleSpoiler) {
			const auto spoilered = file.spoiler;
			const auto &icons = _st.tabbed.icons;
			Menu::AddCheckedAction(
				state->menu.get(),
				tr::lng_context_spoiler_effect(tr::now),
				[=] {
					applyBlockChanges();
					refreshAllAfterChanges(from, [&] {
						auto &entry = _list.files[fileIndex];
						entry.spoiler = !spoilered;
					});
				},
				&icons.menuSpoiler,
				spoilered);
		}
		const auto ttlUser = _toPeer->asUser();
		const auto canSetTtl = !hasPrice()
			&& (_sendType == Api::SendType::Normal)
			&& _sendWay.current().sendImagesAsPhotos()
			&& (file.type == Ui::PreparedFile::Type::Photo
				|| file.type == Ui::PreparedFile::Type::Video)
			&& ttlUser
			&& !ttlUser->isSelf()
			&& !ttlUser->isBot();
		if (canSetTtl) {
			auto submenu = std::make_unique<Ui::PopupMenu>(
				state->menu.get(),
				state->menu->st());
			const auto current = file.ttlSeconds;
			const auto choose = [=](crl::time ttl) {
				applyBlockChanges();
				refreshAllAfterChanges(from, [&] {
					_list.files[fileIndex].ttlSeconds = ttl;
				});
			};
			const auto add = [&](const QString &label, crl::time value) {
				submenu->addAction(
					label,
					[=] { choose(value); },
					((current == value)
						? &st::mediaPlayerMenuCheck
						: nullptr));
			};
			add(tr::lng_ttl_period_once(tr::now), Data::kTimeToLiveSingleView);
			add(tr::lng_seconds(tr::now, lt_count, 3), 3);
			add(tr::lng_seconds(tr::now, lt_count, 10), 10);
			add(tr::lng_seconds(tr::now, lt_count, 30), 30);
			add(tr::lng_ttl_period_keep(tr::now), 0);
			const auto custom = (current > 0)
				&& (current != Data::kTimeToLiveSingleView)
				&& (current != 3)
				&& (current != 10)
				&& (current != 30);
			const auto chooseCustom = crl::guard(this, [=] {
				auto values = std::vector<TimeId>();
				auto phrases = std::vector<QString>();
				values.reserve(60);
				phrases.reserve(60);
				for (auto i = 1; i != 61; ++i) {
					values.push_back(i);
					phrases.push_back(tr::lng_seconds(tr::now, lt_count, i));
				}
				const auto initial = custom ? int(current) : 10;
				_show->show(Box([=](not_null<Ui::GenericBox*> box) {
					box->setTitle(tr::lng_ttl_period_menu());
					const auto take = Ui::TimePickerBox(
						box,
						values,
						phrases,
						initial);
					box->addButton(
						tr::lng_settings_save(),
						crl::guard(this, [=] {
							const auto value = take();
							box->closeBox();
							choose(value);
						}));
					box->addButton(tr::lng_cancel(), [=] {
						box->closeBox();
					});
				}));
			});
			submenu->addAction(
				(custom
					? tr::lng_ttl_period_custom_value(
						tr::now,
						lt_time,
						tr::lng_seconds_tiny(tr::now, lt_count, current))
					: tr::lng_ttl_period_custom(tr::now)),
				chooseCustom,
				(custom ? &st::mediaPlayerMenuCheck : nullptr));
			submenu->addSeparator();
			submenu->addAction(base::make_unique_q<Ui::Menu::MultilineAction>(
				submenu->menu(),
				submenu->st().menu,
				st::historyHasCustomEmoji,
				st::historyHasCustomEmojiPosition,
				TextWithEntities{ tr::lng_ttl_period_hint(tr::now) }));
			state->menu->addAction(
				tr::lng_ttl_period_menu(tr::now),
				std::move(submenu),
				&st::menuIconTTL);
		}
		const auto canEditCover = file.isVideoFile()
			&& (_toPeer->isBroadcast()
				|| _toPeer->isMegagroup()
				|| _toPeer->isChat()
				|| _toPeer->isSelf()
				|| _toPeer->isBot());
		if (canEditCover) {
			const auto edit = [=](Editor::CoverSource source) {
				applyBlockChanges();
				Editor::EditPreparedVideoCover(
					this,
					_show,
					source,
					&_list,
					fileIndex,
					[=] { refreshAllAfterChanges(from); });
			};
			SendMenu::AddEditCoverAction(state->menu.get(), edit);
			if (file.videoCover != nullptr) {
				state->menu->addAction(
					tr::lng_context_clear_cover(tr::now),
					[=] { clearCover(fileIndex); },
					&st::menuIconCancel);
			}
		}
		if (!compressed && !_preparing && !file.archive) {
			const auto selected = archivableIndices(true);
			if (!selected.empty()) {
				state->menu->addAction(
					tr::lng_folder_archive_pack_selected(tr::now),
					[=] { archiveFiles(selected); },
					&st::menuIconArchive);
			}
			if (!file.path.isEmpty()) {
				state->menu->addAction(
					(file.selected
						? tr::lng_folder_archive_deselect
						: tr::lng_folder_archive_select)(tr::now),
					[=] { toggleSelection(fileIndex); },
					&st::menuIconSelect);
			}
		}
		if (state->menu->empty()) {
			state->menu = nullptr;
			return false;
		}
		state->menu->popup(globalPosition);
		return true;
	};

	block.itemDeleteRequest(
	) | rpl::filter([=] {
		return !_removingIndex;
	}) | rpl::on_next([=](int index) {
		applyBlockChanges();

		_removingIndex = index;
		crl::on_main(this, [=] {
			const auto index = base::take(_removingIndex).value_or(-1);
			if (index < 0 || index >= _list.files.size()) {
				return;
			}
			// Just close the box if it is the only one.
			if (_list.files.size() == 1) {
				requestToTakeTextWithTags();
				closeBox();
				return;
			}
			removeFileWithUndo(index);
		});
	}, widget->lifetime());

	block.itemReplaceRequest(
	) | rpl::on_next([=](int index) {
		showContextMenu(index, QCursor::pos(), true);
	}, widget->lifetime());

	block.itemModifyRequest(
	) | rpl::on_next([=](int index) {
		openInEditor(index);
	}, widget->lifetime());

	block.itemRenameRequest(
	) | rpl::on_next([=](int index) {
		renameFile(index);
	}, widget->lifetime());

	block.itemSelectRequest(
	) | rpl::on_next([=](int index) {
		toggleSelection(index);
	}, widget->lifetime());

	block.orderUpdated() | rpl::on_next([=]{
		if (_priceTag) {
			_priceTagBg = QImage();
			_priceTag->update();
		}
	}, widget->lifetime());

	base::install_event_filter(widget, [=](
			not_null<QEvent*> e) {
		if (e->type() == QEvent::ContextMenu) {
			const auto mouse = static_cast<QContextMenuEvent*>(e.get());
			if (from >= till || from >= _list.files.size()) {
				return base::EventFilterResult::Continue;
			}
			auto fileIndex = from;
			if (const auto album = dynamic_cast<Ui::AlbumPreview*>(widget)) {
				const auto indexInBlock = album->indexFromPoint(mouse->pos());
				if (indexInBlock < 0) {
					return base::EventFilterResult::Continue;
				}
				fileIndex += indexInBlock;
			}
			if (fileIndex >= till || fileIndex >= _list.files.size()) {
				return base::EventFilterResult::Continue;
			}
			if (showContextMenu(fileIndex, mouse->globalPos())) {
				return base::EventFilterResult::Cancel;
			}
		}
		return base::EventFilterResult::Continue;
	}, widget->lifetime());
}

void SendFilesBox::refreshControls(bool initial) {
	refreshButtons();
	refreshPriceTag();
	refreshTitleText();
	updateSendWayControls();
	updateCaptionVisibility();
}

void SendFilesBox::setupSendWayControls() {
	const auto onlyOne = (_limits & SendFilesAllow::OnlyOne);
	const auto groupFilesFirst = (_list.hasGroupOption(onlyOne)
			&& (_list.overrideGroupFiles
				== _sendWay.current().groupFiles()))
		? Core::App().settings().sendFilesWay().groupFiles()
		: _sendWay.current().groupFiles();
	const auto asPhotosFirst = (_list.hasSendImagesAsPhotosOption(onlyOne)
			&& (_list.overrideSendImagesAsPhotos
				== _sendWay.current().sendImagesAsPhotos()))
		? Core::App().settings().sendFilesWay().sendImagesAsPhotos()
		: _sendWay.current().sendImagesAsPhotos();
	_groupFiles.create(
		this,
		tr::lng_send_grouped(tr::now),
		_sendWay.current().groupFiles(),
		_st.files.checkbox,
		_st.files.check);
	_sendImagesAsPhotos.create(
		this,
		tr::lng_send_as_documents(tr::now),
		!_sendWay.current().sendImagesAsPhotos(),
		_st.files.checkbox,
		_st.files.check);

	_sendWay.changes(
	) | rpl::on_next([=](SendFilesWay value) {
		_groupFiles->setChecked(value.groupFiles());
		_sendImagesAsPhotos->setChecked(!value.sendImagesAsPhotos());
	}, lifetime());

	_groupFiles->checkedChanges(
	) | rpl::on_next([=](bool checked) {
		auto sendWay = _sendWay.current();
		if (sendWay.groupFiles() == checked) {
			return;
		}
		sendWay.setGroupFiles(checked);
		if (checkWithWay(sendWay)) {
			_sendWay = sendWay;
		} else {
			Ui::PostponeCall(_groupFiles.data(), [=] {
				_groupFiles->setChecked(!checked);
			});
		}
	}, lifetime());

	_sendImagesAsPhotos->checkedChanges(
	) | rpl::on_next([=](bool checked) {
		auto sendWay = _sendWay.current();
		if (sendWay.sendImagesAsPhotos() == !checked) {
			return;
		}
		sendWay.setSendImagesAsPhotos(!checked);
		if (checkWithWay(sendWay)) {
			_sendWay = sendWay;
		} else {
			Ui::PostponeCall(_sendImagesAsPhotos.data(), [=] {
				_sendImagesAsPhotos->setChecked(!checked);
			});
		}
	}, lifetime());

	_wayRemember.create(
		this,
		tr::lng_remember(tr::now),
		false,
		_st.files.checkbox,
		_st.files.check);
	_wayRemember->hide();
	rpl::combine(
		_groupFiles->checkedValue(),
		_sendImagesAsPhotos->checkedValue()
	) | rpl::on_next([=](bool groupFiles, bool asDocuments) {
		_wayRemember->setVisible(
			(groupFiles != groupFilesFirst)
				|| ((!asDocuments) != asPhotosFirst));
		captionResized();
	}, lifetime());

	_hintLabel.create(this, st::editMediaHintLabel);
}

bool SendFilesBox::checkWithWay(Ui::SendFilesWay way, bool silent) const {
	return checkWith({}, way, silent);
}

bool SendFilesBox::checkWith(
		const Ui::PreparedList &added,
		Ui::SendFilesWay way,
		bool silent) const {
	if (!_check) {
		return true;
	}
	const auto compress = way.sendImagesAsPhotos();
	const auto &already = _list.files;
	for (const auto &file : ranges::views::concat(already, added.files)) {
		if (!_check(file, compress, silent)) {
			return false;
		}
	}
	return true;
}

void SendFilesBox::updateSendWayControls() {
	const auto onlyOne = (_limits & SendFilesAllow::OnlyOne);
	_groupFiles->setVisible(_list.hasGroupOption(onlyOne));
	_sendImagesAsPhotos->setVisible(
		_list.hasSendImagesAsPhotosOption(onlyOne));
	_sendImagesAsPhotos->setText((_list.files.size() > 1)
		? tr::lng_send_as_documents(tr::now)
		: tr::lng_send_as_documents_one(tr::now));

	const auto session = &_show->session();
	auto hint = _sendWay.current().sendImagesAsPhotos()
		? _videoEditorHint.text(session, _list)
		: QString();
	if (hint.isEmpty()
		&& session->settings().photoEditorHintShown()
		&& _list.canHaveEditorHintLabel()) {
		hint = tr::lng_edit_photo_editor_hint(tr::now);
	}
	_hintLabel->setText(hint);
	_hintLabel->setVisible(!hint.isEmpty());
}

void SendFilesBox::setupCaption() {
	const auto allow = [=](not_null<DocumentData*> emoji) {
		return Data::AllowEmojiWithoutPremium(_toPeer, emoji);
	};
	const auto show = _show;
	const auto chatStyle = InitMessageFieldHandlers({
		.session = &show->session(),
		.show = show,
		.field = _caption.data(),
		.customEmojiPaused = [=] {
			return show->paused(Window::GifPauseReason::Layer);
		},
		.allowPremiumEmoji = allow,
		.fieldStyle = &_st.files.caption,
	});
	setupCaptionAutocomplete();
	Ui::Emoji::SuggestionsController::Init(
		getDelegate()->outerContainer(),
		_caption,
		&_show->session(),
		{
			.suggestCustomEmoji = true,
			.allowCustomWithoutPremium = allow,
			.st = &_st.suggestions,
		});

	if (!_prefilledCaptionText.text.isEmpty()) {
		_caption->setTextWithTags(
			_prefilledCaptionText,
			Ui::InputField::HistoryAction::Clear);

		auto cursor = _caption->textCursor();
		cursor.movePosition(QTextCursor::End);
		_caption->setTextCursor(cursor);
	}
	_caption->setSubmitSettings(
		Core::App().settings().sendSubmitWay());
	const auto limit = Data::PremiumLimits(
		&_show->session()).captionLengthCurrent();
	const auto length = int(_prefilledCaptionText.text.size());
	_caption->setMaxLength(std::max(limit, length));

	_caption->heightChanges(
	) | rpl::on_next([=] {
		captionResized();
	}, _caption->lifetime());
	const auto submitRepeat = std::make_shared<bool>();
	base::install_event_filter(_caption->rawTextEdit(), [=](
			not_null<QEvent*> e) {
		if (e->type() == QEvent::KeyPress) {
			*submitRepeat = static_cast<QKeyEvent*>(e.get())->isAutoRepeat();
		}
		return base::EventFilterResult::Continue;
	});
	_caption->submits(
	) | rpl::on_next([=](Qt::KeyboardModifiers modifiers) {
		if (*submitRepeat) {
			return;
		}
		const auto ctrlShiftEnter = modifiers.testFlag(Qt::ShiftModifier)
			&& (modifiers.testFlag(Qt::ControlModifier)
				|| modifiers.testFlag(Qt::MetaModifier));
		send({}, ctrlShiftEnter);
	}, _caption->lifetime());
	_caption->cancelled(
	) | rpl::on_next([=] {
		if (hasSelection()) {
			return;
		}
		requestToTakeTextWithTags();
		closeBox();
	}, _caption->lifetime());
	_caption->setMimeDataHook([=](
			not_null<const QMimeData*> data,
			Ui::InputField::MimeAction action) {
		if (action == Ui::InputField::MimeAction::Check) {
			return CanAddFiles(data);
		} else if (action == Ui::InputField::MimeAction::Insert) {
			return addFiles(data);
		}
		Unexpected("action in MimeData hook.");
	});

	updateCaptionVisibility();
	setupEmojiPanel();

	rpl::single(rpl::empty_value()) | rpl::then(
		_caption->changes()
	) | rpl::on_next([=] {
		checkCharsLimitation();
		refreshMessagesCount();
	}, _caption->lifetime());

	if (!_toPeer->isSecretChat()) {
		_aiButton = Ui::SetupCaptionAiButton({
			.parent = this,
			.field = _caption.data(),
			.session = &_show->session(),
			.show = _show,
			.chatStyle = chatStyle,
		});
	}
}

void SendFilesBox::setupCaptionAutocomplete() {
	const auto parent = getDelegate()->outerContainer();
	ChatHelpers::InitFieldAutocomplete(_autocomplete, {
		.parent = parent,
		.show = _show,
		.field = _caption.data(),
		.peer = _toPeer,
		.features = [=] {
			auto result = ChatHelpers::ComposeFeatures();
			result.autocompleteCommands = false;
			result.suggestStickersByEmoji = false;
			return result;
		},
		.sendMenuDetails = _sendMenuDetails,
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

			auto field = Ui::MapFrom(parent, this, _caption->geometry());
			_autocomplete->setBoundings(QRect(
				field.x() - _caption->x(),
				st::defaultBox.margin.top(),
				width(),
				(field.y()
					+ _st.files.caption.textMargins.top()
					+ _st.files.caption.placeholderShift
					+ _st.files.caption.placeholderFont->height
					- st::defaultBox.margin.top())));
		});
	};
	for (auto w = (QWidget*)_caption.data(); w; w = w->parentWidget()) {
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

TextWithTags SendFilesBox::fieldText() const {
	return !_caption->isHidden()
		? _caption->getTextWithAppliedMarkdown()
		: TextWithTags();
}

void SendFilesBox::checkCharsLimitation() {
	const auto limits = Data::PremiumLimits(&_show->session());
	const auto caption = fieldText();
	const auto remove = caption.text.size() - limits.captionLengthCurrent();
	if ((remove > 0) && _emojiToggle) {
		if (!_charsLimitation) {
			_charsLimitation = base::make_unique_q<CharactersLimitLabel>(
				this,
				_emojiToggle.data(),
				style::al_top);
			_charsLimitation->show();
			Data::AmPremiumValue(
				&_show->session()
			) | rpl::on_next([=] {
				checkCharsLimitation();
			}, _charsLimitation->lifetime());
		}
		_charsLimitation->setLeft(remove);
	} else {
		if (_charsLimitation) {
			_charsLimitation = nullptr;
		}
	}
}

void SendFilesBox::setupEmojiPanel() {
	const auto container = getDelegate()->outerContainer();
	using Selector = ChatHelpers::TabbedSelector;
	_emojiPanel = base::make_unique_q<ChatHelpers::TabbedPanel>(
		container,
		ChatHelpers::TabbedPanelDescriptor{
			.ownedSelector = object_ptr<Selector>(
				nullptr,
				ChatHelpers::TabbedSelectorDescriptor{
					.show = _show,
					.st = _st.tabbed,
					.level = Window::GifPauseReason::Layer,
					.mode = ChatHelpers::TabbedSelector::Mode::EmojiOnly,
					.features = {
						.stickersSettings = false,
						.openStickerSets = false,
					},
				}),
		});
	_emojiPanel->setDesiredHeightValues(
		1.,
		st::emojiPanMinHeight / 2,
		st::emojiPanMinHeight);
	_emojiPanel->hide();
	_emojiPanel->selector()->setCurrentPeer(_toPeer);
	_emojiPanel->selector()->setAllowEmojiWithoutPremium(
		_limits & SendFilesAllow::EmojiWithoutPremium);
	_emojiPanel->selector()->emojiChosen(
	) | rpl::on_next([=](ChatHelpers::EmojiChosen data) {
		Ui::InsertEmojiAtCursor(_caption->textCursor(), data.emoji);
	}, lifetime());
	_emojiPanel->selector()->customEmojiChosen(
	) | rpl::on_next([=](ChatHelpers::FileChosen data) {
		const auto info = data.document->sticker();
		if (info
			&& info->setType == Data::StickersType::Emoji
			&& !_show->session().premium()
			&& !Data::AllowEmojiWithoutPremium(_toPeer, data.document)) {
			ShowPremiumPreviewBox(_show, PremiumFeature::AnimatedEmoji);
		} else {
			ChatHelpers::InsertEmojiFromPicker(_caption.data(), data);
		}
	}, lifetime());

	const auto filterCallback = [=](not_null<QEvent*> event) {
		emojiFilterForGeometry(event);
		return base::EventFilterResult::Continue;
	};
	_emojiFilter.reset(base::install_event_filter(container, filterCallback));

	_emojiToggle.create(this, _st.files.emoji);
	_emojiToggle->setVisible(!_caption->isHidden());
	_emojiToggle->installEventFilter(_emojiPanel);
	_emojiToggle->addClickHandler([=] {
		_emojiPanel->toggleAnimated();
	});
}

void SendFilesBox::emojiFilterForGeometry(not_null<QEvent*> event) {
	const auto type = event->type();
	if (type == QEvent::Move || type == QEvent::Resize) {
		// updateEmojiPanelGeometry uses not only container geometry, but
		// also container children geometries that will be updated later.
		crl::on_main(this, [=] { updateEmojiPanelGeometry(); });
	}
}

void SendFilesBox::updateEmojiPanelGeometry() {
	const auto parent = _emojiPanel->parentWidget();
	const auto global = _emojiToggle->mapToGlobal({ 0, 0 });
	const auto local = parent->mapFromGlobal(global);
	_emojiPanel->moveBottomRight(
		local.y(),
		local.x() + _emojiToggle->width() * 3);
}

void SendFilesBox::captionResized() {
	updateBoxSize();
	updateControlsGeometry();
	updateEmojiPanelGeometry();
	update();
}

bool SendFilesBox::addFiles(
		not_null<const QMimeData*> data,
		std::optional<bool> overrideSendImagesAsPhotos) {
	const auto premium = _show->session().premium();
	const auto urls = Core::ReadMimeUrls(data);
	const auto folder = Storage::SingleFolderPath(urls);
	if (!folder.isEmpty()) {
		if (overrideSendImagesAsPhotos == false) {
			const auto files = Storage::FolderFilesForSending(folder);
			return !files.isEmpty()
				&& addFiles(Storage::PrepareMediaList(
					files,
					st::sendMediaPreviewSize,
					premium));
		}
		auto list = Ui::PreparedList();
		list.files.push_back(Storage::PrepareFolderArchive(folder));
		return addFiles(std::move(list));
	}
	auto list = [&] {
		auto result = CanAddUrls(urls)
			? Storage::PrepareMediaList(
				urls,
				st::sendMediaPreviewSize,
				premium)
			: Ui::PreparedList(
				Ui::PreparedList::Error::EmptyFile,
				QString());
		if (result.error == Ui::PreparedList::Error::None) {
			return result;
		} else if (auto read = Core::ReadMimeImage(data)) {
			return Storage::PrepareMediaFromImage(
				std::move(read.image),
				std::move(read.content),
				st::sendMediaPreviewSize);
		}
		return result;
	}();
	if (overrideSendImagesAsPhotos.has_value()) {
		list.overrideSendImagesAsPhotos = overrideSendImagesAsPhotos;
	}
	return addFiles(std::move(list));
}

void SendFilesBox::applySendImagesAsPhotosOverride(
		const Ui::PreparedList &list) {
	if (!list.overrideSendImagesAsPhotos.has_value()) {
		return;
	}
	_list.overrideSendImagesAsPhotos = list.overrideSendImagesAsPhotos;
	auto candidate = _sendWay.current();
	candidate.setSendImagesAsPhotos(*list.overrideSendImagesAsPhotos);
	if (checkWith(list, candidate, true)) {
		_sendWay = candidate;
	}
}

bool SendFilesBox::addFiles(Ui::PreparedList list) {
	if (list.error != Ui::PreparedList::Error::None) {
		return false;
	}
	applySendImagesAsPhotosOverride(list);
	const auto count = int(_list.files.size());
	_list.filesToProcess.insert(
		_list.filesToProcess.end(),
		std::make_move_iterator(list.files.begin()),
		std::make_move_iterator(list.files.end()));
	_list.filesToProcess.insert(
		_list.filesToProcess.end(),
		std::make_move_iterator(list.filesToProcess.begin()),
		std::make_move_iterator(list.filesToProcess.end()));
	enqueueNextPrepare();
	if (_list.files.size() > count) {
		refreshAllAfterChanges(count);
	}
	return true;
}

void SendFilesBox::addPreparedAsyncFile(Ui::PreparedFile &&file) {
	Expects(file.information != nullptr);

	_preparing = std::nullopt;
	const auto count = int(_list.files.size());
	addFile(std::move(file));
	enqueueNextPrepare();
	if (_list.files.size() > count) {
		refreshAllAfterChanges(count);
	}
	if (_preparing) {
		return;
	} else if (const auto onstack = base::take(_whenReadySend)) {
		onstack();
	}
}

void SendFilesBox::addFile(Ui::PreparedFile &&file) {
	// canBeSentInSlowmode checks for non empty filesToProcess.
	auto saved = base::take(_list.filesToProcess);
	_list.files.push_back(std::move(file));
	const auto lastOk = [&] {
		auto way = _sendWay.current();
		if (_limits & SendFilesAllow::OnlyOne) {
			way.setGroupFiles(true);
			if (!_list.canBeSentInSlowmode()) {
				return false;
			}
		} else if (!checkWithWay(way)) {
			return false;
		}
		_sendWay = way;
		return true;
	}();
	if (!lastOk) {
		_list.files.pop_back();
	}
	_list.filesToProcess = std::move(saved);
}

void SendFilesBox::refreshTitleText() {
	using Type = Ui::PreparedFile::Type;
	const auto count = int(_list.files.size());
	if (count > 1) {
		const auto imagesCount = ranges::count(
			_list.files,
			Type::Photo,
			&Ui::PreparedFile::type);
		_titleText = (imagesCount == count)
			? tr::lng_send_images_selected(tr::now, lt_count, count)
			: tr::lng_send_files_selected(tr::now, lt_count, count);
	} else {
		const auto type = _list.files.empty()
			? Type::None
			: _list.files.front().type;
		_titleText = (type == Type::Photo)
			? tr::lng_send_image(tr::now)
			: (type == Type::Video)
			? tr::lng_send_video(tr::now)
			: tr::lng_send_file(tr::now);
	}
	_titleHeight = st::boxTitleHeight;
}

void SendFilesBox::updateBoxSize() {
	auto footerHeight = 0;
	if (!_caption->isHidden()) {
		footerHeight += st::boxPhotoCaptionSkip + _caption->height();
	}
	footerHeight += _replyHeaderHeight.current();
	const auto pairs = std::array<std::pair<RpWidget*, int>, 4>{ {
		{ _groupFiles.data(), st::boxPhotoCompressedSkip },
		{ _sendImagesAsPhotos.data(), st::boxPhotoCompressedSkip },
		{ _wayRemember.data(), st::boxPhotoCompressedSkip },
		{ _hintLabel.data(), st::editMediaLabelMargins.top() },
	} };
	for (const auto &pair : pairs) {
		const auto pointer = pair.first;
		if (pointer && !pointer->isHidden()) {
			footerHeight += pair.second + pointer->heightNoMargins();
		}
	}
	_footerHeight = footerHeight;
}

void SendFilesBox::keyPressEvent(QKeyEvent *e) {
	if (e->matches(QKeySequence::Open)) {
		openDialogToAddFileToAlbum();
	} else if (e->key() == Qt::Key_Enter || e->key() == Qt::Key_Return) {
		if (e->isAutoRepeat()) {
			return;
		}
		const auto modifiers = e->modifiers();
		const auto ctrl = modifiers.testFlag(Qt::ControlModifier)
			|| modifiers.testFlag(Qt::MetaModifier);
		const auto shift = modifiers.testFlag(Qt::ShiftModifier);
		send({}, ctrl && shift);
	} else if (e->key() == Qt::Key_Escape && clearSelection()) {
		e->accept();
	} else {
		BoxContent::keyPressEvent(e);
	}
}

void SendFilesBox::paintEvent(QPaintEvent *e) {
	BoxContent::paintEvent(e);

	if (!_titleText.isEmpty()) {
		auto p = QPainter(this);

		p.setFont(st::boxTitleFont);
		p.setPen(getDelegate()->style().title.textFg);
		Ui::DrawTextLeft(
			p,
			st::boxPhotoTitlePosition.x(),
			st::boxTitlePosition.y() - st::boxTopMargin,
			width(),
			_titleText);
	}
}

void SendFilesBox::resizeEvent(QResizeEvent *e) {
	BoxContent::resizeEvent(e);
	updateControlsGeometry();
}

void SendFilesBox::hideEvent(QHideEvent *e) {
	_priceOnHide = tagPrice();
	BoxContent::hideEvent(e);
}

void SendFilesBox::updateControlsGeometry() {
	auto bottom = height();
	if (!_caption->isHidden()) {
		_caption->resize(st::sendMediaPreviewSize, _caption->height());
		_caption->moveToLeft(
			st::boxPhotoPadding.left(),
			bottom - _caption->height());
		bottom -= st::boxPhotoCaptionSkip + _caption->height();

		if (_emojiToggle) {
			_emojiToggle->moveToLeft(
				(st::boxPhotoPadding.left()
					+ st::sendMediaPreviewSize
					- _emojiToggle->width()),
				_caption->y() + st::boxAttachEmojiTop);
			_emojiToggle->update();
		}
		if (_aiButton) {
			Ui::UpdateCaptionAiButtonGeometry(_aiButton, _caption.data());
			_aiButton->raise();
		}
	}
	const auto pairs = std::array<std::pair<RpWidget*, int>, 4>{ {
		{ _hintLabel.data(), st::editMediaLabelMargins.top() },
		{ _groupFiles.data(), st::boxPhotoCompressedSkip },
		{ _sendImagesAsPhotos.data(), st::boxPhotoCompressedSkip },
		{ _wayRemember.data(), st::boxPhotoCompressedSkip },
	} };
	for (const auto &pair : ranges::views::reverse(pairs)) {
		const auto pointer = pair.first;
		if (pointer && !pointer->isHidden()) {
			pointer->moveToLeft(
				st::boxPhotoPadding.left(),
				bottom - pointer->heightNoMargins());
			bottom -= pair.second + pointer->heightNoMargins();
		}
	}
	const auto replyH = _replyHeaderHeight.current();
	const auto replyTopOverlap = std::min(st::boxPhotoCaptionSkip, replyH);
	const auto replyTop = _titleHeight.current() - replyTopOverlap;
	if (_replyHeader) {
		_replyHeader->setGeometry(0, replyTop, width(), replyH);
	}
	_scroll->resize(width(), bottom - replyTop - replyH);
	_scroll->move(0, replyTop + replyH);
}

void SendFilesBox::showFinished() {
	if (const auto raw = _autocomplete.get()) {
		InvokeQueued(raw, [=] {
			raw->raise();
		});
	}
}

rpl::producer<TextWithTags> SendFilesBox::takeTextWithTagsRequests() const {
	return _textWithTagsRequests.events();
}

void SendFilesBox::requestToTakeTextWithTags() {
	if (_caption->isHidden()) {
		return;
	}
	const auto text = _caption->getTextWithTags();
	if (text.text.isEmpty()) {
		return;
	}
	_textTaken = true;
	_textWithTagsRequests.fire_copy(text);
}

void SendFilesBox::setInnerFocus() {
	if (!_caption->isHidden()) {
		_caption->setFocusFast();
	} else {
		BoxContent::setInnerFocus();
	}
}

void SendFilesBox::saveSendWaySettings(bool rememberAll) {
	auto way = _sendWay.current();
	auto oldWay = Core::App().settings().sendFilesWay();
	if (!rememberAll) {
		way.setGroupFiles(oldWay.groupFiles());
		way.setSendImagesAsPhotos(oldWay.sendImagesAsPhotos());
	} else if (_groupFiles->isHidden()) {
		way.setGroupFiles(oldWay.groupFiles());
	}
	if (rememberAll && _sendImagesAsPhotos->isHidden()) {
		way.setSendImagesAsPhotos(oldWay.sendImagesAsPhotos());
	}
	if (way != oldWay) {
		Core::App().settings().setSendFilesWay(way);
		Core::App().saveSettingsDelayed();
	}
}

bool SendFilesBox::validateLength(const QString &text) const {
	const auto session = &_show->session();
	const auto limit = Data::PremiumLimits(session).captionLengthCurrent();
	const auto remove = int(text.size()) - limit;
	if (remove <= 0) {
		return true;
	}
	_show->showBox(
		Box(CaptionLimitReachedBox, session, remove, &_st.premium));
	return false;
}

void SendFilesBox::send(
		Api::SendOptions options,
		bool ctrlShiftEnter) {
	if (options.scheduled
		&& ranges::any_of(_list.files, &Ui::PreparedFile::ttlSeconds)) {
		showToast(tr::lng_ttl_no_schedule(tr::now));
		return;
	} else if (options.scheduled && hasEphemeralCommand()) {
		showToast(tr::lng_ephemeral_cant_schedule(tr::now));
		return;
	}
	if ((_sendType == Api::SendType::Scheduled
		|| _sendType == Api::SendType::ScheduledToUser)
		&& !options.scheduled) {
		auto child = _sendMenuDetails();
		child.spoiler = SendMenu::SpoilerState::None;
		child.caption = SendMenu::CaptionState::None;
		child.photoQuality = SendMenu::PhotoQualityState::None;
		child.price = std::nullopt;
		return SendMenu::DefaultCallback(_show, sendCallback())(
			{ .type = SendMenu::ActionType::Schedule },
			child);
	}
	if (!options.price) {
		options.price = tagPrice();
	}
	const auto group = _toPeer->isChat() || _toPeer->isMegagroup();
	const auto queryComposer = _privateReplyId || (_preparing && group);
	const auto composer = (queryComposer && _composerReplyTo)
		? _composerReplyTo()
		: SendFilesComposerReply();
	if (_preparing && group) {
		const auto &ephemeral = _show->session().ephemeralMessages();
		if (ephemeral.isEphemeralBotReply(_replyTo.messageId)
			|| (composer.sendReply != _dismissedReplyId
				&& ephemeral.isEphemeralBotReply(composer.sendReply))) {
			_whenReadySend = nullptr;
			showToast(tr::lng_ephemeral_reply_single_message(tr::now));
			return;
		}
	}
	const auto explicitInComposer = !_replyTo.messageId
		&& composer.explicitReply;
	if (_privateReplyHiding
		|| (_privateReplyId
			&& (composer.sendReply != _privateReplyId
				|| explicitInComposer
				|| (_replyTo.messageId
					&& _replyTo.messageId != _privateReplyId)))
		|| (_preparing
			&& explicitInComposer
			&& composer.explicitReply != _dismissedReplyId)) {
		if (_preparing) {
			_whenReadySend = nullptr;
		}
		return;
	} else if (_preparing) {
		const auto privateReply = _cancelQueuedIfPrivateReplyGone
			&& _show->session().ephemeralMessages().isEphemeralBotReply(
				_replyTo.messageId);
		const auto privateReplyId = privateReply
			? _replyTo.messageId
			: FullMsgId();
		_whenReadySend = [=] {
			if (!privateReplyId || privateReplyId == _replyTo.messageId) {
				send(options, ctrlShiftEnter);
			}
		};
		return;
	}
	if (options.price && !hasPrice()) {
		refreshPriceTag();
		return;
	}

	const auto way = _sendWay.current();
	if (ranges::any_of(_list.files, &Ui::PreparedFile::sendAsVoice)) {
		if ((_limits & SendFilesAllow::OnlyOne)
			&& !_list.canBeSentInSlowmode()) {
			showToast(tr::lng_slowmode_no_many(tr::now));
			return;
		}
		if (const auto error = Data::RestrictionError(
				_toPeer,
				ChatRestriction::SendVoiceMessages)) {
			Data::ShowSendErrorToast(_show, _toPeer, error);
			return;
		}
	}

	for (auto &item : _list.files) {
		item.spoiler = false;
	}
	applyBlockChanges();
	for (auto &item : _list.files) {
		item.sendLargePhotos = way.sendLargePhotos();
	}

	if ((_limits & SendFilesAllow::OnlyOne)
		&& (_list.files.size() > 1)
		&& ranges::any_of(_list.files, [](const auto &file) {
			return file.hasAnimatedEditScene();
		})) {
		showToast(tr::lng_slowmode_no_many(tr::now));
		return;
	}

	if (_confirmedCallback) {
		auto caption = fieldText();
		if (!validateLength(caption.text)) {
			return;
		}
		for (const auto &file : _list.files) {
			if (!SkipCaption(file, way)
				&& !validateLength(file.caption.text)) {
				return;
			}
		}
		if (_list.files.size() > 1) {
			const auto history = _toPeer->owner().history(_toPeer);
			const auto last = &_list.files.back(); // gets the common caption
			if (IsEphemeralCommandFileCaption(history, caption)
				|| ranges::any_of(_list.files, [&](const auto &file) {
					return (&file != last)
						&& !SkipCaption(file, way)
						&& IsEphemeralCommandFileCaption(
							history,
							file.caption);
				})) {
				showToast(tr::lng_ephemeral_command_single_message(tr::now));
				return;
			}
		}
		_confirmed = true;
		const auto animated = (_limits & SendFilesAllow::Gifs)
			|| (_limits & SendFilesAllow::Videos);
		Storage::ApplyModifications(_list, animated);
		saveSendWaySettings(_wayRemember && _wayRemember->checked());
		options.fromStickerSet = !_caption->isHidden()
			&& ChatHelpers::HasEmojiFromPack(_caption.data());
		options.invertCaption = _invertCaption;
		if (_secretTtl > 0) {
			options.ttlSeconds = _secretTtl;
		}
		if (options.price > 0) {
			for (auto &file : _list.files) {
				file.spoiler = false;
			}
		}
		for (auto &file : _list.files) {
			if (SkipCaption(file, way)) {
				file.caption = {};
			}
		}
		if (!way.sendImagesAsPhotos()) {
			for (auto &file : _list.files) {
				file.ttlSeconds = 0;
			}
		}

		Assert(_list.filesToProcess.empty());

		auto groupsWay = way;
		if (ranges::any_of(_list.files, &Ui::PreparedFile::ttlSeconds)) {
			groupsWay.setGroupFiles(false);
		}
		auto groups = DivideByGroups(
			std::move(_list),
			groupsWay,
			(_limits & SendFilesAllow::OnlyOne));
		auto bundle = PrepareFilesBundle(
			std::move(groups),
			way,
			ctrlShiftEnter);

		if (!bundle->groups.empty()) {
			auto &group = bundle->groups.back();
			auto &files = group.list.files;
			if (!files.empty()) {
				auto &captioned = (group.type == Ui::AlbumType::PhotoVideo)
					? files.front()
					: files.back();
				if (!SkipFieldCaption(captioned, way)) {
					captioned.caption = std::move(caption);
				}
			}
		}

		if (group && (bundle->totalCount == 1)) {
			options.groupEphemeralFileCommand = IsEphemeralCommandFileCaption(
				_toPeer->owner().history(_toPeer),
				bundle->groups.front().list.files.front().caption);
		}
		_confirmed = true;
		_confirmedCallback(std::move(bundle), options, _replyTo);
	}
	closeBox();
}

bool SendFilesBox::hasEphemeralCommand() const {
	const auto way = _sendWay.current();
	const auto &ephemeral = _show->session().ephemeralMessages();
	const auto command = [&](const TextWithTags &caption) {
		return ephemeral.hasEphemeralCommand(_toPeer, caption.text);
	};
	return (!_list.files.empty()
			&& !SkipFieldCaption(_list.files.back(), way)
			&& command(fieldText()))
		|| ranges::any_of(_list.files, [&](const Ui::PreparedFile &file) {
			return !SkipCaption(file, way) && command(file.caption);
		});
}

void SendFilesBox::stash() {
	if (!_stashCallback || (_stashCheck && !_stashCheck())) {
		return;
	} else if (_preparing && !Core::App().passcodeLocked()) {
		_whenReadySend = [=] { stash(); };
		return;
	}
	for (auto &item : _list.files) {
		item.spoiler = false;
	}
	applyBlockChanges();

	const auto count = int(_list.files.size())
		+ int(_list.filesToProcess.size())
		+ (_preparing ? 1 : 0);
	if ((count > kStashFilesLimit)
		|| (_list.memoryUsage() > kStashFilesMemoryLimit)) {
		showToast(tr::lng_stash_files_limit(tr::now));
		return;
	}
	if (_preparing) {
		_list.filesToProcess.push_front(*base::take(_preparing));
	}
	const auto way = _sendWay.current();
	_list.overrideSendImagesAsPhotos = way.sendImagesAsPhotos();
	_list.overrideGroupFiles = way.groupFiles();
	_list.price = isVisible() ? tagPrice() : _priceOnHide;
	_list.invertCaption = _invertCaption;
	_stashed = true;
	const auto onstack = base::take(_stashCallback);
	auto stashed = SendFilesStashed{
		.list = std::move(_list),
		.caption = _caption->getTextWithTags(),
		.replyTo = _replyTo,
		.privateReplyId = (_privateReplyId
			? _privateReplyId
			: _closedPrivateReplyId),
	};
	closeBox();
	onstack(std::move(stashed));
}

void SendFilesBox::sendWithOptions(Api::SendOptions options) {
	options.price = _list.price;
	send(options, false);
}

Fn<void(Api::SendOptions)> SendFilesBox::sendCallback() {
	const auto shown = tagPrice();
	return crl::guard(this, [=](Api::SendOptions options) {
		if (tagPrice() == shown) {
			send(options, false);
		}
	});
}

SendFilesBox::~SendFilesBox() = default;
