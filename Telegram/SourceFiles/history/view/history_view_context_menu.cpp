/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_context_menu.h"

#include "api/api_attached_stickers.h"
#include "api/api_editing.h"
#include "api/api_global_privacy.h"
#include "api/api_polls.h"
#include "api/api_report.h"
#include "api/api_ringtones.h"
#include "api/api_stickers_creator.h"
#include "api/api_suggest_post.h"
#include "api/api_toggling_media.h" // Api::ToggleFavedSticker
#include "api/api_transcribes.h"
#include "api/api_who_reacted.h"
#include "apiwrap.h"
#include "base/platform/base_platform_info.h"
#include "base/qt/qt_key_modifiers.h"
#include "base/call_delayed.h"
#include "base/unixtime.h"
#include "boxes/delete_messages_box.h"
#include "boxes/moderate_messages_box.h"
#include "boxes/pin_messages_box.h"
#include "boxes/report_messages_box.h"
#include "boxes/star_gift_box.h"
#include "boxes/sticker_set_box.h"
#include "boxes/stickers_box.h"
#include "boxes/translate_box.h"
#include "chat_helpers/message_field.h" // FactcheckFieldIniter.
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/file_utilities.h"
#include "core/shortcuts.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/factchecks.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_channel.h"
#include "data/data_document.h"
#include "data/data_file_click_handler.h"
#include "data/data_forum_topic.h"
#include "data/data_groups.h"
#include "data/data_media_types.h"
#include "data/data_message_reactions.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_poll.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "data/data_user.h"
#include "history/view/controls/history_view_suggest_options.h"
#include "history/view/media/menu/history_view_poll_menu.h"
#include "history/view/media/history_view_media.h"
#include "history/view/media/history_view_save_document_action.h"
#include "history/view/media/history_view_web_page.h"
#include "history/view/reactions/history_view_reactions_list.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_list_widget.h"
#include "history/view/history_view_reaction_preview.h"
#include "history/view/history_view_schedule_box.h"
#include "history/view/history_view_visit_actions.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h"
#include "history/history_item_text.h"
#include "info/statistics/info_statistics_widget.h"
#include "info/info_memento.h"
#include "iv/editor/iv_editor_session.h"
#include "iv/iv_rich_message_html_export.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "media/audio/media_audio.h"
#include "media/player/media_player_instance.h"
#include "menu/menu_item_download_files.h"
#include "menu/menu_item_rate_transcribe.h"
#include "menu/menu_item_rate_transcribe_session.h"
#include "menu/menu_send.h"
#include "menu/menu_timecode_action.h"
#include "secret_chats/secret_chats_file_access.h"
#include "secret_chats/secret_chats_instance.h"
#include "settings/sections/settings_premium.h"
#include "tgw/tgw_log_box.h"
#include "tgw/tgw_selection.h"
#include "ui/boxes/confirm_box.h"
#include "ui/boxes/edit_factcheck_box.h"
#include "ui/boxes/report_box_graphics.h"
#include "ui/boxes/show_or_premium_box.h"
#include "ui/controls/delete_message_context_action.h"
#include "ui/controls/who_reacted_context_action.h"
#include "ui/effects/ripple_animation.h"
#include "ui/image/image.h"
#include "ui/text/format_song_document_name.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/menu/menu_action.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/menu/menu_common.h"
#include "ui/widgets/menu/menu_multiline_action.h"
#include "ui/widgets/menu/menu_separator.h"
#include "ui/widgets/pill_tabs.h"
#include "ui/widgets/popup_menu.h"
#include "ui/delayed_activation.h"
#include "ui/dynamic_image.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/ui_utility.h"
#include "window/window_controller.h"
#include "window/window_peer_menu.h"
#include "window/window_peer_menu_contact.h"
#include "window/window_session_controller.h"

#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_iv.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"

#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>
#include <QtGui/QPainter>
#include <QtGui/QScreen>

namespace HistoryView {
namespace {

constexpr auto kRescheduleLimit = 20;
constexpr auto kTagNameLimit = 12;
constexpr auto kPublicPostLinkToastDuration = 4 * crl::time(1000);

class RevertAction final : public Ui::Menu::ItemBase {
public:
	RevertAction(
		not_null<Ui::Menu::Menu*> parent,
		const style::Menu &st,
		Fn<void()> callback);

	void handleKeyPress(not_null<QKeyEvent*> e) override;

private:
	QPoint prepareRippleStartPosition() const override;
	QImage prepareRippleMask() const override;

	int contentHeight() const override;

	void prepare();
	[[nodiscard]] int countAboutWidth(int outerWidth) const;
	void resizeToMenuWidth(int width);
	void paint(QPainter &p);

	const style::Menu &_st;

	Ui::Text::String _text;
	Ui::Text::String _about = { 1 };
	int _textWidth = 0;
	int _aboutWidth = 0;
	int _height = 0;

};

RevertAction::RevertAction(
	not_null<Ui::Menu::Menu*> parent,
	const style::Menu &st,
	Fn<void()> callback)
: ItemBase(parent, st)
, _st(st) {
	setAcceptBoth(true);
	prepare();
	setActionTriggered(std::move(callback));

	parent->widthValue(
	) | rpl::on_next([=](int width) {
		if (width > 0) {
			resizeToMenuWidth(width);
		}
	}, lifetime());

	paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(this);
		paint(p);
	}, lifetime());

	enableMouseSelecting();
}

void RevertAction::prepare() {
	_text.setText(
		_st.itemStyle,
		tr::lng_ephemeral_revert(tr::now),
		kPlainTextOptions);
	_about.setText(
		st::historyRevertItemAboutStyle,
		tr::lng_ephemeral_revert_about(tr::now),
		kPlainTextOptions);

	const auto &padding = _st.itemPadding;
	const auto added = padding.left() + padding.right();
	const auto goodWidth = added
		+ std::max(_text.maxWidth(), countAboutWidth(_st.widthMax));
	const auto w = std::clamp(goodWidth, _st.widthMin, _st.widthMax);
	setMinWidth(w);
	resizeToMenuWidth(w);
}

int RevertAction::countAboutWidth(int outerWidth) const {
	const auto &padding = _st.itemPadding;
	const auto added = padding.left() + padding.right();
	const auto available = std::max(outerWidth - added, 1);
	return Ui::Text::CountOptimalTextSize(
		_about,
		std::min(std::max(_st.widthMin - added, 1), available),
		available).width();
}

void RevertAction::resizeToMenuWidth(int width) {
	const auto &padding = _st.itemPadding;
	const auto added = padding.left() + padding.right();
	_textWidth = std::max(width - added, 1);
	_aboutWidth = countAboutWidth(width);
	_height = st::ttlItemPadding.top()
		+ _st.itemStyle.font->height
		+ _about.countHeight(_aboutWidth)
		+ st::ttlItemPadding.bottom();
	resize(width, contentHeight());
	update();
}

void RevertAction::paint(QPainter &p) {
	const auto selected = isSelected();
	if (selected && _st.itemBgOver->c.alpha() < 255) {
		p.fillRect(0, 0, width(), _height, _st.itemBg);
	}
	p.fillRect(0, 0, width(), _height, selected ? _st.itemBgOver : _st.itemBg);
	if (isEnabled()) {
		paintRipple(p, 0, 0);
	}

	const auto normalHeight = _st.itemPadding.top()
		+ _st.itemStyle.font->height
		+ _st.itemPadding.bottom();
	const auto deltaHeight = _height - normalHeight;
	st::menuIconRestoreAttention.paint(
		p,
		_st.itemIconPosition + QPoint(0, deltaHeight / 2),
		width());

	p.setPen(selected ? _st.itemFgOver : _st.itemFg);
	_text.drawLeftElided(
		p,
		_st.itemPadding.left(),
		st::ttlItemPadding.top(),
		_textWidth,
		width());
	_about.drawLeft(
		p,
		_st.itemPadding.left(),
		st::ttlItemPadding.top() + _st.itemStyle.font->height,
		_aboutWidth,
		width());
}

QPoint RevertAction::prepareRippleStartPosition() const {
	return mapFromGlobal(QCursor::pos());
}

QImage RevertAction::prepareRippleMask() const {
	return Ui::RippleAnimation::RectMask(size());
}

int RevertAction::contentHeight() const {
	return _height;
}

void RevertAction::handleKeyPress(not_null<QKeyEvent*> e) {
	if (!isSelected()) {
		return;
	}
	const auto key = e->key();
	if (key == Qt::Key_Enter || key == Qt::Key_Return) {
		setClicked(Ui::Menu::TriggeredSource::Keyboard);
	}
}

bool HasEditMessageAction(
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	const auto context = list->elementContext();
	if (!item
		|| item->isSending()
		|| item->hasFailed()
		|| item->isEditingMedia()
		|| !request.selectedItems.empty()
		|| (context != Context::History
			&& context != Context::Replies
			&& context != Context::ShortcutMessages
			&& context != Context::WelcomeMessages
			&& context != Context::ScheduledTopic
			&& context != Context::Monoforum)) {
		return false;
	}
	return true;
}

void SavePhotoToFile(not_null<PhotoData*> photo) {
	const auto media = photo->activeMediaView();
	if (photo->isNull() || !media || !media->loaded()) {
		return;
	}

	const auto image = media->image(Data::PhotoSize::Large)->original(); // clazy:exclude=unused-non-trivial-variable
	FileDialog::GetWritePath(
		Core::App().getFileDialogParent(),
		tr::lng_save_photo(tr::now),
		u"JPEG Image (*.jpg);;"_q + FileDialog::AllFilesFilter(),
		filedialogDefaultName(u"photo"_q, u".jpg"_q),
		crl::guard(&photo->session(), [=](const QString &result) {
			if (!result.isEmpty()) {
				media->saveToFile(result);
			}
		}));
}

void CopyImage(not_null<PhotoData*> photo) {
	const auto media = photo->activeMediaView();
	if (photo->isNull() || !media || !media->loaded()) {
		return;
	}
	media->setToClipboard();
}

void ShowStickerPackInfo(
		not_null<DocumentData*> document,
		not_null<ListWidget*> list) {
	StickerSetBox::Show(list->controller()->uiShow(), document);
}

void ToggleFavedSticker(
		not_null<Window::SessionController*> controller,
		not_null<DocumentData*> document,
		FullMsgId contextId) {
	Api::ToggleFavedSticker(controller->uiShow(), document, contextId);
}

void AddPhotoActions(
		not_null<Ui::PopupMenu*> menu,
		not_null<PhotoData*> photo,
		HistoryItem *item,
		not_null<ListWidget*> list) {
	const auto contextId = item ? item->fullId() : FullMsgId();
	if (!list->hasCopyMediaRestriction(item)) {
		menu->addAction(
			tr::lng_context_save_image(tr::now),
			base::fn_delayed(
				st::defaultDropdownMenu.menu.ripple.hideDuration,
				&photo->session(),
				[=] { SavePhotoToFile(photo); }),
			&st::menuIconSaveImage);
		menu->addAction(tr::lng_context_copy_image(tr::now), [=] {
			const auto item = photo->owner().message(contextId);
			if (item && !list->showCopyMediaRestriction(item)) {
				CopyImage(photo);
			}
		}, &st::menuIconCopy);
	}
	if (!photo->isSecret() && photo->hasAttachedStickers()) {
		const auto controller = list->controller();
		auto callback = [=] {
			auto &attached = photo->session().api().attachedStickers();
			attached.requestAttachedStickerSets(controller, photo);
		};
		menu->addAction(
			tr::lng_context_attached_stickers(tr::now),
			std::move(callback),
			&st::menuIconStickers);
	}
}

void SaveGif(
		not_null<Window::SessionController*> controller,
		FullMsgId itemId) {
	if (const auto item = controller->session().data().message(itemId)) {
		if (const auto media = item->media()) {
			if (const auto document = media->document()) {
				Api::ToggleSavedGif(
					controller->uiShow(),
					document,
					item->fullId(),
					true);
			}
		}
	}
}

void OpenGif(not_null<ListWidget*> list, FullMsgId itemId) {
	const auto controller = list->controller();
	if (const auto item = controller->session().data().message(itemId)) {
		if (const auto media = item->media()) {
			if (const auto document = media->document()) {
				list->elementOpenDocument(document, itemId, true);
			}
		}
	}
}

void ShowInFolder(not_null<DocumentData*> document) {
	const auto filepath = document->filepath(true);
	if (!filepath.isEmpty()) {
		File::ShowInFolder(filepath);
	}
}

void AddDocumentActions(
		not_null<Ui::PopupMenu*> menu,
		not_null<DocumentData*> document,
		HistoryItem *item,
		not_null<ListWidget*> list) {
	if (document->loading()) {
		menu->addAction(tr::lng_context_cancel_download(tr::now), [=] {
			document->cancel();
		}, &st::menuIconCancel);
		return;
	}
	const auto controller = list->controller();
	const auto contextId = item ? item->fullId() : FullMsgId();
	const auto session = &document->session();
	if (item && document->isGifv()) {
		const auto notAutoplayedGif = !Data::AutoDownload::ShouldAutoPlay(
			document->session().settings().autoDownload(),
			item->history()->peer,
			document);
		if (notAutoplayedGif) {
			const auto weak = base::make_weak(list.get());
			menu->addAction(tr::lng_context_open_gif(tr::now), [=] {
				if (const auto strong = weak.get()) {
					OpenGif(strong, contextId);
				}
			}, &st::menuIconShowInChat);
		}
		if (!document->isSecretFile()
			&& !list->hasCopyMediaRestriction(item)) {
			menu->addAction(tr::lng_context_save_gif(tr::now), [=] {
				SaveGif(list->controller(), contextId);
			}, &st::menuIconGif);
		}
	}
	if (document->sticker() && document->sticker()->set) {
		menu->addAction(
			(document->isStickerSetInstalled()
				? tr::lng_context_pack_info(tr::now)
				: tr::lng_context_pack_add(tr::now)),
			[=] { ShowStickerPackInfo(document, list); },
			&st::menuIconStickers);
	}
	const auto sending = item && item->isSending();
	if (!sending
		&& !document->isSecretFile()
		&& document->sticker()
		&& !document->sticker()->set) {
		Api::AddAddToOwnedSetAction(
			Ui::Menu::CreateAddActionCallback(menu),
			controller->uiShow(),
			document);
	}
	if (!sending && !document->isSecretFile() && document->sticker()) {
		const auto isFaved = document->owner().stickers().isFaved(document);
		menu->addAction(
			(isFaved
				? tr::lng_faved_stickers_remove(tr::now)
				: tr::lng_faved_stickers_add(tr::now)),
			[=] { ToggleFavedSticker(controller, document, contextId); },
			isFaved ? &st::menuIconUnfave : &st::menuIconFave);
	}
	if (!document->filepath(true).isEmpty()) {
		menu->addAction(
			(Platform::IsMac()
				? tr::lng_context_show_in_finder(tr::now)
				: tr::lng_context_show_in_folder(tr::now)),
			[=] { ShowInFolder(document); },
			&st::menuIconShowInFolder);
	}
	if (!document->isSecretFile() && document->hasAttachedStickers()) {
		const auto controller = list->controller();
		auto callback = [=] {
			auto &attached = session->api().attachedStickers();
			attached.requestAttachedStickerSets(controller, document);
		};
		menu->addAction(
			tr::lng_context_attached_stickers(tr::now),
			std::move(callback),
			&st::menuIconStickers);
	}
	if (item
		&& !document->isSecretFile()
		&& !list->hasCopyMediaRestriction(item)) {
		const auto controller = list->controller();
		AddSaveSoundForNotifications(menu, item, document, controller);
	}
	if ((document->isVoiceMessage()
			|| document->isVideoMessage())
		&& Menu::HasRateTranscribeItem(item)) {
		if (!menu->empty()) {
			menu->insertAction(0, base::make_unique_q<Menu::RateTranscribe>(
				menu,
				menu->st().menu,
				Menu::RateTranscribeCallbackFactory(item)));
		}
	}
	AddSaveDocumentAction(menu, item, document, list);
	AddCopyFilename(
		menu,
		document,
		[=] { return list->showCopyRestrictionForSelected(); });
}

void AddPostLinkAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!item
		|| !item->hasDirectLink()
		|| IsAnchoredEphemeral(item)
		|| request.pointState == PointState::Outside) {
		return;
	} else if (request.link
		&& !request.link->copyToClipboardContextItemText().isEmpty()) {
		return;
	}
	const auto itemId = item->fullId();
	AddPostLinkAction(
		menu,
		request.navigation->parentController(),
		item,
		(request.view ? request.view->context() : Context::History),
		[=] { ReportVisitPostLinkCopy(list, itemId); });
}

MessageIdsList ExtractIdsList(const SelectedItems &items) {
	return ranges::views::all(
		items
	) | ranges::views::transform(
		&SelectedItem::msgId
	) | ranges::to_vector;
}

bool AddForwardSelectedAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!request.overSelection || request.selectedItems.empty()) {
		return false;
	}
	if (!ranges::all_of(request.selectedItems, &SelectedItem::canForward)) {
		return false;
	}

	menu->addAction(tr::lng_context_forward_selected(tr::now), [=] {
		const auto weak = base::make_weak(list);
		const auto callback = [=] {
			if (const auto strong = weak.get()) {
				strong->cancelSelection();
			}
		};
		Window::ShowForwardMessagesBox(
			request.navigation,
			ExtractIdsList(request.selectedItems),
			callback);
	}, &st::menuIconForward);
	return true;
}

bool AddForwardMessageAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!request.selectedItems.empty()) {
		return false;
	} else if (!item
		|| !item->allowsForward()
		|| IsAnchoredEphemeral(item)) {
		return false;
	}
	const auto owner = &item->history()->owner();
	const auto asGroup = (request.pointState != PointState::GroupPart);
	if (asGroup) {
		if (const auto group = owner->groups().find(item)) {
			if (!ranges::all_of(group->items, &HistoryItem::allowsForward)) {
				return false;
			}
		}
	}
	const auto itemId = item->fullId();
	menu->addAction(tr::lng_context_forward_msg(tr::now), [=] {
		if (const auto item = owner->message(itemId)) {
			Window::ShowForwardMessagesBox(
				request.navigation,
				(asGroup
					? owner->itemOrItsGroup(item)
					: MessageIdsList{ 1, itemId }));
		}
	}, &st::menuIconForward);
	return true;
}

void AddForwardAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	AddForwardSelectedAction(menu, request, list);
	AddForwardMessageAction(menu, request, list);
}

void AddOfferAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!request.selectedItems.empty()) {
		return;
	} else if (!item || !CanAddOfferToMessage(item)) {
		return;
	}
	const auto controller = list->controller();
	const auto itemId = item->fullId();
	menu->addAction(tr::lng_context_add_offer(tr::now), crl::guard(controller, [=] {
		Api::AddOfferToMessage(controller->uiShow(), itemId);
	}), &st::menuIconTagSell);
}

bool AddSendNowSelectedAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!request.overSelection || request.selectedItems.empty()) {
		return false;
	}
	if (!ranges::all_of(request.selectedItems, &SelectedItem::canSendNow)) {
		return false;
	}

	const auto session = &request.navigation->session();
	auto histories = ranges::views::all(
		request.selectedItems
	) | ranges::views::transform([&](const SelectedItem &item) {
		return session->data().message(item.msgId);
	}) | ranges::views::filter([](HistoryItem *item) {
		return item != nullptr;
	}) | ranges::views::transform(
		&HistoryItem::history
	);
	if (histories.begin() == histories.end()) {
		return false;
	}
	const auto history = *histories.begin();

	menu->addAction(tr::lng_context_send_now_selected(tr::now), [=] {
		const auto weak = base::make_weak(list);
		const auto callback = [=] {
			request.navigation->showBackFromStack();
		};
		Window::ShowSendNowMessagesBox(
			request.navigation,
			history,
			ExtractIdsList(request.selectedItems),
			callback);
	}, &st::menuIconSend);
	return true;
}

bool AddSendNowMessageAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!request.selectedItems.empty()) {
		return false;
	} else if (!item || !item->allowsSendNow()) {
		return false;
	}
	const auto owner = &item->history()->owner();
	const auto asGroup = (request.pointState != PointState::GroupPart);
	if (asGroup) {
		if (const auto group = owner->groups().find(item)) {
			if (!ranges::all_of(group->items, &HistoryItem::allowsSendNow)) {
				return false;
			}
		}
	}
	const auto itemId = item->fullId();
	menu->addAction(tr::lng_context_send_now_msg(tr::now), [=] {
		if (const auto item = owner->message(itemId)) {
			Window::ShowSendNowMessagesBox(
				request.navigation,
				item->history(),
				(asGroup
					? owner->itemOrItsGroup(item)
					: MessageIdsList{ 1, itemId }));
		}
	}, &st::menuIconSend);
	return true;
}

bool AddRescheduleAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto owner = &request.navigation->session().data();

	const auto goodSingle = [&] {
		const auto item = request.item;
		if (!HasEditMessageAction(request, list)
			|| !item->allowsReschedule()) {
			return false;
		}
		const auto channel = item->history()->peer->asChannel();
		return !channel
			|| channel->isMegagroup()
			|| channel->canEditMessages()
			|| item->out();
	}();
	const auto goodMany = [&] {
		if (goodSingle) {
			return false;
		}
		const auto &items = request.selectedItems;
		if (!request.overSelection || items.empty()) {
			return false;
		}
		if (items.size() > kRescheduleLimit) {
			return false;
		}
		return ranges::all_of(items, &SelectedItem::canReschedule);
	}();
	if (!goodSingle && !goodMany) {
		return false;
	}
	auto ids = goodSingle
		? MessageIdsList{ request.item->fullId() }
		: ExtractIdsList(request.selectedItems);
	ranges::sort(ids, [&](const FullMsgId &a, const FullMsgId &b) {
		const auto itemA = owner->message(a);
		const auto itemB = owner->message(b);
		return (itemA && itemB) && (itemA->position() < itemB->position());
	});

	auto text = ((ids.size() == 1)
		? tr::lng_context_reschedule
		: tr::lng_context_reschedule_selected)(tr::now);

	menu->addAction(std::move(text), [=] {
		const auto firstItem = owner->message(ids.front());
		if (!firstItem) {
			return;
		}
		const auto callback = [=](Api::SendOptions options) {
			list->cancelSelection();
			auto groupedIds = std::vector<MessageGroupId>();
			for (const auto &id : ids) {
				const auto item = owner->message(id);
				if (!item || !item->isScheduled()) {
					continue;
				}
				if (const auto groupId = item->groupId()) {
					if (ranges::contains(groupedIds, groupId)) {
						continue;
					}
					groupedIds.push_back(groupId);
				}
				Api::RescheduleMessage(item, options);
				// Increase the scheduled date by 1s to keep the order.
				options.scheduled += 1;
			}
		};

		const auto peer = firstItem->history()->peer;
		const auto sendMenuType = !peer
			? SendMenu::Type::Disabled
			: peer->starsPerMessageChecked()
			? SendMenu::Type::SilentOnly
			: peer->isSelf()
			? SendMenu::Type::Reminder
			: HistoryView::CanScheduleUntilOnline(peer)
			? SendMenu::Type::ScheduledToUser
			: SendMenu::Type::Disabled;

		const auto itemDate = firstItem->date();
		const auto date = (itemDate == Api::kScheduledUntilOnlineTimestamp)
			? HistoryView::DefaultScheduleTime()
			: itemDate + (firstItem->isScheduled() ? 0 : crl::time(600));
		const auto repeatPeriod = firstItem->scheduleRepeatPeriod();

		const auto topic = firstItem->topic();
		const auto box = request.navigation->parentController()->show(
			HistoryView::PrepareScheduleBox(
				&request.navigation->session(),
				request.navigation->uiShow(),
				{
					.type = sendMenuType,
					.barePeerId = firstItem->history()->peer->id.value,
					.bareTopicRootId = topic ? topic->rootId().bare : 0,
					.effectAllowed = false,
				},
				callback,
				{ .scheduleRepeatPeriod = repeatPeriod },
				date));

		owner->itemRemoved(
		) | rpl::on_next([=](not_null<const HistoryItem*> item) {
			if (ranges::contains(ids, item->fullId())) {
				box->closeBox();
			}
		}, box->lifetime());
	}, &st::menuIconReschedule);
	return true;
}

bool AddReplyToMessageAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto context = list->elementContext();
	const auto item = request.quote.item
		? request.quote.item
		: request.item;
	const auto topic = item ? item->topic() : nullptr;
	const auto peer = item ? item->history()->peer.get() : nullptr;
	const auto secret = peer && peer->isSecretChat();
	if (!item
		|| (secret ? item->isService() : !CanReplyToItem(item))
		|| (context != Context::History
			&& context != Context::Replies
			&& context != Context::Monoforum)) {
		return false;
	}
	const auto canSendReply = topic
		? Data::CanSendAnything(topic)
		: Data::CanSendAnything(peer);
	const auto canReply = canSendReply || item->allowsForward();
	if (!canReply) {
		return false;
	}

	const auto todoListTaskId = request.link
		? request.link->property(kTodoListItemIdProperty).toInt()
		: 0;
	const auto quote = secret ? SelectedQuote() : request.quote;
	auto text = (todoListTaskId
		? tr::lng_context_reply_to_task
		: !quote
		? tr::lng_context_reply_msg
		: tr::lng_context_quote_and_reply)(
			tr::now,
			Ui::Text::FixAmpersandInAction);
	menu->addAction(std::move(text), [=, itemId = item->fullId()] {
		list->replyToMessageRequestNotify({
			.messageId = itemId,
			.quote = quote.highlight.quote,
			.quoteOffset = quote.highlight.quoteOffset,
			.todoItemId = todoListTaskId,
			.richQuote = quote.highlight.richQuote,
		}, base::IsCtrlPressed());
	}, &st::menuIconReply);
	return true;
}

bool AddTodoListAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto context = list->elementContext();
	const auto item = request.item;
	if (!item
		|| !Window::PeerMenuShowAddTodoListTasks(item)
		|| (context != Context::History
			&& context != Context::Replies
			&& context != Context::Monoforum
			&& context != Context::Pinned)) {
		return false;
	}
	const auto itemId = item->fullId();
	const auto controller = list->controller();
	menu->addAction(tr::lng_todo_add_title(tr::now), [=] {
		if (const auto item = controller->session().data().message(itemId)) {
			Window::PeerMenuAddTodoListTasks(controller, item);
		}
	}, &st::menuIconAdd);
	return true;
}

bool AddViewRepliesAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto context = list->elementContext();
	const auto item = request.item;
	if (!item
		|| !item->isRegular()
		|| (context != Context::History && context != Context::Pinned)) {
		return false;
	}
	const auto topicRootId = item->history()->isForum()
		? item->topicRootId()
		: 0;
	const auto repliesCount = item->repliesCount();
	const auto withReplies = (repliesCount > 0);
	if (!withReplies || !item->history()->peer->isMegagroup()) {
		if (!topicRootId) {
			return false;
		}
	}
	const auto rootId = topicRootId
		? topicRootId
		: repliesCount
		? item->id
		: item->replyToTop();
	const auto highlightId = topicRootId ? item->id : 0;
	const auto phrase = topicRootId
		? tr::lng_replies_view_topic(tr::now)
		: tr::lng_replies_view(
			tr::now,
			lt_count,
			repliesCount);
	const auto controller = list->controller();
	const auto history = item->history();
	menu->addAction(phrase, crl::guard(controller, [=] {
		controller->showRepliesForMessage(
			history,
			rootId,
			highlightId);
	}), &st::menuIconViewReplies);
	return true;
}

bool AddEditMessageAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!HasEditMessageAction(request, list)) {
		return false;
	}
	const auto item = [&]() -> HistoryItem* {
		const auto base = request.item;
		const auto view = (request.overSelection && base->groupId())
			? request.view
			: nullptr;
		if (!view) {
			return base;
		} else if (const auto quoteItem = request.quote.item) {
			return quoteItem;
		} else if (const auto textItem = view->textItem()) {
			return textItem;
		}
		return base;
	}();
	if (!item->allowsEdit(base::unixtime::now())) {
		return false;
	}
	const auto owner = &item->history()->owner();
	const auto itemId = item->fullId();
	menu->addAction(tr::lng_context_edit_msg(tr::now), [=] {
		const auto item = owner->message(itemId);
		if (!item) {
			return;
		}
		if (item->richPage()
			|| Iv::Editor::HasEditWindowFor(&owner->session(), itemId)) {
			Ui::PreventDelayedActivation();
		}
		list->editMessageRequestNotify(item->fullId());
	}, &st::menuIconEdit);
	return true;
}

void AddFactcheckAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!item || !item->history()->session().factchecks().canEdit(item)) {
		return;
	}
	const auto itemId = item->fullId();
	const auto text = item->factcheckText();
	const auto session = &item->history()->session();
	const auto phrase = text.empty()
		? tr::lng_context_add_factcheck(tr::now)
		: tr::lng_context_edit_factcheck(tr::now);
	menu->addAction(phrase, [=] {
		const auto limit = session->factchecks().lengthLimit();
		const auto controller = request.navigation->parentController();
		controller->show(Box(EditFactcheckBox, text, limit, [=](
				TextWithEntities result) {
			const auto show = controller->uiShow();
			session->factchecks().save(itemId, text, result, show);
		}, FactcheckFieldIniter(controller->uiShow())));
	}, &st::menuIconFactcheck);
}

bool AddPinMessageAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto context = list->elementContext();
	const auto item = request.item;
	if (!item || !item->isRegular()) {
		return false;
	}
	const auto topic = item->topic();
	const auto sublist = item->savedSublist();
	if (context != Context::History && context != Context::Pinned) {
		if ((context != Context::Replies || !topic)
			&& (context != Context::Monoforum
				|| !sublist
				|| !item->history()->amMonoforumAdmin())) {
			return false;
		}
	}
	const auto controller = list->controller();
	if (request.overSelection && !request.selectedItems.empty()) {
		const auto selected = ExtractIdsList(request.selectedItems);
		const auto addedPin = AddPinSelectedMessagesAction(
			menu,
			controller,
			selected,
			crl::guard(list, [=] { list->cancelSelection(); }));
		auto ids = Window::MessagesToUnpin(&controller->session(), selected);
		if (!ids.empty()) {
			menu->addAction(
				tr::lng_context_unpin_selected(tr::now),
				crl::guard(controller, [=] {
					const auto clear = crl::guard(list, [=] {
						list->cancelSelection();
					});
					Window::UnpinMessages(controller, ids, clear);
				}),
				&st::menuIconUnpin);
			return true;
		} else if (addedPin) {
			return true;
		}
	}
	const auto group = item->history()->owner().groups().find(item);
	const auto pinItem = ((item->canPin() && item->isPinned()) || !group)
		? item
		: group->items.front().get();
	if (!pinItem->canPin()) {
		return false;
	}
	const auto pinItemId = pinItem->fullId();
	const auto isPinned = pinItem->isPinned();
	menu->addAction(isPinned ? tr::lng_context_unpin_msg(tr::now) : tr::lng_context_pin_msg(tr::now), crl::guard(controller, [=] {
		Window::ToggleMessagePinned(controller, pinItemId, !isPinned);
	}), isPinned ? &st::menuIconUnpin : &st::menuIconPin);
	return true;
}

bool AddGoToMessageAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto context = list->elementContext();
	const auto view = request.view;
	if (!view
		|| !view->data()->isRegular()
		|| (context != Context::Pinned
			&& context != Context::ChatPreview)
		|| (context == Context::Pinned && !view->hasOutLayout())) {
		return false;
	}
	const auto itemId = view->data()->fullId();
	const auto controller = list->controller();
	menu->addAction(tr::lng_context_to_msg(tr::now), crl::guard(controller, [=] {
		if (const auto item = controller->session().data().message(itemId)) {
			controller->showMessage(item);
		}
	}), &st::menuIconShowInChat);
	return true;
}

void AddSendNowAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	AddSendNowSelectedAction(menu, request, list);
	AddSendNowMessageAction(menu, request, list);
}

bool AddDeleteSelectedAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!request.overSelection || request.selectedItems.empty()) {
		return false;
	}
	if (!ranges::all_of(request.selectedItems, &SelectedItem::canDelete)) {
		return false;
	}

	menu->addAction(tr::lng_context_delete_selected(tr::now), [=] {
		const auto clear = crl::guard(list, [=] { list->cancelSelection(); });
		if (ranges::all_of(request.selectedItems, &SelectedItem::ephemeral)) {
			const auto owner = &request.navigation->session().data();
			auto items = std::vector<not_null<HistoryItem*>>();
			items.reserve(request.selectedItems.size());
			for (const auto &selected : request.selectedItems) {
				if (const auto item = owner->message(selected.msgId)) {
					items.push_back(item);
				}
			}
			ConfirmDeleteSelectedEphemeral(
				request.navigation->uiShow(),
				std::move(items),
				clear);
			return;
		}
		auto items = ExtractIdsList(request.selectedItems);
		auto box = Box<DeleteMessagesBox>(
			&request.navigation->session(),
			std::move(items));
		box->setDeleteConfirmedCallback(clear);
		request.navigation->parentController()->show(std::move(box));
	}, &st::menuIconDelete);
	return true;
}

bool AddDeleteMessageAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!request.selectedItems.empty()) {
		return false;
	} else if (!item || !item->canDelete()) {
		return false;
	}
	const auto owner = &item->history()->owner();
	const auto asGroup = (request.pointState != PointState::GroupPart);
	if (asGroup) {
		if (const auto group = owner->groups().find(item)) {
			if (ranges::any_of(group->items, [](auto item) {
				return item->isLocal() || !item->canDelete();
			})) {
				return false;
			}
		}
	}
	const auto controller = list->controller();
	const auto itemId = item->fullId();
	const auto callback = crl::guard(controller, [=] {
		if (const auto item = owner->message(itemId)) {
			if (asGroup) {
				if (const auto group = owner->groups().find(item)) {
					controller->show(Box<DeleteMessagesBox>(
						&owner->session(),
						owner->itemsToIds(group->items)));
					return;
				}
			}
			if (item->isUploading()) {
				controller->cancelUploadLayer(item);
				return;
			}
			const auto list = HistoryItemsList{ item };
			if (CanCreateModerateMessagesBox(list)) {
				const auto opt = DefaultModerateMessagesBoxOptions();
				controller->show(Box(
					CreateModerateMessagesBox,
					ModerateMessagesBoxEntry{ .items = list },
					nullptr,
					opt));
			} else {
				controller->show(Box<DeleteMessagesBox>(item));
			}
		}
	});
	if (item->isUploading()) {
		if (item->media() && item->media()->allowsEditCaption()) {
			menu->addAction(
				tr::lng_context_upload_edit_caption(tr::now),
				crl::guard(controller, [=] {
					if (const auto item = owner->message(itemId)) {
						list->showEditCaptionUploadLayer(item);
					}
				}),
				&st::menuIconEdit);
		}
		menu->addAction(
			tr::lng_context_cancel_upload(tr::now),
			callback,
			&st::menuIconCancel);
		return true;
	}
	menu->addAction(Ui::DeleteMessageContextAction(
		menu->menu(),
		callback,
		item->ttlDestroyAt(),
		[=] { delete menu; }));
	return true;
}

void AddDeleteAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!AddDeleteSelectedAction(menu, request, list)) {
		AddDeleteMessageAction(menu, request, list);
	}
}

void AddDownloadFilesAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!request.overSelection
		|| request.selectedItems.empty()
		|| list->hasCopyRestrictionForSelected()) {
		return;
	}
	Menu::AddDownloadFilesAction(
		menu,
		request.navigation->parentController(),
		request.selectedItems,
		list);
}

void AddSaveRichHtmlAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!request.overSelection || request.selectedItems.empty()) {
		return;
	}
	Iv::AddSaveRichMessageHtmlAction(
		menu,
		request.navigation->parentController(),
		request.selectedItems,
		list);
}

void AddReportAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!request.selectedItems.empty()) {
		return;
	} else if (!item
		|| !item->suggestReport()
		|| item->history()->peer->isRepliesChat()) {
		return;
	}
	const auto owner = &item->history()->owner();
	const auto controller = list->controller();
	const auto itemId = item->fullId();
	const auto callback = crl::guard(controller, [=] {
		if (const auto item = owner->message(itemId)) {
			const auto group = owner->groups().find(item);
			const auto ids = group
				? (ranges::views::all(
					group->items
				) | ranges::views::transform([](const auto &i) {
					return i->fullId().msg;
				}) | ranges::to_vector)
				: std::vector<MsgId>{ 1, itemId.msg };
			const auto peer = item->history()->peer;
			ShowReportMessageBox(controller->uiShow(), peer, ids, {});
		}
	});
	menu->addAction(
		tr::lng_context_report_msg(tr::now),
		callback,
		&st::menuIconReport);
}

void AddBlockSenderAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!request.selectedItems.empty()) {
		return;
	} else if (!item || !item->history()->peer->isRepliesChat()) {
		return;
	}
	const auto owner = &item->history()->owner();
	const auto controller = list->controller();
	const auto itemId = item->fullId();
	menu->addAction(tr::lng_profile_block_user(tr::now), crl::guard(controller, [=] {
		if (owner->message(itemId)) {
			controller->show(
				Box(Window::BlockSenderFromRepliesBox, controller, itemId));
		}
	}), &st::menuIconBlock);
}

bool AddClearSelectionAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!request.overSelection || request.selectedItems.empty()) {
		return false;
	}
	menu->addAction(tr::lng_context_clear_selection(tr::now), [=] {
		list->cancelSelection();
	}, &st::menuIconSelect);
	return true;
}

bool AddSelectMessageAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (request.overSelection && !request.selectedItems.empty()) {
		return false;
	} else if (!item
		|| (item->isLocal()
			&& !item->isEphemeral()
			&& !item->history()->peer->isSecretChat())
		|| item->isService()
		|| IsAnchoredEphemeral(item)
		|| list->hasSelectRestriction()) {
		return false;
	}
	const auto owner = &item->history()->owner();
	const auto itemId = item->fullId();
	const auto asGroup = (request.pointState != PointState::GroupPart);
	menu->addAction(tr::lng_context_select_msg(tr::now), [=] {
		if (const auto item = owner->message(itemId)) {
			if (asGroup) {
				list->selectItemAsGroup(item);
			} else {
				list->selectItem(item);
			}
		}
	}, &st::menuIconSelect);
	if (!request.selectedItems.empty() && list->canSelectItemsUpTo(item)) {
		menu->addAction(tr::lng_context_select_msg_bulk(tr::now), [=] {
			if (const auto item = owner->message(itemId)) {
				list->selectItemsUpTo(item);
			}
		}, &st::menuIconSelect);
	}
	return true;
}

void AddSelectionAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (!AddClearSelectionAction(menu, request, list)) {
		AddSelectMessageAction(menu, request, list);
	}
}

bool AddViewStatisticsAction(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	const auto item = request.item;
	if (!item || !item->isRegular() || item->isService()) {
		return false;
	}
	const auto peer = item->history()->peer;
	const auto channel = peer->asChannel();
	if (!channel || channel->isMegagroup()) {
		return false;
	}
	constexpr auto kMinViewsCount = 10;
	const auto can = (channel->flags() & ChannelDataFlag::CanGetStatistics)
		|| (channel->canPostMessages()
			&& item->viewsCount() >= kMinViewsCount);
	if (!can) {
		return false;
	}
	const auto controller = list->controller();
	const auto itemId = item->fullId();
	menu->addAction(tr::lng_stats_title(tr::now), crl::guard(controller, [=] {
		controller->showSection(Info::Statistics::Make(channel, itemId, {}));
	}), &st::menuIconStats);
	return true;
}

void AddTopMessageActions(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	if (request.item && IsAnchoredEphemeral(request.item)) {
		return;
	}
	AddGoToMessageAction(menu, request, list);
	AddViewRepliesAction(menu, request, list);
	AddEditMessageAction(menu, request, list);
	AddFactcheckAction(menu, request, list);
	AddPinMessageAction(menu, request, list);
	AddViewStatisticsAction(menu, request, list);
}

void AddMessageActions(
		not_null<Ui::PopupMenu*> menu,
		const ContextMenuRequest &request,
		not_null<ListWidget*> list) {
	AddPostLinkAction(menu, request, list);
	AddForwardAction(menu, request, list);
	AddOfferAction(menu, request, list);
	AddSendNowAction(menu, request, list);
	AddDeleteAction(menu, request, list);
	AddDownloadFilesAction(menu, request, list);
	AddSaveRichHtmlAction(menu, request, list);
	AddReportAction(menu, request, list);
	AddBlockSenderAction(menu, request, list);
	if (request.item && request.selectedItems.empty()) {
		AddEphemeralMessageActions(
			menu,
			list->controller()->uiShow(),
			request.item);
	}
	AddSelectionAction(menu, request, list);
	if (request.item && request.selectedItems.empty()) {
		AddEphemeralAboutAction(menu, request.item);
	}
	AddRescheduleAction(menu, request, list);
}

void AddCopyLinkAction(
		not_null<Ui::PopupMenu*> menu,
		const ClickHandlerPtr &link,
		Fn<bool()> accessible) {
	if (!link) {
		return;
	}
	const auto action = link->copyToClipboardContextItemText();
	if (action.isEmpty()) {
		return;
	}
	const auto text = link->copyToClipboardText();
	menu->addAction(
		action,
		[=] {
			if (accessible()) {
				QGuiApplication::clipboard()->setText(text);
			}
		},
		&st::menuIconCopy);
}

void EditTagBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		const Data::ReactionId &id) {
	const auto owner = &controller->session().data();
	const auto title = owner->reactions().myTagTitle(id);
	box->setTitle(title.isEmpty()
		? tr::lng_context_tag_add_name()
		: tr::lng_context_tag_edit_name());
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		tr::lng_edit_tag_about(),
		st::editTagAbout));
	const auto field = box->addRow(object_ptr<Ui::InputField>(
		box,
		st::editTagField,
		tr::lng_edit_tag_name(),
		title));
	field->setMaxLength(kTagNameLimit * 2);
	box->setFocusCallback([=] {
		field->setFocusFast();
	});

	struct State {
		std::unique_ptr<Ui::Text::CustomEmoji> custom;
		QImage image;
	};
	const auto state = field->lifetime().make_state<State>();

	if (const auto customId = id.custom()) {
		state->custom = owner->customEmojiManager().create(
			customId,
			[=] { field->update(); });
	} else {
		owner->reactions().preloadReactionImageFor(id);
	}
	field->paintRequest() | rpl::on_next([=](QRect clip) {
		auto p = QPainter(field);
		const auto top = st::editTagField.textMargins.top();
		if (const auto custom = state->custom.get()) {
			const auto inactive = !field->window()->isActiveWindow();
			custom->paint(p, {
				.textColor = st::windowFg->c,
				.now = crl::now(),
				.position = QPoint(0, top),
				.paused = inactive || On(PowerSaving::kEmojiChat),
			});
		} else {
			if (state->image.isNull()) {
				state->image = owner->reactions().resolveReactionImageFor(
					id);
			}
			if (!state->image.isNull()) {
				const auto size = st::reactionInlineSize;
				const auto skip = (size - st::reactionInlineImage) / 2;
				p.drawImage(skip, top + skip, state->image);
			}
		}
	}, field->lifetime());

	Ui::AddLengthLimitLabel(field, kTagNameLimit);

	const auto save = [=] {
		const auto text = field->getLastText();
		if (text.size() > kTagNameLimit) {
			field->showError();
			return;
		}
		const auto weak = base::make_weak(box);
		controller->session().data().reactions().renameTag(id, text);
		if (const auto strong = weak.get()) {
			strong->closeBox();
		}
	};

	field->submits(
	) | rpl::on_next(save, field->lifetime());

	box->addButton(tr::lng_settings_save(), save);
	box->addButton(tr::lng_cancel(), [=] {
		box->closeBox();
	});
}

[[nodiscard]] Fn<void(Ui::WhoReadParticipant)> MakeModerateReactionChosen(
		not_null<Window::SessionController*> controller,
		FullMsgId itemId,
		not_null<PeerData*> peer,
		Fn<void()> hideMenu) {
	if (!Reactions::CanModerateReactionByDeleteMessages(peer)) {
		return {};
	}
	return [=, hideMenu = std::move(hideMenu)](Ui::WhoReadParticipant who) {
		if (who.id == 0 || who.customEntityData.isEmpty()) {
			return;
		}
		const auto item = controller->session().data().message(itemId);
		if (!item) {
			return;
		}
		const auto participant = item->history()->peer->owner().peer(
			PeerId(who.id));
		if (participant->isSelf()) {
			return;
		}
		if (hideMenu) {
			hideMenu();
		}
		Reactions::ShowModerateReactionBox(
			controller,
			item->history()->peer,
			itemId.msg,
			participant,
			who.reaction);
	};
}

[[nodiscard]] rpl::producer<not_null<UserData*>> LookupMessageAuthor(
		not_null<HistoryItem*> item) {
	struct Author {
		UserData *user = nullptr;
		std::vector<Fn<void(UserData*)>> callbacks;
	};
	struct Authors {
		base::flat_map<FullMsgId, Author> map;
	};
	static auto Cache = base::flat_map<not_null<Main::Session*>, Authors>();

	const auto channel = item->history()->peer->asChannel();
	const auto session = &channel->session();
	const auto id = item->fullId();
	if (!Cache.contains(session)) {
		Cache.emplace(session);
		session->lifetime().add([session] {
			Cache.remove(session);
		});
	}

	return [channel, id](auto consumer) {
		const auto session = &channel->session();
		auto &map = Cache[session].map;
		auto i = map.find(id);
		if (i == end(map)) {
			i = map.emplace(id).first;
			const auto finishWith = [=](UserData *user) {
				auto &entry = Cache[session].map[id];
				entry.user = user;
				for (const auto &callback : base::take(entry.callbacks)) {
					callback(user);
				}
			};
			session->api().request(MTPchannels_GetMessageAuthor(
				channel->inputChannel(),
				MTP_int(id.msg.bare)
			)).done([=](const MTPUser &result) {
				finishWith(session->data().processUser(result));
			}).fail([=] {
				finishWith(nullptr);
			}).send();
		} else if (const auto user = i->second.user
			; user || i->second.callbacks.empty()) {
			if (user) {
				consumer.put_next(not_null(user));
			}
			return rpl::lifetime();
		}

		auto lifetime = rpl::lifetime();
		const auto done = [=](UserData *result) {
			if (result) {
				consumer.put_next(not_null(result));
			}
		};
		const auto guard = lifetime.make_state<base::has_weak_ptr>();
		i->second.callbacks.push_back(crl::guard(guard, done));
		return lifetime;
	};
}

[[nodiscard]] base::unique_qptr<Ui::Menu::ItemBase> MakeMessageAuthorAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		not_null<Window::SessionController*> controller) {
	const auto parent = menu->menu();
	const auto user = std::make_shared<UserData*>(nullptr);
	auto result = base::make_unique_q<Ui::Menu::Action>(
		parent,
		st::whoSentItem,
		tr::lng_contacts_loading(tr::now),
		[=] { if (*user) { controller->showPeerInfo(*user); } },
		nullptr,
		nullptr);
	const auto action = result.get();
	action->setEnabled(false);
	LookupMessageAuthor(
		item
	) | rpl::on_next([=](not_null<UserData*> author) {
		action->setText(
			tr::lng_context_sent_by(tr::now, lt_user, author->name()));
		action->setEnabled(true);
		*user = author;
	}, result->lifetime());
	return result;
}

[[nodiscard]] const Data::SharedContact *LookupSharedContact(
		not_null<Data::Session*> owner,
		FullMsgId itemId) {
	const auto item = owner->message(itemId);
	const auto media = (item && item->computeUnavailableReason().isEmpty())
		? item->media()
		: nullptr;
	return media ? media->sharedContact() : nullptr;
}

} // namespace

void AddPostLinkAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<Window::SessionController*> controller,
		not_null<HistoryItem*> item,
		Context context,
		Fn<void()> copied) {
	if (!item->hasDirectLink() || IsAnchoredEphemeral(item)) {
		return;
	}
	const auto itemId = item->fullId();
	menu->addAction(
		(item->history()->peer->isMegagroup()
			? tr::lng_context_copy_message_link
			: tr::lng_context_copy_post_link)(tr::now),
		[=] {
			CopyPostLink(controller, itemId, context);
			if (copied) {
				copied();
			}
		},
		&st::menuIconLink);
}

std::optional<QString> CurrentVoiceTimecode(FullMsgId itemId) {
	const auto state = ::Media::Player::instance()->getState(
		AudioMsgId::Type::Voice);
	if (state.id.contextId() == itemId
		&& !::Media::Player::IsStoppedOrStopping(state.state)
		&& state.frequency > 0) {
		return Ui::FormatDurationText(state.position / state.frequency);
	}
	return std::nullopt;
}

rpl::producer<QString> VoiceTimecodeUpdates(FullMsgId itemId) {
	return ::Media::Player::instance()->updatedNotifier(
	) | rpl::filter([=](const ::Media::Player::TrackState &state) {
		return (state.id.type() == AudioMsgId::Type::Voice)
			&& (state.id.contextId() == itemId);
	}) | rpl::filter([](const ::Media::Player::TrackState &state) {
		return !::Media::Player::IsStoppedOrStopping(state.state)
			&& state.frequency > 0;
	}) | rpl::map([](const ::Media::Player::TrackState &state) {
		return Ui::FormatDurationText(state.position / state.frequency);
	}) | rpl::distinct_until_changed();
}

void InsertPollMenuLabel(
		not_null<Ui::PopupMenu*> menu,
		TextWithEntities text,
		const style::MenuSeparator &separatorSt) {
	auto label = base::make_unique_q<Ui::Menu::MultilineAction>(
		menu->menu(),
		menu->st().menu,
		st::historyHasCustomEmoji,
		st::historyHasCustomEmojiPosition,
		std::move(text));
	label->setAttribute(Qt::WA_TransparentForMouseEvents);
	menu->insertAction(0, std::move(label));
	auto separator = base::make_unique_q<Ui::Menu::Separator>(
		menu->menu(),
		menu->st().menu,
		separatorSt);
	menu->insertAction(1, std::move(separator));
}

void InsertPollHiddenResultsLabel(not_null<Ui::PopupMenu*> menu) {
	InsertPollMenuLabel(
		menu,
		tr::lng_polls_context_ends(tr::now, tr::rich),
		menu->st().menu.separator);
}

[[nodiscard]] TextWithEntities PollVoteRestrictionsLabelText(
		not_null<HistoryItem*> item,
		not_null<PollData*> poll) {
	auto result = TextWithEntities();
	if (poll->subscribersOnly()) {
		const auto peer = item->history()->peer.get();
		const auto channel = peer->isBroadcast()
			? peer->name()
			: QString();
		result = channel.isEmpty()
			? tr::lng_polls_vote_restricted_subscribers_recent(
				tr::now,
				tr::rich)
			: tr::lng_polls_vote_restricted_subscribers_channel(
				tr::now,
				lt_channel,
				tr::bold(channel),
				tr::rich);
	}
	if (!poll->countries.empty()) {
		auto countriesText = PollCountriesRestrictionText(poll->countries);
		if (result.text.isEmpty()) {
			result = std::move(countriesText);
		} else {
			result.append('\n').append(std::move(countriesText));
		}
	}
	return result;
}

void InsertPollVoteRestrictionsLabel(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		not_null<PollData*> poll) {
	auto text = PollVoteRestrictionsLabelText(item, poll);
	if (text.text.isEmpty()) {
		return;
	}
	InsertPollMenuLabel(menu, std::move(text), st::expandedMenuSeparator);
}

void PopupAtHighlightedMessage(
		not_null<Ui::PopupMenu*> menu,
		not_null<QWidget*> list,
		QRect messageBounds,
		bool rightAligned,
		std::optional<int> reactionTop) {
	const auto listOrigin = list->mapToGlobal(QPoint());
	const auto anchor = messageBounds.translated(listOrigin);
	const auto below = anchor.top() + anchor.height();
	const auto center = rect::center(anchor).x();
	if (!menu->prepareGeometryFor(QPoint(center, below))) {
		return;
	}
	const auto margins = menu->preparedMargins();
	const auto size = menu->rect().marginsRemoved(margins).size();
	const auto area = menu->screen()->availableGeometry();
	const auto body = menu->inner();
	const auto bodyLeftInset = body.x() - margins.left();
	const auto bodyRightInset = size.width() - body.width() - bodyLeftInset;
	const auto leftEdge = anchor.x()
		- st::historyFastShareLeft
		- body.width();
	const auto rightStart = anchor.right() + 1 + st::historyFastShareLeft;
	const auto rightEdge = rightStart + body.width();
	const auto screenLeft = leftEdge >= area.left() + bodyLeftInset;
	const auto screenRight = rightEdge <= area.right() + 1 - bodyRightInset;
	const auto gap = st::historyMessageMenuVerticalSkip;
	const auto roomBelow = area.bottom() + 1 - below - gap;
	const auto roomAbove = anchor.top() - area.top() - gap;
	const auto visibleTop = reactionTop.value_or(margins.top());
	const auto heightBelow = size.height() - (visibleTop - margins.top());
	const auto needsScreenWidth = roomBelow < heightBelow
		&& roomAbove < size.height();
	const auto fitsLeft = screenLeft
		&& (needsScreenWidth || leftEdge >= listOrigin.x());
	const auto fitsRight = screenRight
		&& (needsScreenWidth || rightEdge <= listOrigin.x() + list->width());
	const auto fitsBeside = fitsLeft || fitsRight;
	const auto sideLeft = fitsLeft && (!fitsRight || rightAligned)
		? leftEdge
		: rightStart;
	const auto down = fitsBeside
		|| (roomBelow >= heightBelow)
		|| (roomAbove < size.height() && roomBelow > roomAbove);
	const auto desiredLeft = fitsBeside
		? sideLeft - bodyLeftInset
		: center - size.width() / 2;
	const auto left = std::clamp(
		desiredLeft,
		area.left(),
		std::max(area.left(), area.right() + 1 - size.width()));
	menu->setForcedVerticalOrigin(down
		? Ui::PopupMenu::VerticalOrigin::Top
		: Ui::PopupMenu::VerticalOrigin::Bottom);
	const auto top = fitsBeside
		? anchor.top()
		: down
		? below + gap + menu->preparedPadding().top() - visibleTop
		: anchor.top() - gap;
	const auto x = style::RightToLeft() ? left + size.width() : left;
	if (menu->prepareGeometryFor(QPoint(x, top))) {
		menu->move(left - margins.left(), menu->y());
		Shortcuts::SetHighlightedMenuShortcut(menu, true);
		Shortcuts::Requests(
		) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
			if (menu->isVisible()
				&& menu->isActiveWindow()
				&& request->check(
					Shortcuts::Command::ShowHighlightedMessageMenu,
					3)) {
				request->handle([=] {
					menu->hideMenu(true);
					return true;
				});
			}
		}, menu->lifetime());
		menu->popupPrepared();
	}
}

ContextMenuRequest::ContextMenuRequest(
	not_null<Window::SessionNavigation*> navigation)
: navigation(navigation) {
}

void FillContextMenuItems(
		not_null<Ui::PopupMenu*> result,
		not_null<ListWidget*> list,
		const ContextMenuRequest &request,
		bool skipWhoReacted = false) {
	const auto link = request.link;
	const auto view = request.view;
	const auto item = request.item;
	const auto itemId = item ? item->fullId() : FullMsgId();
	const auto accessible = SecretChats::ItemAccessGuard(item);
	const auto lnkPhoto = link
		? reinterpret_cast<PhotoData*>(
			link->property(kPhotoLinkMediaProperty).toULongLong())
		: nullptr;
	const auto lnkDocument = link
		? reinterpret_cast<DocumentData*>(
			link->property(kDocumentLinkMediaProperty).toULongLong())
		: nullptr;
	const auto poll = item
		? (item->media() ? item->media()->poll() : nullptr)
		: nullptr;
	const auto hasSelection = !request.selectedItems.empty()
		|| !request.selectedText.empty();
	const auto hasWhoReactedItem = item
		&& Api::WhoReactedExists(item, Api::WhoReactedList::All);

	if (!hasSelection
		&& item
		&& item->hasFailed()
		&& peerIsSecretChat(itemId.peer)) {
		if (auto retry = item->history()->session().secretChats().fileRetry(
				itemId)) {
			result->addAction(
				tr::lng_secret_send_retry(tr::now),
				std::move(retry));
		}
	}
	AddReplyToMessageAction(result, request, list);
	if (item) {
		const auto media = item->media();
		const auto document = media ? media->document() : nullptr;
		const auto topic = item->topic();
		const auto peer = item->history()->peer.get();
		const auto canSendText = topic
			? Data::CanSendAnything(topic)
			: Data::CanSendAnything(peer);
		if (canSendText
			&& CanReplyToItem(item)
			&& document
			&& document->isVoiceMessage()) {
			const auto msgId = item->fullId();
			if (const auto timecode = CurrentVoiceTimecode(msgId)) {
				const auto weak = base::make_weak(list.get());
				Menu::AddTimecodeAction(
					result,
					*timecode,
					VoiceTimecodeUpdates(msgId),
					[=] {
						const auto tc = CurrentVoiceTimecode(msgId);
						if (const auto strong = weak.get()) {
							strong->replyToMessageRequestNotify(
								{ .messageId = msgId },
								base::IsCtrlPressed());
							strong->insertTextAtCursor(
								tc.value_or(*timecode));
						}
					});
			}
		}
	}
	AddTodoListAction(result, request, list);

	if ((request.overSelection || (item && list->hasWidgetSelection(item)))
		&& !list->hasCopyRestrictionForSelected()
		&& !list->getSelectedText().empty()) {
		const auto text = request.selectedItems.empty()
			? tr::lng_context_copy_selected(tr::now)
			: tr::lng_context_copy_selected_items(tr::now);
		const auto copy = [=](Iv::RichCopyFormat format) {
			list->copySelectedText(false, format);
			list->clearSelected();
		};
		AddCopyTextAction(result, text, request.richSelection, copy);
	}
	if (request.overSelection
		&& view
		&& !view->history()->peer->isSecretChat()
		&& !Ui::SkipTranslate(
			&list->session(),
			list->getSelectedText().rich)) {
		const auto owner = &view->history()->owner();
		result->addAction(tr::lng_context_translate_selected(tr::now), [=] {
			if (const auto item = owner->message(itemId)) {
				list->controller()->show(Box(
					Ui::TranslateBox,
					item->history()->peer,
					MsgId(),
					list->getSelectedText().rich,
					list->hasCopyRestrictionForSelected()));
			}
		}, &st::menuIconTranslate);
	}

	AddTopMessageActions(result, request, list);
	if (lnkPhoto && request.selectedItems.empty()) {
		AddPhotoActions(result, lnkPhoto, item, list);
	} else if (lnkDocument && request.selectedItems.empty()) {
		AddDocumentActions(result, lnkDocument, item, list);
	} else if (poll) {
		const auto context = list->elementContext();
		AddPollActions(
			result,
			poll,
			item,
			context,
			list->controller(),
			skipWhoReacted);
	} else if (!request.overSelection && view && !hasSelection) {
		const auto owner = &view->history()->owner();
		const auto media = view->media();
		const auto mediaHasTextForCopy = media && media->hasTextForCopy();
		const auto itemMedia = view->data()->media();
		if (itemMedia && itemMedia->sharedContact()) {
			AddContactActions(
				result,
				view->data(),
				list->controller(),
				!list->hasCopyRestriction(view->data()));
		} else if (itemMedia && itemMedia->gift()) {
			AddGiftMessageAction(result, view->data(), list->controller());
		}
		if (view->data()->isRegular()
			&& view->data()->Has<HistoryServiceGramTransfer>()) {
			if (const auto user = view->data()->history()->peer->asUser()) {
				Window::AddSendMoneyAction(
					list->controller(),
					user,
					Ui::Menu::CreateAddActionCallback(result));
			}
		}
		if (const auto document = media ? media->getDocument() : nullptr) {
			AddDocumentActions(result, document, view->data(), list);
		}
		if (!link && (view->hasVisibleText() || mediaHasTextForCopy)) {
			if (!list->hasCopyRestriction(view->data())) {
				const auto asGroup = (request.pointState != PointState::GroupPart);
				const auto copy = [=](Iv::RichCopyFormat format) {
					if (const auto item = owner->message(itemId)) {
						if (!list->showCopyRestriction(item)) {
							if (asGroup && format == Iv::RichCopyFormat::Text) {
								if (const auto group = owner->groups().find(item)) {
									TextUtilities::SetClipboardText(HistoryGroupText(group));
									return;
								}
							}
							Iv::SetRichBlocksClipboard(
								HistoryItemText(item),
								HistoryItemRichBlocks(item),
								&item->history()->session(),
								format);
						}
					}
				};
				AddCopyTextAction(
					result,
					tr::lng_context_copy_text(tr::now),
					CanCopyRichText(view->data(), asGroup),
					copy);
			}

			const auto translate = !item->computeUnavailableReason().isEmpty()
				? tr::marked()
				: mediaHasTextForCopy
				? (HistoryView::TransribedText(item)
					.append('\n')
					.append(item->originalText()))
				: item->originalText();
			if ((!item->translation() || !item->history()->translatedTo())
				&& !item->history()->peer->isSecretChat()
				&& !translate.text.isEmpty()
				&& !Ui::SkipTranslate(&list->session(), translate)) {
				result->addAction(tr::lng_context_translate(tr::now), [=] {
					const auto item = owner->message(itemId);
					if (item && item->computeUnavailableReason().isEmpty()) {
						list->controller()->show(Box(
							Ui::TranslateBox,
							item->history()->peer,
							mediaHasTextForCopy
								? MsgId()
								: item->fullId().msg,
							translate,
							list->hasCopyRestriction(item)));
					}
				}, &st::menuIconTranslate);
			}
		}
		Tgw::AddLogAction(result, view, list->controller()->uiShow());
	}

	AddCopyLinkAction(result, link, accessible);
	AddMessageActions(result, request, list);

	const auto wasAmount = result->items().size();
	if (const auto textItem = view ? view->textItem() : item) {
		AddEmojiPacksAction(
			result,
			textItem,
			HistoryView::EmojiPacksSource::Message,
			list->controller());
	}
	if (item) {
		const auto added = (result->items().size() > wasAmount);
		AddSelectRestrictionAction(result, item, !added);
	}
	if (!skipWhoReacted) {
		if (hasWhoReactedItem) {
			AddWhoReactedAction(result, list, item, list->controller());
		} else if (item) {
			MaybeAddWhenEditedForwardedAction(
				result,
				item,
				list->controller());
		}
	}
}

base::unique_qptr<Ui::PopupMenu> FillContextMenu(
		not_null<ListWidget*> list,
		const ContextMenuRequest &request) {
	const auto link = request.link;
	const auto item = request.item;
	const auto itemId = item ? item->fullId() : FullMsgId();
	const auto pollOption = link
		? link->property(kPollOptionProperty).toByteArray()
		: QByteArray();
	const auto hasPollOption = !pollOption.isEmpty() && item;

	auto result = base::make_unique_q<Ui::PopupMenu>(
		list,
		st::popupMenuWithIcons);

	// Build the full message menu.
	FillContextMenuItems(result, list, request, hasPollOption);

	if (item) {
		const auto media = item->media();
		const auto poll = media ? media->poll() : nullptr;
		if (poll && !poll->closed()) {
			if (poll->hideResultsUntilClose()) {
				InsertPollHiddenResultsLabel(result.get());
			}
			InsertPollVoteRestrictionsLabel(result.get(), item, poll);
		}
	}

	if (hasPollOption) {
		const auto raw = result.get();
		const auto owner = &item->history()->owner();
		const auto controller = list->controller();
		raw->stashContent([=](not_null<Ui::PopupMenu*> menu) {
			FillPollOptionPage(
				menu,
				owner,
				itemId,
				pollOption,
				controller,
				[=] {
					list->replyToMessageRequestNotify({
						.messageId = itemId,
						.pollOption = pollOption,
					}, base::IsCtrlPressed());
				});
		});
	}
	return result;
}

void CopyPostLink(
		not_null<Window::SessionController*> controller,
		FullMsgId itemId,
		Context context,
		std::optional<TimeId> videoTimestamp) {
	CopyPostLink(controller->uiShow(), itemId, context, videoTimestamp);
}

void CopyPostLink(
		std::shared_ptr<Main::SessionShow> show,
		FullMsgId itemId,
		Context context,
		std::optional<TimeId> videoTimestamp) {
	const auto item = show->session().data().message(itemId);
	if (!item || !item->hasDirectLink()) {
		return;
	}
	const auto inRepliesContext = (context == Context::Replies);
	const auto forceNonPublicLink = !videoTimestamp && base::IsCtrlPressed();
	QGuiApplication::clipboard()->setText(
		item->history()->session().api().exportDirectMessageLink(
			item,
			inRepliesContext,
			forceNonPublicLink,
			videoTimestamp));

	const auto isPublicLink = [&] {
		if (forceNonPublicLink) {
			return false;
		}
		const auto channel = item->history()->peer->asChannel();
		Assert(channel != nullptr);
		if (const auto rootId = item->replyToTop()) {
			const auto root = item->history()->owner().message(
				channel->id,
				rootId);
			const auto sender = root
				? root->discussionPostOriginalSender()
				: nullptr;
			if (sender && sender->hasUsername()) {
				return true;
			}
		}
		return channel->hasUsername();
	}();
	if (isPublicLink && !videoTimestamp) {
		show->showToast({
			.text = tr::lng_channel_public_link_copied(
				tr::now, tr::bold
			).append('\n').append(Platform::IsMac()
				? tr::lng_public_post_private_hint_cmd(tr::now)
				: tr::lng_public_post_private_hint_ctrl(tr::now)),
			.iconLottie = u"toast/voip_invite"_q,
			.iconLottieSize = st::toastLottieIconSize,
			.duration = kPublicPostLinkToastDuration,
		});
	} else if (isPublicLink) {
		show->showToast({
			.text = { tr::lng_channel_public_link_copied(tr::now) },
			.iconLottie = u"toast/voip_invite"_q,
			.iconLottieSize = st::toastLottieIconSize,
		});
	} else {
		show->showToast(tr::lng_context_about_private_link(tr::now));
	}
}

void CopyStoryLink(
		std::shared_ptr<Main::SessionShow> show,
		FullStoryId storyId) {
	const auto session = &show->session();
	const auto maybeStory = session->data().stories().lookup(storyId);
	if (!maybeStory) {
		return;
	}
	const auto story = *maybeStory;
	QGuiApplication::clipboard()->setText(
		session->api().exportDirectStoryLink(story));
	show->showToast({
		.text = { tr::lng_channel_public_link_copied(tr::now) },
		.iconLottie = u"toast/voip_invite"_q,
		.iconLottieSize = st::toastLottieIconSize,
	});
}

void FillPollOptionPage(
		not_null<Ui::PopupMenu*> menu,
		not_null<Data::Session*> owner,
		FullMsgId itemId,
		const QByteArray &pollOption,
		not_null<Window::SessionController*> controller,
		Fn<void()> replyToOption) {
	const auto item = owner->message(itemId);
	if (!item) {
		return;
	}
	const auto media = item->media();
	const auto poll = media ? media->poll() : nullptr;
	if (!poll) {
		return;
	}
	if (!poll->closed()
		&& !poll->quiz()
		&& poll->voted()
		&& !poll->revotingDisabled()) {
		menu->addAction(
			tr::lng_polls_retract(tr::now),
			[=] { poll->session().api().polls().sendVotes(itemId, {}); },
			&st::menuIconRetractVote);
	}
	if (replyToOption) {
		menu->addAction(
			tr::lng_context_reply_to_poll_option(
				tr::now,
				Ui::Text::FixAmpersandInAction),
			std::move(replyToOption),
			&st::menuIconReply);
	}
	const auto a = poll->answerByOption(pollOption);
	if (!a) {
		return;
	}
	auto text = a->text;
	menu->addAction(
		tr::lng_context_copy_poll_option(tr::now),
		[text = TextForMimeData::Rich(std::move(text))] {
			TextUtilities::SetClipboardText(text);
		},
		&st::menuIconCopy);
	if (item->hasDirectLink()) {
		const auto link = item->history()->session().api()
			.exportDirectMessageLink(item, false);
		const auto separator = (link.indexOf('?') >= 0) ? u'&' : u'?';
		const auto optionLink = link
			+ separator
			+ u"option="_q
			+ PollOptionToLink(pollOption);
		menu->addAction(
			tr::lng_context_copy_poll_option_link(tr::now),
			[optionLink] {
				QGuiApplication::clipboard()->setText(optionLink);
			},
			&st::menuIconLink);
	}
	const auto canDelete = [&] {
		if (!a->addedDate) {
			return false;
		}
		if (poll->creator()) {
			return true;
		}
		if (a->addedBy && a->addedBy->isSelf()) {
			const auto period = poll->session()
				.appConfig()
				.pollAnswerDeletePeriod();
			return (base::unixtime::now() - a->addedDate) < period;
		}
		return false;
	}();
	if (canDelete) {
		menu->addAction(
			tr::lng_context_delete_poll_option(tr::now),
			[=] {
				if (const auto item = owner->message(itemId)) {
					if (const auto media = item->media()) {
						if (const auto poll = media->poll()) {
							poll->session().api().polls()
								.deleteAnswer(itemId, pollOption);
						}
					}
				}
			},
			&st::menuIconDelete);
	}
	if (const auto addedBy = a->addedBy) {
		menu->addSeparator(&st::expandedMenuSeparator);
		const auto date = a->addedDate
			? Ui::FormatDateTime(
				base::unixtime::parse(a->addedDate))
			: QString();
		auto action = base::make_unique_q<Ui::WhoReactedEntryAction>(
			menu->menu(),
			nullptr,
			menu->menu()->st(),
			Ui::WhoReactedEntryData());
		const auto raw = action.get();
		const auto thumbnail = Ui::MakeUserpicThumbnail(addedBy);
		const auto size = st::defaultWhoRead.photoSize;
		const auto refresh = [=] {
			raw->setData({
				.text = tr::lng_polls_option_added_by(
					tr::now,
					lt_user,
					addedBy->shortName()),
				.date = date,
				.type = Ui::WhoReactedType::RefRecipient,
				.userpic = thumbnail->image(size),
				.callback = [=] { controller->showPeerInfo(addedBy); },
			});
		};
		thumbnail->subscribeToUpdates(refresh);
		refresh();
		menu->lifetime().add([=] {
			thumbnail->subscribeToUpdates(nullptr);
		});
		menu->addAction(std::move(action));
	}
	{
		auto packIds = std::vector<StickerSetIdentifier>();
		for (const auto &entity : a->text.entities) {
			if (entity.type() == EntityType::CustomEmoji) {
				const auto id = Data::ParseCustomEmojiData(entity.data());
				if (const auto set = owner->document(id)->sticker()) {
					if (set->set.id
						&& !ranges::contains(
							packIds,
							set->set.id,
							&StickerSetIdentifier::id)) {
						packIds.push_back(set->set);
					}
				}
			}
		}
		AddEmojiPacksAction(
			menu,
			std::move(packIds),
			EmojiPacksSource::PollOption,
			controller);
	}
}

void AttachPollOptionTabs(
		not_null<Ui::PopupMenu*> menu,
		QPoint desiredPosition) {
	if (!menu->hasStashedContent()) {
		return;
	}
	const auto &tabsSt = st::popupMenuPillTabs;
	const auto tabs = Ui::CreateChild<Ui::PillTabs>(
		menu.get(),
		std::vector<QString>{
			tr::lng_context_poll_option_tab(tr::now),
			tr::lng_context_poll_message_tab(tr::now),
		},
		0,
		tabsSt);

	const auto height = tabsSt.height;
	const auto margin = tabsSt.margin;
	tabs->setShadow(st::defaultBoxShadow);
	tabs->show();

	// Reserve space for tabs by increasing additional padding top.
	{
		auto padding = menu->additionalMenuPadding();
		auto margins = menu->additionalMenuMargins();
		padding.setTop(padding.top() + height + margin);
		menu->setAdditionalMenuPadding(padding, margins);
		menu->prepareGeometryFor(desiredPosition);
	}

	// Position tabs just above _inner (in the reserved padding space).
	const auto reposition = [=] {
		const auto inner = menu->inner();
		tabs->setGeometry(tabs->shadowExtend()
			+ QRect(
				inner.x(),
				inner.y() - height - margin,
				inner.width(),
				height));
	};
	reposition();

	// Wire tab changes to swap stashed content.
	tabs->activeIndexChanges(
	) | rpl::on_next([=](int index) {
		const auto direction = (index > 0)
			? Ui::PopupMenu::SwitchDirection::LeftToRight
			: Ui::PopupMenu::SwitchDirection::RightToLeft;
		crl::on_main(menu, [=] {
			menu->swapStashed(direction);
		});
	}, tabs->lifetime());

	// Reposition after geometry is prepared.
	menu->animatePhaseValue(
	) | rpl::on_next([=](Ui::PopupMenu::AnimatePhase phase) {
		if (phase == Ui::PopupMenu::AnimatePhase::StartShow) {
			reposition();
		}
	}, tabs->lifetime());

	menu->showStateValue(
	) | rpl::on_next([=](Ui::PopupMenu::ShowState showState) {
		if (showState.appearing) {
			tabs->show();
			tabs->raise();
			const auto raw = showState.widthProgress;
			const auto delayed = std::clamp(
				(raw - 0.4) / 0.6,
				0.,
				1.);
			tabs->setShowProgress(
				delayed,
				showState.opacity * delayed);
		} else if (showState.toggling) {
			tabs->setShowProgress(1., showState.opacity);
		} else {
			tabs->show();
			tabs->setShowProgress(1., 1.);
			reposition();
		}
	}, tabs->lifetime());
}

void AddGiftMessageAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		not_null<Window::SessionController*> controller) {
	const auto media = item->media();
	const auto gift = media ? media->gift() : nullptr;
	if (!gift || gift->type == Data::GiftType::BirthdaySuggest) {
		return;
	}
	const auto peer = item->history()->peer;
	const auto user = peer->asUser();
	const auto isGift = gift->slug.isEmpty() || !gift->channel;
	if (!isGift
		|| (user
			&& (user->isInaccessible() || user->isNotificationsUser()))) {
		return;
	}
	const auto starGiftUpgrade = gift->upgrade
		&& (gift->type == Data::GiftType::StarGift);
	const auto out = item->out();
	const auto outgoingGift = starGiftUpgrade ? !out : out;
	if (!outgoingGift
		&& (gift->type == Data::GiftType::ChatTheme
			|| gift->type == Data::GiftType::GiftOffer
			|| !Ui::CanSendStarGiftTo(peer))) {
		return;
	}
	menu->addAction(
		(outgoingGift
			? tr::lng_context_gift_send(tr::now)
			: tr::lng_gift_send_title(tr::now)),
		crl::guard(controller, [=] {
			Ui::ShowStarGiftBox(controller, peer);
		}),
		&st::menuIconGiftPremium);
}

void AddPollActions(
		not_null<Ui::PopupMenu*> menu,
		not_null<PollData*> poll,
		not_null<HistoryItem*> item,
		Context context,
		not_null<Window::SessionController*> controller,
		bool skipRetractVote,
		bool skipViewStats) {
	const auto itemId = item->fullId();
	if (!item->computeUnavailableReason().isEmpty()) {
		return;
	}
	{
		constexpr auto kRadio = "\xf0\x9f\x94\x98";
		const auto radio = QString::fromUtf8(kRadio);
		auto text = poll->question;
		for (const auto &answer : poll->answers) {
			text.append('\n').append(radio).append(answer.text);
		}
		if (!Ui::SkipTranslate(&poll->session(), text)) {
			menu->addAction(tr::lng_context_translate(tr::now), [=] {
				const auto item = poll->owner().message(itemId);
				if (item && item->computeUnavailableReason().isEmpty()) {
					controller->show(Box(
						Ui::TranslateBox,
						item->history()->peer,
						MsgId(),
						std::move(text),
						(CopyRestrictionTypeFor(
							item->history()->peer->migrateToOrMe(),
							item) != CopyRestrictionType::None)));
				}
			}, &st::menuIconTranslate);
		}
	}
	if ((context != Context::History)
		&& (context != Context::Replies)
		&& (context != Context::Pinned)
		&& (context != Context::ScheduledTopic)
		&& (context != Context::ChatPreview)) {
		return;
	}
	if (poll->canViewStats() && item->isRegular() && !skipViewStats) {
		menu->addAction(tr::lng_polls_view_stats(tr::now), [=] {
			const auto item = poll->owner().message(itemId);
			if (item && item->computeUnavailableReason().isEmpty()) {
				ShowPollStatsBox(controller, itemId);
			}
		}, &st::menuIconStats);
	}
	if (poll->closed()) {
		return;
	}
	if (!skipRetractVote
		&& poll->voted()
		&& !poll->quiz()
		&& !poll->revotingDisabled()) {
		menu->addAction(tr::lng_polls_retract(tr::now), [=] {
			poll->session().api().polls().sendVotes(itemId, {});
		}, &st::menuIconRetractVote);
	}
	if (item->canStopPoll()) {
		menu->addAction(tr::lng_polls_stop(tr::now), [=] {
			controller->show(Ui::MakeConfirmBox({
				.text = tr::lng_polls_stop_warning(),
				.confirmed = [=](Fn<void()> &&close) {
					close();
					if (const auto item = poll->owner().message(itemId)) {
						controller->session().api().polls().close(item);
					}
				},
				.confirmText = tr::lng_polls_stop_sure(),
				.cancelText = tr::lng_cancel(),
			}));
		}, &st::menuIconRemove);
	}
}

void AddContactActions(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		not_null<Window::SessionController*> controller,
		bool canShare) {
	const auto owner = &item->history()->owner();
	const auto itemId = item->fullId();
	const auto accessible = SecretChats::ItemAccessGuard(item);
	const auto lookup = [=] {
		return accessible() ? LookupSharedContact(owner, itemId) : nullptr;
	};
	const auto contact = lookup();
	if (!contact) {
		return;
	}
	if (canShare && item->allowsForward() && !contact->vcard.isEmpty()) {
		menu->addAction(tr::lng_info_share_contact(tr::now), [=] {
			if (const auto card = lookup()) {
				Window::PeerMenuShareContactBox(controller, *card);
			}
		});
	}
	menu->addAction(tr::lng_profile_copy_phone(tr::now), [=] {
		if (const auto card = lookup()) {
			QGuiApplication::clipboard()->setText(card->phoneNumber);
		}
	}, &st::menuIconCopy);
}

void AddSaveSoundForNotifications(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		not_null<DocumentData*> document,
		not_null<Window::SessionController*> controller) {
	if (document->isSecretFile() || ItemHasTtl(item)) {
		return;
	}
	const auto &ringtones = document->session().api().ringtones();
	if (document->size > ringtones.maxSize()) {
		return;
	} else if (ranges::contains(ringtones.list(), document->id)) {
		return;
	} else if (int(ringtones.list().size()) >= ringtones.maxSavedCount()) {
		return;
	} else if (document->song()) {
		if (document->duration() > ringtones.maxDuration()) {
			return;
		}
	} else if (document->voice()) {
		if (document->duration() > ringtones.maxDuration()) {
			return;
		}
	} else {
		return;
	}
	const auto show = controller->uiShow();
	const auto itemId = item->fullId();
	menu->addAction(tr::lng_context_save_custom_sound(tr::now), [=] {
		Api::ToggleSavedRingtone(
			document,
			itemId,
			[=] { show->showToast(
				tr::lng_ringtones_toast_added(tr::now)); },
			true);
	}, &st::menuIconSoundAdd);
}

void AddWhenEditedForwardedAuthorActionHelper(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		not_null<Window::SessionController*> controller,
		bool insertSeparator) {
	if (const auto forwarded = item->Get<HistoryMessageForwarded>()) {
		if (!forwarded->story && forwarded->psaType.isEmpty()) {
			if (insertSeparator && !menu->empty()) {
				menu->addSeparator(&st::expandedMenuSeparator);
			}
			menu->addAction(Ui::WhenReadContextAction(
				menu.get(),
				Api::WhenOriginal(item->from(), forwarded->originalDate)));
		}
	} else if (const auto edited = item->Get<HistoryMessageEdited>()) {
		if (!item->hideEditedBadge()) {
			if (insertSeparator && !menu->empty()) {
				menu->addSeparator(&st::expandedMenuSeparator);
			}
			if (item->history()->session().messagePrimaryEditedDate()) {
				const auto sent = base::unixtime::parse(item->date());
				auto label = base::make_unique_q<Ui::Menu::MultilineAction>(
					menu->menu(),
					menu->st().menu,
					st::historyHasCustomEmoji,
					st::historyHasCustomEmojiPosition,
					tr::marked(tr::lng_sent_on(
						tr::now,
						lt_date,
						langDayOfMonthShort(sent.date()),
						lt_time,
						QLocale().toString(sent.time(), QLocale::ShortFormat))));
				label->setAttribute(Qt::WA_TransparentForMouseEvents);
				menu->addAction(std::move(label));
			} else {
				menu->addAction(Ui::WhenReadContextAction(
					menu.get(),
					Api::WhenEdited(item->from(), edited->date)));
			}
		}
	}
	if (item->canLookupMessageAuthor()) {
		if (insertSeparator && !menu->empty()) {
			menu->addSeparator(&st::expandedMenuSeparator);
		}
		menu->addAction(MakeMessageAuthorAction(menu, item, controller));
	}
}

void AddWhoReactedAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<QWidget*> context,
		not_null<HistoryItem*> item,
		not_null<Window::SessionController*> controller) {
	const auto whoReadIds = std::make_shared<Api::WhoReadList>();
	const auto weak = base::make_weak(menu.get());
	const auto user = item->history()->peer;
	const auto showOrPremium = [=] {
		if (const auto strong = weak.get()) {
			strong->hideMenu();
		}
		const auto type = Ui::ShowOrPremium::ReadTime;
		const auto name = user->shortName();
		auto box = Box(Ui::ShowOrPremiumBox, type, name, [=] {
			const auto api = &controller->session().api();
			api->globalPrivacy().updateHideReadTime({});
		}, [=] {
			Settings::ShowPremium(controller, u"revtime_hidden"_q);
		});
		controller->show(std::move(box));
	};
	const auto itemId = item->fullId();
	const auto participantChosen = [=](Ui::WhoReadParticipant who) {
		if (const auto strong = weak.get()) {
			strong->hideMenu();
		}
		const auto participant = user->owner().peer(PeerId(who.id));
		Reactions::ShowReactionParticipantInfo(
			controller,
			participant,
			user,
			itemId.msg,
			who.dateReacted);
	};
	const auto moderateReactionChosen = MakeModerateReactionChosen(
		controller,
		itemId,
		user,
		[=] {
			if (const auto strong = weak.get()) {
				strong->hideMenu();
			}
		});
	const auto showAllChosen = [=, itemId = item->fullId()]{
		// Pressing on an item that has a submenu doesn't hide it :(
		if (const auto strong = weak.get()) {
			strong->hideMenu();
		}
		if (const auto item = controller->session().data().message(itemId)) {
			controller->showSection(
				std::make_shared<Info::Memento>(
					whoReadIds,
					itemId,
					HistoryView::Reactions::DefaultSelectedTab(
						item,
						whoReadIds)));
		}
	};
	if (!menu->empty()) {
		menu->addSeparator(&st::expandedMenuSeparator);
	}
	if (item->history()->peer->isUser()) {
		AddWhenEditedForwardedAuthorActionHelper(
			menu,
			item,
			controller,
			false);
		menu->addAction(Ui::WhenReadContextAction(
			menu.get(),
			Api::WhoReacted(item, context, st::defaultWhoRead, whoReadIds),
			showOrPremium));
	} else {
		menu->addAction(Ui::WhoReactedContextAction(
			menu.get(),
			Api::WhoReacted(item, context, st::defaultWhoRead, whoReadIds),
			Data::ReactedMenuFactory(&controller->session()),
			participantChosen,
			showAllChosen,
			moderateReactionChosen));
		AddWhenEditedForwardedAuthorActionHelper(
			menu,
			item,
			controller,
			true);
	}
}

void MaybeAddWhenEditedForwardedAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		not_null<Window::SessionController*> controller) {
	AddWhenEditedForwardedAuthorActionHelper(menu, item, controller, true);
}

void AddEditTagAction(
		not_null<Ui::PopupMenu*> menu,
		const Data::ReactionId &id,
		not_null<Window::SessionController*> controller) {
	const auto owner = &controller->session().data();
	const auto editLabel = owner->reactions().myTagTitle(id).isEmpty()
		? tr::lng_context_tag_add_name(tr::now)
		: tr::lng_context_tag_edit_name(tr::now);
	menu->addAction(editLabel, [=] {
		controller->show(Box(EditTagBox, controller, id));
	}, &st::menuIconTagRename);
}

void AddTagPackAction(
		not_null<Ui::PopupMenu*> menu,
		const Data::ReactionId &id,
		not_null<Window::SessionController*> controller) {
	if (const auto custom = id.custom()) {
		const auto owner = &controller->session().data();
		if (const auto set = owner->document(custom)->sticker()) {
			if (set->set.id) {
				AddEmojiPacksAction(
					menu,
					{ set->set },
					EmojiPacksSource::Tag,
					controller);
			}
		}
	}
}

void ShowTagMenu(
		not_null<base::unique_qptr<Ui::PopupMenu>*> menu,
		QPoint position,
		not_null<QWidget*> context,
		not_null<HistoryItem*> item,
		const Data::ReactionId &id,
		not_null<Window::SessionController*> controller) {
	using namespace Data;
	const auto itemId = item->fullId();
	const auto owner = &controller->session().data();
	*menu = base::make_unique_q<Ui::PopupMenu>(
		context,
		st::popupMenuExpandedSeparator);
	(*menu)->addAction(tr::lng_context_filter_by_tag(tr::now), [=] {
		HashtagClickHandler(SearchTagToQuery(id)).onClick({
			.button = Qt::LeftButton,
			.other = QVariant::fromValue(ClickHandlerContext{
				.sessionWindow = controller,
			}),
		});
	}, &st::menuIconTagFilter);

	AddEditTagAction(menu->get(), id, controller);

	const auto removeTag = [=] {
		if (const auto item = owner->message(itemId)) {
			const auto &list = item->reactions();
			if (ranges::contains(list, id, &MessageReaction::id)) {
				item->toggleReaction(id, HistoryReactionSource::Quick);
			}
		}
	};
	(*menu)->addAction(base::make_unique_q<Ui::Menu::Action>(
		(*menu)->menu(),
		st::menuWithIconsAttention,
		tr::lng_context_remove_tag(tr::now),
		removeTag,
		&st::menuIconTagRemoveAttention,
		&st::menuIconTagRemoveAttention));

	AddTagPackAction(menu->get(), id, controller);

	(*menu)->popup(position);
}

void ShowTagInListMenu(
		not_null<base::unique_qptr<Ui::PopupMenu>*> menu,
		QPoint position,
		not_null<QWidget*> context,
		const Data::ReactionId &id,
		not_null<Window::SessionController*> controller) {
	*menu = base::make_unique_q<Ui::PopupMenu>(
		context,
		st::popupMenuExpandedSeparator);

	AddEditTagAction(menu->get(), id, controller);
	AddTagPackAction(menu->get(), id, controller);

	(*menu)->popup(position);
}

void AddCopyFilename(
		not_null<Ui::PopupMenu*> menu,
		not_null<DocumentData*> document,
		Fn<bool()> showCopyRestrictionForSelected) {
	const auto filenameToCopy = [&] {
		if (document->isAudioFile()) {
			return TextForMimeData().append(
				Ui::Text::FormatSongNameFor(document).string());
		} else if (document->sticker()
			|| document->isAnimation()
			|| document->isVideoMessage()
			|| document->isVideoFile()
			|| document->isVoiceMessage()) {
			return TextForMimeData();
		} else {
			return TextForMimeData().append(document->filename());
		}
	}();
	if (!filenameToCopy.empty()) {
		menu->addAction(tr::lng_context_copy_filename(tr::now), [=] {
			if (!showCopyRestrictionForSelected()) {
				TextUtilities::SetClipboardText(filenameToCopy);
			}
		}, &st::menuIconCopy);
	}
}

bool CanCopyRichText(not_null<HistoryItem*> item, bool asGroup) {
	if (asGroup && item->history()->owner().groups().find(item)) {
		return false;
	}
	const auto page = item->richPage();
	return page
		&& !page->blocks.empty()
		&& item->computeUnavailableReason().isEmpty();
}

void AddCopyTextAction(
		not_null<Ui::PopupMenu*> menu,
		const QString &text,
		bool rich,
		Fn<void(Iv::RichCopyFormat)> copy) {
	using Format = Iv::RichCopyFormat;
	if (!rich) {
		menu->addAction(
			text,
			[=] { copy(Format::Text); },
			&st::menuIconCopy);
		return;
	}
	const auto action = menu->addAction(
		tr::lng_context_copy_as(tr::now),
		Fn<void()>(),
		&st::menuIconCopy);
	const auto sub = menu->ensureSubmenu(action, st::popupMenuWithIcons);
	sub->addAction(
		tr::lng_context_copy_as_text(tr::now),
		[=] { copy(Format::Text); },
		&st::ivEditorToolbarPlainTextIcon);
	sub->addAction(
		tr::lng_context_copy_as_markdown(tr::now),
		[=] { copy(Format::Markdown); },
		&st::ivEditorToolbarTextStyleIcon);
	sub->addAction(
		tr::lng_context_copy_as_html(tr::now),
		[=] { copy(Format::Html); },
		&st::ivEditorToolbarCodeIcon);
}

void ShowWhoReactedMenu(
		not_null<base::unique_qptr<Ui::PopupMenu>*> menu,
		QPoint position,
		not_null<QWidget*> context,
		not_null<HistoryItem*> item,
		const Data::ReactionId &id,
		not_null<Window::SessionController*> controller,
		rpl::lifetime &lifetime) {
	if (item->reactionsAreTags()) {
		ShowTagMenu(menu, position, context, item, id, controller);
		return;
	}

	struct State {
		int addedToBottom = 0;
	};
	const auto itemId = item->fullId();
	const auto originPeer = item->history()->peer;
	const auto participantChosen = [=](Ui::WhoReadParticipant who) {
		const auto participant = originPeer->owner().peer(PeerId(who.id));
		Reactions::ShowReactionParticipantInfo(
			controller,
			participant,
			originPeer,
			itemId.msg,
			who.dateReacted);
	};
	const auto moderateReactionChosen = MakeModerateReactionChosen(
		controller,
		itemId,
		originPeer,
		[=] {
			if (*menu) {
				(*menu)->hideMenu();
			}
		});
	const auto showAllChosen = [=, itemId = item->fullId()]{
		if (const auto item = controller->session().data().message(itemId)) {
			controller->showSection(std::make_shared<Info::Memento>(
				nullptr,
				itemId,
				HistoryView::Reactions::DefaultSelectedTab(item, id)));
		}
	};
	const auto owner = &controller->session().data();
	const auto filler = lifetime.make_state<Ui::WhoReactedListMenu>(
		Data::ReactedMenuFactory(&controller->session()),
		participantChosen,
		showAllChosen,
		moderateReactionChosen);
	const auto state = lifetime.make_state<State>();
	Api::WhoReacted(
		item,
		id,
		context,
		st::defaultWhoRead
	) | rpl::filter([=](const Ui::WhoReadContent &content) {
		return content.state != Ui::WhoReadState::Unknown;
	}) | rpl::on_next([=, &lifetime](Ui::WhoReadContent &&content) {
		const auto creating = !*menu;
		const auto appendBottom = [=] {
			state->addedToBottom = 0;
			if (const auto custom = id.custom()) {
				if (const auto set = owner->document(custom)->sticker()) {
					if (set->set.id) {
						state->addedToBottom = 2;
						AddEmojiPacksAction(
							menu->get(),
							{ set->set },
							EmojiPacksSource::Reaction,
							controller);
					}
				}
			}
		};
		if (creating) {
			*menu = base::make_unique_q<Ui::PopupMenu>(
				context,
				st::whoReadMenu);
			(*menu)->lifetime().add(base::take(lifetime));
			Tgw::ListSelection::Watch(context, menu->get());
		}
		filler->populate(
			menu->get(),
			content,
			nullptr,
			state->addedToBottom,
			appendBottom);
		if (creating) {
			if (!(*menu)->empty() && AttachReactionPreviewToMenu(
					not_null(menu->get()),
					controller,
					position,
					itemId,
					id)) {
				(*menu)->popupPrepared();
			} else {
				(*menu)->popup(position);
			}
		}
	}, lifetime);
}

std::vector<StickerSetIdentifier> CollectEmojiPacks(
		not_null<HistoryItem*> item,
		EmojiPacksSource source) {
	auto result = std::vector<StickerSetIdentifier>();
	const auto owner = &item->history()->owner();
	const auto push = [&](DocumentId id) {
		if (const auto set = owner->document(id)->sticker()) {
			if (set->set.id
				&& !ranges::contains(
					result,
					set->set.id,
					&StickerSetIdentifier::id)) {
				result.push_back(set->set);
			}
		}
	};
	switch (source) {
	case EmojiPacksSource::Message:
		for (const auto &entity : item->originalText().entities) {
			if (entity.type() == EntityType::CustomEmoji) {
				const auto data = Data::ParseCustomEmojiData(entity.data());
				push(data);
			}
		}
		break;
	default: Unexpected("Source in CollectEmojiPacks.");
	}
	return result;
}

void AddEmojiPacksAction(
		not_null<Ui::PopupMenu*> menu,
		std::vector<StickerSetIdentifier> packIds,
		EmojiPacksSource source,
		not_null<Window::SessionController*> controller) {
	if (packIds.empty()) {
		return;
	}

	const auto count = int(packIds.size());
	const auto manager = &controller->session().data().customEmojiManager();
	const auto name = (count == 1)
		? TextWithEntities{ manager->lookupSetName(packIds[0].id) }
		: TextWithEntities();
	if (!menu->empty()) {
		menu->addSeparator();
	}
	auto text = [&] {
		switch (source) {
		case EmojiPacksSource::Message:
			return name.text.isEmpty()
				? tr::lng_context_animated_emoji_many(
					tr::now,
					lt_count,
					count,
					tr::rich)
				: tr::lng_context_animated_emoji(
					tr::now,
					lt_name,
					TextWithEntities{ name },
					tr::rich);
		case EmojiPacksSource::Tag:
			return tr::lng_context_animated_tag(
				tr::now,
				lt_name,
				TextWithEntities{ name },
				tr::rich);
		case EmojiPacksSource::Reaction:
			if (!name.text.isEmpty()) {
				return tr::lng_context_animated_reaction(
					tr::now,
					lt_name,
					TextWithEntities{ name },
					tr::rich);
			}
			return tr::lng_context_animated_reactions_many(
				tr::now,
				lt_count,
				count,
				tr::rich);
		case EmojiPacksSource::PollOption:
			return name.text.isEmpty()
				? tr::lng_context_animated_poll_option_many(
					tr::now,
					lt_count,
					count,
					tr::rich)
				: tr::lng_context_animated_poll_option(
					tr::now,
					lt_name,
					TextWithEntities{ name },
					tr::rich);
		}
		Unexpected("Source in AddEmojiPacksAction.");
	}();
	auto button = base::make_unique_q<Ui::Menu::MultilineAction>(
		menu->menu(),
		menu->st().menu,
		st::historyHasCustomEmoji,
		st::historyHasCustomEmojiPosition,
		std::move(text));
	const auto weak = base::make_weak(controller);
	button->setActionTriggered([=] {
		const auto strong = weak.get();
		if (!strong) {
			return;
		} else if (packIds.size() > 1) {
			strong->show(Box<StickersBox>(strong->uiShow(), packIds));
			return;
		}
		// Single used emoji pack.
		strong->show(Box<StickerSetBox>(
			strong->uiShow(),
			packIds.front(),
			Data::StickersType::Emoji));
	});
	menu->addAction(std::move(button));
}

void AddEmojiPacksAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		EmojiPacksSource source,
		not_null<Window::SessionController*> controller) {
	AddEmojiPacksAction(
		menu,
		CollectEmojiPacks(item, source),
		source,
		controller);
}

void AddSelectRestrictionAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item,
		bool addIcon) {
	const auto peer = item->history()->peer;
	if ((peer->allowsForwarding() && !item->forbidsForward())
		|| item->isSponsored()) {
		return;
	}
	if (addIcon && !menu->empty()) {
		menu->addSeparator();
	}
	const auto user = peer->asUser();
	auto button = base::make_unique_q<Ui::Menu::MultilineAction>(
		menu->menu(),
		menu->st().menu,
		st::historyHasCustomEmoji,
		((addIcon && !user)
			? st::historySponsoredAboutMenuLabelPosition
			: st::historyHasCustomEmojiPosition),
		(peer->isMegagroup()
			? tr::lng_context_noforwards_info_group(tr::now, tr::rich)
			: (peer->isChannel())
			? tr::lng_context_noforwards_info_channel(tr::now, tr::rich)
			: (user && user->isBot())
			? tr::lng_context_noforwards_info_bot(tr::now, tr::rich)
			: user
			? ((user->flags() & UserDataFlag::NoForwardsMyEnabled)
				? tr::lng_context_noforwards_info_mine(tr::now, tr::rich)
				: tr::lng_context_noforwards_info_his(
					tr::now,
					lt_user,
					tr::bold(user->shortName()),
					tr::rich))
			: tr::lng_context_noforwards_info_channel(tr::now, tr::rich)),
		(addIcon && !user) ? &st::menuIconCopyright : nullptr);
	button->setAttribute(Qt::WA_TransparentForMouseEvents);
	menu->addAction(std::move(button));
}

void AddEphemeralMessageActions(
		not_null<Ui::PopupMenu*> menu,
		std::shared_ptr<Ui::Show> show,
		not_null<HistoryItem*> item) {
	const auto owner = &item->history()->owner();
	const auto session = &item->history()->session();
	const auto itemId = item->fullId();
	const auto anchored = IsAnchoredEphemeral(item);
	if (!anchored && !item->isEphemeral()) {
		return;
	}
	if (!item->out()) {
		menu->addAction(tr::lng_context_report_msg(tr::now), [=] {
			if (const auto item = owner->message(itemId)) {
				ShowReportEphemeralBox(show, item);
			}
		}, &st::menuIconReport);
	}
	if (anchored) {
		menu->addAction(base::make_unique_q<RevertAction>(
			menu->menu(),
			st::menuWithIconsAttention,
			[=] {
				if (const auto item = owner->message(itemId)) {
					session->ephemeralMessages().deleteMessage(item);
				}
			}));
		return;
	}
	menu->addAction(tr::lng_context_delete_msg(tr::now), [=] {
		show->show(Ui::MakeConfirmBox({
			.text = tr::lng_selected_delete_sure_this(),
			.confirmed = [=](Fn<void()> &&close) {
				close();
				if (const auto item = owner->message(itemId)) {
					session->ephemeralMessages().deleteMessage(item);
				}
			},
			.confirmText = tr::lng_box_delete(),
			.confirmStyle = &st::attentionBoxButton,
		}));
	}, &st::menuIconDelete);
}

void AddEphemeralAboutAction(
		not_null<Ui::PopupMenu*> menu,
		not_null<HistoryItem*> item) {
	if (IsAnchoredEphemeral(item)) {
		InsertPollMenuLabel(
			menu,
			tr::lng_ephemeral_anchored_visible_you(tr::now, tr::marked),
			menu->st().menu.separator);
		return;
	} else if (!item->isEphemeral()) {
		return;
	}
	if (!menu->empty()) {
		menu->addSeparator();
	}
	auto label = base::make_unique_q<Ui::Menu::MultilineAction>(
		menu->menu(),
		menu->st().menu,
		st::historyHasCustomEmoji,
		st::historyHasCustomEmojiPosition,
		tr::lng_ephemeral_about(tr::now, tr::rich));
	label->setAttribute(Qt::WA_TransparentForMouseEvents);
	menu->addAction(std::move(label));
}

TextWithEntities TransribedText(not_null<HistoryItem*> item) {
	if (const auto saved = item->Get<HistoryMessageTranscription>()) {
		return tr::marked(saved->text);
	}
	const auto media = item->media();
	const auto document = media ? media->document() : nullptr;
	if (!document || !document->isVoiceMessage()) {
		return {};
	}
	const auto &entry = document->session().api().transcribes().entry(item);
	if (!entry.requestId
		&& entry.shown
		&& !entry.toolong
		&& !entry.failed
		&& !entry.pending
		&& !entry.result.isEmpty()) {
		return { entry.result };
	}
	return {};
}

bool ItemHasTtl(HistoryItem *item) {
	return (item && item->media())
		? (item->media()->ttlSeconds() > 0)
		: false;
}

} // namespace HistoryView
