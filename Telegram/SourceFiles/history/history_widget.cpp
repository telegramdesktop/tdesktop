/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/history_widget.h"

#include "api/api_bot.h"
#include "api/api_chat_participants.h"
#include "api/api_compose_with_ai.h"
#include "api/api_editing.h"
#include "api/api_global_privacy.h"
#include "api/api_news_feed.h"
#include "api/api_report.h"
#include "api/api_send_progress.h"
#include "api/api_sending.h"
#include "api/api_suggest_post.h"
#include "api/api_unread_things.h"
#include "apiwrap.h"
#include "base/qt/qt_key_modifiers.h"
#include "base/call_delayed.h"
#include "base/event_filter.h"
#include "base/options.h"
#include "base/qt_signal_producer.h"
#include "base/qthelp_regex.h"
#include "base/random.h"
#include "base/unixtime.h"
#include "boxes/peers/edit_peer_permissions_box.h" // ShowAboutGigagroup.
#include "boxes/peers/edit_peer_requests_box.h"
#include "boxes/compose_ai_box.h"
#include "boxes/delete_messages_box.h"
#include "boxes/edit_caption_box.h"
#include "boxes/message_video_edit.h"
#include "boxes/moderate_messages_box.h"
#include "boxes/premium_limits_box.h"
#include "boxes/premium_preview_box.h"
#include "boxes/send_credits_box.h"
#include "boxes/send_files_box.h"
#include "boxes/send_gif_with_caption_box.h"
#include "boxes/share_box.h"
#include "boxes/star_gift_box.h"
#include "calls/calls_instance.h"
#include "chat_helpers/bot_keyboard.h"
#include "chat_helpers/emoji_pack_source.h"
#include "chat_helpers/emoji_suggestions_widget.h"
#include "chat_helpers/field_autocomplete.h"
#include "chat_helpers/message_field.h"
#include "chat_helpers/rich_paste_toast.h"
#include "chat_helpers/tabbed_panel.h"
#include "chat_helpers/tabbed_section.h"
#include "chat_helpers/tabbed_selector.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "core/mime_type.h"
#include "core/shortcuts.h"
#include "core/ui_integration.h"
#include "data/business/data_shortcut_messages.h"
#include "data/components/credits.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/recent_inline_bots.h"
#include "data/components/scheduled_messages.h"
#include "data/components/sponsored_messages.h"
#include "data/notify/data_notify_settings.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/stickers/data_stickers.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_compose_stash.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_drafts.h"
#include "data/data_file_origin.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_group_call.h"
#include "data/data_histories.h"
#include "data/data_message_reactions.h"
#include "data/data_peer_values.h" // Data::AmPremiumValue.
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_poll.h"
#include "data/data_premium_limits.h" // Data::PremiumLimits.
#include "data/data_secret_chat.h"
#include "data/data_session.h"
#include "data/data_todo_list.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "dialogs/dialogs_key.h"
#include "history/admin_log/history_admin_log_section.h"
#include "history/view/controls/compose_controls_common.h"
#include "history/view/controls/history_view_bot_menu_button.h"
#include "history/view/controls/history_view_bot_menu_hold.h"
#include "history/view/controls/history_view_channel_bar.h"
#include "history/view/controls/history_view_characters_limit.h"
#include "history/view/controls/history_view_compose_ai_button.h"
#include "history/view/controls/history_view_compose_ai_rewrite.h"
#include "history/view/controls/history_view_compose_ai_tooltip.h"
#include "history/view/controls/history_view_compose_search.h"
#include "history/view/controls/history_view_compose_stash.h"
#include "history/view/controls/history_view_compose_stash_hint.h"
#include "history/view/controls/history_view_draft_options.h"
#include "history/view/controls/history_view_forward_panel.h"
#include "history/view/controls/history_view_rich_draft_preview.h"
#include "history/view/controls/history_view_suggest_options.h"
#include "history/view/controls/history_view_ttl_button.h"
#include "history/view/controls/history_view_voice_live_text.h"
#include "history/view/controls/history_view_voice_record_bar.h"
#include "history/view/controls/history_view_webpage_processor.h"
#include "history/view/media/history_view_media.h"
#include "history/view/reactions/history_view_reactions_button.h"
#include "history/view/history_view_chat_section.h"
#include "history/view/history_view_contact_status.h"
#include "history/view/history_view_cursor_state.h"
#include "history/view/history_view_draw_to_reply.h"
#include "history/view/history_view_element.h"
#include "history/view/history_view_group_call_bar.h"
#include "history/view/history_view_group_members_widget.h"
#include "history/view/history_view_item_preview.h"
#include "history/view/history_view_list_widget.h"
#include "history/view/history_view_paid_reaction_toast.h"
#include "history/view/history_view_pinned_bar.h"
#include "history/view/history_view_pinned_section.h"
#include "history/view/history_view_pinned_tracker.h"
#include "history/view/history_view_reply.h"
#include "history/view/history_view_requests_bar.h"
#include "history/view/history_view_schedule_box.h"
#include "history/view/history_view_scheduled_section.h"
#include "history/view/history_view_self_forwards_tagger.h"
#include "history/view/history_view_service_message.h"
#include "history/view/history_view_sticker_toast.h"
#include "history/view/history_view_subsection_tabs.h"
#include "history/view/history_view_top_bar_widget.h"
#include "history/view/history_view_translate_bar.h"
#include "history/history.h"
#include "history/history_drag_area.h"
#include "history/history_inner_widget.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "history/history_item_helpers.h" // GetErrorForSending.
#include "history/history_streamed_drafts.h"
#include "history/history_unread_things.h"
#include "history/history_view_pull_to_next_channel.h"
#include "history/history_view_timed_video.h"
#include "info/profile/info_profile_values.h" // SharedMediaCountValue.
#include "inline_bots/bot_attach_web_view.h"
#include "inline_bots/inline_bot_result.h"
#include "inline_bots/inline_results_widget.h"
#include "iv/editor/iv_editor_session.h"
#include "iv/iv_rich_message_serializer.h"
#include "iv/iv_rich_page.h"
#include "lang/lang_keys.h"
#include "main/session/send_as_peers.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwidget.h"
#include "media/audio/media_audio.h"
#include "media/audio/media_audio_capture.h"
#include "media/player/media_player_instance.h"
#include "menu/menu_send.h"
#include "menu/menu_timecode_action.h"
#include "mtproto/mtproto_config.h"
#include "secret_chats/secret_chats_instance.h"
#include "settings/business/settings_quick_replies.h"
#include "settings/settings_credits_graphics.h"
#include "storage/file_upload.h"
#include "storage/localimageloader.h"
#include "storage/storage_account.h"
#include "storage/storage_folder_archive.h"
#include "storage/storage_media_prepare.h"
#include "support/support_autocomplete.h"
#include "support/support_common.h"
#include "support/support_helper.h"
#include "support/support_preload.h"
#include "tgw/tgw_scroll.h"
#include "ui/boxes/confirm_box.h"
#include "ui/boxes/report_box_graphics.h"
#include "ui/chat/attach/attach_prepare.h"
#include "ui/chat/attach/attach_send_files_way.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/chat/choose_send_as.h"
#include "ui/chat/choose_theme_controller.h"
#include "ui/chat/group_call_bar.h"
#include "ui/chat/message_bar.h"
#include "ui/chat/pinned_bar.h"
#include "ui/chat/requests_bar.h"
#include "ui/controls/compose_ai_button_factory.h"
#include "ui/controls/emoji_button.h"
#include "ui/controls/send_as_button.h"
#include "ui/controls/send_button.h"
#include "ui/controls/silent_toggle.h"
#include "ui/effects/message_sending_animation_controller.h"
#include "ui/effects/message_sending_text_flight.h"
#include "ui/effects/ripple_animation.h"
#include "ui/effects/spoiler_mess.h"
#include "ui/image/image.h"
#include "ui/text/format_values.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/menu/menu_add_action_callback_factory.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/dropdown_menu.h"
#include "ui/widgets/elastic_scroll.h"
#include "ui/widgets/inner_dropdown.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/emoji_config.h"
#include "ui/item_text_options.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rect.h"
#include "ui/screen_reader_mode.h"
#include "ui/ui_utility.h"
#include "webrtc/webrtc_environment.h"
#include "window/notifications_manager.h"
#include "window/window_adaptive.h"
#include "window/window_columns.h"
#include "window/window_controller.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller.h"
#include "window/window_slide_animation.h"

#include "styles/style_boxes.h"
#include "styles/style_chat.h"
#include "styles/style_chat_helpers.h"
#include "styles/style_info.h"
#include "styles/style_iv.h"
#include "styles/style_layers.h"
#include "styles/style_window.h"

#include <QtGui/QWindow>
#include <QtCore/QMimeData>

namespace {

constexpr auto kMessagesPerPageFirst = 30;
constexpr auto kMessagesPerPage = 50;
constexpr auto kPreloadHeightsCount = 3; // when 3 screens to scroll left make a preload request
constexpr auto kScrollToVoiceAfterScrolledMs = 1000;
constexpr auto kSkipRepaintWhileScrollMs = 100;
constexpr auto kShowMembersDropdownTimeoutMs = 300;
constexpr auto kDisplayEditTimeWarningMs = 300 * 1000;
constexpr auto kFullDayInMs = 86400 * 1000;
constexpr auto kSaveDraftTimeout = crl::time(1000);
constexpr auto kSaveDraftAnywayTimeout = 5 * crl::time(1000);
constexpr auto kSaveCloudDraftIdleTimeout = 14 * crl::time(1000);
constexpr auto kRefreshSlowmodeLabelTimeout = crl::time(200);
constexpr auto kCommonModifiers = 0
	| Qt::ShiftModifier
	| Qt::MetaModifier
	| Qt::ControlModifier;
const auto kPsaAboutPrefix = "cloud_lng_about_psa_";

[[nodiscard]] rpl::producer<PeerData*> ActivePeerValue(
		not_null<Window::SessionController*> controller) {
	return controller->activeChatValue(
	) | rpl::map([](Dialogs::Key key) {
		const auto history = key.history();
		return history ? history->peer.get() : nullptr;
	});
}

[[nodiscard]] FullReplyTo EmptyReplyTo(PeerData *peer) {
	return (peer && peer->forum() && !peer->isBot())
		? FullReplyTo{ .topicRootId = Data::ForumTopic::kGeneralId }
		: FullReplyTo();
}

} // namespace

struct HistoryWidget::ListRevealHold final : base::has_weak_ptr {
	base::flat_set<not_null<PeerData*>> watched;
	base::Timer timer;
	rpl::lifetime lifetime;
	crl::time deadline = 0;
	uint64 generation = 0;
	bool releasePending = false;
	bool refreshAwaited = false;
};

HistoryWidget::HistoryWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Window::AbstractSectionWidget(
	parent,
	controller,
	ActivePeerValue(controller))
, _api(&controller->session().mtp())
, _updateEditTimeLeftDisplay([=] { updateField(); })
, _fieldBarCancel(this, st::historyReplyCancel)
, _topBars(std::make_unique<Ui::RpWidget>(this))
, _topBar(this, controller)
, _scroll(
	this,
	controller->chatStyle()->value(lifetime(), st::historyScroll))
, _updateHistoryItems([=] { updateHistoryItemsByTimer(); })
, _cornerButtons(
	_scroll.data(),
	controller->chatStyle(),
	static_cast<HistoryView::CornerButtonsDelegate*>(this))
, _pullToNext(std::make_unique<HistoryView::PullToNextChannel>(
	this,
	_scroll.data(),
	controller))
, _supportAutocomplete(session().supportMode()
	? object_ptr<Support::Autocomplete>(this, &session())
	: nullptr)
, _send(std::make_shared<Ui::SendButton>(this, st::historySend))
, _slowmodeLabelTimer([=] { updateSendButtonType(); })
, _aiButton(Ui::CreateChild<HistoryView::Controls::ComposeAiButton>(
	this,
	st::historyAiComposeButton))
, _sendAsFile(Ui::CreateChild<Ui::IconButton>(
	this,
	st::historySendAsFileButton))
, _expand(Ui::CreateChild<Ui::IconButton>(
	this,
	st::historyExpandComposeButton))
, _discardRichDraft(Ui::CreateChild<Ui::IconButton>(
	this,
	st::historyDiscardRichDraftButton))
, _unblock(
	this,
	tr::lng_unblock_button(tr::now, tr::upper),
	st::historyUnblock)
, _botStart(
	this,
	tr::lng_bot_start(tr::now, tr::upper),
	st::historyComposeButton)
, _joinChannel(
	this,
	tr::lng_profile_join_channel(tr::now, tr::upper),
	st::historyComposeButton)
, _muteUnmute(
	this,
	tr::lng_channel_mute(tr::now, tr::upper),
	st::historyComposeButton)
, _discardSecretChat(
	this,
	tr::lng_secret_chat_delete_button(tr::now).toUpper(),
	st::historyUnblock)
, _reportMessages(this, QString(), st::historyComposeButton)
, _attachToggle(this, st::historyAttach)
, _tabbedSelectorToggle(this, st::historyAttachEmoji)
, _botKeyboardShow(this, st::historyBotKeyboardShow)
, _botKeyboardHide(this, st::historyBotKeyboardHide)
, _botCommandStart(this, st::historyBotCommandStart)
, _voiceRecordBar(std::make_unique<VoiceRecordBar>(
	this,
	controller->uiShow(),
	_send,
	st::historySendSize.height()))
, _forwardPanel(std::make_unique<ForwardPanel>([=] { updateField(); }))
, _field(
	this,
	st::historyComposeField,
	Ui::InputField::Mode::MultiLine,
	tr::lng_message_ph())
, _richDraftPreview(std::make_unique<HistoryView::Controls::RichDraftPreview>(
	this,
	&session(),
	[=] {
		return controller->isGifPausedAtLeastFor(
			Window::GifPauseReason::Any);
	},
	[=] {
		if (_history) {
			Iv::Editor::ShowComposeBox(
				controller,
				_history->peer,
				prepareSendAction({}),
				sendMenuDetails());
		}
	},
	[=] {
		updateControlsGeometry();
	}))
, _aiRewrite(createAiRewrite())
, _kbScroll(this, st::botKbScroll)
, _keyboard(_kbScroll->setOwnedWidget(object_ptr<BotKeyboard>(
	controller,
	this)))
, _membersDropdownShowTimer([=] { showMembersDropdown(); })
, _highlighter(
	&session().data(),
	[=](const HistoryItem *item) { return item->mainView(); },
	[=](const HistoryView::Element *view) {
		session().data().requestViewRepaint(view);
	})
, _saveDraftTimer([=] { saveDraft(); })
, _saveCloudDraftTimer([=] { saveCloudDraft(); })
, _paidReactionToast(std::make_unique<HistoryView::PaidReactionToast>(
	this,
	&session().data(),
	rpl::single(0),
	[=](not_null<const HistoryView::Element*> view) {
		return _list && _list->itemTop(view) >= 0;
	}))
, _topShadow(this) {
	setAcceptDrops(true);
	setVisualTabOrder(true);

	// The controls inside these are created in an order of their own - the
	// top bar's selection buttons start with the one placed last, the bars
	// are raised over each other in the reverse of their visual order, and
	// the gift button of the mute bar is set up before the one placed to
	// its left. The outer ordering above sees each of them as a single
	// child and keeps whatever order they have, so they arrange themselves.
	_topBar->setVisualTabOrder(true);
	_topBars->setVisualTabOrder(true);
	_muteUnmute->setVisualTabOrder(true);

	session().downloaderTaskFinished() | rpl::on_next([=] {
		update();
	}, lifetime());

	_scroll->setHandleTouch(false);
	_scroll->lockWheelDirection();
	const auto crossAxis = [=](QPoint delta, Qt::ScrollPhase phase) {
		return _list && _list->consumeScrollAction(delta, phase);
	};
	_scroll->setCrossAxisWheelProcess(crossAxis);
	Tgw::ListScroll::WatchInput(
		_scroll.data(),
		[=] {
			Tgw::ListScroll::Input(this);
			if (_list) {
				_list->registerReadMetricsActivity();
			}
		},
		crossAxis);
	_scroll->scrolls() | rpl::on_next([=] {
		handleScroll();
	}, lifetime());
	_scroll->setOverscrollTypes(
		Ui::ElasticScroll::OverscrollType::Real,
		Ui::ElasticScroll::OverscrollType::Real);
	_scroll->setOverscrollBg(QColor(0, 0, 0, 0));
	_scroll->setOverscrollEdges(
		[=] { return historyLoadedAtTop(); },
		[=] { return historyLoadedAtBottom(); });
	_scroll->geometryChanged(
	) | rpl::on_next(crl::guard(_list, [=] {
		_list->onParentGeometryChanged();
	}), lifetime());

	_scroll->setBottomContentRequest([=] {
		if (!_history
			|| _firstLoadRequest
			|| !_history->loadedAtBottom()) {
			return false;
		}
		using Result = Data::SponsoredMessages::AppendResult;
		const auto tryToAppend = [=] {
			return session().sponsoredMessages().append(_history);
		};
		const auto result = tryToAppend();
		if (result == Result::MediaLoading
			&& !_historySponsoredPreloading) {
			session().downloaderTaskFinished(
			) | rpl::on_next([=] {
				if (tryToAppend() != Result::MediaLoading) {
					_historySponsoredPreloading.destroy();
				}
			}, _historySponsoredPreloading);
		}
		return (result == Result::Appended);
	});

	_fieldBarCancel->addClickHandler([=] { cancelFieldAreaState(); });
	_send->addClickHandler([=] { sendButtonClicked(); });

	Iv::Editor::SetupSendLockBadge(
		_send.get(),
		st::ivComposeSendLockBadgePosition,
		_sendLockBadge.events());

	_mediaEditManager.setViewLookup([=](const HistoryItem *item) {
		return _list ? _list->viewByItem(item) : nullptr;
	});
	_mediaEditManager.updateRequests() | rpl::on_next([this] {
		updateOverStates(mapFromGlobal(QCursor::pos()));
		updateField();
	}, lifetime());

	setupSendMenu(_send.get(), [=](SendMenu::Action action, SendMenu::Details) {
		if (action.type == SendMenu::ActionType::Send) {
			send(action.options);
		} else {
			sendScheduled(action.options);
		}
	});
	_unblock->addClickHandler([=] { unblockUser(); });
	_botStart->addClickHandler([=] { sendBotStartCommand(); });
	_joinChannel->addClickHandler([=] { joinChannel(); });
	_muteUnmute->addClickHandler([=] {
		if (!HistoryView::HandleChannelBarClick(
				_muteUnmute.data(),
				_joinChannel.data(),
				_history,
				controller->uiShow())) {
			toggleMuteUnmute();
		}
	});
	_discardSecretChat->addClickHandler([=] { deleteSecretChat(); });
	setupGiftToChannelButton();
	setupDirectMessageButton();
	_reportMessages->addClickHandler([=] { reportSelectedMessages(); });
	_field->submits(
	) | rpl::on_next([=](Qt::KeyboardModifiers modifiers) {
		sendWithModifiers(modifiers);
	}, _field->lifetime());
	_field->cancelled(
	) | rpl::on_next([=] {
		if (_peer && _peer->amMonoforumAdmin()) {
			QWidget::setEnabled(false);
			crl::on_main([=] {
				QWidget::setEnabled(true);
				QWidget::setFocus();
			});
		}
		escape();
	}, _field->lifetime());
	_field->tabbed(
	) | rpl::on_next([=](not_null<Ui::InputField::TabbedRequest*> request) {
		if (_supportAutocomplete) {
			_supportAutocomplete->activate(_field.data());
			request->handled = true;
		}
	}, _field->lifetime());
	_field->heightChanges(
	) | rpl::on_next([=] {
		fieldResized();
	}, _field->lifetime());
	_field->focusedChanges(
	) | rpl::filter(rpl::mappers::_1) | rpl::on_next([=] {
		fieldFocused();
	}, _field->lifetime());
	if (session().settings().shouldShowStashHint()) {
		using StashHintManager = HistoryView::Controls::StashHintManager;
		_stashHintManager = std::make_unique<StashHintManager>(
			HistoryView::Controls::StashHintDescriptor{
				.session = &session(),
				.toastParent = [=]() -> QWidget* { return _scroll.data(); },
				.fieldText = [=] { return _field->getTextWithTags().text; },
				.canUse = [=] { return canUseComposeStash(); },
			});
	}
	_field->changes(
	) | rpl::on_next([=] {
		_aiRewrite->clearAppliedFromEditor();
		fieldChanged();
	}, _field->lifetime());
	Data::AmPremiumValue(&session()) | rpl::on_next([=] {
		checkCharsLimitation();
		updateAiButtonVisibility();
		updateSendAsFileVisibility();
		updateExpandButtonVisibility();
		updateSendButtonType();
	}, lifetime());
#ifdef Q_OS_MACOS
	// Removed an ability to insert text from the menu bar
	// when the field is hidden.
	_field->shownValue(
	) | rpl::on_next([=](bool shown) {
		_field->setEnabled(shown);
	}, _field->lifetime());
#endif // Q_OS_MACOS
	controller->widget()->shownValue(
	) | rpl::skip(1) | rpl::on_next([=] {
		windowIsVisibleChanged();
	}, lifetime());

	initTabbedSelector();

	_attachToggle->setClickedCallback([=] {
		const auto toggle = _attachBotsMenu && _attachBotsMenu->isHidden();
		base::call_delayed(st::historyAttach.ripple.hideDuration, this, [=] {
			if (_attachBotsMenu && toggle) {
				_attachBotsMenu->showAnimated();
			} else {
				chooseAttach();
				if (_attachBotsMenu) {
					_attachBotsMenu->hideAnimated();
				}
			}
		});
	});

	const auto rawTextEdit = _field->rawTextEdit().get();
	rpl::merge(
		_field->scrollTop().changes() | rpl::to_empty,
		base::qt_signal_producer(
			rawTextEdit,
			&QTextEdit::cursorPositionChanged)
	) | rpl::on_next([=] {
		saveDraftDelayed();
	}, _field->lifetime());

	_fieldBarCancel->hide();

	_topBar->hide();
	_scroll->hide();
	_kbScroll->hide();

	controller->chatStyle()->paletteChanged(
	) | rpl::on_next([=] {
		_scroll->updateBars();
	}, lifetime());

	_forwardPanel->itemsUpdated(
	) | rpl::on_next([=] {
		updateControlsVisibility();
		updateControlsGeometry();
	}, lifetime());

	_fieldChatStyle = InitMessageField(controller, _field, [=](
			not_null<DocumentData*> document) {
		if (_peer && Data::AllowEmojiWithoutPremium(_peer, document)) {
			return true;
		}
		showPremiumToast(document);
		return false;
	});
	InitMessageFieldFade(_field, st::historyComposeField.textBg);

	setupFastButtonMode();
	initAiButton();
	initSendAsFileButton();
	initExpandButton();
	initDiscardRichDraftButton();

	_fieldCharsCountManager.limitExceeds(
	) | rpl::on_next([=] {
		const auto hide = _fieldCharsCountManager.isLimitExceeded();
		if (_silent) {
			_silent->setVisible(!hide);
		}
		if (_ttlInfo) {
			_ttlInfo->setVisible(!hide);
		}
		if (_giftToUser) {
			_giftToUser->setVisible(!hide);
		}
		if (_scheduled) {
			_scheduled->setVisible(!hide);
		}
		updateFieldSize();
		moveFieldControls();
	}, lifetime());

	_send->widthValue() | rpl::skip(1) | rpl::on_next([=] {
		updateFieldSize();
		moveFieldControls();
	}, _send->lifetime());

	_keyboard->sendCommandRequests(
	) | rpl::on_next([=](Bot::SendCommandRequest r) {
		sendBotCommand(r);
	}, lifetime());

	if (_supportAutocomplete) {
		supportInitAutocomplete();
	}
	_field->rawTextEdit()->installEventFilter(this);
	_field->setMimeDataHook(WrappedMessageFieldMimeHook([=](
			not_null<const QMimeData*> data,
			Ui::InputField::MimeAction action) {
		const auto pasteResult = Ui::CheckLargeTextPaste(
			&session(),
			_field,
			data);
		if (pasteResult.exceeds) {
			if (action == Ui::InputField::MimeAction::Check) {
				return true;
			}
			const auto text = _field->getTextWithTags();
			const auto cursor = _field->textCursor();
			sendTextAsFile(
				pasteResult.resultingText,
				text,
				cursor.position(),
				cursor.anchor());
			return true;
		}
		if (action == Ui::InputField::MimeAction::Check) {
			return canSendFiles(data);
		} else if (action == Ui::InputField::MimeAction::Insert) {
			if (confirmSendingFiles(
					data,
					std::nullopt,
					Core::ReadMimeText(data))) {
				return true;
			}
			offerRichPaste(data);
			return false;
		}
		Unexpected("action in MimeData hook.");
	}, _field));

	updateFieldSubmitSettings();

	_field->hide();
	_richDraftPreview->hide();
	_send->hide();
	_unblock->hide();
	_botStart->hide();
	_joinChannel->hide();
	_muteUnmute->hide();
	_discardSecretChat->hide();
	_reportMessages->hide();

	initVoiceRecordBar();

	_attachToggle->hide();
	_tabbedSelectorToggle->hide();
	_botKeyboardShow->hide();
	_botKeyboardHide->hide();
	_botCommandStart->hide();

	session().attachWebView().requestBots();
	rpl::merge(
		session().attachWebView().attachBotsUpdates(),
		session().changes().peerUpdates(
			Data::PeerUpdate::Flag::Rights
			| Data::PeerUpdate::Flag::StarsPerMessage
		) | rpl::filter([=](const Data::PeerUpdate &update) {
			return update.peer == _peer;
		}) | rpl::to_empty
	) | rpl::on_next([=] {
		refreshAttachBotsMenu();
	}, lifetime());

	_botKeyboardShow->addClickHandler([=] { toggleKeyboard(); });
	_botKeyboardHide->addClickHandler([=] { toggleKeyboard(); });
	_botCommandStart->addClickHandler([=] { startBotCommand(); });

	_topShadow->hide();

	_attachDragAreas = DragArea::SetupDragAreaToContainer(
		this,
		crl::guard(this, [=](not_null<const QMimeData*> d) {
			if (!_peer || isRecording()) {
				return false;
			}
			const auto topic = resolveReplyToTopic();
			return topic
				? Data::CanSendAnyOf(topic, Data::FilesSendRestrictions())
				: Data::CanSendAnyOf(_peer, Data::FilesSendRestrictions());
		}),
		crl::guard(this, [=](bool f) { _field->setAcceptDrops(f); }),
		crl::guard(this, [=] { updateControlsGeometry(); }),
		nullptr,
		crl::guard(this, [=] { return (_editMsgId != 0); }));
	_attachDragAreas.document->setDroppedCallback([=](const QMimeData *data) {
		confirmSendingFiles(data, false);
		Window::ActivateWindow(controller);
	});
	_attachDragAreas.photo->setDroppedCallback([=](const QMimeData *data) {
		confirmSendingFiles(data, true);
		Window::ActivateWindow(controller);
	});
	_attachDragAreas.photo->setArchiveDroppedCallback([=](
			const QMimeData *data) {
		const auto urls = Core::ReadMimeUrls(data);
		if (!urls.isEmpty()) {
			auto list = Ui::PreparedList();
			list.files.push_back(Storage::PrepareFilesArchive(urls));
			confirmSendingFiles(std::move(list), QString());
		}
		Window::ActivateWindow(controller);
	});

	Core::App().mediaDevices().recordAvailabilityValue(
	) | rpl::on_next([=](Webrtc::RecordAvailability value) {
		_recordAvailability = value;
		if (_list) {
			updateSendButtonType();
		}
	}, lifetime());

	session().data().newItemAdded(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		newItemAdded(item);
	}, lifetime());

	session().data().historyChanged(
	) | rpl::on_next([=](not_null<History*> history) {
		handleHistoryChange(history);
	}, lifetime());

	session().data().viewResizeRequest(
	) | rpl::on_next([=](not_null<HistoryView::Element*> view) {
		const auto item = view->data();
		const auto history = item->history();
		if (item->mainView() == view
			&& (history == _history || history == _migrated)) {
			updateHistoryGeometry();
		}
	}, lifetime());
	session().data().viewHeightAdjusted(
	) | rpl::on_next([=](Data::Session::ViewHeightAdjusted data) {
		const auto item = data.view->data();
		const auto history = item->history();
		if (item->mainView() == data.view
			&& (history == _history || history == _migrated)) {
			updateHistoryGeometry();
		}
	}, lifetime());

	session().data().itemShowHighlightRequest(
	) | rpl::on_next([=](not_null<HistoryItem*> item) {
		const auto history = item->history();
		if (history == _history || history == _migrated) {
			if (item->mainView()) {
				enqueueMessageHighlight({ item });
				animatedScrollToItem(item->id);
			}
		}
	}, lifetime());

	session().data().itemDataChanges(
	) | rpl::filter([=](not_null<HistoryItem*> item) {
		return !_list && (item->mainView() != nullptr);
	}) | rpl::on_next([=](not_null<HistoryItem*> item) {
		item->mainView()->itemDataChanged();
	}, lifetime());

	Core::App().settings().largeEmojiChanges(
	) | rpl::on_next([=] {
		crl::on_main(this, [=] {
			updateHistoryGeometry();
		});
	}, lifetime());
	Core::App().settings().sendSubmitWayValue(
	) | rpl::on_next([=] {
		crl::on_main(this, [=] {
			updateFieldSubmitSettings();
		});
	}, lifetime());

	session().data().channelDifferenceTooLong(
	) | rpl::filter([=](not_null<ChannelData*> channel) {
		return _peer == channel.get();
	}) | rpl::on_next([=] {
		_cornerButtons.updateJumpDownVisibility();
		preloadHistoryIfNeeded();
	}, lifetime());

	session().data().userIsBotChanges(
	) | rpl::filter([=](not_null<UserData*> user) {
		return (_peer == user.get());
	}) | rpl::on_next([=](not_null<UserData*> user) {
		_list->refreshAboutView();
		_list->updateBotInfo();
		updateControlsVisibility();
		updateControlsGeometry();
	}, lifetime());

	session().data().botCommandsChanges(
	) | rpl::filter([=](not_null<PeerData*> peer) {
		return _peer && (_peer == peer);
	}) | rpl::on_next([=] {
		if (updateCmdStartShown()) {
			updateControlsVisibility();
			updateControlsGeometry();
		}
	}, lifetime());

	using EntryUpdateFlag = Data::EntryUpdate::Flag;
	session().changes().entryUpdates(
		EntryUpdateFlag::HasPinnedMessages
		| EntryUpdateFlag::ForwardDraft
	) | rpl::on_next([=](const Data::EntryUpdate &update) {
		if (_pinnedTracker
			&& (update.flags & EntryUpdateFlag::HasPinnedMessages)
			&& ((update.entry.get() == _history)
				|| (update.entry.get() == _migrated))) {
			checkPinnedBarState();
		}
		if (update.flags & EntryUpdateFlag::ForwardDraft) {
			updateForwarding();
		}
	}, lifetime());

	session().changes().localDraftAdditions(
	) | rpl::filter([=](const Data::LocalDraftAddition &addition) {
		return (addition.thread.get() == _history);
	}) | rpl::on_next([=](const Data::LocalDraftAddition &addition) {
		applyLocalDraftAddition(addition);
	}, lifetime());

	using HistoryUpdateFlag = Data::HistoryUpdate::Flag;
	session().changes().historyUpdates(
		HistoryUpdateFlag::MessageSent
		| HistoryUpdateFlag::BotKeyboard
		| HistoryUpdateFlag::CloudDraft
		| HistoryUpdateFlag::UnreadMentions
		| HistoryUpdateFlag::UnreadReactions
		| HistoryUpdateFlag::UnreadPollVotes
		| HistoryUpdateFlag::UnreadView
		| HistoryUpdateFlag::TopPromoted
		| HistoryUpdateFlag::ClientSideMessages
		| HistoryUpdateFlag::StreamedDrafts
	) | rpl::filter([=](const Data::HistoryUpdate &update) {
		return (_history == update.history.get());
	}) | rpl::on_next([=](const Data::HistoryUpdate &update) {
		const auto flags = update.flags;
		if (flags & HistoryUpdateFlag::MessageSent) {
			synteticScrollToY(_scroll->scrollTopMax());
		}
		if (flags & HistoryUpdateFlag::BotKeyboard) {
			updateBotKeyboard(update.history);
		}
		if (flags & HistoryUpdateFlag::CloudDraft) {
			applyCloudDraft(update.history);
		}
		if (flags & (HistoryUpdateFlag::ClientSideMessages
			| HistoryUpdateFlag::StreamedDrafts)) {
			updateSendButtonType();
		}
		if ((flags & HistoryUpdateFlag::UnreadMentions)
			|| (flags & HistoryUpdateFlag::UnreadReactions)
			|| (flags & HistoryUpdateFlag::UnreadPollVotes)) {
			_cornerButtons.updateUnreadThingsVisibility();
		}
		if (flags & HistoryUpdateFlag::UnreadView) {
			unreadCountUpdated();
		}
		if (flags & HistoryUpdateFlag::TopPromoted) {
			updateHistoryGeometry();
			updateControlsVisibility();
			updateControlsGeometry();
			this->update();
		}
	}, lifetime());

	using MessageUpdateFlag = Data::MessageUpdate::Flag;
	session().changes().messageUpdates(
		MessageUpdateFlag::Destroyed
		| MessageUpdateFlag::Edited
		| MessageUpdateFlag::ReplyMarkup
		| MessageUpdateFlag::BotCallbackSent
	) | rpl::on_next([=](const Data::MessageUpdate &update) {
		const auto flags = update.flags;
		if (flags & MessageUpdateFlag::Destroyed) {
			itemRemoved(update.item);
			return;
		}
		if (flags & MessageUpdateFlag::Edited) {
			itemEdited(update.item);
		}
		if (flags & MessageUpdateFlag::ReplyMarkup) {
			if (_keyboard->forMsgId() == update.item->fullId()) {
				updateBotKeyboard(update.item->history(), true);
			}
		}
		if (flags & MessageUpdateFlag::BotCallbackSent) {
			botCallbackSent(update.item);
		}
	}, lifetime());

	session().changes().realtimeMessageUpdates(
		MessageUpdateFlag::NewUnreadReaction
	) | rpl::on_next([=](const Data::MessageUpdate &update) {
		maybeMarkReactionsRead(update.item);
	}, lifetime());

	session().data().sentToScheduled(
	) | rpl::on_next([=](const Data::SentToScheduled &value) {
		const auto history = value.history;
		if (history == _history) {
			const auto id = value.scheduledId;
			crl::on_main(this, [=] {
				if (history == _history) {
					controller->showSection(
						std::make_shared<HistoryView::ScheduledMemento>(
							history,
							id));
				}
			});
			return;
		}
	}, lifetime());

	session().data().sentFromScheduled(
	) | rpl::on_next([=](const Data::SentFromScheduled &value) {
		if (value.item->awaitingVideoProcessing()
			&& !_sentFromScheduledTip
			&& HistoryView::ShowScheduledVideoPublished(
				controller,
				value,
				crl::guard(this, [=] { _sentFromScheduledTip = false; }))) {
			_sentFromScheduledTip = true;
		}
	}, lifetime());

	using MediaSwitch = Media::Player::Instance::Switch;
	Media::Player::instance()->switchToNextEvents(
	) | rpl::filter([=](const MediaSwitch &pair) {
		return (pair.from.type() == AudioMsgId::Type::Voice);
	}) | rpl::on_next([=](const MediaSwitch &pair) {
		scrollToCurrentVoiceMessage(pair.from.contextId(), pair.to);
	}, lifetime());

	session().user()->flagsValue(
	) | rpl::on_next([=](UserData::Flags::Change change) {
		if (change.diff & UserData::Flag::Premium) {
			if (const auto user = _peer ? _peer->asUser() : nullptr) {
				if (user->requiresPremiumToWrite()) {
					handlePeerUpdate();
				}
			}
		}
	}, lifetime());

	using PeerUpdateFlag = Data::PeerUpdate::Flag;
	session().changes().peerUpdates(
		PeerUpdateFlag::Rights
		| PeerUpdateFlag::Migration
		| PeerUpdateFlag::UnavailableReason
		| PeerUpdateFlag::IsBlocked
		| PeerUpdateFlag::Admins
		| PeerUpdateFlag::Members
		| PeerUpdateFlag::OnlineStatus
		| PeerUpdateFlag::Notifications
		| PeerUpdateFlag::ChannelAmIn
		| PeerUpdateFlag::DiscussionLink
		| PeerUpdateFlag::Slowmode
		| PeerUpdateFlag::BotStartToken
		| PeerUpdateFlag::MessagesTTL
		| PeerUpdateFlag::ChatThemeToken
		| PeerUpdateFlag::FullInfo
		| PeerUpdateFlag::ManagedBot
		| PeerUpdateFlag::StarsPerMessage
		| PeerUpdateFlag::GiftSettings
		| PeerUpdateFlag::BarSettings
	) | rpl::filter([=](const Data::PeerUpdate &update) {
		if (update.peer.get() == _peer) {
			return true;
		} else if (update.peer->isSelf()
			&& (update.flags & PeerUpdateFlag::GiftSettings)) {
			refreshSendGiftToggle();
			updateControlsVisibility();
			updateControlsGeometry();
		}
		return false;
	}) | rpl::map([](const Data::PeerUpdate &update) {
		return update.flags;
	}) | rpl::on_next([=](Data::PeerUpdate::Flags flags) {
		if (flags & PeerUpdateFlag::Rights) {
			updateFieldPlaceholder();
			updateSendButtonType();
			_preview->checkNow(false);

			const auto was = (_sendAs != nullptr);
			refreshSendAsToggle();
			if (was != (_sendAs != nullptr)) {
				updateControlsVisibility();
				updateControlsGeometry();
				orderWidgets();
			}
		}
		if (flags & PeerUpdateFlag::Migration) {
			handlePeerMigration();
		}
		if (flags & PeerUpdateFlag::Notifications) {
			updateNotifyControls();
		}
		if (flags & PeerUpdateFlag::UnavailableReason) {
			const auto unavailable = _peer->computeUnavailableReason();
			if (!unavailable.isEmpty()) {
				const auto account = not_null(&_peer->account());
				closeCurrent();
				if (const auto primary = Core::App().windowFor(account)) {
					primary->showToast(unavailable);
				}
				return;
			}
		}
		if (flags & PeerUpdateFlag::StarsPerMessage) {
			updateFieldPlaceholder();
			updateSendButtonType();
			if (_list && _peer->isUser()) {
				_list->refreshAboutView(true);
				_list->updateBotInfo();
			}
		}
		if (flags & PeerUpdateFlag::GiftSettings) {
			refreshSendGiftToggle();
		}
		if (flags & (PeerUpdateFlag::BotStartToken
			| PeerUpdateFlag::GiftSettings)) {
			updateControlsVisibility();
			updateControlsGeometry();
		}
		if (flags & PeerUpdateFlag::Slowmode) {
			updateSendButtonType();
		}
		if ((flags & PeerUpdateFlag::ManagedBot) && _list) {
			_list->refreshAboutView();
			_list->updateBotInfo();
		}
		if (flags & PeerUpdateFlag::ChannelAmIn) {
			refreshJoinChannelText();
		}
		if (flags & (PeerUpdateFlag::IsBlocked
			| PeerUpdateFlag::Admins
			| PeerUpdateFlag::Members
			| PeerUpdateFlag::OnlineStatus
			| PeerUpdateFlag::Rights
			| PeerUpdateFlag::ChannelAmIn
			| PeerUpdateFlag::DiscussionLink)) {
			handlePeerUpdate();
		}
		if (flags & PeerUpdateFlag::MessagesTTL) {
			checkMessagesTTL();
		}
		if ((flags & PeerUpdateFlag::ChatThemeToken) && _list) {
			const auto emoji = _peer->themeToken();
			if (Data::CloudThemes::TestingColors() && !emoji.isEmpty()) {
				_peer->owner().cloudThemes().themeForTokenValue(
					emoji
				) | rpl::filter_optional(
				) | rpl::take(
					1
				) | rpl::on_next([=](const Data::CloudTheme &theme) {
					const auto &themes = _peer->owner().cloudThemes();
					const auto text = themes.prepareTestingLink(theme);
					if (!text.isEmpty()) {
						_field->setText(text);
					}
				}, _list->lifetime());
			}
		}
		if (flags & PeerUpdateFlag::FullInfo) {
			fullInfoUpdated();
			updateSendButtonType();
			if (_peer->starsPerMessageChecked()) {
				session().credits().load();
			} else if (const auto channel = _peer->asChannel()) {
				if (channel->allowedReactions().paidEnabled) {
					session().credits().load();
				}
			}
		}
		if ((flags & PeerUpdateFlag::BarSettings) && _list) {
			_list->update();
		}
	}, lifetime());

	Api::NewsAvailableValue(
		&session()
	) | rpl::skip(1) | rpl::filter([=] {
		return _peer && _peer->isBroadcast();
	}) | rpl::on_next([=] {
		refreshJoinChannelText();
		updateNotifyControls();
	}, lifetime());

	using Type = Data::DefaultNotify;
	rpl::merge(
		session().data().notifySettings().defaultUpdates(Type::User),
		session().data().notifySettings().defaultUpdates(Type::Group),
		session().data().notifySettings().defaultUpdates(Type::Broadcast)
	) | rpl::on_next([=] {
		updateNotifyControls();
	}, lifetime());

	session().data().itemVisibilityQueries(
	) | rpl::filter([=](
			const Data::Session::ItemVisibilityQuery &query) {
		const auto history = query.item->history();
		const auto view = query.item->mainView();
		return !_showAnimation
			&& ((_history == history)
				|| (query.view && (_migrated == history)))
			&& (view != nullptr)
			&& (!query.view || (query.view == view))
			&& _list
			&& !_list->isHidden()
			&& isVisible();
	}) | rpl::on_next([=](
			const Data::Session::ItemVisibilityQuery &query) {
		if (const auto view = query.item->mainView()) {
			auto top = _list->itemTop(view);
			if (top >= 0) {
				auto scrollTop = _scroll->scrollTop();
				if (top + view->height() > scrollTop
					&& top < scrollTop + _scroll->height()) {
					*query.isVisible = true;
				}
			}
		}
	}, lifetime());

	_topBar->membersShowAreaActive(
	) | rpl::on_next([=](bool active) {
		setMembersShowAreaActive(active);
	}, _topBar->lifetime());
	_topBar->forwardSelectionRequest(
	) | rpl::on_next([=] {
		forwardSelected();
	}, _topBar->lifetime());
	_topBar->deleteSelectionRequest(
	) | rpl::on_next([=] {
		confirmDeleteSelected();
	}, _topBar->lifetime());
	_topBar->clearSelectionRequest(
	) | rpl::on_next([=] {
		clearSelected();
	}, _topBar->lifetime());
	_topBar->cancelChooseForReportRequest(
	) | rpl::on_next([=] {
		setChooseReportMessagesDetails({}, nullptr);
	}, _topBar->lifetime());
	_topBar->searchRequest(
	) | rpl::on_next([=] {
		if (_history) {
			controller->searchInChat(_history);
		}
	}, _topBar->lifetime());

	session().api().sendActions(
	) | rpl::filter([=](const Api::SendAction &action) {
		const auto creating = _creatingBotTopic.get();
		if (creating
			&& action.history == creating->owningHistory()
			&& action.replyTo.topicRootId == creating->rootId()) {
			// Guard 'this' (the call reads _creatingBotTopic) and re-check
			// the topic: it may be gone or already handled by another call.
			const auto weak = _creatingBotTopic;
			Ui::PostponeCall(this, [=] {
				using namespace HistoryView;
				const auto topic = base::take(_creatingBotTopic).get();
				if (!topic || topic != weak.get()) {
					return;
				}
				controller->showSection(
					std::make_shared<ChatMemento>(ChatViewId{
						.history = topic->owningHistory(),
						.repliesRootId = topic->rootId(),
					}),
					Window::SectionShow::Way::ClearStack);
			});
			return false;
		}
		return (action.history == _history);
	}) | rpl::on_next([=](const Api::SendAction &action) {
		const auto lastKeyboardUsed = lastForceReplyReplied(
			action.replyTo.messageId);
		const auto cancelSent = [&] {
			const auto draft = _history->localDraft({}, {});
			const auto shown = (_replyTo || !draft) ? _replyTo : draft->reply;
			const auto matches = (shown.messageId == action.replyTo.messageId);
			const auto cancelledReply = (matches || lastKeyboardUsed)
				&& cancelReply(lastKeyboardUsed);
			const auto cancelledSuggest
				= (action.options.suggest == suggestOptions())
				&& cancelSuggestPost();
			return cancelledReply || cancelledSuggest;
		};
		if (action.replaceMediaOf) {
		} else if (action.options.scheduled) {
			if (!action.keepReply) {
				cancelSent();
			}
			crl::on_main(this, [=, history = action.history] {
				controller->showSection(
					std::make_shared<HistoryView::ScheduledMemento>(history));
			});
		} else {
			fastShowAtEnd(action.history);
			if (!_justMarkingAsRead
				&& !action.options.skipComposerCleanup
				&& !action.keepReply
				&& !action.replyTo.storyId
				&& cancelSent()
				&& !action.clearDraft) {
				saveCloudDraft();
			}
		}
		if (action.options.handleSupportSwitch) {
			handleSupportSwitch(action.history);
		}
	}, lifetime());

	_selfForwardsTagger = std::make_unique<HistoryView::SelfForwardsTagger>(
		controller,
		this,
		[=] { return _list; },
		_scroll.data(),
		[=] { return _history; });

	if (session().supportMode()) {
		session().data().chatListEntryRefreshes(
		) | rpl::on_next([=] {
			crl::on_main(this, [=] { checkSupportPreload(true); });
		}, lifetime());
	}

	Core::App().materializeLocalDraftsRequests(
	) | rpl::on_next([=] {
		saveFieldToHistoryLocalDraft();
	}, lifetime());

	setupScheduledToggle();
	setupSendAsToggle();
	orderWidgets();
	setupComposeStash();
	setupShortcuts();

	_attachToggle->setAccessibleName(tr::lng_attach(tr::now));
	_tabbedSelectorToggle->setAccessibleName(tr::lng_emoji_sticker_gif(tr::now));
	_botKeyboardShow->setAccessibleName(tr::lng_bot_keyboard_show(tr::now));
	_botKeyboardHide->setAccessibleName(tr::lng_bot_keyboard_hide(tr::now));
	_botCommandStart->setAccessibleName(tr::lng_bot_commands_start(tr::now));
	_fieldBarCancel->setAccessibleName(tr::lng_cancel(tr::now));

	session().data().botCommandsChanges(
	) | rpl::filter([=](not_null<PeerData*> peer) {
		return _peer && (_peer == peer.get());
	}) | rpl::on_next([=] {
		if (updateCmdStartShown()) {
			updateControlsVisibility();
			updateControlsGeometry();
		}
	}, lifetime());
}

void HistoryWidget::setGeometryWithTopMoved(
		const QRect &newGeometry,
		int topDelta) {
	_topDelta = topDelta;
	bool willBeResized = (size() != newGeometry.size());
	if (geometry() != newGeometry) {
		auto weak = base::make_weak(this);
		setGeometry(newGeometry);
		if (!weak) {
			return;
		}
	}
	if (!willBeResized) {
		resizeEvent(nullptr);
	}
	_topDelta = 0;
}

Dialogs::EntryState HistoryWidget::computeDialogsEntryState() const {
	return Dialogs::EntryState{
		.key = _history,
		.section = Dialogs::EntryState::Section::History,
		.currentReplyTo = replyTo(),
		.currentSuggest = suggestOptions(),
	};
}

void HistoryWidget::refreshJoinChannelText() {
	if (const auto channel = _peer ? _peer->asChannel() : nullptr) {
		HistoryView::UpdateJoinBarButton(_joinChannel.data(), channel);
	}
}

void HistoryWidget::refreshGiftToChannelShown() {
	if (!_giftToChannel || !_peer) {
		return;
	}
	const auto channel = _peer->asChannel();
	_giftToChannel->setVisible(channel
		&& channel->isBroadcast()
		&& channel->stargiftsAvailable());
}

void HistoryWidget::refreshDirectMessageShown() {
	if (!_directMessage || !_peer) {
		return;
	}
	const auto channel = _peer->asChannel();
	const auto monoforum = channel ? channel->broadcastMonoforum() : nullptr;
	const auto visible = monoforum && !monoforum->monoforumDisabled();
	_directMessage->setVisible(visible);
	if (visible) {
		using Flags = Data::Flags<ChannelDataFlags>;
		_directMessageLifetime = monoforum->flagsValue(
		) | rpl::skip(
			1
		) | rpl::on_next([=](Flags::Change change) {
			if (change.diff & ChannelDataFlag::MonoforumDisabled) {
				refreshDirectMessageShown();
			}
		});
	}
}

void HistoryWidget::refreshTopBarActiveChat() {
	const auto state = computeDialogsEntryState();
	_topBar->setActiveChat(state, _history->sendActionPainter());
	if (state.key) {
		controller()->setDialogsEntryState(state);
	}
}

void HistoryWidget::refreshTabbedPanel() {
	if (_peer && controller()->hasTabbedSelectorOwnership()) {
		createTabbedPanel();
	} else {
		setTabbedPanel(nullptr);
	}
}

void HistoryWidget::initVoiceRecordBar() {
	_voiceRecordBar->bindToSection(this);
	_voiceRecordBar->setRecordingCallbacks(
		[=] { return _peer; },
		[=] { return replyTo().messageId; },
		[=] {
			return (!_editMsgId && !bypassNormalDraftHandling())
				? Data::DraftKey::Local(MsgId(), PeerId())
				: Data::DraftKey::None();
		},
		[=] { return showSlowmodeError(); });
	_voiceRecordBar->setTTLFilter([=] {
		if (_editMsgId) {
			return false;
		} else if (const auto peer = _history ? _history->peer.get() : nullptr) {
			if (const auto user = peer->asUser()) {
				if (!user->isSelf() && !user->isBot()) {
					return true;
				}
			}
		}
		return false;
	});

	const auto applyLocalDraft = [=] {
		if (_history && _history->localDraft(MsgId(), PeerId())) {
			applyDraft();
		}
	};

	_voiceRecordBar->sendActionUpdates(
	) | rpl::on_next([=](const auto &data) {
		if (!_history) {
			return;
		} else if (data.progress >= 0 && suppressSendAction()) {
			return;
		}
		session().sendProgressManager().update(
			_history,
			data.type,
			data.progress);
	}, lifetime());

	_voiceRecordBar->sendVoiceRequests(
	) | rpl::on_next([=](const VoiceToSend &data) {
		sendVoice(data);
	}, lifetime());

	_voiceRecordBar->sendTextRequests(
	) | rpl::filter([=] {
		return HistoryView::Controls::CanSendLiveText(
			controller()->uiShow(),
			_history,
			Data::DraftKey::Local(MsgId(), PeerId()),
			_field);
	}) | rpl::on_next([=](const QString &text) {
		_voiceRecordBar->discardVoiceDraft();
		_voiceRecordBar->dismiss();
		setFieldText({ text });
		send({});
	}, lifetime());

	_voiceRecordBar->cancelRequests(
	) | rpl::on_next(applyLocalDraft, lifetime());

	_voiceRecordBar->lockShowStarts(
	) | rpl::on_next([=] {
		_cornerButtons.updateJumpDownVisibility();
		_cornerButtons.updateUnreadThingsVisibility();
		if (_stash) {
			_stash->updateButton();
		}
	}, lifetime());

	_voiceRecordBar->errors(
	) | rpl::on_next([=](::Media::Capture::Error error) {
		using Error = ::Media::Capture::Error;
		switch (error) {
		case Error::AudioInit:
		case Error::AudioTimeout:
			controller()->showToast(tr::lng_record_audio_problem(tr::now));
			break;
		case Error::VideoInit:
		case Error::VideoTimeout:
			controller()->showToast(tr::lng_record_video_problem(tr::now));
			break;
		default:
			controller()->showToast(u"Unknown error."_q);
			break;
		}
	}, lifetime());

	_voiceRecordBar->updateSendButtonTypeRequests(
	) | rpl::on_next([=] {
		updateSendButtonType();
	}, lifetime());

	_voiceRecordBar->lockViewportEvents(
	) | rpl::on_next([=](not_null<QEvent*> e) {
		_scroll->viewportEvent(e);
	}, lifetime());

	_voiceRecordBar->recordingTipRequests(
	) | rpl::on_next([=](bool refused) {
		const auto can = Webrtc::RecordAvailability::VideoAndAudio;
		if (refused && _recordAvailability != can) {
			return;
		}
		const auto textOnly = _voiceRecordBar->recordTextOnly();
		if (!textOnly) {
			Core::App().settings().setRecordVideoMessages(
				!Core::App().settings().recordVideoMessages());
		}
		updateSendButtonType();
		if (refused) {
			return;
		}
		switch (_send->type()) {
		case Ui::SendButton::Type::Record:
			controller()->showToast((_recordAvailability == can && !textOnly)
				? tr::lng_record_voice_tip(tr::now)
				: tr::lng_record_hold_tip(tr::now));
			break;
		case Ui::SendButton::Type::Round:
			controller()->showToast(tr::lng_record_video_tip(tr::now));
			break;
		}
	}, lifetime());

	_voiceRecordBar->recordingStateChanges(
	) | rpl::on_next([=](bool active) {
		_field->setDisabled(active);
		controller()->widget()->setInnerFocus();
		updateAiButtonVisibility();
		updateSendAsFileVisibility();
		updateExpandButtonVisibility();
		if (_stash) {
			_stash->updateButton();
		}
	}, _recordingStateLifetime);

	_voiceRecordBar->hideFast();
}

void HistoryWidget::initAiButton() {
	_aiButton->hide();
	_aiButton->setAccessibleName(tr::lng_ai_compose_title(tr::now));
	_aiButton->setClickedCallback([=] {
		if (_aiTooltipManager) {
			_aiTooltipManager->hideAndRemember();
		}
		updateAiButtonVisibility();
		showAiComposeBox();
	});

	_aiTooltipManager = std::make_unique<HistoryView::Controls::AiTooltipManager>(
		this,
		_aiButton,
		tr::lng_ai_compose_tooltip(tr::rich),
		"ai_compose_tooltip_hidden"_cs);
}

void HistoryWidget::initSendAsFileButton() {
	_sendAsFile->hide();
	_sendAsFile->setClickedCallback([=] {
		if (_sendAsFileTooltipManager) {
			_sendAsFileTooltipManager->hideAndRemember();
		}
		const auto cursor = _field->textCursor();
		const auto text = _field->getTextWithTags();
		sendTextAsFile(text.text, text, cursor.position(), cursor.anchor());
	});

	_sendAsFileTooltipManager = std::make_unique<HistoryView::Controls::AiTooltipManager>(
		this,
		_sendAsFile,
		tr::lng_send_as_file_tooltip(tr::rich),
		"send_as_file_tooltip_hidden"_cs);
}

void HistoryWidget::initExpandButton() {
	_expand->hide();
	_expand->setAccessibleName(tr::lng_article_menu_item(tr::now));
	_expand->setClickedCallback([=] {
		showRichEditor();
	});
}

void HistoryWidget::offerRichPaste(not_null<const QMimeData*> data) {
	if (!_history || !canShowRichEditor() || editingMessage()) {
		return;
	}
	const auto decision = ChatHelpers::MimeDataRichPasteOffer(
		&session(),
		data);
	if (!decision) {
		return;
	}
	const auto copy = ChatHelpers::CloneMimeData(data);
	const auto was = _field->getTextWithTags();
	const auto cursor = _field->textCursor();
	const auto position = cursor.position();
	const auto anchor = cursor.anchor();
	const auto from = std::min(position, anchor);
	const auto till = std::max(position, anchor);
	const auto textFrom = int(_field->getTextWithTagsPart(0, from).text.size());
	const auto textTill = int(_field->getTextWithTagsPart(0, till).text.size());
	const auto tail = cursor.document()->characterCount() - till;
	crl::on_main(this, [=] {
		const auto now = _field->getTextWithTags();
		if (now == was
			|| !_richPasteOfferThrottle.take()) {
			return;
		}
		ChatHelpers::ShowRichPasteToast({
			.session = &session(),
			.parent = _scroll.data(),
			.cancel = _field->changes(),
			.offer = decision->offer,
			.action = crl::guard(this, [=] {
				const auto unchanged = (_field->getTextWithTags() == now);
				if (decision->offer == ChatHelpers::RichPasteOffer::Field) {
					if (!unchanged) {
						return;
					}
					_field->setTextWithTags(ChatHelpers::TextWithTagsReplaced(
						was,
						textFrom,
						textTill,
						decision->markdown));
					_field->setCursorPosition(
						_field->textCursor().document()->characterCount()
							- tail);
					return;
				}
				if (unchanged) {
					_field->setTextWithTags(was);
					auto cursor = _field->textCursor();
					cursor.setPosition(anchor);
					if (position != anchor) {
						cursor.setPosition(position, QTextCursor::KeepAnchor);
					}
					_field->setTextCursor(cursor);
				}
				showRichEditorWithPaste(copy);
			}),
		});
	});
}

void HistoryWidget::showRichEditorWithPaste(
		std::shared_ptr<QMimeData> data) {
	_pendingRichPaste = std::move(data);
	showRichEditor();
	_pendingRichPaste = nullptr;
}

void HistoryWidget::showRichEditor() {
	if (!_history) {
		return;
	}
	const auto window = controller();
	if (editingMessage()) {
		const auto item = session().data().message(
			_history->peer,
			_editMsgId);
		if (item) {
			Iv::Editor::ShowEditFromFieldBox(
				window,
				item,
				prepareSendAction({}),
				_field->getTextWithAppliedMarkdown(item->originalText().text),
				crl::guard(this, [=] {
					cancelEdit();
				}));
		}
		return;
	}
	using Options = Iv::Editor::ComposeBoxOptions;
	const auto support = session().supportMode();
	auto options = Options();
	options.initialPaste = _pendingRichPaste;
	if (support) {
		options.scope = Options::Scope::Detached;
		options.returnText = crl::guard(this, [=, history = _history](
				TextWithTags text) {
			if (_history != history || editingMessage()) {
				return false;
			}
			const auto length = int(text.text.size());
			restoreFieldText(text, length, length, QString());
			return true;
		});
	}
	Iv::Editor::ShowComposeBox(
		window,
		_history->peer,
		prepareSendAction({}),
		sendMenuDetails(),
		_field->getTextWithAppliedMarkdown(),
		crl::guard(this, [=] {
			if (support) {
				migrateSupportFieldToRichEditor();
			} else {
				migrateFieldToRichEditor();
			}
		}),
		std::move(options));
}

void HistoryWidget::migrateSupportFieldToRichEditor() {
	if (!_history) {
		return;
	}
	clearFieldText();
	_history->clearLocalDraft(MsgId(), PeerId());
}

void HistoryWidget::sendTextAsFile(
		const QString &fileText,
		TextWithTags restoreText,
		int restorePosition,
		int restoreAnchor) {
	auto result = Ui::PrepareTextAsFile(fileText);

	_field->setTextWithTags({});

	auto box = Box<SendFilesBox>(
		controller(),
		std::move(result),
		TextWithTags{},
		_peer,
		Api::SendType::Normal,
		sendMenuDetails());
	setupSendFilesConfirmation(box.data());
	_stash->setupBox(box.data());
	box->setCancelledCallback(crl::guard(this, [=] {
		restoreFieldText(
			restoreText,
			restoreAnchor,
			restorePosition,
			QString());
	}));
	box->takeTextWithTagsRequests(
	) | rpl::on_next(crl::guard(this, [=](TextWithTags &&caption) {
		const auto joined = JoinDraftTexts(restoreText, caption);
		const auto length = int(joined.text.size());
		restoreFieldText(joined, length, length, QString());
	}), box->lifetime());

	Window::ActivateWindow(controller());
	controller()->show(std::move(box));
}

void HistoryWidget::initTabbedSelector() {
	refreshTabbedPanel();

	_tabbedSelectorToggle->addClickHandler([=] {
		if (_tabbedPanel && _tabbedPanel->isHidden()) {
			_tabbedPanel->showAnimated();
		} else {
			toggleTabbedSelectorMode();
		}
	});

	const auto selector = controller()->tabbedSelector();

	selector->bindKeyboardShortcut(_field.data(), [=] {
		if (_tabbedPanel && _tabbedSelectorToggle->isVisible()) {
			_tabbedPanel->showAnimated();
		}
	});

	base::install_event_filter(this, selector, [=](not_null<QEvent*> e) {
		if (_tabbedPanel && e->type() == QEvent::ParentChange) {
			setTabbedPanel(nullptr);
		}
		return base::EventFilterResult::Continue;
	});

	auto filter = rpl::filter([=] {
		return !isHidden();
	});
	using Selector = TabbedSelector;

	selector->emojiChosen(
	) | rpl::filter([=] {
		return !isHidden() && !_field->isHidden();
	}) | rpl::on_next([=](ChatHelpers::EmojiChosen data) {
		Ui::InsertEmojiAtCursor(_field->textCursor(), data.emoji);
	}, lifetime());

	rpl::merge(
		selector->fileChosen() | filter,
		selector->customEmojiChosen() | filter,
		controller()->stickerOrEmojiChosen() | filter
	) | rpl::on_next([=](ChatHelpers::FileChosen &&data) {
		fileChosen(std::move(data));
	}, lifetime());

	selector->photoChosen(
	) | filter | rpl::on_next([=](ChatHelpers::PhotoChosen data) {
		sendExistingPhoto(data.photo, data.options);
	}, lifetime());

	selector->inlineResultChosen(
	) | filter | rpl::filter([=](const ChatHelpers::InlineChosen &data) {
		if (!data.recipientOverride) {
			return true;
		} else if (data.recipientOverride != _peer) {
			showHistory(data.recipientOverride->id, ShowAtTheEndMsgId);
		}
		return (data.recipientOverride == _peer);
	}) | rpl::on_next([=](ChatHelpers::InlineChosen data) {
		sendInlineResult(data);
	}, lifetime());

	selector->contextMenuRequested(
	) | filter | rpl::on_next([=] {
		selector->showMenuWithDetails(sendMenuDetails());
	}, lifetime());

	selector->choosingStickerUpdated(
	) | rpl::on_next([=](const Selector::Action &data) {
		if (!_history) {
			return;
		}
		const auto type = Api::SendProgressType::ChooseSticker;
		if (data != Selector::Action::Cancel) {
			if (!suppressSendAction()) {
				session().sendProgressManager().update(_history, type);
			}
		} else {
			session().sendProgressManager().cancel(_history, type);
		}
	}, lifetime());
}

void HistoryWidget::supportInitAutocomplete() {
	_supportAutocomplete->hide();

	_supportAutocomplete->insertRequests(
	) | rpl::on_next([=](const QString &text) {
		supportInsertText(text);
	}, _supportAutocomplete->lifetime());

	_supportAutocomplete->shareContactRequests(
	) | rpl::on_next([=](const Support::Contact &contact) {
		supportShareContact(contact);
	}, _supportAutocomplete->lifetime());
}

void HistoryWidget::supportInsertText(const QString &text) {
	_field->setFocus();
	_field->textCursor().insertText(text);
	_field->ensureCursorVisible();
}

void HistoryWidget::supportShareContact(Support::Contact contact) {
	if (!_history) {
		return;
	}
	const auto undoOnClose = !contact.comment.isEmpty()
		|| _field->textCursor().hasSelection();
	if (contact.comment.isEmpty()) {
		supportInsertText(contact.comment);
	} else {
		_field->setFocus();
		auto cursor = _field->textCursor();
		cursor.beginEditBlock();
		cursor.insertText(contact.comment);
		cursor.endEditBlock();
		_field->ensureCursorVisible();
	}
	contact.comment = _field->getLastText();

	const auto submit = [=](Qt::KeyboardModifiers modifiers) {
		const auto history = _history;
		if (!history) {
			return;
		}
		auto options = Api::SendOptions{
			.sendAs = prepareSendAction({}).options.sendAs,
		};
		auto action = Api::SendAction(history);
		send(options, false);
		options.handleSupportSwitch = Support::HandleSwitch(modifiers);
		action.options = options;
		session().api().shareContact(
			contact.phone,
			contact.firstName,
			contact.lastName,
			action);
	};
	const auto box = controller()->show(Box<Support::ConfirmContactBox>(
		controller(),
		_history,
		contact,
		crl::guard(this, submit)));
	if (undoOnClose) {
		box->boxClosing(
		) | rpl::on_next([=] {
			_field->document()->undo();
		}, lifetime());
	}
}

void HistoryWidget::scrollToCurrentVoiceMessage(
		FullMsgId fromId,
		FullMsgId toId) {
	if (crl::now() <= _lastUserScrolled + kScrollToVoiceAfterScrolledMs) {
		return;
	}
	if (!_list) {
		return;
	}

	auto from = session().data().message(fromId);
	auto to = session().data().message(toId);
	if (!from || !to) {
		return;
	}

	// If history has pending resize items, the scrollTopItem won't be updated.
	// And the scrollTop will be reset back to scrollTopItem + scrollTopOffset.
	handlePendingHistoryUpdate();

	if (const auto toView = to->mainView()) {
		auto toTop = _list->itemTop(toView);
		if (toTop >= 0 && !isItemCompletelyHidden(from)) {
			auto scrollTop = _scroll->scrollTop();
			auto scrollBottom = scrollTop + _scroll->height();
			auto toBottom = toTop + toView->height();
			if ((toTop < scrollTop && toBottom < scrollBottom)
				|| (toTop > scrollTop && toBottom > scrollBottom)) {
				animatedScrollToItem(to->id);
			}
		}
	}
}

void HistoryWidget::animatedScrollToItem(MsgId msgId) {
	Expects(_history != nullptr);

	if (hasPendingResizedItems()) {
		updateListSize();
	}

	auto to = session().data().message(_history->peer, msgId);
	if (_list->itemTop(to) < 0) {
		return;
	}

	auto scrollTo = std::clamp(
		itemTopForHighlight(to->mainView()),
		0,
		_scroll->scrollTopMax());
	animatedScrollToY(
		scrollTo,
		to,
		Tgw::ListScroll::Placement(this, to->fullId()));
}

void HistoryWidget::animatedScrollToY(
		int scrollTo,
		HistoryItem *attachTo,
		Fn<std::optional<int>()> placement) {
	Expects(_history != nullptr);

	if (hasPendingResizedItems()) {
		const auto was = Tgw::ListScroll::Consumed(this);
		updateListSize();
		if (placement && (Tgw::ListScroll::Consumed(this) != was)) {
			scrollTo = placement().value_or(scrollTo);
		}
	}

	// Attach our scroll animation to some item.
	auto itemTop = _list->itemTop(attachTo);
	auto scrollTop = _scroll->scrollTop();
	if (itemTop < 0 && !_history->isEmpty()) {
		attachTo = _history->blocks.back()->messages.back()->data();
		itemTop = _list->itemTop(attachTo);
	}
	if (itemTop < 0 || (scrollTop == scrollTo)) {
		synteticScrollToY(scrollTo);
		return;
	}

	_scrollToAnimation.stop();
	const auto itemId = attachTo->fullId();
	const auto consumed = Tgw::ListScroll::Consumed(this);
	auto maxAnimatedDelta = _scroll->height();
	auto transition = anim::sineInOut;
	if (scrollTo > scrollTop + maxAnimatedDelta) {
		scrollTop = scrollTo - maxAnimatedDelta;
		synteticScrollToY(scrollTop);
		transition = anim::easeOutCubic;
	} else if (scrollTo + maxAnimatedDelta < scrollTop) {
		scrollTop = scrollTo + maxAnimatedDelta;
		synteticScrollToY(scrollTop);
		transition = anim::easeOutCubic;
	} else {
		// In local showHistory() we forget current scroll state,
		// so we need to restore it synchronously, otherwise we may
		// jump to the bottom of history in some updateHistoryGeometry() call.
		synteticScrollToY(scrollTop);
	}
	const auto relativeFrom = scrollTop - itemTop;
	const auto relativeTo = scrollTo - itemTop;
	_scrollToFlight.start(
		relativeFrom,
		relativeTo,
		[=] { return Tgw::ListScroll::Consumed(this); },
		consumed,
		[=] { return Tgw::ListScroll::Inputs(this); },
		std::move(placement));
	_scrollToFlight.animate(
		&_scrollToAnimation,
		[=] { scrollToAnimationCallback(itemId, relativeTo); },
		relativeFrom,
		relativeTo,
		st::slideDuration,
		anim::sineInOut);
}

void HistoryWidget::scrollToAnimationCallback(
		FullMsgId attachToId,
		int relativeTo) {
	auto itemTop = _list->itemTop(session().data().message(attachToId));
	if (itemTop < 0) {
		_scrollToAnimation.stop();
	} else {
		const auto value = _scrollToAnimation.value(relativeTo);
		_scrollToFlight.frame(
			itemTop,
			value,
			_scroll->scrollTop(),
			!_scrollToAnimation.animating(),
			[=](int top) { synteticScrollToY(top); });
	}
	if (!_scrollToAnimation.animating()) {
		preloadHistoryByScroll();
		checkReplyReturns();
	}
}

void HistoryWidget::enqueueMessageHighlight(
		const HistoryView::SelectedQuote &quote) {
	_highlighter.enqueue(quote);
}

Ui::ChatPaintHighlight HistoryWidget::itemHighlight(
		not_null<const HistoryItem*> item) const {
	return _highlighter.state(item);
}

HistoryView::Element *HistoryWidget::closestLoadedView(MsgId id) const {
	const auto migrated = _migrated && (id < 0) && (-id < ServerMaxMsgId);
	const auto history = migrated ? _migrated : _history;
	const auto target = migrated ? MsgId(-id) : id;
	auto result = (HistoryView::Element*)nullptr;
	for (const auto &block : history->blocks) {
		for (const auto &view : block->messages) {
			if (!view->data()->isRegular()
				|| (_list->itemTop(view.get()) < 0)) {
				continue;
			}
			result = view.get();
			if (view->data()->id >= target) {
				return result;
			}
		}
	}
	return result;
}

int HistoryWidget::itemTopForHighlight(
		not_null<HistoryView::Element*> view) const {
	if (const auto group = session().data().groups().find(view->data())) {
		if (const auto leader = group->items.front()->mainView()) {
			view = leader;
		}
	}
	const auto itemTop = _list->itemTop(view);
	Assert(itemTop >= 0);

	const auto item = view->data();
	const auto unwatchedEffect = item->hasUnwatchedEffect();
	const auto showReactions = item->hasUnreadReaction() || unwatchedEffect;
	const auto reactionCenter = showReactions
		? view->reactionButtonParameters({}, {}).center.y()
		: -1;

	const auto visibleAreaHeight = _scroll->height();
	const auto viewHeight = view->height();
	const auto heightLeft = (visibleAreaHeight - viewHeight);
	if (heightLeft >= 0) {
		return std::max(itemTop - (heightLeft / 2), 0);
	}
	const auto highlight = itemHighlight(item);
	if (const auto range = HistoryView::FindHighlightYRange(
			view,
			highlight)) {
		return HistoryView::AdjustScrollForRange(
			itemTop,
			visibleAreaHeight,
			range);
	} else if (reactionCenter >= 0) {
		const auto maxSize = st::reactionInlineImage;

		// Show message right till the bottom.
		const auto forBottom = itemTop + viewHeight - visibleAreaHeight;

		// Show message bottom and some space below for the effect.
		const auto bottomResult = forBottom + maxSize;

		// Show the reaction button center in the middle.
		const auto byReactionResult = itemTop
			+ reactionCenter
			- visibleAreaHeight / 2;

		// Show the reaction center and some space above it for the effect.
		const auto maxAllowed = itemTop + reactionCenter - 2 * maxSize;
		return std::max(
			std::min(maxAllowed, std::max(bottomResult, byReactionResult)),
			0);
	}
	return itemTop;
}

void HistoryWidget::initFieldAutocomplete() {
	_emojiSuggestions = nullptr;
	_autocomplete = nullptr;
	if (!_peer) {
		return;
	}
	const auto processShortcut = [=](QString shortcut) {
		if (!_peer) {
			return;
		}
		const auto messages = &_peer->owner().shortcutMessages();
		const auto shortcutId = messages->lookupShortcutId(shortcut);
		if (shortcut.isEmpty()) {
			controller()->showSettings(Settings::QuickRepliesId());
		} else if (!_peer->session().premium()) {
			ShowPremiumPreviewToBuy(
				controller(),
				PremiumFeature::QuickReplies);
		} else if (shortcutId) {
			session().api().sendShortcutMessages(_peer, shortcutId);
			session().api().finishForwarding(prepareSendAction({}));
			setFieldText(_field->getTextWithTagsPart(
				_field->textCursor().position()));
		}
	};
	ChatHelpers::InitFieldAutocomplete(_autocomplete, {
		.parent = this,
		.show = controller()->uiShow(),
		.field = _field.data(),
		.peer = _peer,
		.features = [=] {
			auto result = ChatHelpers::ComposeFeatures();
			if (_showAnimation
				|| isChoosingTheme()
				|| (isSearching() && !_editMsgId)
				|| (_inlineBot && !_inlineLookingUpBot)) {
				result.autocompleteMentions = false;
				result.autocompleteHashtags = false;
				result.autocompleteCommands = false;
			}
			if (_editMsgId || isSearching()) {
				result.autocompleteCommands = false;
				result.suggestStickersByEmoji = false;
			}
			return result;
		},
		.sendMenuDetails = [=] { return sendMenuDetails(); },
		.stickerChoosing = [=] {
			if (_history && !suppressSendAction()) {
				session().sendProgressManager().update(
					_history,
					Api::SendProgressType::ChooseSticker);
			}
		},
		.stickerChosen = [=](ChatHelpers::FileChosen &&data) {
			fileChosen(std::move(data));
		},
		.setText = [=](TextWithTags text) { if (_peer) setFieldText(text); },
		.sendBotCommand = [=](QString command) {
			if (_peer) {
				sendBotCommand({ _peer, command, FullMsgId(), replyTo() });
				session().api().finishForwarding(prepareSendAction({}));
			}
			return true;
		},
		.processShortcut = processShortcut,
		.moderateKeyActivateCallback = [=](int key) {
			const auto context = [=](FullMsgId itemId) {
				return _list->prepareClickContext(Qt::LeftButton, itemId);
			};
			return !_keyboard->isHidden() && _keyboard->moderateKeyActivate(
				key,
				context);
		},
	});
	const auto allow = [=](const auto&) {
		return _peer->isSelf();
	};
	_emojiSuggestions.reset(Ui::Emoji::SuggestionsController::Init(
		this,
		_field,
		&controller()->session(),
		{ .suggestCustomEmoji = true, .allowCustomWithoutPremium = allow }));
}

InlineBotQuery HistoryWidget::parseInlineBotQuery() const {
	return (isChoosingTheme() || _editMsgId || isSearching())
		? InlineBotQuery()
		: ParseInlineBotQuery(&session(), _field);
}

void HistoryWidget::updateInlineBotQuery() {
	if (!_history) {
		return;
	}
	const auto query = parseInlineBotQuery();
	if (_inlineBotUsername != query.username) {
		_inlineBotUsername = query.username;
		if (_inlineBotResolveRequestId) {
			_api.request(_inlineBotResolveRequestId).cancel();
			_inlineBotResolveRequestId = 0;
		}
		if (query.lookingUpBot) {
			_inlineBot = nullptr;
			_inlineLookingUpBot = true;
			const auto username = _inlineBotUsername;
			_inlineBotResolveRequestId = _api.request(
				MTPcontacts_ResolveUsername(
					MTP_flags(0),
					MTP_string(username),
					MTP_string())
			).done([=](const MTPcontacts_ResolvedPeer &result) {
				const auto &data = result.data();
				const auto resolvedBot = [&]() -> UserData* {
					if (const auto user = session().data().processUsers(
							data.vusers())) {
						if (user->isBot()
							&& !user->botInfo->inlinePlaceholder.isEmpty()) {
							return user;
						}
					}
					return nullptr;
				}();
				session().data().processChats(data.vchats());

				_inlineBotResolveRequestId = 0;
				const auto query = parseInlineBotQuery();
				if (_inlineBotUsername == query.username) {
					applyInlineBotQuery(
						query.lookingUpBot ? resolvedBot : query.bot,
						query.query);
				} else {
					clearInlineBot();
				}
			}).fail([=](const MTP::Error &error) {
				_inlineBotResolveRequestId = 0;
				if (username == _inlineBotUsername) {
					clearInlineBot();
				}
			}).send();
		} else {
			applyInlineBotQuery(query.bot, query.query);
		}
	} else if (query.lookingUpBot) {
		if (!_inlineLookingUpBot) {
			applyInlineBotQuery(_inlineBot, query.query);
		}
	} else {
		applyInlineBotQuery(query.bot, query.query);
	}
}

void HistoryWidget::applyInlineBotQuery(UserData *bot, const QString &query) {
	if (bot) {
		if (_inlineBot != bot) {
			_inlineBot = bot;
			_inlineLookingUpBot = false;
			inlineBotChanged();
		}
		if (!_inlineResults) {
			_inlineResults.create(this, controller());
			_inlineResults->setResultSelectedCallback([=](
					InlineBots::ResultSelected result) {
				if (result.open) {
					const auto request = result.result->openRequest();
					const auto showDrawButton = canWriteMessage();
					if (const auto photo = request.photo()) {
						controller()->openPhoto(
							photo,
							{ .showDrawButton = showDrawButton });
					} else if (const auto document = request.document()) {
						controller()->openDocument(
							document,
							false,
							{ .showDrawButton = showDrawButton });
					}
				} else {
					sendInlineResult(result);
				}
			});
			_inlineResults->setSendMenuDetails([=] {
				return sendMenuDetails();
			});
			_inlineResults->requesting(
			) | rpl::on_next([=](bool requesting) {
				_tabbedSelectorToggle->setLoading(requesting);
			}, _inlineResults->lifetime());
			updateControlsGeometry();
			orderWidgets();
		}
		_inlineResults->queryInlineBot(_inlineBot, _peer, query);
		if (_autocomplete) {
			_autocomplete->hideAnimated();
		}
	} else {
		clearInlineBot();
	}
}

void HistoryWidget::orderWidgets() {
	_voiceRecordBar->raise();
	_send->raise();
	_aiButton->raise();
	_sendAsFile->raise();
	_expand->raise();
	_richDraftPreview->raise();
	_discardRichDraft->raise();
	_topBars->raise();
	if (_businessBotStatus) {
		_businessBotStatus->bar().raise();
	}
	if (_contactStatus) {
		_contactStatus->bar().raise();
	}
	if (_paysStatus) {
		_paysStatus->bar().raise();
	}
	if (_translateBar) {
		_translateBar->raise();
	}
	if (_sponsoredMessageBar) {
		_sponsoredMessageBar->raise();
	}
	if (_pinnedBar) {
		_pinnedBar->raise();
	}
	if (_requestsBar) {
		_requestsBar->raise();
	}
	if (_groupCallBar) {
		_groupCallBar->raise();
	}
	if (_chooseTheme) {
		_chooseTheme->raise();
	}
	if (_subsectionTabs) {
		_subsectionTabs->raise();
	}
	_topShadow->raise();
	if (_autocomplete) {
		_autocomplete->raise();
	}
	if (_membersDropdown) {
		_membersDropdown->raise();
	}
	if (_inlineResults) {
		_inlineResults->raise();
	}
	if (_tabbedPanel) {
		_tabbedPanel->raise();
	}
	if (_emojiSuggestions) {
		_emojiSuggestions->raise();
	}
	if (_attachBotsMenu) {
		_attachBotsMenu->raise();
	}
	if (_aiTooltipManager) {
		_aiTooltipManager->raise();
	}
	if (_sendAsFileTooltipManager) {
		_sendAsFileTooltipManager->raise();
	}
	_attachDragAreas.document->raise();
	_attachDragAreas.photo->raise();
}

void HistoryWidget::toggleChooseChatTheme(
		not_null<PeerData*> peer,
		std::optional<bool> show) {
	const auto update = [=] {
		updateInlineBotQuery();
		updateControlsGeometry();
		updateControlsVisibility();
	};
	if (peer.get() != _peer) {
		return;
	} else if (_chooseTheme) {
		if (show.has_value() ? !*show : isChoosingTheme()) {
			const auto was = base::take(_chooseTheme);
			if (Ui::InFocusChain(this)) {
				setInnerFocus();
			}
			update();
		}
		return;
	} else if (!show.value_or(true)) {
		return;
	} else if (_voiceRecordBar->isActive()) {
		controller()->showToast(tr::lng_chat_theme_cant_voice(tr::now));
		return;
	}
	_chooseTheme = std::make_unique<Ui::ChooseThemeController>(
		this,
		controller(),
		peer);
	_chooseTheme->shouldBeShownValue(
	) | rpl::on_next(update, _chooseTheme->lifetime());
}

Ui::ChatTheme *HistoryWidget::customChatTheme() const {
	return _list ? _list->theme().get() : nullptr;
}

bool HistoryWidget::suppressSendAction() const {
	if (!_history) {
		return false;
	}
	const auto &ephemeral = session().ephemeralMessages();
	return ephemeral.isEphemeralBotReply(replyTo().messageId)
		|| (_peer && ephemeral.hasEphemeralCommand(
			_peer,
			_field->getLastText()));
}

void HistoryWidget::fieldChanged() {
	if (_stashHintManager) {
		const auto save = bool(
			_textUpdateEvents & TextUpdateEvent::SaveDraft);
		const auto sendTyping = bool(
			_textUpdateEvents & TextUpdateEvent::SendTyping);
		_stashHintManager->trackChange(save && sendTyping);
	}
	const auto updateTyping = (_textUpdateEvents
		& TextUpdateEvent::SendTyping);

	InvokeQueued(this, [=] {
		updateInlineBotQuery();
		if (_history
			&& !_inlineBot
			&& !_editMsgId
			&& (!_autocomplete || !_autocomplete->stickersEmoji())
			&& updateTyping
			&& fieldHasSendText()
			&& !suppressSendAction()) {
			session().sendProgressManager().update(
				_history,
				Api::SendProgressType::Typing);
		}
	});

	checkCharsCount();

	updateSendButtonType();
	if (!fieldHasSendText()) {
		_fieldIsEmpty = true;
	} else if (_fieldIsEmpty) {
		_fieldIsEmpty = false;
		if (_kbShown && (!_kbReplyTo || !forceReplyPending())) {
			toggleKeyboard();
		}
	}
	if (updateCmdStartShown()) {
		updateControlsVisibility();
		updateControlsGeometry();
	}
	updateAiButtonVisibility();
	updateSendAsFileVisibility();
	updateExpandButtonVisibility();

	_saveCloudDraftTimer.cancel();
	if (bypassNormalDraftHandling()) {
		return;
	}
	if (!_peer || !(_textUpdateEvents & TextUpdateEvent::SaveDraft)) {
		return;
	}

	if (_draftHeldByRecording
		&& fieldHasSendText()
		&& !_voiceRecordBar->isActive()) {
		// The field can't be changed while it reports its own change.
		Ui::PostponeCall(this, [=] {
			if (!base::take(_draftHeldByRecording)) {
				return;
			}
			if (const auto draft = HistoryView::Controls::TakeHeldDraft(
					_history,
					Data::DraftKey::Local(MsgId(), PeerId()),
					_field)) {
				setFieldText(
					draft->textWithTags,
					TextUpdateEvent::SaveDraft,
					FieldHistoryAction::NewEntry);
				if (_preview) {
					_preview->apply(draft->webpage, true);
				}
			}
		});
	}
	_saveDraftText = true;
	saveDraft(true);
}

void HistoryWidget::saveDraftDelayed() {
	if (bypassNormalDraftHandling()) {
		cancelPendingDraftSaves();
		return;
	}
	if (!_peer || !(_textUpdateEvents & TextUpdateEvent::SaveDraft)) {
		return;
	}
	if (!_field->textCursor().position()
		&& !_field->textCursor().anchor()
		&& !_field->scrollTop().current()) {
		if (!session().local().hasDraftCursors(_peer->id)) {
			return;
		}
	}
	saveDraft(true);
}

void HistoryWidget::saveDraft(bool delayed) {
	if (!_peer) {
		return;
	} else if (delayed) {
		auto ms = crl::now();
		if (!_saveDraftStart) {
			_saveDraftStart = ms;
			return _saveDraftTimer.callOnce(kSaveDraftTimeout);
		} else if (ms - _saveDraftStart < kSaveDraftAnywayTimeout) {
			return _saveDraftTimer.callOnce(kSaveDraftTimeout);
		}
	}
	writeDrafts();
}

void HistoryWidget::saveFieldToHistoryLocalDraft() {
	if (bypassNormalDraftHandling()) {
		return;
	}
	if (!_history || localDraftHeld()) {
		return;
	}

	const auto topicRootId = MsgId();
	const auto monoforumPeerId = PeerId();
	if (_editMsgId) {
		_history->setLocalEditDraft(std::make_unique<Data::Draft>(
			_field,
			FullReplyTo{
				.messageId = FullMsgId(_history->peer->id, _editMsgId),
				.topicRootId = topicRootId,
				.monoforumPeerId = monoforumPeerId,
			},
			suggestOptions(true),
			_preview->draft(),
			_saveEditMsgRequestId));
	} else {
		const auto suggest = suggestOptions();
		if (_replyTo || suggest.exists || !_field->empty()) {
			auto draft = std::make_unique<Data::Draft>(
				_field,
				_replyTo,
				suggest,
				_preview->draft());
			draft->aiApplied = _aiRewrite->appliedFromEditor();
			_history->setLocalDraft(std::move(draft));
		} else {
			_history->clearLocalDraft(topicRootId, monoforumPeerId);
		}
		_history->clearLocalEditDraft(topicRootId, monoforumPeerId);
	}
}

Data::Draft *HistoryWidget::cloudDraft() const {
	return _history ? _history->cloudDraft(MsgId(), PeerId()) : nullptr;
}

std::shared_ptr<const Iv::RichPage> HistoryWidget::shownRichMessage() const {
	if (const auto draft = shouldShowRichDraftPreview() ? cloudDraft() : nullptr) {
		return draft->richMessage;
	}
	return nullptr;
}

bool HistoryWidget::isComposeBoxOpen() const {
	return _history
		&& Iv::Editor::IsComposeBoxOpen(
			&session(),
			_history->peer->id,
			MsgId(),
			PeerId());
}

bool HistoryWidget::hasEditDraft() const {
	return _history
		&& (_history->localEditDraft(MsgId(), PeerId()) != nullptr);
}

bool HistoryWidget::bypassNormalDraftHandling() const {
	return !_editMsgId
		&& !hasEditDraft()
		&& isComposeBoxOpen();
}

bool HistoryWidget::localDraftHeld() const {
	if (_draftHeldByRecording
		|| (_draftHeldWithoutField && !_editMsgId)
		|| shouldShowRichDraftPreview()) {
		return true;
	} else if (!_history || _editMsgId) {
		return false;
	}
	const auto &changes = session().changes();
	return isSearching()
		? (changes.cloudDraftAwaitsField(_history)
			|| changes.localDraftAwaitsField(_history))
		: (_field->empty() && changes.localDraftAwaitsField(_history));
}

bool HistoryWidget::shouldShowRichDraftPreview() const {
	const auto draft = cloudDraft();
	return !_threadFieldVisible
		&& !_editMsgId
		&& draft
		&& draft->hasRichMessage();
}

void HistoryWidget::clearRichDraft() {
	if (!_history) {
		return;
	}
	const auto reply = _replyTo;
	const auto discard = Data::PrepareRichDraftDiscard(
		_history,
		Data::DraftKey::Local(MsgId(), PeerId()),
		reply,
		shouldShowRichDraftPreview());
	clearFieldText();
	if (!discard.keepLocal) {
		if (reply.messageId) {
			_history->setLocalDraft(
				std::make_unique<Data::Draft>(discard.cloud));
		} else {
			_history->clearLocalDraft(MsgId(), PeerId());
		}
	}
	_history->clearCloudDraft(MsgId(), PeerId());
	applyDraft(Ui::InputField::HistoryAction::NewEntry);
	updateControlsVisibility();
	updateControlsGeometry();
	if (const auto cloudDraft = _history->createCloudDraft(
			MsgId(),
			PeerId(),
			&discard.cloud)) {
		session().api().saveDraftToCloud(
			not_null{ _history },
			*cloudDraft);
	}
}

void HistoryWidget::migrateFieldToRichEditor() {
	if (!_history) {
		return;
	}
	if (editingMessage()) {
		cancelEdit();
	} else {
		clearRichDraft();
	}
}

void HistoryWidget::fileChosen(ChatHelpers::FileChosen &&data) {
	controller()->hideLayer(anim::type::normal);
	if (const auto info = data.document->sticker()
		; info && info->setType == Data::StickersType::Emoji) {
		if (data.document->isPremiumEmoji()
			&& !session().premium()
			&& (!_peer
				|| !Data::AllowEmojiWithoutPremium(
					_peer,
					data.document))) {
			showPremiumToast(data.document);
		} else if (!_field->isHidden()) {
			ChatHelpers::InsertEmojiFromPicker(_field.data(), data);
		}
	} else if (_history) {
		if (data.needsCaption) {
			closeModesHidingComposer();
			const auto document = data.document;
			const auto from = data.messageSendingFrom;
			Ui::SendGifWithCaption(
				controller()->uiShow(),
				_field,
				document,
				_peer,
				sendMenuDetails(),
				crl::guard(this, [=](
						Api::SendOptions options,
						TextWithTags caption,
						Ui::PreparedList &&edited) {
					if (!edited.files.empty()) {
						options.suggest = suggestOptions();
						sendingFilesConfirmed(
							Ui::MakeSingleFileBundle(std::move(edited)),
							options,
							replyTo());
						return;
					}
					controller()->sendingAnimation().appendSending(from);
					auto messageToSend = Api::MessageToSend(
						prepareSendAction(options));
					messageToSend.textWithTags = std::move(caption);
					sendExistingDocument(
						document,
						std::move(messageToSend),
						from.localId);
				}));
			return;
		}
		controller()->sendingAnimation().appendSending(
			data.messageSendingFrom);
		const auto localId = data.messageSendingFrom.localId;
		auto messageToSend = Api::MessageToSend(
			prepareSendAction(data.options));
		messageToSend.textWithTags = base::take(data.caption);
		sendExistingDocument(
			data.document,
			std::move(messageToSend),
			localId);
	}
}

bool HistoryWidget::processChosenSticker(ChatHelpers::FileChosen &&chosen) {
	if (!_peer) {
		return false;
	}
	fileChosen(std::move(chosen));
	return true;
}

void HistoryWidget::saveCloudDraft() {
	if (bypassNormalDraftHandling()) {
		_saveCloudDraftTimer.cancel();
		return;
	}
	controller()->session().api().saveCurrentDraftToCloud();
}

void HistoryWidget::writeDraftTexts() {
	Expects(_history != nullptr);

	session().local().writeDrafts(_history);
	if (_migrated) {
		_migrated->clearDrafts();
		session().local().writeDrafts(_migrated);
	}
}

void HistoryWidget::writeDraftCursors() {
	Expects(_history != nullptr);

	session().local().writeDraftCursors(_history);
	if (_migrated) {
		_migrated->clearDrafts();
		session().local().writeDraftCursors(_migrated);
	}
}

void HistoryWidget::writeDrafts() {
	if (bypassNormalDraftHandling()) {
		cancelPendingDraftSaves();
		return;
	}
	const auto save = (_history != nullptr) && (_saveDraftStart > 0);
	_saveDraftStart = 0;
	_saveDraftTimer.cancel();
	if (save) {
		if (_saveDraftText) {
			writeDraftTexts();
		}
		writeDraftCursors();
	}
	_saveDraftText = false;

	if (!_editMsgId && !_inlineBot) {
		_saveCloudDraftTimer.callOnce(kSaveCloudDraftIdleTimeout);
	}
}

void HistoryWidget::cancelPendingDraftSaves() {
	_saveDraftStart = 0;
	_saveDraftText = false;
	_saveDraftTimer.cancel();
	_saveCloudDraftTimer.cancel();
}

bool HistoryWidget::isRecording() const {
	return _voiceRecordBar->isRecording();
}

void HistoryWidget::activate() {
	if (_history) {
		if (!_historyInited) {
			updateHistoryGeometry(true);
		} else if (hasPendingResizedItems()) {
			updateHistoryGeometry();
		}
	}
	controller()->widget()->setInnerFocus();
}

void HistoryWidget::setInnerFocus() {
	if (_list) {
		if (isSearching() && !_nonEmptySelection) {
			_composeSearch->setInnerFocus();
		} else if (isChoosingTheme()) {
			_chooseTheme->setFocus();
		} else if (_showAnimation
			|| _nonEmptySelection
			|| (_list && _list->wasSelectedText())
			|| isRecording()
			|| isJoinChannel()
			|| isBotStart()
			|| isBlocked()
			|| !_richDraftPreview->isHidden()
			|| (!_canSendTexts && !_editMsgId)) {
			if (_scroll->isHidden() || _list->isHidden()) {
				setFocus();
			} else {
				_list->setFocus();
			}
		} else {
			_field->setFocus();
		}
	} else if (_scroll->isHidden()) {
		setFocus();
	}
}

bool HistoryWidget::notify_switchInlineBotButtonReceived(
		const QString &query,
		UserData *samePeerBot,
		MsgId samePeerReplyTo) {
	if (samePeerBot) {
		const auto to = controller()->dialogsEntryStateCurrent();
		if (!to.key.owningHistory()) {
			return false;
		}
		controller()->switchInlineQuery(to, samePeerBot, query);
		return true;
	} else if (const auto bot = _peer ? _peer->asUser() : nullptr) {
		const auto to = bot->isBot()
			? bot->botInfo->inlineReturnTo()
			: Dialogs::EntryState();
		if (!to.key.owningHistory()) {
			return false;
		}
		bot->botInfo->setInlineReturnTo(Dialogs::EntryState());
		controller()->switchInlineQuery(to, bot, query);
		return true;
	}
	return false;
}

void HistoryWidget::tryProcessKeyInput(not_null<QKeyEvent*> e) {
	e->accept();
	keyPressEvent(e);
	if (!e->isAccepted()
		&& _canSendTexts
		&& _field->isVisible()
		&& !e->text().isEmpty()) {
		_field->setFocusFast();
		QCoreApplication::sendEvent(_field->rawTextEdit(), e);
	}
}

void HistoryWidget::setupShortcuts() {
	Shortcuts::Requests(
	) | rpl::filter([=] {
		return _history
			&& Ui::AppInFocus()
			&& Ui::InFocusChain(this)
			&& !controller()->isLayerShown()
			&& window()->isActiveWindow();
	}) | rpl::on_next([=](not_null<Shortcuts::Request*> request) {
		using Command = Shortcuts::Command;
		request->check(Command::Search, 1) && request->handle([=] {
			controller()->searchInChat(_history);
			return true;
		});
		request->check(Command::ShowChatMenu, 1) && request->handle([=] {
			Window::ActivateWindow(controller());
			_topBar->showPeerMenu();
			return true;
		});
		request->check(Command::StartCall, 1)
			&& request->handle([=] { return _topBar->startCall(); });
		_canSendMessages
			&& request->check(Command::ShowScheduled, 1)
			&& request->handle([=] {
				using Scheduled = HistoryView::ScheduledMemento;
				controller()->showSection(
					std::make_shared<Scheduled>(_history));
				return true;
			});
		_canSendTexts
			&& _field->isVisible()
			&& request->check(Command::ComposeAiApplyInPlace, 1)
			&& request->handle([=] {
				triggerAiApplyInPlace();
				return true;
			});
		canShowRichEditor()
			&& request->check(Command::ShowRichEditor, 1)
			&& request->handle([=] {
				showRichEditor();
				return true;
			});
		_preview
			&& (_previewDrawPreview
				|| _preview->draft().removed
				|| _preview->disabled())
			&& request->check(Command::ToggleWebPagePreview, 1)
			&& request->handle([=] {
				if (_previewDrawPreview) {
					_preview->apply({ .removed = true });
				} else if (_preview->disabled()) {
					_preview->setDisabled(false);
				} else {
					_preview->apply({}, true);
				}
				return true;
			});
		_stash
			&& _stash->canExchange()
			&& request->check(Command::StashMessage, 1)
			&& request->handle([=] {
				_stash->exchange();
				return true;
			});
		if (showRecordButton()
			&& _canSendMessages
			&& _joinChannel->isHidden()
			&& !_composeSearch) {
			const auto isVoice = request->check(Command::RecordVoice, 1);
			const auto isRound = !isVoice
				&& request->check(Command::RecordRound, 1);
			(isVoice || isRound) && request->handle([=] {
				if (_voiceRecordBar
					&& canWriteMessage()
					&& _botStart->isHidden()) {
					_voiceRecordBar->startRecordingAndLock(isRound);
					return true;
				}
				return false;
			});
		}
		const auto channel = _peer ? _peer->asChannel() : nullptr;
		const auto hasRecentActions = channel
			&& (channel->hasAdminRights() || channel->amCreator());
		if (hasRecentActions) {
			request->check(Command::ShowAdminLog, 1) && request->handle([=] {
				controller()->showSection(
					std::make_shared<AdminLog::SectionMemento>(channel));
				return true;
			});
		}
		if (session().supportMode()) {
			request->check(
				Command::SupportToggleMuted
			) && request->handle([=] {
				toggleMuteUnmute();
				return true;
			});
		}
	}, lifetime());
}

void HistoryWidget::setupComposeStash() {
	using namespace HistoryView::Controls;
	_stash = std::make_unique<StashManager>(StashManagerDescriptor{
		.session = &session(),
		.buttons = &_cornerButtons,
		.show = controller()->uiShow(),
		.history = [=] { return _history; },
		.key = [] { return Data::DraftKey::Local(MsgId(), PeerId()); },
		.allowed = [=] { return canUseComposeStash(); },
		.hasContent = [=] { return hasStashableContent(); },
		.canSendTexts = [=] { return _canSendTexts; },
		.take = [=] { return takeComposeStash(); },
		.apply = [=](Data::ComposeStash &&stash) {
			applyComposeStash(std::move(stash));
		},
		.suggest = [=] { return suggestOptions(); },
		.sendReply = [=] { return replyTo().messageId; },
		.clearComposer = [=] {
			invalidate_weak_ptrs(&_textSendGuard);
			cancelReplyOrSuggest();
			updateForwarding();
			saveFieldToHistoryLocalDraft();
			saveDraftWithTextNow();
		},
		.openFiles = [=](
				Ui::PreparedList &list,
				const TextWithTags *caption) -> SendFilesBox* {
			if (showSendingFilesError(list)) {
				return nullptr;
			}
			return confirmSendingFiles(std::move(list), QString(), caption)
				? _sendFilesBox.data()
				: nullptr;
		},
		.filesError = [=](const Ui::PreparedList &list) {
			return showSendingFilesError(list);
		},
		.menuDetails = [=] { return sendMenuDetails(); },
		.send = [=](Api::SendOptions options) {
			send(options, false);
			if (readyToForward()) {
				updateForwarding();
			}
		},
	});
}

bool HistoryWidget::canUseComposeStash() const {
	return canWriteMessage()
		&& !_editMsgId
		&& !_chooseTheme
		&& !_voiceRecordBar->isActive();
}

bool HistoryWidget::hasStashableContent() const {
	return _history
		&& (!_field->empty()
			|| _replyTo
			|| _suggestOptions
			|| readyToForward()
			|| shownRichMessage());
}

std::unique_ptr<Data::ComposeStash> HistoryWidget::takeComposeStash() {
	Expects(_history != nullptr);

	invalidate_weak_ptrs(&_textSendGuard);
	if (!hasStashableContent()) {
		return nullptr;
	}
	auto result = std::make_unique<Data::ComposeStash>();
	if (const auto draft = shownRichMessage() ? cloudDraft() : nullptr) {
		result->draft = *draft;
		result->draft.saveRequestId = 0;
		clearRichDraft();
	} else {
		result->draft = Data::Draft(
			_field,
			_replyTo,
			suggestOptions(),
			_preview ? _preview->draft() : Data::WebPageDraft());
		result->draft.aiApplied = _aiRewrite->appliedFromEditor();
		clearFieldText();
		if (_preview) {
			_preview->apply({ .removed = true });
		}
	}
	cancelReplyOrSuggest();
	result->forward = _history->forwardDraft(MsgId(), PeerId());
	if (!result->forward.ids.empty()) {
		_history->setForwardDraft(MsgId(), PeerId(), {});
		updateForwarding();
	}
	saveDraftWithTextNow();
	saveCloudDraft();
	if (_stashHintManager) {
		_stashHintManager->markUsed();
	}
	return result;
}

void HistoryWidget::applyComposeStash(Data::ComposeStash &&stash) {
	Expects(_history != nullptr);

	if (stash.draft.hasRichMessage()) {
		_history->clearLocalDraft(MsgId(), PeerId());
		const auto cloud = _history->createCloudDraft(
			MsgId(),
			PeerId(),
			&stash.draft);
		applyDraft();
		if (cloud) {
			session().api().saveDraftToCloud(not_null{ _history }, *cloud);
		}
	} else {
		const auto reply = stash.draft.reply;
		if (_canSendTexts || stash.hasText()) {
			_history->setDraft(
				Data::DraftKey::Local(MsgId(), PeerId()),
				std::make_unique<Data::Draft>(std::move(stash.draft)));
			applyDraft();
		}
		if (!_canSendTexts && reply) {
			replyToMessage(reply);
		}
		saveDraftWithTextNow();
		saveCloudDraft();
	}
	if (!stash.forward.ids.empty()) {
		_history->setForwardDraft(
			MsgId(),
			PeerId(),
			std::move(stash.forward));
		updateForwarding();
	}
	if (_stashHintManager) {
		_stashHintManager->markUsed();
	}
}

void HistoryWidget::setupGiftToChannelButton() {
	_giftToChannel = Ui::CreateChild<Ui::IconButton>(
		_muteUnmute.data(),
		st::historyGiftToChannel);
	_giftToChannel->setAccessibleName(tr::lng_gift_channel_title(tr::now));
	widthValue() | rpl::on_next([=](int width) {
		_giftToChannel->moveToRight(0, 0, width);
	}, _giftToChannel->lifetime());
	_giftToChannel->setClickedCallback([=] {
		Ui::ShowStarGiftBox(controller(), _peer);
	});
	rpl::combine(
		_muteUnmute->shownValue(),
		_joinChannel->shownValue()
	) | rpl::on_next([=](bool muteUnmute, bool joinChannel) {
		const auto newParent = (muteUnmute && !joinChannel)
			? _muteUnmute.data()
			: (joinChannel && !muteUnmute)
			? _joinChannel.data()
			: nullptr;
		if (newParent) {
			_giftToChannel->setParent(newParent);
			_giftToChannel->moveToRight(0, 0);
			refreshGiftToChannelShown();
		}
	}, _giftToChannel->lifetime());
}

void HistoryWidget::setupDirectMessageButton() {
	_directMessage = Ui::CreateChild<Ui::IconButton>(
		_muteUnmute.data(),
		st::historyDirectMessage);
		_directMessage->setAccessibleName(tr::lng_profile_direct_messages(tr::now));
	widthValue() | rpl::on_next([=](int width) {
		_directMessage->moveToLeft(0, 0, width);
	}, _directMessage->lifetime());
	_directMessage->setClickedCallback([=] {
		if (const auto channel = _peer ? _peer->asChannel() : nullptr) {
			if (channel->invitePeekExpires()) {
				controller()->showToast(
					tr::lng_channel_invite_private(tr::now));
			} else if (const auto monoforum = channel->monoforumLink()) {
				controller()->showPeerHistory(
					monoforum,
					Window::SectionShow::Way::Forward);
			}
		}
	});
	rpl::combine(
		_muteUnmute->shownValue(),
		_joinChannel->shownValue()
	) | rpl::on_next([=](bool muteUnmute, bool joinChannel) {
		const auto newParent = (muteUnmute && !joinChannel)
			? _muteUnmute.data()
			: (joinChannel && !muteUnmute)
			? _joinChannel.data()
			: nullptr;
		if (newParent) {
			_directMessage->setParent(newParent);
			_directMessage->moveToLeft(0, 0);
			refreshDirectMessageShown();
		}
	}, _directMessage->lifetime());
}

void HistoryWidget::pushReplyReturn(not_null<HistoryItem*> item) {
	if (item->history() != _history && item->history() != _migrated) {
		return;
	}
	_cornerButtons.pushReplyReturn(item);
	updateControlsVisibility();
}

QVector<FullMsgId> HistoryWidget::replyReturns() const {
	return _cornerButtons.replyReturns();
}

void HistoryWidget::setReplyReturns(
		PeerId peer,
		QVector<FullMsgId> replyReturns) {
	if (!_peer || _peer->id != peer) {
		return;
	}
	_cornerButtons.setReplyReturns(std::move(replyReturns));
}

void HistoryWidget::fastShowAtEnd(not_null<History*> history) {
	if (_history != history) {
		return;
	}

	clearAllLoadRequests();
	setMsgId(ShowAtUnreadMsgId);
	_pinnedClickedId = FullMsgId();
	_minPinnedId = std::nullopt;
	if (_history->isReadyFor(_showAtMsgId)) {
		_history->forgetScrollState();
		if (_migrated) {
			_migrated->forgetScrollState();
		}
		historyLoaded();
	} else {
		firstLoadMessages();
		doneShow();
	}
}

bool HistoryWidget::applyDraft(FieldHistoryAction fieldHistoryAction) {
	if (bypassNormalDraftHandling()) {
		_draftHeldByRecording = false;
		_draftHeldWithoutField = false;
		clearFieldText(0, fieldHistoryAction);
		if (_preview) {
			_preview->apply({ .removed = true });
		}
		updateCmdStartShown();
		updateControlsVisibility();
		updateControlsGeometry();
		return true;
	}
	InvokeQueued(this, [=] {
		if (_autocomplete) {
			_autocomplete->requestStickersUpdate();
		}
	});

	const auto editDraft = _history
		? _history->localEditDraft(MsgId(), PeerId())
		: nullptr;
	const auto richDraft = (!editDraft && shouldShowRichDraftPreview())
		? cloudDraft()
		: nullptr;
	const auto draft = editDraft
		? editDraft
		: _history
		? _history->localDraft(MsgId(), PeerId())
		: nullptr;
	const auto fieldAvailable = _canSendTexts && canWriteMessage(true);
	const auto wasHeld = _draftHeldWithoutField;
	if (!editDraft) {
		_draftHeldWithoutField = draft && !richDraft && !fieldAvailable;
	}
	if (_draftHeldWithoutField && !wasHeld) {
		_replyAtFieldHold = _replyTo;
	}
	const auto editMsgId = editDraft ? editDraft->reply.messageId.msg : 0;
	if (_voiceRecordBar->isActive()
		|| (!_canSendTexts && !editMsgId && !richDraft)) {
		if (_voiceRecordBar->isActive()) {
			_draftHeldByRecording = _history
				&& _history->localDraft(MsgId(), PeerId());
		}
		if (!_canSendTexts) {
			clearFieldText(0, fieldHistoryAction);
		}
		return false;
	}
	_draftHeldByRecording = false;

	if (richDraft) {
		_textUpdateEvents = 0;
		clearFieldText(0, fieldHistoryAction);
		if ((_replyTo != richDraft->reply)
			|| (_replyTo && !_replyEditMsg)) {
			_replyTo = richDraft->reply;
			_replyEditMsg = _replyTo
				? session().data().message(_replyTo.messageId)
				: nullptr;
			if (_replyEditMsg && IsAnchoredEphemeral(_replyEditMsg)) {
				_replyEditMsg = nullptr;
				_replyTo = {
					.topicRootId = _replyTo.topicRootId,
					.monoforumPeerId = _replyTo.monoforumPeerId,
				};
			}
			if (_replyEditMsg) {
				updateReplyEditText(_replyEditMsg);
				updateReplyToName();
			} else if (_replyTo.messageId) {
				requestMessageData(_replyTo.messageId);
			}
		}
		_processingReplyItem = nullptr;
		_processingReplyTo = _replyTo;
		setEditMsgId(0);
		cancelSuggestPost();
		_mediaEditManager.cancel();
		_canReplaceMedia = _canAddMedia = false;
		if (_preview) {
			_preview->apply({ .removed = true });
			_preview->setDisabled(false);
		}
		_textUpdateEvents = TextUpdateEvent::SaveDraft
			| TextUpdateEvent::SendTyping;
		updateCmdStartShown();
		updateControlsVisibility();
		updateControlsGeometry();
		refreshTopBarActiveChat();
		return true;
	}

	if (_editMsgId && !editDraft && draft
		&& !draft->reply && !draft->suggest) {
		_suggestOptions = nullptr;
	}

	if (!draft || (!editDraft && !fieldAvailable && !isBotStart())) {
		const auto fieldWillBeHiddenAfterEdit = (!canWriteMessage()
			&& _editMsgId != 0);
		clearFieldText(0, fieldHistoryAction);
		setInnerFocus();
		_processingReplyItem = _replyEditMsg = nullptr;
		_processingReplyTo = _replyTo = FullReplyTo();
		setEditMsgId(0);
		if (_preview) {
			_preview->apply({ .removed = true });
		}
		if (fieldWillBeHiddenAfterEdit) {
			updateControlsVisibility();
			updateControlsGeometry();
		}
		refreshTopBarActiveChat();
		return true;
	}

	const auto chosen = (wasHeld
		&& _replyTo.replying()
		&& _replyTo != _replyAtFieldHold)
		? _replyTo
		: FullReplyTo();
	const auto webpage = draft->webpage; // processReply() may drop the draft.
	_textUpdateEvents = 0;
	setFieldText(draft->textWithTags, 0, fieldHistoryAction);
	_aiRewrite->setAppliedFromEditor(draft->aiApplied);
	setInnerFocus();
	draft->cursor.applyTo(_field);
	_textUpdateEvents = TextUpdateEvent::SaveDraft
		| TextUpdateEvent::SendTyping;

	_processingReplyItem = _replyEditMsg = nullptr;
	_processingReplyTo = _replyTo = FullReplyTo();
	setEditMsgId(editMsgId);
	updateCmdStartShown();
	updateControlsVisibility();
	updateControlsGeometry();
	refreshTopBarActiveChat();
	if (_editMsgId) {
		if (editDraft && editDraft->suggest) {
			using namespace HistoryView;
			applySuggestOptions(editDraft->suggest, SuggestMode::Change);
		} else {
			cancelSuggestPost();
		}
		updateReplyEditTexts();
		if (!_replyEditMsg) {
			requestMessageData(FullMsgId(_peer->id, _editMsgId));
		}
		updateExpandButtonVisibility();
	} else {
		const auto draft = _history->localDraft(MsgId(), PeerId());
		_processingReplyTo = (draft && !chosen) ? draft->reply : chosen;
		if (_processingReplyTo) {
			_processingReplyItem = session().data().message(
				_processingReplyTo.messageId);
		} else if (draft && draft->suggest) {
			using namespace HistoryView;
			applySuggestOptions(draft->suggest, SuggestMode::New);
		}
		processReply(isSearching());
	}

	if (_preview) {
		_preview->setDisabled(_editMsgId
			&& _replyEditMsg
			&& _replyEditMsg->media()
			&& !_replyEditMsg->media()->webpage());
		if (!_editMsgId) {
			_preview->apply(webpage, true);
		} else if (!_replyEditMsg
			|| !_replyEditMsg->media()
			|| _replyEditMsg->media()->webpage()) {
			_preview->apply(webpage, false);
		}
	}
	return true;
}

void HistoryWidget::applyCloudDraft(History *history) {
	Expects(!session().supportMode());

	if (_history == history
		&& !_editMsgId
		&& !bypassNormalDraftHandling()) {
		if (_preview && _preview->draft().manual) {
			const auto draft = _history->localDraft(MsgId(), PeerId());
			if (draft && !draft->webpage.manual && !draft->webpage.removed) {
				_preview->dropManual();
			}
		}
		applyDraft(Ui::InputField::HistoryAction::NewEntry);

		updateControlsVisibility();
		updateControlsGeometry();
	}
}

void HistoryWidget::applyLocalDraftAddition(
		const Data::LocalDraftAddition &addition) {
	if (_editMsgId || bypassNormalDraftHandling()) {
		return;
	}
	if ((_replyTo || suggestOptions().exists || !_field->empty())
		&& !localDraftHeld()) {
		saveFieldToHistoryLocalDraft();
		addition.append();
	}
	applyDraft(Ui::InputField::HistoryAction::NewEntry);

	updateControlsVisibility();
	updateControlsGeometry();
}

bool HistoryWidget::insideJumpToEndInsteadOfToUnread() const {
	Expects(_history != nullptr);

	if (session().supportMode() || !_history->trackUnreadMessages()) {
		return true;
	} else if (!_historyInited) {
		return false;
	}
	_history->calculateFirstUnreadMessage();
	const auto unread = _history->firstUnreadMessage();
	const auto visibleBottom = _scroll->scrollTop() + _scroll->height();
	DEBUG_LOG(("JumpToEnd(%1, %2, %3): "
		"unread: %4, top: %5, visibleBottom: %6."
		).arg(_history->peer->name()
		).arg(_history->inboxReadTillId().bare
		).arg(Logs::b(_history->loadedAtBottom())
		).arg(unread ? unread->data()->id.bare : 0
		).arg(unread ? _list->itemTop(unread) : -1
		).arg(visibleBottom));
	return unread && _list->itemTop(unread) <= visibleBottom;
}

void HistoryWidget::showHistory(
		PeerId peerId,
		MsgId showAtMsgId,
		const Window::SectionShow &params) {
	_pinnedClickedId = FullMsgId();
	_minPinnedId = std::nullopt;
	_showAtMsgParams = {};

	const auto wasState = controller()->dialogsEntryStateCurrent();
	const auto startBot = (showAtMsgId == ShowAndStartBotMsgId);
	_showAndMaybeSendStart = (showAtMsgId == ShowAndMaybeStartBotMsgId);
	if (startBot || _showAndMaybeSendStart) {
		showAtMsgId = ShowAtTheEndMsgId;
	}
	const auto takeStartRequest = [&] {
		return startBot || (!_history->isEmpty() && clearMaybeSendStart());
	};

	_highlighter.clear();
	controller()->sendingAnimation().clear();
	_topToast.hide(anim::type::instant);
	_hiddenSenderTooltip.hide();
	if (_history) {
		if (_peer->id == peerId) {
			updateForwarding();

			if (params.reapplyLocalDraft) {
				return;
			} else if (showAtMsgId == ShowAtUnreadMsgId
				&& insideJumpToEndInsteadOfToUnread()) {
				DEBUG_LOG(("JumpToEnd(%1, %2, %3): "
					"Jumping to end instead of unread."
					).arg(_history->peer->name()
					).arg(_history->inboxReadTillId().bare
					).arg(Logs::b(_history->loadedAtBottom())));
				showAtMsgId = ShowAtTheEndMsgId;
			} else if (showAtMsgId == ShowForChooseMessagesMsgId) {
				if (_chooseForReport) {
					clearSelected();
					_chooseForReport->active = true;
					_list->setChooseReportReason(
						_chooseForReport->reportInput);
					updateControlsVisibility();
					updateControlsGeometry();
					updateTopBarChooseForReport();
				}
				return;
			}
			if (!IsServerMsgId(showAtMsgId)
				&& !IsClientMsgId(showAtMsgId)
				&& !IsServerMsgId(-showAtMsgId)) {
				// To end or to unread.
				destroyUnreadBar();
			}
			const auto canShowNow = _history->isReadyFor(showAtMsgId);
			if (!canShowNow) {
				if (!_firstLoadRequest) {
					DEBUG_LOG(("JumpToEnd(%1, %2, %3): Showing delayed at %4."
						).arg(_history->peer->name()
						).arg(_history->inboxReadTillId().bare
						).arg(Logs::b(_history->loadedAtBottom())
						).arg(showAtMsgId.bare));
					delayedShowAt(showAtMsgId, params);
				} else if (_showAtMsgId != showAtMsgId) {
					clearAllLoadRequests();
					setMsgId(showAtMsgId, params);
					firstLoadMessages();
					doneShow();
				}
			} else {
				_history->forgetScrollState();
				if (_migrated) {
					_migrated->forgetScrollState();
				}

				clearDelayedShowAt();
				const auto skipId = (_migrated && showAtMsgId < 0)
					? FullMsgId(_migrated->peer->id, -showAtMsgId)
					: (showAtMsgId > 0)
					? FullMsgId(_history->peer->id, showAtMsgId)
					: FullMsgId();
				if (skipId) {
					_cornerButtons.skipReplyReturn(skipId);
				}

				setMsgId(showAtMsgId, params);
				if (_historyInited) {
					DEBUG_LOG(("JumpToEnd(%1, %2, %3): "
						"Showing instant at %4."
						).arg(_history->peer->name()
						).arg(_history->inboxReadTillId().bare
						).arg(Logs::b(_history->loadedAtBottom())
						).arg(showAtMsgId.bare));

					const auto to = countInitialScrollTop();
					const auto item = getItemFromHistoryOrMigrated(
						_showAtMsgId);
					animatedScrollToY(
						std::clamp(to, 0, _scroll->scrollTopMax()),
						item,
						(item || (to == ScrollMax))
							? Tgw::ListScroll::Placement(
								this,
								item ? item->fullId() : FullMsgId())
							: nullptr);
				} else {
					historyLoaded();
				}
			}

			_topBar->update();
			update();

			if (const auto user = _peer->asUser()) {
				if (const auto &info = user->botInfo) {
					if (takeStartRequest()) {
						if (startBot && wasState.key) {
							info->setInlineReturnTo(wasState);
						}
						sendBotStartCommand(startBot);
						if (startBot
							&& (_inlineBot == user)
							&& (params.way
								== Window::SectionShow::Way::ClearStack)) {
							_history->clearLocalDraft(MsgId(), PeerId());
							applyDraft();
						}
						_send->finishAnimating();
					}
				}
			}
			return;
		} else {
			_sponsoredMessagesStateKnown = false;
			session().sponsoredMessages().clearItems(_history);
			session().data().hideShownSpoilers();
			_composeSearch = nullptr;
		}
		session().sendProgressManager().update(
			_history,
			Api::SendProgressType::Typing,
			-1);
		session().data().histories().sendPendingReadInbox(_history);
		session().sendProgressManager().cancelTyping(_history);
	}

	_cornerButtons.clearReplyReturns();
	if (_history) {
		_aiRewrite->cancel();
		if (Ui::InFocusChain(this)) {
			// Removing focus from list clears selected and updates top bar.
			setFocus();
		}
		controller()->session().api().saveCurrentDraftToCloud();
		if (_migrated) {
			_migrated->clearDrafts(); // use migrated draft only once
		}

		_history->showAtMsgId = _showAtMsgId;

		destroyUnreadBarOnClose();
		_sponsoredMessageBar = nullptr;
		_pinnedBar = nullptr;
		_hidingPinnedBar = nullptr;
		_translateBar = nullptr;
		_pinnedTracker = nullptr;
		_groupCallBar = nullptr;
		_requestsBar = nullptr;
		_chooseTheme = nullptr;
		_membersDropdown.destroy();
		_scrollToAnimation.stop();

		_voiceRecordBar->dismiss();
		setHistory(nullptr);
		_list = nullptr;
		_peer = nullptr;
		_suggestOptions = nullptr;
		_sendPayment.clear();
		invalidate_weak_ptrs(&_textSendGuard);
		_topicsRequested.clear();
		_canSendMessages = false;
		_canSendTexts = false;
		_fieldDisabled = nullptr;
		_silent.destroy();
		updateBotKeyboard();

		_subsectionCheckLifetime.destroy();
		_subsectionTopicsLifetime.destroy();
		if (_subsectionTabs) {
			_subsectionTabsLifetime.destroy();
			controller()->saveSubsectionTabs(base::take(_subsectionTabs));
		}
	} else {
		Assert(_list == nullptr);
	}

	HistoryView::Element::ClearGlobal();

	_saveEditMsgRequestId = 0;
	_processingReplyItem = _replyEditMsg = nullptr;
	_processingReplyTo = _replyTo = FullReplyTo();
	_editMsgId = MsgId();
	_canReplaceMedia = _canAddMedia = false;
	_photoEditMedia = nullptr;
	updateReplaceMediaButton();
	_fieldBarCancel->hide();

	_mediaEditManager.cancel();
	_membersDropdownShowTimer.cancel();
	_scroll->takeWidget<HistoryInner>().destroy();

	clearInlineBot();

	_showAtMsgId = showAtMsgId;
	_showAtMsgParams = params;
	_historyInited = false;
	_paysStatus = nullptr;
	_contactStatus = nullptr;
	_businessBotStatus = nullptr;

	Core::App().mediaDevices().refreshRecordAvailability();

	if (peerId) {
		using namespace HistoryView;
		_peer = session().data().peer(peerId);
		_contactStatus = std::make_unique<ContactStatus>(
			controller(),
			_topBars.get(),
			_peer,
			false);
		_contactStatus->bar().heightValue(
		) | rpl::on_next([=] {
			updateControlsGeometry();
		}, _contactStatus->bar().lifetime());
		const auto settingsPeer = _peer->migrateToOrMe();
		if (!settingsPeer->barSettings()) {
			session().api().requestPeerSettings(settingsPeer);
		}

		refreshGiftToChannelShown();
		refreshDirectMessageShown();
		if (const auto user = _peer->asUser()) {
			_paysStatus = std::make_unique<PaysStatus>(
				controller(),
				_topBars.get(),
				user);
			_paysStatus->bar().heightValue(
			) | rpl::on_next([=] {
				updateControlsGeometry();
			}, _paysStatus->bar().lifetime());
			_businessBotStatus = std::make_unique<BusinessBotStatus>(
				controller(),
				_topBars.get(),
				user);
			_businessBotStatus->bar().heightValue(
			) | rpl::on_next([=] {
				updateControlsGeometry();
			}, _businessBotStatus->bar().lifetime());
		}
		orderWidgets();
		controller()->tabbedSelector()->setCurrentPeer(_peer);
	}
	refreshTabbedPanel();
	initFieldAutocomplete();

	if (_peer) {
		_unblock->setText(Ui::Text::Upper((_peer->isUser()
			&& _peer->asUser()->isBot()
			&& !_peer->asUser()->isSupport())
				? tr::lng_restart_button(tr::now)
				: tr::lng_unblock_button(tr::now)));
	}

	_nonEmptySelection = false;
	_itemRevealPending.clear();
	_itemRevealAnimations.clear();
	_itemsRevealHeight = 0;

	if (_peer) {
		setHistory(_peer->owner().history(_peer));
		if (_migrated
			&& !_migrated->isEmpty()
			&& (!_history->loadedAtTop() || !_migrated->loadedAtBottom())) {
			_migrated->clear(History::ClearType::Unload);
		}
		_history->setFakeUnreadWhileOpened(true);

		if (_showAtMsgId == ShowForChooseMessagesMsgId) {
			_showAtMsgId = ShowAtUnreadMsgId;
			if (_chooseForReport) {
				_chooseForReport->active = true;
			}
		} else {
			_chooseForReport = nullptr;
		}
		if (_showAtMsgId == ShowAtUnreadMsgId
			&& !_history->trackUnreadMessages()
			&& !hasSavedScroll()) {
			_showAtMsgId = ShowAtTheEndMsgId;
		}
		refreshTopBarActiveChat();
		updateTopBarSelection();

		if (_peer->isChannel()) {
			updateNotifyControls();
			session().data().notifySettings().request(_peer);
			refreshSilentToggle();
		} else if (_peer->isRepliesChat() || _peer->isVerifyCodes()) {
			updateNotifyControls();
		}
		refreshSuggestPostToggle();
		refreshScheduledToggle();
		refreshSendGiftToggle();
		refreshSendAsToggle();

		if (_showAtMsgId == ShowAtUnreadMsgId) {
			if (_history->scrollTopItem) {
				_showAtMsgId = _history->showAtMsgId;
			}
		} else {
			_history->forgetScrollState();
			if (_migrated) {
				_migrated->forgetScrollState();
			}
		}

		_list = _scroll->setOwnedWidget(
			object_ptr<HistoryInner>(this, _scroll, controller(), _history));
		_joinChannel->bindVisit(_list.data());
		_pullToNext->reset(anim::type::instant);
		_list->sendIntroSticker(
		) | rpl::on_next([=](not_null<DocumentData*> sticker) {
			sendExistingDocument(
				sticker,
				Api::MessageToSend(prepareSendAction({})));
		}, _list->lifetime());

		if (const auto channel = _peer->asChannel()) {
			channel->updateFull();
			if (!channel->isBroadcast()) {
				using Flags = Data::Flags<ChannelDataFlags>;
				channel->flagsValue() | rpl::skip(
					1
				) | rpl::on_next([=](Flags::Change change) {
					refreshJoinChannelText();
					if (change.diff & ChannelDataFlag::MonoforumDisabled) {
						updateCanSendMessage();
						updateSendRestriction();
						updateHistoryGeometry();
					}
				}, _list->lifetime());
			}
			refreshJoinChannelText();
		}

		controller()->adaptive().changes(
		) | rpl::on_next([=] {
			_history->forceFullResize();
			if (_migrated) {
				_migrated->forceFullResize();
			}
			updateHistoryGeometry();
			update();
		}, _list->lifetime());

		if (_chooseForReport && _chooseForReport->active) {
			_list->setChooseReportReason(_chooseForReport->reportInput);
		}
		updateTopBarChooseForReport();

		_updateHistoryItems.cancel();

		setupTranslateBar();
		setupPinnedTracker();
		setupGroupCallBar();
		setupRequestsBar();
		checkMessagesTTL();
		if (_history->scrollTopItem
			|| (_migrated && _migrated->scrollTopItem)
			|| _history->isReadyFor(_showAtMsgId)) {
			historyLoaded();
		} else {
			firstLoadMessages();
			doneShow();
		}

		handlePeerUpdate();

		session().local().readDraftsWithCursors(_history);
		if (!applyDraft()) {
			clearFieldText();
		}
		if (canWriteMessage() && !_isInlineBot) {
			_voiceRecordBar->restoreVoiceDraft();
		}
		checkCharsCount();
		_aiRewrite->setPeer(_peer);
		_send->finishAnimating();

		updateControlsGeometry();

		if (const auto user = _peer->asUser()) {
			if (const auto &info = user->botInfo) {
				if (takeStartRequest()) {
					if (startBot && wasState.key) {
						info->setInlineReturnTo(wasState);
					}
					sendBotStartCommand(startBot);
				}
			} else {
				Info::Profile::BirthdayValue(
					user
				) | rpl::map(
					Data::IsBirthdayTodayValue
				) | rpl::flatten_latest(
				) | rpl::distinct_until_changed(
				) | rpl::on_next([=] {
					refreshSendGiftToggle();
					updateControlsVisibility();
					updateControlsGeometry();
				}, _list->lifetime());
			}
		}
		if (!_history->folderKnown()) {
			session().data().histories().requestDialogEntry(_history);
		}

		// Must be done before unreadCountUpdated(), or we auto-close.
		if (_history->unreadMark()) {
			session().data().histories().changeDialogUnreadMark(
				_history,
				false);
		}
		if (_migrated && _migrated->unreadMark()) {
			session().data().histories().changeDialogUnreadMark(
				_migrated,
				false);
		}
		unreadCountUpdated(); // set _historyDown badge.
		showAboutTopPromotion();

		if (!session().sponsoredMessages().isTopBarFor(_history)) {
			const auto checkState = [=] {
				using State = Data::SponsoredMessages::State;
				const auto state = session().sponsoredMessages().state(
					_history);
				_sponsoredMessagesStateKnown = (state != State::None);
				if (state == State::InjectToMiddle) {
					injectSponsoredMessages();
				}
			};
			const auto history = _history;
			session().sponsoredMessages().request(
				_history,
				crl::guard(this, [=, this] {
					if (history == _history) {
						checkState();
					}
				}));
			checkState();
		} else {
			requestSponsoredMessageBar();
		}
	} else {
		_chooseForReport = nullptr;
		refreshTopBarActiveChat();
		updateTopBarSelection();
		checkMessagesTTL();
		clearFieldText();
		doneShow();
	}
	updateForwarding();
	updateOverStates(mapFromGlobal(QCursor::pos()));

	if (_history) {
		const auto msgId = (_showAtMsgId == ShowAtTheEndMsgId)
			? ShowAtUnreadMsgId
			: _showAtMsgId;
		controller()->setActiveChatEntry({
			_history,
			FullMsgId(_history->peer->id, msgId) });
	}
	update();
	controller()->floatPlayerAreaUpdated();
	session().data().itemVisibilitiesUpdated();

	crl::on_main(this, [=] { controller()->widget()->setInnerFocus(); });
}

void HistoryWidget::setHistory(History *history) {
	if (_history == history) {
		return;
	}
	_aiRewrite->setPeer(nullptr);
	_pullToNext->setHistory(history);

	const auto was = _attachBotsMenu && _history && _history->peer->isUser();
	const auto now = _attachBotsMenu && history && history->peer->isUser();
	if (was && !now) {
		_attachToggle->removeEventFilter(_attachBotsMenu.get());
		_attachBotsMenu->hideFast();
	} else if (now && !was && !ChatHelpers::ShowPanelOnClick()) {
		_attachToggle->installEventFilter(_attachBotsMenu.get());
	}

	const auto unloadHeavyViewParts = [](History *history) {
		if (history) {
			history->owner().unloadHeavyViewParts(
				history->delegateMixin()->delegate());
			history->forceFullResize();
		}
	};

	if (_history) {
		untrackThreadFieldVisibility();
		unregisterDraftSources();
		_draftHeldByRecording = false;
		_draftHeldWithoutField = false;
		clearAllLoadRequests();
		clearSupportPreloadRequest();
		_historySponsoredPreloading.destroy();
		const auto wasHistory = base::take(_history);
		const auto wasMigrated = base::take(_migrated);
		unloadHeavyViewParts(wasHistory);
		unloadHeavyViewParts(wasMigrated);
		if (const auto wasCreatingBotTopic = base::take(_creatingBotTopic).get()) {
			if (wasCreatingBotTopic->creating()) {
				wasCreatingBotTopic->forum()->discardCreatingId(
					wasCreatingBotTopic->rootId());
			}
		}
	}
	if (history) {
		_history = history;
		_migrated = _history ? _history->migrateFrom() : nullptr;
		registerDraftSource();
		if (_history) {
			setupPreview();
			trackThreadFieldVisibility();
		} else {
			_previewDrawPreview = nullptr;
			_preview = nullptr;
		}
	}
	refreshAttachBotsMenu();
}

void HistoryWidget::setupPreview() {
	Expects(_history != nullptr);

	using namespace HistoryView::Controls;
	_preview = std::make_unique<WebpageProcessor>(_history, _field);
	_preview->repaintRequests() | rpl::on_next([=] {
		updateField();
	}, _preview->lifetime());

	_preview->parsedValue(
	) | rpl::on_next([=](WebpageParsed value) {
		_previewTitle.setText(
			st::msgNameStyle,
			value.title,
			Ui::NameTextOptions());
		_previewDescription.setText(
			st::defaultTextStyle,
			value.description,
			Ui::DialogTextOptions());
		const auto changed = (!_previewDrawPreview != !value.drawPreview);
		_previewDrawPreview = value.drawPreview;
		if (changed) {
			updateControlsGeometry();
			updateControlsVisibility();
		}
		updateField();
	}, _preview->lifetime());
}

void HistoryWidget::injectSponsoredMessages() const {
	session().sponsoredMessages().inject(
		_history,
		_showAtMsgId,
		_scroll->height() * 2,
		_scroll->width());
}

void HistoryWidget::refreshAttachBotsMenu() {
	_attachBotsMenu = nullptr;
	if (!_history || _editMsgId) {
		return;
	}
	_attachBotsMenu = InlineBots::MakeAttachBotsMenu(
		this,
		controller(),
		_history->peer,
		[=] { return prepareSendAction({}); },
		[=] { return sendMenuDetails(); },
		[=](bool compress) { chooseAttach(compress); },
		crl::guard(this, [=] {
			return _field->getTextWithAppliedMarkdown();
		}),
		crl::guard(this, [=] {
			migrateFieldToRichEditor();
		}));
	if (!_attachBotsMenu) {
		return;
	}
	_attachBotsMenu->setOrigin(
		Ui::PanelAnimation::Origin::BottomLeft);
	if (!ChatHelpers::ShowPanelOnClick()) {
		_attachToggle->installEventFilter(_attachBotsMenu.get());
	}
	_attachBotsMenu->heightValue(
	) | rpl::on_next([=] {
		moveFieldControls();
	}, _attachBotsMenu->lifetime());
}

void HistoryWidget::unregisterDraftSources() {
	if (!_history) {
		return;
	}
	session().local().unregisterDraftSource(
		_history,
		Data::DraftKey::Local(MsgId(), PeerId()));
	session().local().unregisterDraftSource(
		_history,
		Data::DraftKey::LocalEdit(MsgId(), PeerId()));
}

void HistoryWidget::registerDraftSource() {
	if (!_history) {
		return;
	}
	const auto peerId = _history->peer->id;
	const auto editMsgId = _editMsgId;
	if (!editMsgId && isComposeBoxOpen()) {
		return;
	}
	const auto key = editMsgId
		? Data::DraftKey::LocalEdit(MsgId(), PeerId())
		: Data::DraftKey::Local(MsgId(), PeerId());
	const auto draft = [=] {
		if (localDraftHeld() && !editMsgId) {
			return Storage::MessageDraftFrom(_history->draft(key));
		}
		return Storage::MessageDraft{
			(editMsgId
				? FullReplyTo{ FullMsgId(peerId, editMsgId) }
				: _replyTo),
			suggestOptions(editMsgId != 0),
			_field->getTextWithTags(),
			_preview->draft(),
		};
	};
	auto draftSource = Storage::MessageDraftSource{
		.draft = draft,
		.cursor = [=] { return MessageCursor(_field); },
		.owner = this,
	};
	session().local().registerDraftSource(
		_history,
		key,
		std::move(draftSource));
}

void HistoryWidget::untrackThreadFieldVisibility() {
	_threadFieldVisibleLifetime.destroy();
	_threadFieldVisible = false;
}

void HistoryWidget::trackThreadFieldVisibility() {
	if (!_history) {
		_threadFieldVisible = false;
		return;
	}
	const auto peerId = _history->peer->id;
	Iv::Editor::FieldVisibleValue(
		&session(),
		peerId,
		MsgId(),
		PeerId()
	) | rpl::distinct_until_changed(
	) | rpl::on_next([=](bool visible) {
		_threadFieldVisible = visible;
		if (visible && !_editMsgId) {
			cancelPendingDraftSaves();
		}
		unregisterDraftSources();
		registerDraftSource();
		updateCmdStartShown();
		updateSendButtonType();
		updateControlsVisibility();
		updateControlsGeometry();
	}, _threadFieldVisibleLifetime);
}

void HistoryWidget::setEditMsgId(MsgId msgId) {
	unregisterDraftSources();
	const auto wasEditing = bool(_editMsgId);
	_editMsgId = msgId;
	if (wasEditing != bool(msgId)) {
		refreshAttachBotsMenu();
	}
	if (!msgId) {
		_mediaEditManager.cancel();
		_canReplaceMedia = _canAddMedia = false;
		if (_preview) {
			_preview->setDisabled(false);
		}
	}
	if (_history) {
		refreshSendAsToggle();
		orderWidgets();
	}
	registerDraftSource();
}

void HistoryWidget::clearDelayedShowAt() {
	_delayedShowAtMsgId = -1;
	clearDelayedShowAtRequest();
}

void HistoryWidget::clearDelayedShowAtRequest() {
	Expects(_history != nullptr);

	if (_delayedShowAtRequest) {
		_history->owner().histories().cancelRequest(_delayedShowAtRequest);
		_delayedShowAtRequest = 0;
	}
}

void HistoryWidget::clearSupportPreloadRequest() {
	Expects(_history != nullptr);

	if (_supportPreloadRequest) {
		auto &histories = _history->owner().histories();
		histories.cancelRequest(_supportPreloadRequest);
		_supportPreloadRequest = 0;
	}
}

void HistoryWidget::clearAllLoadRequests() {
	Expects(_history != nullptr);

	auto &histories = _history->owner().histories();
	clearDelayedShowAtRequest();
	if (_firstLoadRequest) {
		histories.cancelRequest(_firstLoadRequest);
		_firstLoadRequest = 0;
	}
	if (_preloadRequest) {
		histories.cancelRequest(_preloadRequest);
		_preloadRequest = 0;
	}
	if (_preloadDownRequest) {
		histories.cancelRequest(_preloadDownRequest);
		_preloadDownRequest = 0;
	}
}

bool HistoryWidget::updateReplaceMediaButton() {
	if (!_canReplaceMedia && !_canAddMedia) {
		const auto result = (_replaceMedia != nullptr);
		_replaceMedia.destroy();
		return result;
	} else if (_replaceMedia) {
		return false;
	}
	_replaceMedia.create(
		this,
		_canReplaceMedia ? st::historyReplaceMedia : st::historyAddMedia);
	_replaceMedia->setAccessibleName(_canReplaceMedia
		? tr::lng_attach_replace(tr::now)
		: tr::lng_attach(tr::now));
	if (_canReplaceMedia) {
		_mediaEditManager.setupReplaceHover(
			_replaceMedia.data(),
			this,
			[=] { return fieldHasSendText(); },
			controller()->uiShow());
	}
	const auto hideDuration = st::historyReplaceMedia.ripple.hideDuration;
	_replaceMedia->setClickedCallback([=] {
		base::call_delayed(hideDuration, this, [=] {
			startMediaReplace();
		});
	});
	return true;
}

void HistoryWidget::startMediaReplace() {
	EditCaptionBox::StartMediaReplace(
		controller(),
		{ _history->peer->id, _editMsgId },
		_field->getTextWithTags(),
		suggestOptions(),
		_mediaEditManager.spoilered(),
		_mediaEditManager.invertCaption(),
		crl::guard(_list, [=] { cancelEdit(); }));
}

void HistoryWidget::updateFieldSubmitSettings() {
	const auto settings = _isInlineBot
		? Ui::InputField::SubmitSettings::None
		: Core::App().settings().sendSubmitWay();
	_field->setSubmitSettings(settings);
}

void HistoryWidget::updateNotifyControls() {
	if (!_peer || (!_peer->isChannel() && !_peer->isRepliesChat() && !_peer->isVerifyCodes())) {
		return;
	}

	HistoryView::UpdateMuteBarButton(_muteUnmute.data(), _history);
	if (!session().data().notifySettings().silentPostsUnknown(_peer)) {
		if (_silent) {
			_silent->setChecked(
				session().data().notifySettings().silentPosts(_peer));
			updateFieldPlaceholder();
		} else if (hasSilentToggle()) {
			refreshSilentToggle();
			updateControlsVisibility();
			updateControlsGeometry();
		}
	}
}

void HistoryWidget::refreshSilentToggle() {
	if (!_silent && hasSilentToggle()) {
		_silent.create(this, _peer->asChannel());
		orderWidgets();
	} else if (_silent && !hasSilentToggle()) {
		_silent.destroy();
	}
}

void HistoryWidget::setupFastButtonMode() {
	const auto field = _field->rawTextEdit();
	base::install_event_filter(field, [=](not_null<QEvent*> e) {
		if (e->type() != QEvent::KeyPress
			|| !_history
			|| !FastButtonsMode()
			|| !session().fastButtonsBots().enabled(_history->peer)
			|| !_field->getLastText().isEmpty()) {
			return base::EventFilterResult::Continue;
		}
		const auto k = static_cast<QKeyEvent*>(e.get());
		const auto key = k->key();
		if (key < Qt::Key_1 || key > Qt::Key_9 || k->modifiers()) {
			return base::EventFilterResult::Continue;
		}
		const auto item = _history ? _history->lastMessage() : nullptr;
		const auto markup = item ? item->inlineReplyKeyboard() : nullptr;
		const auto link = markup
			? markup->getLinkByIndex(key - Qt::Key_1)
			: nullptr;
		if (!link) {
			return base::EventFilterResult::Continue;
		}
		ActivateClickHandler(window(), link, {
			Qt::LeftButton,
			QVariant::fromValue(ClickHandlerContext{
				.itemId = item->fullId(),
				.sessionWindow = base::make_weak(controller()),
			}),
		});
		return base::EventFilterResult::Cancel;
	});
}

void HistoryWidget::setupScheduledToggle() {
	controller()->activeChatValue(
	) | rpl::map([=](Dialogs::Key key) -> rpl::producer<> {
		if (const auto history = key.history()) {
			return session().scheduledMessages().updates(history);
		} else if (const auto topic = key.topic()) {
			return session().scheduledMessages().updates(
				topic->owningHistory());
		}
		return rpl::never<rpl::empty_value>();
	}) | rpl::flatten_latest(
	) | rpl::on_next([=] {
		refreshScheduledToggle();
		updateControlsVisibility();
		updateControlsGeometry();
	}, lifetime());
}

void HistoryWidget::refreshScheduledToggle() {
	const auto has = _history
		&& _canSendMessages
		&& (session().scheduledMessages().count(_history) > 0);
	if (!_scheduled && has) {
		_scheduled.create(this, st::historyScheduledToggle);
		_scheduled->setAccessibleName(tr::lng_scheduled_messages(tr::now));
		_scheduled->show();
		_scheduled->addClickHandler([=] {
			controller()->showSection(
				std::make_shared<HistoryView::ScheduledMemento>(_history));
		});
		orderWidgets(); // Raise drag areas to the top.
	} else if (_scheduled && !has) {
		_scheduled.destroy();
	}
}

void HistoryWidget::refreshSendGiftToggle() {
	using Type = Api::DisallowedGiftType;
	const auto user = _peer ? _peer->asUser() : nullptr;
	const auto disallowed = user ? user->disallowedGiftTypes() : Type();
	const auto all = Type::Premium
		| Type::Unlimited
		| Type::Limited
		| Type::Unique;
	const auto has = user
		&& _canSendMessages
		&& !user->isServiceUser()
		&& !user->isSelf()
		&& !user->isBot()
		&& ((disallowed & Type::SendHide)
			|| (session().user()->disallowedGiftTypes() & Type::SendHide)
			|| Data::IsBirthdayToday(user->birthday()))
		&& ((disallowed & all) != all);
	if (!_giftToUser && has) {
		_giftToUser.create(this, st::historyGiftToUser);
		_giftToUser->setAccessibleName(tr::lng_gift_send_title(tr::now));
		_giftToUser->show();
		_giftToUser->addClickHandler([=] {
			Ui::ShowStarGiftBox(controller(), _peer);
		});
		orderWidgets(); // Raise drag areas to the top.
	} else if (_giftToUser && !has) {
		_giftToUser.destroy();
	}
}

void HistoryWidget::applySuggestOptions(
		SuggestOptions suggest,
		HistoryView::SuggestMode mode) {
	Expects(suggest.exists);

	using namespace HistoryView;
	_suggestOptions = std::make_unique<SuggestOptionsBar>(
		controller()->uiShow(),
		_peer,
		suggest,
		mode);
	_suggestOptions->updates() | rpl::on_next([=] {
		updateField();
		saveDraftWithTextNow();
	}, _suggestOptions->lifetime());
	saveDraftWithTextNow();
}

void HistoryWidget::saveDraftWithTextNow() {
	if (bypassNormalDraftHandling()) {
		cancelPendingDraftSaves();
		return;
	}
	_saveDraftText = true;
	_saveDraftStart = crl::now();
	saveDraft();
}

void HistoryWidget::refreshSuggestPostToggle() {
	const auto has = _peer
		&& _peer->isMonoforum()
		&& !_peer->amMonoforumAdmin();
	if (!_toggleSuggestPost && has) {
		_toggleSuggestPost.create(this, st::historySuggestPostToggle);
		_toggleSuggestPost->setVisible(!_suggestOptions);
		_toggleSuggestPost->addClickHandler([=] {
			using namespace HistoryView;
			applySuggestOptions({ .exists = 1 }, SuggestMode::New);
			cancelReply();
			_processingReplyTo = FullReplyTo();
			_processingReplyItem = nullptr;
			updateControlsVisibility();
			updateControlsGeometry();
		});
		orderWidgets();
	} else if (_toggleSuggestPost && !has) {
		_toggleSuggestPost.destroy();
		cancelSuggestPost();
	}
}

void HistoryWidget::setupSendAsToggle() {
	session().sendAsPeers().updated(
	) | rpl::filter([=](Main::SendAsKey key) {
		return (key.peer == _peer)
			&& (key.type == Main::SendAsType::Message);
	}) | rpl::on_next([=] {
		refreshSendAsToggle();
		updateControlsVisibility();
		updateControlsGeometry();
		orderWidgets();
	}, lifetime());
}

void HistoryWidget::refreshSendAsToggle() {
	Expects(_peer != nullptr);

	const auto key = Main::SendAsKey{ _peer, Main::SendAsType::Message };
	if (_editMsgId || !session().sendAsPeers().shouldChoose(key)) {
		_sendAs.destroy();
		return;
	} else if (_sendAs) {
		return;
	}
	const auto &st = st::defaultComposeControls.chooseSendAs;
	_sendAs.create(this, st.button);
	_sendAs->setAccessibleName(tr::lng_send_as_title(tr::now));
	Ui::SetupSendAsButton(_sendAs.data(), st, controller());
}

bool HistoryWidget::contentOverlapped(const QRect &globalRect) {
	return _attachDragAreas.document->overlaps(globalRect)
		|| _attachDragAreas.photo->overlaps(globalRect)
		|| (_autocomplete && _autocomplete->overlaps(globalRect))
		|| (_tabbedPanel && _tabbedPanel->overlaps(globalRect))
		|| (_inlineResults && _inlineResults->overlaps(globalRect));
}

bool HistoryWidget::canWriteMessage(bool ignoreSearch) const {
	return _history
		&& _canSendMessages
		&& !isBlocked()
		&& !isJoinChannel()
		&& !isMuteUnmute()
		&& !isBotStart()
		&& (ignoreSearch || !isSearching());
}

void HistoryWidget::updateControlsVisibility() {
	auto fieldDisabledRemoved = (_fieldDisabled != nullptr);
	auto fieldVisibilityChanged = false;
	const auto hideExtra = hideExtraButtons();
	const auto guard = gsl::finally([&] {
		if (fieldDisabledRemoved) {
			_fieldDisabled = nullptr;
		}
	});
	const auto hideField = [&] {
		if (!_field->isHidden()) {
			if (Ui::InFocusChain(_field)) {
				setFocus();
			}
			_field->hide();
			fieldVisibilityChanged = true;
		}
	};
	const auto showField = [&] {
		if (_draftHeldWithoutField && !_editMsgId) {
			Ui::PostponeCall(_list.data(), [=] {
				if (_draftHeldWithoutField && !_editMsgId) {
					applyDraft(FieldHistoryAction::NewEntry);
				}
			});
		}
		if (_field->isHidden()) {
			_field->show();
			fieldVisibilityChanged = true;
		}
	};
	const auto hidePreview = [&] {
		if (!_richDraftPreview->isHidden()) {
			_richDraftPreview->hide();
			fieldVisibilityChanged = true;
		}
	};
	const auto showPreview = [&] {
		if (const auto draft = cloudDraft()) {
			_richDraftPreview->setDraft(*draft, Data::FileOriginCloudDraft{
				.peerId = _history->peer->id,
			});
		}
		if (_richDraftPreview->isHidden()) {
			_richDraftPreview->show();
			fieldVisibilityChanged = true;
		}
	};

	if (!_showAnimation) {
		_topShadow->setVisible(_peer != nullptr);
		_topBar->setVisible(_peer != nullptr);
	}
	_cornerButtons.updateJumpDownVisibility();
	_cornerButtons.updateUnreadThingsVisibility();
	if (_stash) {
		_stash->updateButton();
	}
	if (!_history || _showAnimation) {
		hideChildWidgets();
		return;
	}

	if (_scroll->isHidden()) {
		_scroll->show();
	}
	_topBars->show();
	if (_sponsoredMessageBar && checkSponsoredMessageBarVisibility()) {
		_sponsoredMessageBar->toggle(true, anim::type::normal);
	}
	if (_paysStatus) {
		_paysStatus->show();
	}
	if (_contactStatus) {
		_contactStatus->show();
	}
	if (_businessBotStatus) {
		_businessBotStatus->show();
	}
	if (_subsectionTabs) {
		_subsectionTabs->show();
	}
	if (isChoosingTheme()
		|| isBotStart()
		|| (!editingMessage()
			&& (isSearching()
				|| isBlocked()
				|| isJoinChannel()
				|| isMuteUnmute()
				|| isReportMessages()
				|| isDiscardedSecretChat()))) {
		const auto toggle = [&](Ui::FlatButton *shown) {
			const auto toggleOne = [&](not_null<Ui::FlatButton*> button) {
				if (button.get() != shown) {
					button->hide();
				} else if (button->isHidden()) {
					button->clearState();
					button->show();
				}
			};
			toggleOne(_reportMessages);
			toggleOne(_joinChannel);
			toggleOne(_muteUnmute);
			toggleOne(_botStart);
			toggleOne(_unblock);
			toggleOne(_discardSecretChat);
		};
		if (isChoosingTheme()) {
			_chooseTheme->show();
			setInnerFocus();
			toggle(nullptr);
		} else if (isReportMessages()) {
			toggle(_reportMessages);
		} else if (isDiscardedSecretChat()) {
			toggle(_discardSecretChat);
		} else if (isBlocked()) {
			toggle(_unblock);
		} else if (isJoinChannel()) {
			toggle(_joinChannel);
		} else if (isMuteUnmute()) {
			toggle(_muteUnmute);
		} else if (isBotStart()) {
			toggle(_botStart);
		}
		_kbShown = false;
		if (_autocomplete) {
			_autocomplete->hide();
		}
		if (_supportAutocomplete) {
			_supportAutocomplete->hide();
		}
		_send->hide();
		if (_silent) {
			_silent->hide();
		}
		if (_scheduled) {
			_scheduled->hide();
		}
		if (_toggleSuggestPost) {
			_toggleSuggestPost->hide();
		}
		if (_giftToUser) {
			_giftToUser->hide();
		}
		if (_ttlInfo) {
			_ttlInfo->hide();
		}
		if (_sendAs) {
			_sendAs->hide();
		}
		_kbScroll->hide();
		_fieldBarCancel->hide();
		_attachToggle->hide();
		if (_replaceMedia) {
			_replaceMedia->hide();
		}
		_tabbedSelectorToggle->hide();
		_botKeyboardShow->hide();
		_botKeyboardHide->hide();
		_botCommandStart->hide();
		if (_botMenu) {
			_botMenu->hide();
		}
		if (_tabbedPanel) {
			_tabbedPanel->hideFast();
		}
		if (_voiceRecordBar) {
			_voiceRecordBar->dismiss();
		}
		if (_inlineResults) {
			_inlineResults->hideFast();
		}
		if (_sendRestriction) {
			_sendRestriction->hide();
		}
		hidePreview();
		hideField();
	} else if (editingMessage() || _canSendMessages) {
		if (_autocomplete) {
			_autocomplete->requestRefresh();
		}
		_unblock->hide();
		_botStart->hide();
		_joinChannel->hide();
		_muteUnmute->hide();
		_discardSecretChat->hide();
		_reportMessages->hide();
		_send->show();
		updateSendButtonType();

		if (_canSendTexts || _editMsgId) {
			const auto richDraft = !_voiceRecordBar->isActive()
				&& _canSendTexts
				&& shouldShowRichDraftPreview();
			if (richDraft) {
				showPreview();
				hideField();
			} else {
				hidePreview();
				showField();
			}
		} else {
			hidePreview();
			fieldDisabledRemoved = false;
			if (!_fieldDisabled) {
				_fieldDisabled = CreateDisabledFieldView(this, _peer);
				orderWidgets();
				updateControlsGeometry();
				update();
			}
			_fieldDisabled->show();
			hideField();
		}
		if (_kbShown) {
			_kbScroll->show();
			_tabbedSelectorToggle->hide();
			showKeyboardHideButton();
			_botKeyboardShow->hide();
			_botCommandStart->hide();
		} else if (_kbReplyTo) {
			_kbScroll->hide();
			_tabbedSelectorToggle->show();
			_botKeyboardHide->hide();
			_botKeyboardShow->hide();
			_botCommandStart->hide();
		} else {
			_kbScroll->hide();
			_tabbedSelectorToggle->show();
			_botKeyboardHide->hide();
			if (_keyboard->hasMarkup()) {
				_botKeyboardShow->show();
				_botCommandStart->hide();
			} else {
				_botKeyboardShow->hide();
				_botCommandStart->setVisible(_cmdStartShown);
			}
		}
		if (_replaceMedia) {
			_replaceMedia->show();
			_attachToggle->hide();
		} else {
			_attachToggle->show();
		}
		if (_botMenu) {
			_botMenu->show();
		}
		if (_sendRestriction) {
			_sendRestriction->hide();
		}
		{
			auto rightButtonsChanged = false;
			if (_silent) {
				const auto was = _silent->isVisible();
				const auto now = (!_editMsgId) && (!hideExtra);
				if (was != now) {
					_silent->setVisible(now);
					rightButtonsChanged = true;
				}
			}
			if (_scheduled) {
				const auto was = _scheduled->isVisible();
				const auto now = (!_editMsgId) && (!hideExtra);
				if (was != now) {
					_scheduled->setVisible(now);
					rightButtonsChanged = true;
				}
			}
			if (_toggleSuggestPost) {
				const auto was = _toggleSuggestPost->isVisible();
				const auto now = !_suggestOptions;
				if (was != now) {
					_toggleSuggestPost->setVisible(now);
					rightButtonsChanged = true;
				}
			}
			if (_giftToUser) {
				const auto was = _giftToUser->isVisible();
				const auto now = (!_editMsgId) && (!hideExtra);
				if (was != now) {
					_giftToUser->setVisible(now);
					rightButtonsChanged = true;
				}
			}
			if (_ttlInfo) {
				const auto was = _ttlInfo->isVisible();
				const auto now = (!_editMsgId) && (!hideExtra);
				if (was != now) {
					_ttlInfo->setVisible(now);
					rightButtonsChanged = true;
				}
			}
			if (rightButtonsChanged) {
				updateFieldSize();
			}
		}
		if (_sendAs) {
			_sendAs->show();
		}
		updateFieldPlaceholder();

		if (_editMsgId
			|| _replyTo
			|| readyToForward()
			|| _previewDrawPreview
			|| _kbReplyTo
			|| _suggestOptions) {
			if (_fieldBarCancel->isHidden()) {
				_fieldBarCancel->show();
				updateControlsGeometry();
				update();
			}
		} else {
			_fieldBarCancel->hide();
		}
	} else {
		if (_autocomplete) {
			_autocomplete->hide();
		}
		if (_supportAutocomplete) {
			_supportAutocomplete->hide();
		}
		_send->hide();
		_unblock->hide();
		_botStart->hide();
		_joinChannel->hide();
		_muteUnmute->hide();
		_discardSecretChat->hide();
		_reportMessages->hide();
		_attachToggle->hide();
		if (_silent) {
			_silent->hide();
		}
		if (_scheduled) {
			_scheduled->hide();
		}
		if (_toggleSuggestPost) {
			_toggleSuggestPost->hide();
		}
		if (_giftToUser) {
			_giftToUser->hide();
		}
		if (_ttlInfo) {
			_ttlInfo->hide();
		}
		if (_sendAs) {
			_sendAs->hide();
		}
		if (_botMenu) {
			_botMenu->hide();
		}
		_kbScroll->hide();
		if (_replyTo || readyToForward() || _kbReplyTo) {
			if (_fieldBarCancel->isHidden()) {
				_fieldBarCancel->show();
				updateControlsGeometry();
				update();
			}
		} else {
			_fieldBarCancel->hide();
		}
		_tabbedSelectorToggle->hide();
		_botKeyboardShow->hide();
		_botKeyboardHide->hide();
		_botCommandStart->hide();
		if (_tabbedPanel) {
			_tabbedPanel->hideFast();
		}
		if (_voiceRecordBar) {
			_voiceRecordBar->dismiss();
		}
		if (_composeSearch) {
			_composeSearch->hideAnimated();
		}
		if (_inlineResults) {
			_inlineResults->hideFast();
		}
		if (_sendRestriction) {
			_sendRestriction->show();
		}
		_kbScroll->hide();
		hidePreview();
		hideField();
	}
	//checkTabbedSelectorToggleTooltip();
	if (fieldVisibilityChanged) {
		updateControlsGeometry();
		update();
	}
	updateAiButtonVisibility();
	updateSendAsFileVisibility();
	updateExpandButtonVisibility();
	updateDiscardRichDraftVisibility();
	updateMouseTracking();
}

void HistoryWidget::showAboutTopPromotion() {
	Expects(_history != nullptr);
	Expects(_list != nullptr);

	if (!_history->useTopPromotion() || _history->topPromotionAboutShown()) {
		return;
	}
	_history->markTopPromotionAboutShown();
	const auto type = _history->topPromotionType();
	const auto custom = type.isEmpty()
		? QString()
		: Lang::GetNonDefaultValue(kPsaAboutPrefix + type.toUtf8());
	const auto text = type.isEmpty()
		? tr::lng_proxy_sponsor_about(tr::now, tr::rich)
		: custom.isEmpty()
		? tr::lng_about_psa_default(tr::now, tr::rich)
		: tr::rich(custom);
	showInfoTooltip(text, nullptr);
}

void HistoryWidget::updateMouseTracking() {
	const auto trackMouse = !_fieldBarCancel->isHidden();
	setMouseTracking(trackMouse);
}

void HistoryWidget::destroyUnreadBar() {
	if (_history) _history->destroyUnreadBar();
	if (_migrated) _migrated->destroyUnreadBar();
}

void HistoryWidget::destroyUnreadBarOnClose() {
	if (!_history || !_historyInited) {
		return;
	} else if (_scroll->scrollTop() >= _scroll->scrollTopMax()) {
		destroyUnreadBar();
		return;
	}
	const auto top = unreadBarTop();
	if (top && *top < _scroll->scrollTop()) {
		destroyUnreadBar();
		return;
	}
}

void HistoryWidget::newItemAdded(not_null<HistoryItem*> item) {
	if (_history != item->history()
		|| !_historyInited
		|| item->isScheduled()) {
		return;
	}
	if (item->isSponsored()) {
		if (const auto view = item->mainView()) {
			view->resizeGetHeight(width());
			updateHistoryGeometry(
				false,
				true,
				{ ScrollChangeNoJumpToBottom, 0 });
		}
		return;
	}

	// If we get here in non-resized state we can't rely on results of
	// markingMessagesRead() and mark chat as read.
	// If we receive N messages being not at bottom:
	// - on first message we set unreadcount += 1, firstUnreadMessage.
	// - on second we get wrong markingMessagesRead() and read both.
	session().data().sendHistoryChangeNotifications();

	if (item->isSending()) {
		synteticScrollToY(_scroll->scrollTopMax());
	} else if (_scroll->scrollTop() < _scroll->scrollTopMax()) {
		return;
	}
	if (item->showNotification()) {
		destroyUnreadBar();
		if (markingMessagesRead()) {
			if (_list && item->hasUnwatchedEffect()) {
				_list->startEffectOnRead(item);
			}
			if (item->isUnreadMention() && !item->isUnreadMedia()) {
				session().api().markContentsRead(item);
			}
			session().data().histories().readInboxOnNewMessage(item);

			// Also clear possible scheduled messages notifications.
			// Side-effect: Also clears all notifications from forum topics.
			Core::App().notifications().clearFromHistory(_history);
		}
	}
	const auto view = item->mainView();
	if (!view) {
		return;
	} else if (anim::Disabled()) {
		if (!On(PowerSaving::kChatBackground)) {
			// Strange case of disabled animations, but enabled bg rotation.
			if (item->out() || _history->peer->isSelf()) {
				_list->theme()->rotateComplexGradientBackground();
			}
		}
		return;
	}
	const auto streamed = item->history()->streamedDraftsIfExists();
	if (!streamed || !streamed->hasFor(item)) {
		_itemRevealPending.emplace(item);
	}
}

void HistoryWidget::maybeMarkReactionsRead(not_null<HistoryItem*> item) {
	if (!_historyInited || !_list) {
		return;
	}
	const auto view = item->mainView();
	const auto itemTop = _list->itemTop(view);
	if (itemTop <= 0 || !markingContentsRead()) {
		return;
	}
	const auto reactionCenter
		= view->reactionButtonParameters({}, {}).center.y();
	const auto visibleTop = _scroll->scrollTop();
	const auto visibleBottom = visibleTop + _scroll->height();
	if (itemTop + reactionCenter < visibleTop
		|| itemTop + view->height() > visibleBottom) {
		return;
	}
	session().api().markContentsRead(item);
}

bool HistoryWidget::handleDrawToReplyRequest(
		Data::DrawToReplyRequest request) {
	if (!_peer || request.messageId.peer != _peer->id) {
		return false;
	}
	auto image = HistoryView::ResolveDrawToReplyImage(
		&session().data(),
		request);
	if (image.isNull()) {
		return false;
	}
	const auto replyTo = request.messageId;
	HistoryView::OpenDrawToReplyEditor(
		controller(),
		std::move(image),
		crl::guard(this, [=](QImage &&result) {
			if (result.isNull()) {
				return;
			}
			if (replyTo) {
				replyToMessage({ .messageId = replyTo });
			}
			auto list = Storage::PrepareMediaFromImage(
				std::move(result),
				QByteArray(),
				st::sendMediaPreviewSize);
			confirmSendingFiles(std::move(list));
		}));
	return true;
}

void HistoryWidget::unreadCountUpdated() {
	if (_history->unreadMark() || (_migrated && _migrated->unreadMark())) {
		crl::on_main(this, [=, history = _history] {
			if (history == _history) {
				closeCurrent();
			}
		});
	} else {
		const auto hideCounter = _history->isForum()
			|| !_history->trackUnreadMessages();
		_cornerButtons.updateJumpDownVisibility(hideCounter
			? 0
			: _history->amMonoforumAdmin()
			? _history->chatListUnreadState().messages
			: _history->chatListBadgesState().unreadCounter);
	}
}

void HistoryWidget::closeCurrent() {
	const auto id = controller()->windowId();
	const auto chat = id.chat();
	if (chat && (chat == _history || chat == _migrated)) {
		controller()->window().close();
	} else if (id.hasChatsList()
		|| !controller()->content()->stackIsEmpty()) {
		controller()->showBackFromStack();
	} else {
		controller()->showByInitialId();
	}
}

void HistoryWidget::messagesFailed(const MTP::Error &error, int requestId) {
	if (error.type() == u"CHANNEL_PRIVATE"_q
		&& _peer->isChannel()
		&& _peer->asChannel()->invitePeekExpires()) {
		_peer->asChannel()->privateErrorReceived();
	} else if (error.type() == u"CHANNEL_PRIVATE"_q
		|| error.type() == u"CHANNEL_PUBLIC_GROUP_NA"_q
		|| error.type() == u"USER_BANNED_IN_CHANNEL"_q) {
		auto was = _peer;
		auto hiddenList = QPointer<HistoryInner>();
		if (requestId && _delayedShowAtRequest == requestId) {
			_delayedShowAtRequest = 0;
			if (_list && _list->isHidden()) {
				hiddenList = _list;
			}
		}
		closeCurrent();
		if (hiddenList) {
			crl::on_main(hiddenList, [=] {
				if (_list == hiddenList) {
					resumeListReveal();
				}
			});
		}
		const auto wasAccount = not_null(&was->account());
		if (const auto primary = Core::App().windowFor(wasAccount)) {
			primary->showToast(was->isMegagroup()
				? tr::lng_group_not_accessible(tr::now)
				: tr::lng_channel_not_accessible(tr::now));
		}
		return;
	}

	LOG(("RPC Error: %1 %2: %3").arg(
		QString::number(error.code()),
		error.type(),
		error.description()));

	if (_preloadRequest == requestId) {
		_preloadRequest = 0;
	} else if (_preloadDownRequest == requestId) {
		_preloadDownRequest = 0;
	} else if (_firstLoadRequest == requestId) {
		_firstLoadRequest = 0;
		closeCurrent();
	} else if (_delayedShowAtRequest == requestId) {
		_delayedShowAtRequest = 0;
		resumeListReveal();
	}
}

void HistoryWidget::messagesReceived(
		not_null<PeerData*> peer,
		const MTPmessages_Messages &messages,
		int requestId) {
	Expects(_history != nullptr);

	const auto toMigrated = (peer == _peer->migrateFrom());
	if (peer != _peer && !toMigrated) {
		if (_preloadRequest == requestId) {
			_preloadRequest = 0;
		} else if (_preloadDownRequest == requestId) {
			_preloadDownRequest = 0;
		} else if (_firstLoadRequest == requestId) {
			_firstLoadRequest = 0;
		} else if (_delayedShowAtRequest == requestId) {
			_delayedShowAtRequest = 0;
			resumeListReveal();
		}
		return;
	}

	auto count = 0;
	const QVector<MTPMessage> emptyList, *histList = &emptyList;
	switch (messages.type()) {
	case mtpc_messages_messages: {
		auto &d(messages.c_messages_messages());
		_history->owner().processUsers(d.vusers());
		_history->owner().processChats(d.vchats());
		peer->processTopics(d.vtopics());
		histList = &d.vmessages().v;
		count = histList->size();
	} break;
	case mtpc_messages_messagesSlice: {
		auto &d(messages.c_messages_messagesSlice());
		_history->owner().processUsers(d.vusers());
		_history->owner().processChats(d.vchats());
		peer->processTopics(d.vtopics());
		histList = &d.vmessages().v;
		count = d.vcount().v;
	} break;
	case mtpc_messages_channelMessages: {
		auto &d(messages.c_messages_channelMessages());
		_history->owner().processUsers(d.vusers());
		_history->owner().processChats(d.vchats());
		if (const auto channel = peer->asChannel()) {
			channel->ptsReceived(d.vpts().v);
		} else {
			LOG(("API Error: received messages.channelMessages when "
				"no channel was passed! (HistoryWidget::messagesReceived)"));
		}
		peer->processTopics(d.vtopics());
		histList = &d.vmessages().v;
		count = d.vcount().v;
	} break;
	case mtpc_messages_messagesNotModified: {
		LOG(("API Error: received messages.messagesNotModified! "
			"(HistoryWidget::messagesReceived)"));
	} break;
	}

	if (_preloadRequest == requestId) {
		addMessagesToFront(peer, *histList);
		_preloadRequest = 0;
		preloadHistoryIfNeeded();
	} else if (_preloadDownRequest == requestId) {
		addMessagesToBack(peer, *histList);
		_preloadDownRequest = 0;
		preloadHistoryIfNeeded();
		if (_history->loadedAtBottom()) {
			checkActivation();
		}
	} else if (_firstLoadRequest == requestId) {
		if (toMigrated) {
			_history->clear(History::ClearType::Unload);
		} else if (_migrated) {
			_migrated->clear(History::ClearType::Unload);
		}
		addMessagesToFront(peer, *histList);
		_firstLoadRequest = 0;
		if (_firstLoadFromTheStart && !toMigrated) {
			_history->markLoadedAtTop();
		}
		if (_history->loadedAtTop() && _history->isEmpty() && count > 0) {
			firstLoadMessages();
			return;
		}

		historyLoaded();
		injectSponsoredMessages();
	} else if (_delayedShowAtRequest == requestId) {
		if (toMigrated) {
			_history->clear(History::ClearType::Unload);
		} else if (_migrated) {
			_migrated->clear(History::ClearType::Unload);
		}

		clearAllLoadRequests();
		_firstLoadRequest = -1; // hack - don't updateListSize yet
		_history->getReadyFor(_delayedShowAtMsgId);
		if (_history->isEmpty()) {
			addMessagesToFront(peer, *histList);
			if (_firstLoadFromTheStart && !toMigrated) {
				_history->markLoadedAtTop();
			}
		}
		_firstLoadRequest = 0;

		if (_history->loadedAtTop()
			&& _history->isEmpty()
			&& count > 0) {
			firstLoadMessages();
			return;
		}
		const auto skipId = (_migrated && _delayedShowAtMsgId < 0)
			? FullMsgId(_migrated->peer->id, -_delayedShowAtMsgId)
			: (_delayedShowAtMsgId > 0)
			? FullMsgId(_history->peer->id, _delayedShowAtMsgId)
			: FullMsgId();
		if (skipId) {
			_cornerButtons.skipReplyReturn(skipId);
		}

		_delayedShowAtRequest = 0;
		setMsgId(_delayedShowAtMsgId, _delayedShowAtMsgParams);
		historyLoaded();
	}
	if (session().supportMode()) {
		crl::on_main(this, [=] { checkSupportPreload(); });
	}
}

void HistoryWidget::historyLoaded() {
	_historyInited = false;
	doneShow();
}

bool HistoryWidget::clearMaybeSendStart() {
	if (!_showAndMaybeSendStart || !_history) {
		return false;
	} else if (!_history->peer->isFullLoaded()) {
		_history->peer->updateFull();
		return false;
	}
	_showAndMaybeSendStart = false;
	if (const auto user = _history ? _history->peer->asUser() : nullptr) {
		if (user->blockStatus() == PeerData::BlockStatus::NotBlocked) {
			if (const auto info = user->botInfo.get()) {
				if (!info->startToken.isEmpty()) {
					return true;
				}
			}
		}
	}
	return false;
}

void HistoryWidget::windowShown() {
	updateControlsGeometry();
}

bool HistoryWidget::markingMessagesRead() const {
	return markingContentsRead() && !session().supportMode();
}

bool HistoryWidget::markingContentsRead() const {
	return historyShown() && controller()->widget()->markingAsRead();
}

bool HistoryWidget::countingReads() const {
	return historyShown() && controller()->widget()->countingReads();
}

bool HistoryWidget::historyShown() const {
	return _history
		&& _list
		&& _historyInited
		&& !_firstLoadRequest
		&& !_delayedShowAtRequest
		&& !_showAnimation;
}

void HistoryWidget::checkActivation() {
	if (_list) {
		_list->checkActivation();
	}
}

void HistoryWidget::firstLoadMessages() {
	if (!_history || _firstLoadRequest) {
		return;
	}

	auto from = _history;
	auto offsetId = MsgId();
	auto offset = 0;
	auto loadCount = kMessagesPerPage;
	_firstLoadFromTheStart = false;
	if (_showAtMsgId == ShowAtUnreadMsgId) {
		if (const auto around = _migrated ? _migrated->loadAroundId() : 0) {
			_history->getReadyFor(_showAtMsgId);
			from = _migrated;
			offset = -loadCount / 2;
			offsetId = around;
		} else if (const auto around = _history->loadAroundId()) {
			_history->getReadyFor(_showAtMsgId);
			offset = -loadCount / 2;
			offsetId = around;
			_firstLoadFromTheStart = (around == 1);
		} else {
			_history->getReadyFor(ShowAtTheEndMsgId);
		}
	} else if (_showAtMsgId == ShowAtTheEndMsgId) {
		_history->getReadyFor(_showAtMsgId);
		loadCount = kMessagesPerPageFirst;
	} else if (_showAtMsgId > 0) {
		_history->getReadyFor(_showAtMsgId);
		offset = -loadCount / 2;
		offsetId = _showAtMsgId;
	} else if (_showAtMsgId < 0 && _history->peer->isChannel()) {
		if (_showAtMsgId < 0 && -_showAtMsgId < ServerMaxMsgId && _migrated) {
			_history->getReadyFor(_showAtMsgId);
			from = _migrated;
			offset = -loadCount / 2;
			offsetId = -_showAtMsgId;
		} else if (_showAtMsgId == SwitchAtTopMsgId) {
			_history->getReadyFor(_showAtMsgId);
		}
	}

	const auto offsetDate = 0;
	const auto maxId = 0;
	const auto minId = 0;
	const auto historyHash = uint64(0);

	const auto history = from;
	const auto type = Data::Histories::RequestType::History;
	auto &histories = history->owner().histories();
	_firstLoadRequest = histories.sendRequest(history, type, [=](
			Fn<void()> finish) {
		return history->session().api().request(MTPmessages_GetHistory(
			history->peer->input(),
			MTP_int(offsetId),
			MTP_int(offsetDate),
			MTP_int(offset),
			MTP_int(loadCount),
			MTP_int(maxId),
			MTP_int(minId),
			MTP_long(historyHash)
		)).done([=](const MTPmessages_Messages &result) {
			messagesReceived(history->peer, result, _firstLoadRequest);
			finish();
		}).fail([=](const MTP::Error &error) {
			messagesFailed(error, _firstLoadRequest);
			finish();
		}).send();
	});
}

void HistoryWidget::loadMessages() {
	if (!_history || _preloadRequest) {
		return;
	}

	if (_history->isEmpty() && _migrated && _migrated->isEmpty()) {
		return firstLoadMessages();
	}

	auto loadMigrated = _migrated
		&& (_history->isEmpty()
			|| _history->loadedAtTop()
			|| (!_migrated->isEmpty() && !_migrated->loadedAtBottom()));
	const auto from = loadMigrated ? _migrated : _history;
	if (from->loadedAtTop()) {
		return;
	}

	const auto offsetId = from->minMsgId();
	const auto addOffset = 0;
	const auto loadCount = offsetId
		? kMessagesPerPage
		: kMessagesPerPageFirst;
	const auto offsetDate = 0;
	const auto maxId = 0;
	const auto minId = 0;
	const auto historyHash = uint64(0);

	DEBUG_LOG(("JumpToEnd(%1, %2, %3): Loading up before %4."
		).arg(_history->peer->name()
		).arg(_history->inboxReadTillId().bare
		).arg(Logs::b(_history->loadedAtBottom())
		).arg(offsetId.bare));

	const auto history = from;
	const auto type = Data::Histories::RequestType::History;
	auto &histories = history->owner().histories();
	_preloadRequest = histories.sendRequest(history, type, [=](
			Fn<void()> finish) {
		return history->session().api().request(MTPmessages_GetHistory(
			history->peer->input(),
			MTP_int(offsetId),
			MTP_int(offsetDate),
			MTP_int(addOffset),
			MTP_int(loadCount),
			MTP_int(maxId),
			MTP_int(minId),
			MTP_long(historyHash)
		)).done([=](const MTPmessages_Messages &result) {
			messagesReceived(history->peer, result, _preloadRequest);
			finish();
		}).fail([=](const MTP::Error &error) {
			messagesFailed(error, _preloadRequest);
			finish();
		}).send();
	});
}

bool HistoryWidget::historyLoadedAtTop() const {
	if (!_history) {
		return true;
	} else if (_firstLoadRequest) {
		return false;
	}
	const auto loadMigrated = _migrated
		&& (_history->isEmpty()
			|| _history->loadedAtTop()
			|| (!_migrated->isEmpty() && !_migrated->loadedAtBottom()));
	const auto from = loadMigrated ? _migrated : _history;
	return from->loadedAtTop();
}

bool HistoryWidget::historyLoadedAtBottom() const {
	// While the first load request is pending the (visible) scroll area
	// shows a blank list, but getReadyFor() may have already marked the
	// history as loaded at bottom before any server page arrived. Report
	// unloaded edges for that interval: it keeps the elastic overscroll
	// (and the pull-to-next-channel gesture riding on it) away from the
	// blank list until the requested messages are actually shown.
	if (!_history) {
		return true;
	} else if (_firstLoadRequest) {
		return false;
	}
	const auto loadMigrated = _migrated
		&& !(_migrated->isEmpty()
			|| _migrated->loadedAtBottom()
			|| (!_history->isEmpty() && !_history->loadedAtTop()));
	const auto from = loadMigrated ? _migrated : _history;
	return from->loadedAtBottom();
}

void HistoryWidget::loadMessagesDown() {
	if (!_history || _preloadDownRequest) {
		return;
	}

	if (_history->isEmpty() && _migrated && _migrated->isEmpty()) {
		return firstLoadMessages();
	}

	const auto loadMigrated = _migrated
		&& !(_migrated->isEmpty()
			|| _migrated->loadedAtBottom()
			|| (!_history->isEmpty() && !_history->loadedAtTop()));
	const auto from = loadMigrated ? _migrated : _history;
	if (from->loadedAtBottom()) {
		if (_sponsoredMessagesStateKnown) {
			session().sponsoredMessages().request(_history, nullptr);
		}
		return;
	}

	const auto loadCount = kMessagesPerPage;
	auto addOffset = -loadCount;
	auto offsetId = from->maxMsgId();
	if (!offsetId) {
		if (loadMigrated || !_migrated) {
			return;
		}
		++offsetId;
		++addOffset;
	}
	const auto offsetDate = 0;
	const auto maxId = 0;
	const auto minId = 0;
	const auto historyHash = uint64(0);

	DEBUG_LOG(("JumpToEnd(%1, %2, %3): Loading down after %4."
		).arg(_history->peer->name()
		).arg(_history->inboxReadTillId().bare
		).arg(Logs::b(_history->loadedAtBottom())
		).arg(offsetId.bare));

	const auto history = from;
	const auto type = Data::Histories::RequestType::History;
	auto &histories = history->owner().histories();
	_preloadDownRequest = histories.sendRequest(history, type, [=](
			Fn<void()> finish) {
		return history->session().api().request(MTPmessages_GetHistory(
			history->peer->input(),
			MTP_int(offsetId + 1),
			MTP_int(offsetDate),
			MTP_int(addOffset),
			MTP_int(loadCount),
			MTP_int(maxId),
			MTP_int(minId),
			MTP_long(historyHash)
		)).done([=](const MTPmessages_Messages &result) {
			messagesReceived(history->peer, result, _preloadDownRequest);
			finish();
		}).fail([=](const MTP::Error &error) {
			messagesFailed(error, _preloadDownRequest);
			finish();
		}).send();
	});
}

void HistoryWidget::delayedShowAt(
		MsgId showAtMsgId,
		const Window::SectionShow &params) {
	if (!_history) {
		return;
	}
	_delayedShowAtMsgParams = params;
	if (_delayedShowAtRequest && _delayedShowAtMsgId == showAtMsgId) {
		return;
	}

	clearAllLoadRequests();
	_delayedShowAtMsgId = showAtMsgId;

	DEBUG_LOG(("JumpToEnd(%1, %2, %3): Loading delayed around %4."
		).arg(_history->peer->name()
		).arg(_history->inboxReadTillId().bare
		).arg(Logs::b(_history->loadedAtBottom())
		).arg(showAtMsgId.bare));

	auto from = _history;
	auto offsetId = MsgId();
	auto offset = 0;
	auto loadCount = kMessagesPerPage;
	_firstLoadFromTheStart = false;
	if (_delayedShowAtMsgId == ShowAtUnreadMsgId) {
		if (const auto around = _migrated ? _migrated->loadAroundId() : 0) {
			from = _migrated;
			offset = -loadCount / 2;
			offsetId = around;
		} else if (const auto around = _history->loadAroundId()) {
			offset = -loadCount / 2;
			offsetId = around;
			_firstLoadFromTheStart = (around == 1);
		} else {
			loadCount = kMessagesPerPageFirst;
		}
	} else if (_delayedShowAtMsgId == ShowAtTheEndMsgId) {
		loadCount = kMessagesPerPageFirst;
	} else if (_delayedShowAtMsgId > 0) {
		offset = -loadCount / 2;
		offsetId = _delayedShowAtMsgId;
	} else if (_delayedShowAtMsgId < 0 && _history->peer->isChannel()) {
		if ((_delayedShowAtMsgId < 0)
			&& (-_delayedShowAtMsgId < ServerMaxMsgId)
			&& _migrated) {
			from = _migrated;
			offset = -loadCount / 2;
			offsetId = -_delayedShowAtMsgId;
		}
	}
	const auto offsetDate = 0;
	const auto maxId = 0;
	const auto minId = 0;
	const auto historyHash = uint64(0);

	const auto history = from;
	const auto type = Data::Histories::RequestType::History;
	auto &histories = history->owner().histories();
	_delayedShowAtRequest = histories.sendRequest(history, type, [=](
			Fn<void()> finish) {
		return history->session().api().request(MTPmessages_GetHistory(
			history->peer->input(),
			MTP_int(offsetId),
			MTP_int(offsetDate),
			MTP_int(offset),
			MTP_int(loadCount),
			MTP_int(maxId),
			MTP_int(minId),
			MTP_long(historyHash)
		)).done([=](const MTPmessages_Messages &result) {
			messagesReceived(history->peer, result, _delayedShowAtRequest);
			finish();
		}).fail([=](const MTP::Error &error) {
			messagesFailed(error, _delayedShowAtRequest);
			finish();
		}).send();
	});
}

void HistoryWidget::handleScroll() {
	if (!_itemsRevealHeight) {
		preloadHistoryIfNeeded();
	}
	visibleAreaUpdated();
	if (!_itemsRevealHeight) {
		updatePinnedViewer();
	}
	const auto now = crl::now();
	if (!_synteticScrollEvent) {
		_lastUserScrolled = now;
	}
	const auto scrollTop = _scroll->scrollTop();
	if (scrollTop != _lastScrollTop) {
		if (!_synteticScrollEvent) {
			checkLastPinnedClickedIdReset(_lastScrollTop, scrollTop);
		}
		_lastScrolled = now;
		_lastScrollTop = scrollTop;
	}
}

bool HistoryWidget::isItemCompletelyHidden(HistoryItem *item) const {
	const auto view = item ? item->mainView() : nullptr;
	if (!view) {
		return true;
	}
	const auto top = _list ? _list->itemTop(item) : -2;
	if (top < 0) {
		return true;
	}

	const auto bottom = top + view->height();
	const auto scrollTop = _scroll->scrollTop();
	const auto scrollBottom = scrollTop + _scroll->height();
	return (top >= scrollBottom || bottom <= scrollTop);
}

void HistoryWidget::visibleAreaUpdated() {
	if (_list
		&& !_list->isHidden()
		&& !_firstLoadRequest
		&& !_scroll->isHidden()) {
		const auto scrollTop = _scroll->scrollTop();
		const auto scrollBottom = scrollTop + _scroll->height();
		_list->visibleAreaUpdated(scrollTop, scrollBottom);
		controller()->floatPlayerAreaUpdated();
		session().data().itemVisibilitiesUpdated();
	}
}

void HistoryWidget::preloadHistoryIfNeeded() {
	if (_firstLoadRequest
		|| _delayedShowAtRequest
		|| _scroll->isHidden()
		|| !_peer
		|| !_historyInited) {
		return;
	}

	_cornerButtons.updateJumpDownVisibility();
	_cornerButtons.updateUnreadThingsVisibility();
	if (!_scrollToAnimation.animating()) {
		preloadHistoryByScroll();
		checkReplyReturns();
	}
	const auto hasNonEmpty = _history->findFirstNonEmpty();
	const auto readyForBotStart = hasNonEmpty
		|| (_history->loadedAtTop() && _history->loadedAtBottom());
	if (readyForBotStart && clearMaybeSendStart() && hasNonEmpty) {
		sendBotStartCommand();
	}
}

void HistoryWidget::preloadHistoryByScroll() {
	if (_firstLoadRequest
		|| _delayedShowAtRequest
		|| _scroll->isHidden()
		|| !_peer
		|| !_historyInited) {
		return;
	}

	auto scrollTop = _scroll->scrollTop();
	auto scrollTopMax = _scroll->scrollTopMax();
	auto scrollHeight = _scroll->height();
	if (scrollTop + kPreloadHeightsCount * scrollHeight >= scrollTopMax) {
		loadMessagesDown();
	}
	if (scrollTop <= kPreloadHeightsCount * scrollHeight) {
		loadMessages();
	}
	if (session().supportMode()) {
		crl::on_main(this, [=] { checkSupportPreload(); });
	}
}

void HistoryWidget::checkSupportPreload(bool force) {
	if (!_history
		|| _firstLoadRequest
		|| _preloadRequest
		|| _preloadDownRequest
		|| (_supportPreloadRequest && !force)
		|| controller()->activeChatEntryCurrent().key.history() != _history) {
		return;
	}

	const auto setting = session().settings().supportSwitch();
	const auto command = Support::GetSwitchCommand(setting);
	const auto descriptor = !command
		? Dialogs::RowDescriptor()
		: (*command == Shortcuts::Command::ChatNext)
		? controller()->resolveChatNext()
		: controller()->resolveChatPrevious();
	auto history = descriptor.key.history();
	if (!history || _supportPreloadHistory == history) {
		return;
	}
	clearSupportPreloadRequest();
	_supportPreloadHistory = history;
	_supportPreloadRequest = Support::SendPreloadRequest(history, [=] {
		_supportPreloadRequest = 0;
		_supportPreloadHistory = nullptr;
		crl::on_main(this, [=] { checkSupportPreload(); });
	});
}

void HistoryWidget::checkReplyReturns() {
	if (_firstLoadRequest
		|| _scroll->isHidden()
		|| !_peer
		|| !_historyInited) {
		return;
	}
	auto scrollTop = _scroll->scrollTop();
	auto scrollTopMax = _scroll->scrollTopMax();
	auto scrollHeight = _scroll->height();
	while (const auto replyReturn = _cornerButtons.replyReturn()) {
		auto below = !replyReturn->mainView()
			&& (replyReturn->history() == _history)
			&& !_history->isEmpty()
			&& (replyReturn->id
				< _history->blocks.back()->messages.back()->data()->id);
		if (!below) {
			below = !replyReturn->mainView()
				&& (replyReturn->history() == _migrated)
				&& !_history->isEmpty();
		}
		if (!below) {
			below = !replyReturn->mainView()
				&& _migrated
				&& (replyReturn->history() == _migrated)
				&& !_migrated->isEmpty()
				&& (replyReturn->id
					< _migrated->blocks.back()->messages.back()->data()->id);
		}
		if (!below && replyReturn->mainView()) {
			below = (scrollTop >= scrollTopMax)
				|| (_list->itemTop(replyReturn)
					< scrollTop + scrollHeight / 2);
		}
		if (below) {
			_cornerButtons.calculateNextReplyReturn();
		} else {
			break;
		}
	}
}

void HistoryWidget::cancelInlineBot() {
	const auto &textWithTags = _field->getTextWithTags();
	if (textWithTags.text.size() > _inlineBotUsername.size() + 2) {
		setFieldText(
			{ '@' + _inlineBotUsername + ' ', TextWithTags::Tags() },
			TextUpdateEvent::SaveDraft,
			Ui::InputField::HistoryAction::NewEntry);
	} else {
		clearFieldText(
			TextUpdateEvent::SaveDraft,
			Ui::InputField::HistoryAction::NewEntry);
	}
}

void HistoryWidget::windowIsVisibleChanged() {
	InvokeQueued(this, [=] {
		preloadHistoryIfNeeded();
	});
}

TextWithEntities HistoryWidget::prepareTextForEditMsg() const {
	const auto original = (_editMsgId && _replyEditMsg)
		? QStringView(_replyEditMsg->originalText().text)
		: QStringView();
	const auto textWithTags = _field->getTextWithAppliedMarkdown(original);
	const auto prepareFlags = Ui::ItemTextOptions(
		_history,
		session().user()).flags;
	auto left = TextWithEntities {
		textWithTags.text,
		TextUtilities::ConvertTextTagsToEntities(textWithTags.tags) };
	TextUtilities::PrepareForSending(left, prepareFlags);
	return left;
}

void HistoryWidget::setupSendMenu(
		not_null<Ui::RpWidget*> button,
		Fn<void(SendMenu::Action, SendMenu::Details)> action) {
	using namespace SendMenu;
	SetupMenuAndShortcuts(
		button,
		controller()->uiShow(),
		[=] {
			auto result = sendButtonMenuDetails();
			if ((button == _send.get())
				&& (result.type != SendMenu::Type::Disabled)) {
				result.aiCompose = _aiRewrite->menuState();
			}
			return result;
		},
		[=](Action value, Details details) {
			if (value.type == ActionType::CaptionUp
				|| value.type == ActionType::CaptionDown
				|| value.type == ActionType::SpoilerOn
				|| value.type == ActionType::SpoilerOff
				|| value.type == ActionType::EditCover
				|| value.type == ActionType::RemoveCover) {
				_mediaEditManager.apply(value, controller()->uiShow());
			} else if (!_aiRewrite->handleMenuAction(
					value,
					details,
					this,
					[=] { showAiComposeBox(); })) {
				action(value, details);
			}
		});
}

void HistoryWidget::showAiComposeBox() {
	const auto text = prepareTextForEditMsg();
	if (text.text.isEmpty()) {
		return;
	}
	auto send = Fn<void(TextWithEntities &&, Api::SendOptions, Fn<void()>)>(
		nullptr);
	auto setupMenu = Fn<void(
		not_null<Ui::RpWidget*>,
		Fn<void(Api::SendOptions)>)>(nullptr);
	if (_list && canSendAiComposeDirect()) {
		send = crl::guard(_list, [=](
				TextWithEntities result,
				Api::SendOptions options,
				Fn<void()> done) {
			sendWithTextOverride(std::move(result), options, std::move(done));
		});
		setupMenu = crl::guard(_list, [=](
				not_null<Ui::RpWidget*> button,
				Fn<void(Api::SendOptions)> sendCallback) {
			setupSendMenu(
				button,
				SendMenu::DefaultCallback(
					controller()->uiShow(),
					sendCallback));
		});
	}
	HistoryView::Controls::ShowComposeAiBox(controller()->uiShow(), {
		.session = &session(),
		.text = text,
		.chatStyle = _fieldChatStyle,
		.apply = crl::guard(this, [=](const TextWithEntities &result) {
			_aiRewrite->applyFromEditor(result);
		}),
		.send = std::move(send),
		.setupMenu = std::move(setupMenu),
		.chatStylePeer = _peer,
	});
}

void HistoryWidget::triggerAiApplyInPlace() {
	Api::TriggerAiApplyInPlace(
		&session(),
		controller()->uiShow(),
		this,
		_field,
		prepareTextForEditMsg(),
		crl::guard(this, [=](TextWithTags textWithTags, int cursor) {
			setFieldText(
				textWithTags,
				TextUpdateEvent::SaveDraft,
				Ui::InputField::HistoryAction::NewEntry);
			_field->setCursorPosition(cursor);
		}));
}

void HistoryWidget::saveEditMessage(Api::SendOptions options) {
	Expects(_history != nullptr);

	if (_saveEditMsgRequestId) {
		return;
	} else if (_mediaEditManager.videoCoverUploading()) {
		return;
	}

	const auto item = session().data().message(_history->peer, _editMsgId);
	if (!item) {
		cancelEdit();
		return;
	}
	const auto webPageDraft = _preview->draft();
	const auto sending = prepareTextForEditMsg();

	const auto hasMediaWithCaption = item
		&& item->media()
		&& item->media()->allowsEditCaption();
	if (sending.text.isEmpty()
		&& (webPageDraft.removed
			|| webPageDraft.url.isEmpty()
			|| !webPageDraft.manual)
		&& !hasMediaWithCaption) {
		if (item->computeSuggestionActions() == SuggestionActions::None) {
			controller()->show(Box<DeleteMessagesBox>(item));
		}
		return;
	} else {
		const auto limits = Data::PremiumLimits(&session());
		const auto maxTextSize = hasMediaWithCaption
			? limits.captionLengthCurrent()
			: limits.messageLengthCurrent();
		const auto remove = _fieldCharsCountManager.count() - maxTextSize;
		if (remove > 0) {
			controller()->showToast(
				tr::lng_edit_limit_reached(tr::now, lt_count, remove));
#ifndef _DEBUG
			return;
#else
			if (!base::IsCtrlPressed()) {
				return;
			}
#endif
		}
	}

	const auto weak = base::make_weak(this);
	const auto history = _history;
	const auto editingId = item->fullId();
	const auto submitted = _field->getLastText();
	const auto finishSave = [=](mtpRequestId requestId) {
		if (requestId != _saveEditMsgRequestId) {
			return false;
		}
		_saveEditMsgRequestId = 0;
		return (_history == history)
			&& (_editMsgId == editingId.msg)
			&& (_field->getLastText() == submitted);
	};

	const auto done = [=](mtpRequestId requestId) {
		if (!weak || _history != history) {
			const auto draft = history->localEditDraft({}, {});
			if (draft
				&& draft->reply.messageId == editingId
				&& draft->textWithTags.text == submitted) {
				history->clearLocalEditDraft(MsgId(), PeerId());
				history->session().local().writeDrafts(history);
			}
		} else if (finishSave(requestId)) {
			cancelEdit();
		}
	};

	const auto fail = [=](const QString &error, mtpRequestId requestId) {
		if (const auto editDraft = history->localEditDraft({}, {})) {
			if (editDraft->saveRequestId == requestId) {
				editDraft->saveRequestId = 0;
			}
		}
		crl::guard(weak, [=] {
			const auto current = finishSave(requestId);
			if (error == Api::kAlbumOrderFailed) {
				controller()->showToast(
					tr::lng_unconfirmed_auth_review_failed(tr::now));
			} else if (ranges::contains(
					Api::kDefaultEditMessagesErrors,
					error)) {
				controller()->showToast(tr::lng_edit_error(tr::now));
			} else if (error == u"MESSAGE_NOT_MODIFIED"_q) {
				if (current) {
					cancelEdit();
				}
			} else if (error == u"MESSAGE_EMPTY"_q) {
				_field->selectAll();
				setInnerFocus();
			} else {
				controller()->showToast(tr::lng_edit_error(tr::now));
			}
			update();
		})();
	};

	options.invertCaption = _mediaEditManager.invertCaption();
	options.suggest = suggestOptions(true);

	if (item->computeSuggestionActions()
		== SuggestionActions::AcceptAndDecline) {
		if (!options.suggest) {
			return;
		}
		const auto withPaymentApproved = [=](int approved) {
			auto copy = options;
			copy.starsApproved = approved;
			saveEditMessage(copy);
		};
		const auto messagesCount = hasMediaWithCaption
			? 1
			: (1 + int(_forwardPanel->items().size()));
		const auto checked = checkSendPayment(
			messagesCount,
			options,
			crl::guard(_suggestOptions.get(), withPaymentApproved));
		if (!checked) {
			return;
		}
	}

	_saveEditMsgRequestId = Api::EditTextMessage(
		item,
		sending,
		webPageDraft,
		options,
		done,
		fail,
		_mediaEditManager.mediaEdit());
}

void HistoryWidget::hideChildWidgets() {
	if (Ui::InFocusChain(this)) {
		// Removing focus from list clears selected and updates top bar.
		setFocus();
	}
	if (_tabbedPanel) {
		_tabbedPanel->hideFast();
	}
	if (_sponsoredMessageBar) {
		_sponsoredMessageBar->toggle(false, anim::type::instant);
	}
	_topBars->hide();
	if (_subsectionTabs) {
		_subsectionTabs->hide();
	}
	if (_voiceRecordBar) {
		_voiceRecordBar->dismiss();
	}
	if (_composeSearch) {
		_composeSearch->hideAnimated();
	}
	if (_chooseTheme) {
		_chooseTheme->hide();
	}
	_richDraftPreview->hide();
	if (_paysStatus) {
		_paysStatus->hide();
	}
	if (_contactStatus) {
		_contactStatus->hide();
	}
	if (_businessBotStatus) {
		_businessBotStatus->hide();
	}
	hideChildren();
}

void HistoryWidget::hideSelectorControlsAnimated() {
	if (_autocomplete) {
		_autocomplete->hideAnimated();
	}
	if (_supportAutocomplete) {
		_supportAutocomplete->hide();
	}
	if (_tabbedPanel) {
		_tabbedPanel->hideAnimated(TabbedPanel::HideOption::IgnoreShow);
	}
	if (_inlineResults) {
		_inlineResults->hideAnimated();
	}
}

Api::SendAction HistoryWidget::prepareSendAction(
		Api::SendOptions options,
		std::optional<FullReplyTo> reply) {
	auto result = Api::SendAction(_history, options);
	result.replyTo = reply ? std::move(*reply) : replyTo();

	if (const auto forum = _history->asForum()) {
		if (forum->bot() && Data::IsBotUserCreatesTopics(_history->peer)) {
			const auto readyRootId = [&]() -> MsgId {
				const auto id = result.replyTo.messageId;
				if (id.peer == _history->peer->id) {
					if (const auto item = session().data().message(id)) {
						return item->topicRootId();
					}
				}
				return {};
			}();
			if (readyRootId) {
				result.replyTo.topicRootId = readyRootId;
			} else {
				const auto existing = _creatingBotTopic.get();
				const auto topic = existing
					? existing
					: forum->reserveNewBotTopic();
				const auto rootId = topic->rootId();
				if (!existing) {
					_creatingBotTopic = topic;
					auto draft = _history->forwardDraft(MsgId(0), PeerId());
					if (!draft.ids.empty()) {
						_history->setForwardDraft(MsgId(0), PeerId(), {});
						_history->setForwardDraft(
							rootId,
							PeerId(),
							std::move(draft));
					}
				}
				if (!result.replyTo.messageId) {
					result.replyTo.messageId = FullMsgId(
						_history->peer->id,
						rootId);
				}
				result.replyTo.topicRootId = rootId;
			}
		}
	}

	result.options.suggest = reply ? options.suggest : suggestOptions();
	result.options.sendAs = _sendAs
		? _history->session().sendAsPeers().resolveChosen(
			_history->peer).get()
		: nullptr;
	result.clearDraft = !isComposeBoxOpen();
	return result;
}

void HistoryWidget::sendVoice(
		const VoiceToSend &data,
		std::optional<Api::SendAction> directRetry) {
	if (!canWriteMessage(directRetry.has_value())
		|| data.bytes.isEmpty()
		|| !_history) {
		return;
	} else if (data.outdated && data.outdated()) {
		if (_draftHeldByRecording) {
			applyDraft();
		}
		return;
	}

	auto action = directRetry
		? *directRetry
		: prepareSendAction(data.options);
	if (directRetry && !CanSendVoiceTo(action, data.video)) {
		return;
	}
	const auto ephemeralReply = session().ephemeralMessages()
		.isEphemeralBotReply(action.replyTo.messageId);
	if (ephemeralReply) {
		_sendPayment.clearRetry();
	} else {
		const auto reply = data.preview.null()
			? action.replyTo
			: replyTo();
		const auto withPaymentApproved = [=](int approved) {
			if (!CanRetryPaidMedia(
					&session(),
					reply,
					data.preview.null() ? reply : replyTo())) {
				if (_draftHeldByRecording) {
					applyDraft();
				}
				return;
			}
			auto copy = data;
			copy.options.starsApproved = approved;
			if (!copy.preview.null()) {
				sendVoice(copy);
				return;
			}
			auto retry = action;
			retry.options.starsApproved = approved;
			sendVoice(copy, retry);
		};
		const auto checked = checkSendPayment(
			1,
			action.options,
			crl::guard(_list, withPaymentApproved),
			PrepareDisplacedVoiceSend(
				&_sendPayment,
				controller()->uiShow(),
				data,
				action,
				1));
		if (!checked) {
			return;
		}
	}

	session().api().sendVoiceMessage(
		data.bytes,
		data.waveform,
		data.duration,
		data.video,
		data.videoSource,
		data.transcription,
		action);
	if (data.clearVoiceDraft) {
		data.clearVoiceDraft();
	}
	_voiceRecordBar->clearListenState(data.preview);
	if (_draftHeldByRecording && !isSearching()) {
		applyDraft();
	}
	if (action.options.suggest == suggestOptions() && cancelSuggestPost()) {
		saveCloudDraft();
	}
}

void HistoryWidget::send(Api::SendOptions options, bool withAiStyle) {
	if (!_history || (withAiStyle && _aiRewrite->cancelActive())) {
		return;
	} else if (_editMsgId) {
		saveEditMessage({});
		return;
	} else if (const auto page = shownRichMessage()) {
		sendRichDraft(page, options);
		return;
	}
	if (!options.scheduled) {
		auto action = Api::SendAction(_history, options);
		action.replyTo = replyTo();
		auto message = Api::MessageToSend(std::move(action));
		message.textWithTags = _field->getTextWithAppliedMarkdown();
		if (!session().ephemeralMessages().wouldSend(message)
			&& showSlowmodeError()) {
			return;
		}
	}
	if (_voiceRecordBar->isListenState()) {
		_voiceRecordBar->requestToSendWithOptions(options);
		return;
	}

	options.fromStickerSet = ChatHelpers::HasEmojiFromPack(_field.data());
	if (withAiStyle && interceptSendWithAiStyle(options)) {
		return;
	}
	sendTextWithTags(
		_field->getTextWithAppliedMarkdown(),
		true,
		options,
		nullptr,
		true);
}

void HistoryWidget::sendRichDraft(
		std::shared_ptr<const Iv::RichPage> page,
		Api::SendOptions options,
		std::optional<TextWithEntities> summary) {
	if (!page) {
		return;
	}
	const auto reply = replyTo();
	if (!summary) {
		summary = Iv::FlattenRichPageSummary(page);
	}
	const auto ephemeral = session().ephemeralMessages().wouldSendMedia(
		_peer,
		reply,
		summary->text);
	if (ephemeral && options.scheduled) {
		controller()->showToast(tr::lng_ephemeral_cant_schedule(tr::now));
		return;
	}
	if (!options.scheduled) {
		_cornerButtons.clearReplyReturns();
		if (!ephemeral && showSlowmodeError()) {
			return;
		}
	}
	if (!session().premium()
		&& Iv::RichPageUsesPremiumFormatting(*page)) {
		if (Iv::RichPageIsFlattenSafe(*page)) {
			const auto ephemeralReply = session().ephemeralMessages()
				.isEphemeralBotReply(reply.messageId);
			Iv::Editor::OfferRichMessagePremiumChoice(
				controller()->uiShow(),
				ephemeralReply ? nullptr : _peer,
				*page,
				crl::guard(_list, [=] {
					const auto valid = !ephemeralReply
						|| (shownRichMessage() == page
							&& session().ephemeralMessages()
								.isEphemeralBotReply(reply.messageId));
					if (valid && replyTo() == reply) {
						sendRichDraftWithoutFormatting(page, options);
					}
				}));
		} else {
			Iv::Editor::ShowRichMessagesPremiumToast(
				controller()->uiShow());
		}
		return;
	}

	auto action = prepareSendAction(options);
	auto withPaymentApproved = Fn<void(int)>();
	if (!options.scheduled) {
		withPaymentApproved = crl::guard(_list, [=](int approved) {
			if (CanRetryPaidMedia(&session(), reply, replyTo())) {
				auto copy = options;
				copy.starsApproved = approved;
				sendRichDraft(page, copy, summary);
			}
		});
	}
	if (showSendRichDraftError(
			options.scheduled != 0,
			std::move(withPaymentApproved),
			action.options,
			ephemeral)) {
		return;
	}

	const auto serialized = Iv::SerializeInputRichMessage(
		&session(),
		*page,
		Iv::SerializeInputRichMessageMode::FinalSubmit);
	if (serialized.status == Iv::SerializeInputRichMessageStatus::EmptyContent) {
		controller()->showToast(tr::lng_article_submit_empty(tr::now));
		return;
	} else if (serialized.status != Iv::SerializeInputRichMessageStatus::Success
		|| !serialized.value) {
		controller()->showToast(tr::lng_attach_failed(tr::now));
		return;
	}
	if (ephemeral) {
		_sendPayment.clearRetry();
	}

	session().api().sendRichMessage(
		page,
		*summary,
		*serialized.value,
		action);

	clearFieldText();
	if (_preview) {
		_preview->apply({ .removed = true });
	}
	saveDraftWithTextNow();
	if (session().supportMode()) {
		updateCmdStartShown();
		updateControlsVisibility();
		updateControlsGeometry();
	} else {
		applyCloudDraft(_history);
	}

	hideSelectorControlsAnimated();
	setInnerFocus();

	if (!_keyboard->hasMarkup() && _keyboard->forceReply() && !_kbReplyTo) {
		toggleKeyboard();
	}
	session().sendProgressManager().update(
		_history,
		Api::SendProgressType::Typing,
		-1);
}

void HistoryWidget::sendRichDraftWithoutFormatting(
		std::shared_ptr<const Iv::RichPage> page,
		Api::SendOptions options) {
	if (!page || !_history) {
		return;
	}
	const auto flattened = Iv::FlattenRichPageToSimpleText(*page);
	sendTextWithTags(
		{
			flattened.text,
			TextUtilities::ConvertEntitiesToTextTags(flattened.entities),
		},
		false,
		options,
		nullptr);
	applyCloudDraft(_history);
}

void HistoryWidget::sendTextWithTags(
		TextWithTags textWithTags,
		bool useWebPageDraft,
		Api::SendOptions options,
		Fn<void()> done,
		bool fromField) {
	if (!options.scheduled) {
		_cornerButtons.clearReplyReturns();
	}

	auto message = Api::MessageToSend(prepareSendAction(options));
	message.textWithTags = textWithTags;
	if (useWebPageDraft && _preview) {
		message.webPage = _preview->draftForSend();
	}
	const auto ephemeral = session().ephemeralMessages().wouldSend(message);
	if (options.scheduled && ephemeral) {
		controller()->showToast(tr::lng_ephemeral_cant_schedule(tr::now));
		return;
	}

	const auto ignoreSlowmodeCountdown = (options.scheduled != 0);
	const auto reply = replyTo();
	const auto withPaymentApproved = [=](int approved) {
		if (replyTo() != reply
			|| session().ephemeralMessages().wouldSend(message)) {
			return;
		}
		auto copy = options;
		copy.starsApproved = approved;
		sendTextWithTags(
			message.textWithTags,
			useWebPageDraft,
			copy,
			done,
			fromField);
	};
	if (showSendMessageError(
			message.textWithTags,
			ignoreSlowmodeCountdown,
			crl::guard(&_textSendGuard, withPaymentApproved),
			message.action.options,
			ephemeral)) {
		return;
	}
	if (ephemeral) {
		_sendPayment.clearRetry();
	}

	const auto nextLocalMessageId = session().data().nextLocalMessageId();
	const auto hasText = !message.textWithTags.text.trimmed().isEmpty();

	auto wasScrollBottom = std::optional<int>();
	if (hasText
		&& message.webPage.url.isEmpty()
		&& _list
		&& !Ui::SelectionBlocksSendingAnimation(_list->inSelectionMode())) {
		auto from = Ui::PrepareTextSending(
			_field,
			textWithTags,
			nextLocalMessageId,
			(options.scheduled != 0));
		if (from) {
			if (from->fieldText
				&& _historyInited
				&& _history->loadedAtBottom()
				&& _scroll->scrollTop() >= _scroll->scrollTopMax()) {
				wasScrollBottom = _scroll->y() + _scroll->height();
			}
			controller()->sendingAnimation().appendSending(std::move(*from));
		}
	}

	// Just a flag not to drop reply info if we're not sending anything.
	_justMarkingAsRead = !hasText
		&& message.webPage.url.isEmpty();
	session().api().sendMessage(std::move(message), nextLocalMessageId);
	_justMarkingAsRead = false;

	const auto created = session().data().message(_peer, nextLocalMessageId);
	const auto key = Data::DraftKey::Local(MsgId(), PeerId());
	const auto sent = (fromField && created) ? &textWithTags : nullptr;
	HistoryView::Controls::DropSentDraft(_history, key, _field, sent);
	clearFieldText();
	if (_preview) {
		_preview->apply({ .removed = true });
	}
	saveDraftWithTextNow();

	hideSelectorControlsAnimated();

	setInnerFocus();

	if (!_keyboard->hasMarkup() && _keyboard->forceReply() && !_kbReplyTo) {
		toggleKeyboard();
	}
	session().changes().historyUpdated(
		_history,
		(options.scheduled
			? Data::HistoryUpdate::Flag::ScheduledSent
			: Data::HistoryUpdate::Flag::MessageSent));
	if (wasScrollBottom) {
		const auto lift = _scroll->y() + _scroll->height() - *wasScrollBottom;
		const auto item = session().data().message(
			_history->peer,
			nextLocalMessageId);
		if (item && lift > 0) {
			liftItemReveal(item, lift);
		}
	}
	if (done) {
		done();
	}
}

void HistoryWidget::sendWithTextOverride(
		TextWithEntities text,
		Api::SendOptions options,
		Fn<void()> done) {
	if (!canSendAiComposeDirect()) {
		return;
	}
	const auto useWebPageDraft = (text.text == prepareTextForEditMsg().text);
	sendTextWithTags({
		text.text,
		TextUtilities::ConvertEntitiesToTextTags(text.entities),
	}, useWebPageDraft, options, std::move(done));
}

void HistoryWidget::sendWithModifiers(Qt::KeyboardModifiers modifiers) {
	send({ .handleSupportSwitch = Support::HandleSwitch(modifiers) });
}

void HistoryWidget::sendScheduled(Api::SendOptions initialOptions) {
	if (!_list || _aiRewrite->cancelActive()) {
		return;
	}
	const auto ignoreSlowmodeCountdown = true;
	if (shownRichMessage()
		? showSendRichDraftError(ignoreSlowmodeCountdown)
		: showSendMessageError(
			_field->getTextWithAppliedMarkdown(),
			ignoreSlowmodeCountdown)) {
		return;
	}
	controller()->show(
		HistoryView::PrepareScheduleBox(
			_list,
			controller()->uiShow(),
			sendButtonDefaultDetails(),
			[=](Api::SendOptions options) { send(options); },
			initialOptions));
}

SendMenu::Details HistoryWidget::sendMenuDetails() const {
	const auto ephemeralReply = session().ephemeralMessages()
		.isEphemeralBotReply(replyTo().messageId);
	const auto type = (!_peer
		|| ephemeralReply
		|| _peer->isSecretChat())
		? SendMenu::Type::Disabled
		: _peer->starsPerMessageChecked()
		? SendMenu::Type::SilentOnly
		: _peer->isSelf()
		? SendMenu::Type::Reminder
		: HistoryView::CanScheduleUntilOnline(_peer)
		? SendMenu::Type::ScheduledToUser
		: SendMenu::Type::Scheduled;
	const auto effectAllowed = _peer && _peer->isUser();
	return {
		.type = type,
		.barePeerId = _peer ? _peer->id.value : 0,
		.effectAllowed = effectAllowed,
	};
}

SendMenu::Details HistoryWidget::saveMenuDetails() const {
	return (_editMsgId && _replyEditMsg && !_replyEditMsg->richPage())
		? _mediaEditManager.sendMenuDetails(fieldHasSendText())
		: SendMenu::Details();
}

auto HistoryWidget::computeSendButtonType() const {
	using Type = Ui::SendButton::Type;

	if (_editMsgId) {
		return Type::Save;
	} else if (_isInlineBot) {
		return Type::Cancel;
	} else if (showRecordButton()) {
		const auto both = Webrtc::RecordAvailability::VideoAndAudio;
		const auto video = Core::App().settings().recordVideoMessages();
		return (video
			&& _recordAvailability == both
			&& !_voiceRecordBar->recordTextOnly())
			? Type::Round
			: Type::Record;
	}
	return Type::Send;
}

bool HistoryWidget::canSendAiComposeDirect() const {
	using Type = Ui::SendButton::Type;
	return _history
		&& _peer
		&& (computeSendButtonType() == Type::Send)
		&& !_peer->slowmodeSecondsLeft()
		&& !(_peer->slowmodeApplied() && _history->latestSendingMessage())
		&& !_peer->starsPerMessageChecked();
}

SendMenu::Details HistoryWidget::sendButtonMenuDetails() const {
	using Type = Ui::SendButton::Type;
	if (showStopButton()) {
		return {};
	}
	const auto type = computeSendButtonType();
	if (type == Type::Save) {
		return saveMenuDetails();
	} else if (type != Type::Send) {
		return {};
	}
	return sendButtonDefaultDetails();
}

SendMenu::Details HistoryWidget::sendButtonDefaultDetails() const {
	auto result = sendMenuDetails();
	if (!hasSendableContent() && !_previewDrawPreview) {
		result.effectAllowed = false;
	}
	return result;
}

void HistoryWidget::unblockUser() {
	if (const auto user = _peer ? _peer->asUser() : nullptr) {
		const auto show = controller()->uiShow();
		Window::PeerMenuUnblockUserWithBotRestart(show, user);
	} else {
		updateControlsVisibility();
	}
}

void HistoryWidget::deleteSecretChat() {
	const auto secretChat = _peer ? _peer->asSecretChat() : nullptr;
	if (!secretChat) {
		updateControlsVisibility();
		return;
	}
	const auto session = &this->session();
	const auto controller = this->controller();
	auto box = Ui::MakeConfirmBox({
		.text = tr::lng_secret_chat_delete_sure(tr::now),
		.confirmed = [=](Fn<void()> &&close) {
			close();
			Core::App().closeChatFromWindows(secretChat);
			session->secretChats().deleteChat(secretChat, false);
		},
		.confirmText = tr::lng_secret_chat_delete_button(tr::now),
		.confirmStyle = &st::attentionBoxButton,
	});
	controller->show(std::move(box));
}

void HistoryWidget::sendBotStartCommand(bool commandOnly) {
	if (!_peer
		|| !_peer->isUser()
		|| !_peer->asUser()->isBot()
		|| !_canSendMessages) {
		updateControlsVisibility();
		return;
	}
	if (commandOnly && _peer->asUser()->botInfo->startToken.isEmpty()) {
		// The local /start would land below the end this flight targets.
		_scrollToAnimation.stop();
	}
	session().api().sendBotStart(
		controller()->uiShow(),
		_peer->asUser(),
		nullptr,
		QString(),
		nullptr,
		commandOnly);
	updateControlsVisibility();
	updateControlsGeometry();
}

void HistoryWidget::joinChannel() {
	if (!_peer || !_peer->isChannel() || !isJoinChannel()) {
		updateControlsVisibility();
		return;
	} else if (!HistoryView::HandleChannelBarClick(
			_joinChannel.data(),
			_joinChannel.data(),
			_history,
			controller()->uiShow())) {
		session().api().joinChannel(_peer->asChannel());
	}
}

void HistoryWidget::toggleMuteUnmute() {
	const auto wasMuted = _history->muted();
	const auto muteForSeconds = Data::MuteValue{
		.unmute = wasMuted,
		.forever = !wasMuted,
	};
	session().data().notifySettings().update(_peer, muteForSeconds);
}

void HistoryWidget::reportSelectedMessages() {
	if (!_list || !_chooseForReport || !_list->getSelectionState().count) {
		return;
	}
	const auto ids = _list->getSelectedItems();
	const auto done = _chooseForReport->callback;
	clearSelected();
	controller()->clearChooseReportMessages();
	if (done) {
		done(ranges::views::all(
			ids
		) | ranges::views::transform(&FullMsgId::msg) | ranges::to_vector);
	}
}

History *HistoryWidget::history() const {
	return _history;
}

PeerData *HistoryWidget::peer() const {
	return _peer;
}

// Sometimes _showAtMsgId is set directly.
void HistoryWidget::setMsgId(
		MsgId showAtMsgId,
		const Window::SectionShow &params) {
	_showAtMsgParams = params;
	if (_showAtMsgId != showAtMsgId) {
		_showAtMsgId = showAtMsgId;
		if (_history) {
			controller()->setActiveChatEntry({
				_history,
				FullMsgId(_history->peer->id, _showAtMsgId) });
		}
	}
}

MsgId HistoryWidget::msgId() const {
	return _showAtMsgId;
}

void HistoryWidget::showAnimated(
		Window::SlideDirection direction,
		const Window::SectionSlideParams &params) {
	validateSubsectionTabs();

	_showAnimation = nullptr;

	// If we show pinned bar here, we don't want it to change the
	// calculated and prepared scrollTop of the messages history.
	_preserveScrollTop = true;
	show();
	_topBar->finishAnimating();
	_cornerButtons.finishAnimations();
	if (_pinnedBar) {
		_pinnedBar->finishAnimating();
	}
	if (_translateBar) {
		_translateBar->finishAnimating();
	}
	if (_groupCallBar) {
		_groupCallBar->finishAnimating();
	}
	if (_requestsBar) {
		_requestsBar->finishAnimating();
	}
	const auto fromBottom = (direction == Window::SlideDirection::FromBottom);
	_topShadow->setVisible(fromBottom
		? params.withTopBarShadow
		: !params.withTopBarShadow);
	_preserveScrollTop = false;
	_stickerToast = nullptr;

	auto newContentCache = Ui::GrabWidget(this);

	hideChildWidgets();
	if (params.withTopBarShadow && !fromBottom) {
		_topShadow->show();
	}

	if (_history && !fromBottom) {
		_topBar->show();
		_topBar->setAnimatingMode(true);
	}

	_showAnimation = std::make_unique<Window::SlideAnimation>();
	_showAnimation->setDirection(direction);
	_showAnimation->setRepaintCallback([=] { update(); });
	_showAnimation->setFinishedCallback([=] { showFinished(); });
	_showAnimation->setPixmaps(params.oldContentCache, newContentCache);
	_showAnimation->start();

	activate();
}

void HistoryWidget::showFast() {
	validateSubsectionTabs();
	show();
}

void HistoryWidget::showFinished() {
	_cornerButtons.finishAnimations();
	if (_pinnedBar) {
		_pinnedBar->finishAnimating();
	}
	if (_translateBar) {
		_translateBar->finishAnimating();
	}
	if (_groupCallBar) {
		_groupCallBar->finishAnimating();
	}
	if (_requestsBar) {
		_requestsBar->finishAnimating();
	}
	_showAnimation = nullptr;
	doneShow();
	if (canWriteMessage() && !_isInlineBot) {
		_voiceRecordBar->restoreVoiceDraft();
	}
	synteticScrollToY(_scroll->scrollTop());
}

void HistoryWidget::doneShow() {
	_topBar->setAnimatingMode(false);
	updateCanSendMessage();
	updateBotKeyboard();
	updateControlsVisibility();
	if (!_historyInited) {
		updateHistoryGeometry(true);
	} else {
		handlePendingHistoryUpdate();
	}
	// If we show pinned bar here, we don't want it to change the
	// calculated and prepared scrollTop of the messages history.
	_preserveScrollTop = true;
	preloadHistoryIfNeeded();
	updatePinnedViewer();
	if (_pinnedBar) {
		_pinnedBar->finishAnimating();
	}
	checkSponsoredMessageBar();
	if (_sponsoredMessageBar) {
		_sponsoredMessageBar->finishAnimating();
	}
	if (_translateBar) {
		_translateBar->finishAnimating();
	}
	if (_groupCallBar) {
		_groupCallBar->finishAnimating();
	}
	if (_requestsBar) {
		_requestsBar->finishAnimating();
	}
	checkActivation();
	controller()->widget()->setInnerFocus();
	_preserveScrollTop = false;
	checkSuggestToGigagroup();

	if (_history) {
		_history->saveMeAsActiveSubsectionThread();
	}
}

void HistoryWidget::cornerButtonsShowAtPosition(
		Data::MessagePosition position) {
	if (!_peer) {
		return;
	} else if (position == Data::UnreadMessagePosition) {
		DEBUG_LOG(("JumpToEnd(%1, %2, %3): Show at unread requested."
			).arg(_history->peer->name()
			).arg(_history->inboxReadTillId().bare
			).arg(Logs::b(_history->loadedAtBottom())));
		showHistory(_peer->id, ShowAtUnreadMsgId);
	} else if (_peer && position.fullId.peer == _peer->id) {
		showHistory(_peer->id, position.fullId.msg);
	} else if (_migrated && position.fullId.peer == _migrated->peer->id) {
		showHistory(_peer->id, -position.fullId.msg);
	}
}

Data::Thread *HistoryWidget::cornerButtonsThread() {
	return _history;
}

FullMsgId HistoryWidget::cornerButtonsCurrentId() {
	return (_migrated && _showAtMsgId < 0)
		? FullMsgId(_migrated->peer->id, -_showAtMsgId)
		: (_history && _showAtMsgId > 0)
		? FullMsgId(_history->peer->id, _showAtMsgId)
		: FullMsgId();
}

bool HistoryWidget::checkSendPayment(
		int messagesCount,
		Api::SendOptions options,
		Fn<void(int)> withPaymentApproved,
		Fn<void(int)> resendDisplaced) {
	return _peer
		&& _sendPayment.check(
			controller(),
			_peer,
			options,
			messagesCount,
			std::move(withPaymentApproved),
			{},
			std::move(resendDisplaced));
}

void HistoryWidget::checkSuggestToGigagroup() {
	const auto group = _peer ? _peer->asMegagroup() : nullptr;
	if (!group || !group->owner().suggestToGigagroup(group)) {
		return;
	}
	InvokeQueued(_list, [=] {
		if (!controller()->isLayerShown()) {
			group->owner().setSuggestToGigagroup(group, false);
			group->session().api().request(MTPhelp_DismissSuggestion(
				group->input(),
				MTP_string("convert_to_gigagroup")
			)).send();
			controller()->show(Box([=](not_null<Ui::GenericBox*> box) {
				box->setTitle(tr::lng_gigagroup_suggest_title());
				box->addRow(
					object_ptr<Ui::FlatLabel>(
						box,
						tr::lng_gigagroup_suggest_text(
						) | rpl::map(tr::rich),
						st::infoAboutGigagroup));
				box->addButton(
					tr::lng_gigagroup_suggest_more(),
					AboutGigagroupCallback(group, controller()));
				box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
			}));
		}
	});
}

void HistoryWidget::finishAnimating() {
	if (!_showAnimation) {
		return;
	}
	_showAnimation = nullptr;
	_topShadow->setVisible(_peer != nullptr);
	_topBar->setVisible(_peer != nullptr);
	_cornerButtons.finishAnimations();
}

void HistoryWidget::chooseAttach(
		std::optional<bool> overrideSendImagesAsPhotos) {
	if (_editMsgId) {
		if (_replaceMedia) {
			startMediaReplace();
		} else {
			controller()->showToast(tr::lng_edit_caption_attach(tr::now));
		}
		return;
	}

	if (!_peer || !_canSendMessages) {
		return;
	}
	if (!session().ephemeralMessages().isEphemeralBotReply(
			replyTo().messageId)) {
		if (const auto error = Data::AnyFileRestrictionError(_peer)) {
			Data::ShowSendErrorToast(controller(), _peer, error);
			return;
		} else if (showSlowmodeError()) {
			return;
		}
	}

	const auto filter = (overrideSendImagesAsPhotos == true)
		? FileDialog::PhotoVideoFilesFilter()
		: FileDialog::AllOrImagesFilter();

	const auto callbackOnResult = crl::guard(this, [=](
			FileDialog::OpenResult &&result) {
		if (result.paths.isEmpty() && result.remoteContent.isEmpty()) {
			return;
		}

		if (!result.remoteContent.isEmpty()) {
			auto read = Images::Read({
				.content = result.remoteContent,
			});
			if (!read.image.isNull() && !read.animated) {
				confirmSendingFiles(
					std::move(read.image),
					std::move(result.remoteContent),
					overrideSendImagesAsPhotos);
			} else {
				uploadFile(result.remoteContent, SendMediaType::File);
			}
		} else {
			const auto premium = controller()->session().user()->isPremium();
			auto list = Storage::PrepareMediaList(
				result.paths,
				st::sendMediaPreviewSize,
				premium);
			list.overrideSendImagesAsPhotos = overrideSendImagesAsPhotos;
			confirmSendingFiles(std::move(list));
		}
	});
	FileDialog::GetOpenPaths(
		this,
		tr::lng_choose_files(tr::now),
		filter,
		callbackOnResult,
		nullptr);
}

void HistoryWidget::sendButtonClicked() {
	const auto type = _send->type();
	if (type == Ui::SendButton::Type::Cancel) {
		cancelInlineBot();
	} else if (type == Ui::SendButton::Type::Stop) {
		stopStreamedDraft();
	} else if (type != Ui::SendButton::Type::Record
		&& type != Ui::SendButton::Type::Round) {
		send({});
	}
}

void HistoryWidget::stopStreamedDraft() {
	if (const auto streamed = _history
			? _history->streamedDraftsIfExists()
			: nullptr) {
		streamed->requestStop(MsgId(0));
	}
	updateSendButtonType();
}

void HistoryWidget::leaveEventHook(QEvent *e) {
	if (hasMouseTracking()) {
		clearOverStates();
	}
}

void HistoryWidget::mouseMoveEvent(QMouseEvent *e) {
	const auto pos = e ? e->pos() : mapFromGlobal(QCursor::pos());
	updateOverStates(pos);
}

void HistoryWidget::updateOverStates(QPoint pos) {
	const auto isReadyToForward = readyToForward();
	const auto detailsRect = QRect(
		0,
		_field->y() - st::historySendPadding - st::historyReplyHeight,
		width() - _fieldBarCancel->width(),
		st::historyReplyHeight);
	const auto hasWebPage = !!_previewDrawPreview;
	const auto inDetails = detailsRect.contains(pos)
		&& (_editMsgId
			|| replyTo()
			|| isReadyToForward
			|| hasWebPage
			|| _suggestOptions);
	const auto canEditPreview = canEditMediaPreview();
	const auto inMediaEdit = inDetails
		&& canEditPreview
		&& QRect(
			detailsRect.x() + st::historyReplySkip,
			(detailsRect.y()
				+ (detailsRect.height() - st::historyReplyPreview) / 2),
			st::historyReplyPreview,
			st::historyReplyPreview).contains(pos);
	const auto inClickable = inDetails;
	if (_inMediaEdit != inMediaEdit) {
		_inMediaEdit = inMediaEdit;
		if (canEditPreview) {
			_inMediaEditOver.start(
				[=] { updateField(); },
				_inMediaEdit ? 0. : 1.,
				_inMediaEdit ? 1. : 0.,
				st::defaultMessageBar.duration);
		} else {
			_inMediaEditOver.stop();
		}
	}
	_inDetails = inDetails && !inMediaEdit;
	if (inClickable != _inClickable) {
		_inClickable = inClickable;
		setCursor(_inClickable ? style::cur_pointer : style::cur_default);
	}
}

void HistoryWidget::clearOverStates() {
	if (_inMediaEdit) {
		_inMediaEdit = false;
		if (canEditMediaPreview()) {
			_inMediaEditOver.start(
				[=] { updateField(); },
				1.,
				0.,
				st::defaultMessageBar.duration);
		} else {
			_inMediaEditOver.stop();
		}
	}
	_inDetails = false;
	if (_inClickable) {
		_inClickable = false;
		setCursor(style::cur_default);
	}
}

bool HistoryWidget::canEditMediaPreview() const {
	return _editMsgId
		&& !_mediaEditManager.hasReplacementGif()
		&& (_photoEditMedia
			|| FindEditableMessageVideo(_replyEditMsg));
}

void HistoryWidget::leaveToChildEvent(QEvent *e, QWidget *child) {
// e -- from enterEvent() of child RpWidget
	if (hasMouseTracking()) {
		clearOverStates();
	}
}

void HistoryWidget::mouseReleaseEvent(QMouseEvent *e) {
}

void HistoryWidget::sendBotCommand(const Bot::SendCommandRequest &request) {
	sendBotCommand(request, {});
}

void HistoryWidget::sendBotCommand(
		const Bot::SendCommandRequest &request,
		Api::SendOptions options) {
	// replyTo != 0 from ReplyKeyboardMarkup, == 0 from command links
	if (_peer != request.peer.get()) {
		return;
	}

	const auto action = prepareSendAction(options);

	// 'bot' may be nullptr in case of sending from FieldAutocomplete.
	const auto toSend = (request.replyTo/* || !bot*/)
		? request.command
		: Bot::WrapCommandInChat(_peer, request.command, request.context);

	auto message = Api::MessageToSend(action);
	message.textWithTags = { toSend, TextWithTags::Tags() };
	message.action.replyTo = request.replyTo
		? ((!_peer->isUser()/* && (botStatus == 0 || botStatus == 2)*/)
			? request.replyTo
			: replyTo())
		: FullReplyTo();

	const auto ephemeral = session().ephemeralMessages().wouldSend(message);
	if (!ephemeral && showSlowmodeError()) {
		return;
	}
	if (!ephemeral) {
		const auto withPaymentApproved = [=](int approved) {
			if (!Bot::CanRetryPaidCommand(request, toSend)) {
				return;
			}
			auto copy = options;
			copy.starsApproved = approved;
			sendBotCommand(request, copy);
		};
		const auto checked = checkSendPayment(
			1,
			action.options,
			withPaymentApproved);
		if (!checked) {
			return;
		}
	}

	const auto forMsgId = _keyboard->forMsgId();
	const auto lastKeyboardUsed = (forMsgId == request.replyTo.messageId)
		&& (forMsgId == FullMsgId(_peer->id, _history->lastKeyboardId));

	session().api().sendMessage(std::move(message));
	if (request.replyTo) {
		if (_replyTo == request.replyTo) {
			cancelReply();
			saveCloudDraft();
		}
		if (_keyboard->singleUse()
			&& _keyboard->hasMarkup()
			&& lastKeyboardUsed) {
			if (_kbShown) {
				toggleKeyboard(false);
			}
			_history->lastKeyboardUsed = true;
		}
	}

	setInnerFocus();
}

void HistoryWidget::hideSingleUseKeyboard(FullMsgId replyToId) {
	if (!_peer || _peer->id != replyToId.peer) {
		return;
	}

	const auto lastKeyboardUsed = (_keyboard->forMsgId() == replyToId)
		&& (_keyboard->forMsgId()
			== FullMsgId(_peer->id, _history->lastKeyboardId));
	if (replyToId) {
		if (_replyTo.messageId == replyToId) {
			cancelReply();
			saveCloudDraft();
		}
		if (_keyboard->singleUse()
			&& _keyboard->hasMarkup()
			&& lastKeyboardUsed) {
			if (_kbShown) {
				toggleKeyboard(false);
			}
			_history->lastKeyboardUsed = true;
		}
	}
}

bool HistoryWidget::insertBotCommand(const QString &cmd) {
	if (!_canSendTexts) {
		return false;
	}

	const auto insertingInlineBot = !cmd.isEmpty() && (cmd.at(0) == '@');
	auto toInsert = cmd;
	if (!toInsert.isEmpty() && !insertingInlineBot) {
		auto bot = (PeerData*)(_peer->asUser());
		if (!bot) {
			if (const auto link = HistoryView::Element::HoveredLink()) {
				bot = link->data()->fromOriginal().get();
			}
		}
		if (bot && (!bot->isUser() || !bot->asUser()->isBot())) {
			bot = nullptr;
		}
		const auto username = bot ? bot->asUser()->username() : QString();
		const auto botStatus = _peer->isChat()
			? _peer->asChat()->botStatus
			: _peer->isMegagroup()
			? _peer->asChannel()->mgInfo->botStatus
			: Data::BotStatus::NoBots;
		if ((toInsert.indexOf('@') < 0)
			&& !username.isEmpty()
			&& (botStatus != Data::BotStatus::NoBots)) {
			toInsert += '@' + username;
		}
	}
	toInsert += ' ';

	if (!insertingInlineBot) {
		const auto &textWithTags = _field->getTextWithTags();
		auto textWithTagsToSet = TextWithTags();
		const auto m = QRegularExpression(
			u"^/[A-Za-z_0-9]{0,64}(@[A-Za-z_0-9]{0,32})?(\\s|$)"_q).match(
				textWithTags.text);
		textWithTagsToSet = m.hasMatch()
			? _field->getTextWithTagsPart(m.capturedLength())
			: textWithTags;
		textWithTagsToSet.text = toInsert + textWithTagsToSet.text;
		for (auto &tag : textWithTagsToSet.tags) {
			tag.offset += toInsert.size();
		}
		_field->setTextWithTags(textWithTagsToSet);

		auto cur = QTextCursor(_field->textCursor());
		cur.movePosition(QTextCursor::End);
		_field->setTextCursor(cur);
	} else {
		setFieldText(
			{ toInsert, TextWithTags::Tags() },
			TextUpdateEvent::SaveDraft,
			Ui::InputField::HistoryAction::NewEntry);
		setInnerFocus();
		return true;
	}
	return false;
}

bool HistoryWidget::insertTextAtCursor(const QString &text) {
	if (shouldShowRichDraftPreview()
		|| (_draftHeldWithoutField && !_editMsgId)) {
		return false;
	} else if (_canSendTexts) {
		Menu::InsertTextAtCursor(_field, text);
	}
	return true;
}

bool HistoryWidget::eventFilter(QObject *obj, QEvent *e) {
	if (e->type() == QEvent::KeyPress) {
		const auto k = static_cast<QKeyEvent*>(e);
		if ((k->modifiers() & kCommonModifiers) == Qt::ControlModifier) {
			if (k->key() == Qt::Key_Up) {
#ifdef Q_OS_MACOS
				// Cmd + Up is used instead of Home.
				if (fieldHasSendText()
					&& !base::options::value<bool>(
						HistoryView::Controls::kOptionMacCmdReplyImmediately)) {
					return false;
				}
#endif
				return replyToPreviousMessage();
			} else if (k->key() == Qt::Key_Down) {
#ifdef Q_OS_MACOS
				// Cmd + Down is used instead of End.
				if (fieldHasSendText()
					&& !base::options::value<bool>(
						HistoryView::Controls::kOptionMacCmdReplyImmediately)) {
					return false;
				}
#endif
				return replyToNextMessage();
			}
		}
	}
	return RpWidget::eventFilter(obj, e);
}

bool HistoryWidget::floatPlayerHandleWheelEvent(QEvent *e) {
	return _peer ? _scroll->viewportEvent(e) : false;
}

QRect HistoryWidget::floatPlayerAvailableRect() {
	return _peer ? mapToGlobal(_scroll->geometry()) : mapToGlobal(rect());
}

bool HistoryWidget::readyToForward() const {
	return _canSendMessages && !_forwardPanel->empty();
}

bool HistoryWidget::hasSilentToggle() const {
	return _peer
		&& _peer->isBroadcast()
		&& Data::CanSendAnything(_peer)
		&& !session().data().notifySettings().silentPostsUnknown(_peer);
}

void HistoryWidget::handleSupportSwitch(not_null<History*> updated) {
	if (_history != updated || !session().supportMode()) {
		return;
	}

	const auto setting = session().settings().supportSwitch();
	if (auto method = Support::GetSwitchMethod(setting)) {
		crl::on_main(this, std::move(method));
	}
}

bool HistoryWidget::isBotStart() const {
	const auto user = _peer ? _peer->asUser() : nullptr;
	if (!user
		|| !user->isBot()
		|| !_canSendMessages) {
		return false;
	} else if (!user->botInfo->startToken.isEmpty()) {
		return true;
	} else if (_history->isEmpty() && !_history->lastMessage()) {
		return true;
	}
	return false;
}

bool HistoryWidget::isReportMessages() const {
	return _peer && _chooseForReport && _chooseForReport->active;
}

bool HistoryWidget::isBlocked() const {
	return _peer && _peer->isUser() && _peer->asUser()->isBlocked();
}

bool HistoryWidget::isDiscardedSecretChat() const {
	const auto secretChat = _peer ? _peer->asSecretChat() : nullptr;
	return secretChat && (secretChat->state() == SecretChatState::Closed);
}

bool HistoryWidget::isJoinChannel() const {
	if (const auto channel = _peer ? _peer->asChannel() : nullptr) {
		return !channel->amIn() && !channel->isMonoforum();
	}
	return false;
}

bool HistoryWidget::isChoosingTheme() const {
	return _chooseTheme && _chooseTheme->shouldBeShown();
}

bool HistoryWidget::isMuteUnmute() const {
	return _peer
		&& ((_peer->isBroadcast() && !_peer->asChannel()->canPostMessages())
			|| (_peer->isGigagroup() && !Data::CanSendAnything(_peer))
			|| _peer->isRepliesChat()
			|| _peer->isVerifyCodes());
}

bool HistoryWidget::isSearching() const {
	return _composeSearch != nullptr;
}

void HistoryWidget::closeModesHidingComposer() {
	if (_composeSearch) {
		_composeSearch->hideAnimated();
	}
	toggleChooseChatTheme(_peer, false);
	setChooseReportMessagesDetails({}, nullptr);
}

bool HistoryWidget::closeModesHidingReply() {
	const auto hidden = isSearching()
		|| isChoosingTheme()
		|| isReportMessages();
	if (!hidden || !_replyTo.replying()) {
		return false;
	}
	_sendPayment.clearRetry();
	closeModesHidingComposer();
	return true;
}

bool HistoryWidget::showRecordButton() const {
	return (_recordAvailability != Webrtc::RecordAvailability::None)
		&& !_voiceRecordBar->isListenState()
		&& !_voiceRecordBar->isRecordingByAnotherBar()
		&& !hasSendableContent()
		&& !_previewDrawPreview
		&& (_replyTo || !readyToForward())
		&& !_editMsgId;
}

bool HistoryWidget::showInlineBotCancel() const {
	return _inlineBot && !_inlineLookingUpBot;
}

bool HistoryWidget::showStopButton() const {
	using Type = Ui::SendButton::Type;

	const auto type = computeSendButtonType();
	if ((_send->isDown() && _send->type() != Type::Stop)
		|| !_voiceRecordBar->isHidden()
		|| type == Type::Save
		|| type == Type::Cancel) {
		return false;
	}
	const auto streamed = _history
		? _history->streamedDraftsIfExists()
		: nullptr;
	return streamed && streamed->stoppableFor(MsgId(0));
}

void HistoryWidget::updateSendButtonType() {
	using Type = Ui::SendButton::Type;

	const auto rewriting = _aiRewrite->active();
	const auto type = rewriting
		? Type::Send
		: showStopButton()
		? Type::Stop
		: computeSendButtonType();
	const auto forbidden = (type == Type::Record || type == Type::Round)
		&& _voiceRecordBar->recordForbidden(type == Type::Round);
	// This logic is duplicated in ChatWidget.
	const auto disabledBySlowmode = _peer
		&& _peer->slowmodeApplied()
		&& (_history->latestSendingMessage() != nullptr);
	const auto delay = [&] {
		return (type != Type::Cancel
			&& type != Type::Save
			&& type != Type::Stop
			&& _peer)
			? _peer->slowmodeSecondsLeft()
			: 0;
	}();
	const auto ephemeralReply = session().ephemeralMessages()
		.isEphemeralBotReply(replyTo().messageId);
	const auto perMessage = (_peer && !ephemeralReply)
		? _peer->starsPerMessageChecked()
		: 0;
	const auto richPage = shownRichMessage();
	const auto richMessage = (richPage != nullptr);
	_sendLockBadge.fire(richMessage
		&& !session().premium()
		&& Iv::RichPageUsesPremiumFormatting(*richPage));
	const auto messages = !_peer
		? 0
		: _voiceRecordBar->isListenState()
		? 1
		: ComputeSendingMessagesCount(_history, {
			.forward = &_forwardPanel->items(),
			.text = richMessage ? nullptr : &_field->getTextWithTags(),
			.richMessage = richMessage,
		});
	const auto stars = perMessage ? (perMessage * messages) : 0;
	const auto shownDelay = rewriting ? 0 : delay;
	_send->setState({
		.type = (shownDelay > 0) ? Type::Slowmode : type,
		.slowmodeDelay = shownDelay,
		.starsToSend = stars,
		.forbidden = forbidden,
	});
	_send->setDisabled(!rewriting
		&& disabledBySlowmode
		&& (type == Type::Send
			|| type == Type::Record
			|| type == Type::Round));

	if (delay != 0) {
		_slowmodeLabelTimer.callOnce(kRefreshSlowmodeLabelTimeout);
	}
	_aiRewrite->refresh();
}

bool HistoryWidget::updateCmdStartShown() {
	const auto bot = (_peer && _peer->isUser() && _peer->asUser()->isBot())
		? _peer->asUser()
		: nullptr;
	auto cmdStartShown = false;
	if (_history
		&& _peer
		&& (false
			|| (_peer->isChat() && !_peer->asChat()->botCommands().empty())
			|| (_peer->isMegagroup()
				&& !_peer->asChannel()->mgInfo->botCommands().empty()))) {
		if (!isBotStart()
			&& !isBlocked()
			&& !_keyboard->hasMarkup()
			&& !_keyboard->forceReply()
			&& !_editMsgId) {
			if (!hasSendableContent()) {
				cmdStartShown = true;
			}
		}
	}
	constexpr auto kSmallMenuAfter = 10;
	const auto commandsChanged = (_cmdStartShown != cmdStartShown);
	auto buttonChanged = false;
	if (!bot
		|| (bot->botInfo->botMenuButtonUrl.isEmpty()
			&& bot->botInfo->commands.empty())) {
		buttonChanged = (_botMenu != nullptr);
		_botMenu = nullptr;
		_botMenuPeer = 0;
	} else if (!_botMenu || _botMenuPeer != bot->id) {
		buttonChanged = true;
		_botMenu = std::make_unique<HistoryView::BotMenuButton>(
			this,
			bot->botInfo->botMenuButtonText,
			_fieldCharsCountManager.count() > kSmallMenuAfter,
			[=] {
				const auto user = _peer ? _peer->asUser() : nullptr;
				const auto bot = (user && user->isBot()) ? user : nullptr;
				if (bot && !bot->botInfo->botMenuButtonUrl.isEmpty()) {
					session().attachWebView().open({
						.bot = bot,
						.context = { .controller = controller() },
						.button = {
							.url = bot->botInfo->botMenuButtonUrl.toUtf8(),
						},
						.source = InlineBots::WebViewSourceBotMenu(),
					});
				} else if (_autocomplete && !_autocomplete->isHidden()) {
					_autocomplete->hideAnimated();
				} else if (_autocomplete) {
					_autocomplete->showFiltered(_peer, "/", true);
				}
			},
			[=] { updateFieldSize(); },
			session().data().customEmojiManager().factory());
		{
			using namespace HistoryView::Controls;
			_botMenu->lifetime().make_state<BotMenuHoldTracker>(
				_botMenu.get(),
				kBotMenuHoldDuration,
				[=] {
					if (!_autocomplete) {
						return;
					} else if (_autocomplete->isHidden()) {
						_autocomplete->showFiltered(_peer, u"/"_q, true);
					}
					_autocomplete->startPressDragSelect();
				});
		}
		_botMenuPeer = bot->id;
		orderWidgets();
	}
	const auto textSmall = _fieldCharsCountManager.count() > kSmallMenuAfter;
	const auto textChanged = _botMenu
		&& _botMenu->refresh(
			bot->botInfo->botMenuButtonText,
			textSmall,
			_field->document());
	_cmdStartShown = cmdStartShown;
	return commandsChanged || buttonChanged || textChanged;
}

bool HistoryWidget::searchInChatEmbedded(
		QString query,
		Dialogs::Key chat,
		PeerData *searchFrom) {
	const auto peer = chat.peer(); // windows todo
	const auto type = controller()->windowId().type;
	const auto allowedInList = (type == Window::SeparateType::Archive)
		|| (type == Window::SeparateType::News)
		|| (type == Window::SeparateType::Forum
			&& chat.history()
			&& !searchFrom);
	if (!peer
		|| ((Window::SeparateId(peer) != controller()->windowId())
			&& !controller()->isPrimary()
			&& !allowedInList)) {
		return false;
	} else if (_peer != peer) {
		const auto weak = base::make_weak(this);
		controller()->showPeerHistory(peer);
		if (!weak) {
			return false;
		}
	}
	if (_peer != peer) {
		return false;
	} else if (_composeSearch) {
		_composeSearch->setInnerFocus();
		_composeSearch->setQuery(query, searchFrom); // May destroy it.
		return true;
	}
	switchToSearch(query, searchFrom);
	return true;
}

void HistoryWidget::switchToSearch(QString query, PeerData *from) {
	const auto search = crl::guard(_list, [=] {
		if (!_peer) {
			return;
		}
		const auto update = [=] {
			updateControlsVisibility();
			updateBotKeyboard();
			updateFieldPlaceholder();

			updateControlsGeometry();
		};
		_composeSearch = std::make_unique<HistoryView::ComposeSearch>(
			this,
			controller(),
			_history,
			from,
			query);

		update();
		setInnerFocus();

		using Activation = HistoryView::ComposeSearch::Activation;
		_composeSearch->activations(
		) | rpl::on_next([=](Activation activation) {
			const auto item = activation.item;
			auto params = ::Window::SectionShow(
				::Window::SectionShow::Way::ClearStack);
			params.highlight = Window::SearchHighlightId(activation.query);
			controller()->showPeerHistory(
				item->history()->peer->id,
				params,
				item->fullId().msg);
		}, _composeSearch->lifetime());

		_composeSearch->destroyRequests(
		) | rpl::take(1) | rpl::on_next([=] {
			_composeSearch = nullptr;

			if (!_inlineBot && !parseInlineBotQuery().username.isEmpty()) {
				updateInlineBotQuery();
			}
			update();
			setInnerFocus();
		}, _composeSearch->lifetime());
	});
	if (!preventsClose(search, Window::SectionCloseReason::KeepSection)) {
		search();
	}
}

bool HistoryWidget::kbWasHidden() const {
	return _history
		&& (_keyboard->forMsgId()
			== FullMsgId(
				_history->peer->id,
				_history->lastKeyboardHiddenId));
}

bool HistoryWidget::forceReplyPending() const {
	return _keyboard->forceReply()
		&& (!_history
			|| !_history->lastKeyboardUsed
			|| (_keyboard->forMsgId()
				!= FullMsgId(_history->peer->id, _history->lastKeyboardId)));
}

void HistoryWidget::showKeyboardHideButton() {
	_botKeyboardHide->setVisible(!_peer->isUser()
		|| !_keyboard->persistent());
}

void HistoryWidget::toggleKeyboard(bool manual) {
	const auto fieldEnabled = canWriteMessage() && !_showAnimation;
	if (_kbShown || _kbReplyTo) {
		_botKeyboardHide->hide();
		if (_kbShown) {
			if (fieldEnabled) {
				_botKeyboardShow->show();
			}
			if (manual && _history) {
				_history->lastKeyboardHiddenId = _keyboard->forMsgId().msg;
			}

			_kbScroll->hide();
			_kbShown = false;

			_field->setMaxHeight(computeMaxFieldHeight());

			_kbReplyTo = nullptr;
			if (!readyToForward()
				&& !_previewDrawPreview
				&& !_editMsgId
				&& !_replyTo
				&& !_suggestOptions) {
				_fieldBarCancel->hide();
				updateMouseTracking();
			}
		} else {
			if (_history) {
				_history->clearLastKeyboard();
			} else {
				updateBotKeyboard();
			}
		}
	} else if (!_keyboard->hasMarkup() && _keyboard->forceReply()) {
		_botKeyboardHide->hide();
		_botKeyboardShow->hide();
		if (fieldEnabled) {
			_botCommandStart->show();
		}
		_kbScroll->hide();
		_kbShown = false;

		_field->setMaxHeight(computeMaxFieldHeight());

		_kbReplyTo = (false
			|| _peer->isChat()
			|| _peer->isChannel()
			|| _keyboard->forceReply())
			? session().data().message(_keyboard->forMsgId())
			: nullptr;
		if (_kbReplyTo && !_editMsgId && !_replyTo && fieldEnabled) {
			updateReplyToName();
			updateReplyEditText(_kbReplyTo);
		}
		if (manual && _history) {
			_history->lastKeyboardHiddenId = 0;
		}
	} else if (fieldEnabled) {
		showKeyboardHideButton();
		_botKeyboardShow->hide();
		_kbScroll->show();
		_kbShown = true;

		const auto maxheight = computeMaxFieldHeight();
		const auto kbheight = std::min(
			_keyboard->height(),
			maxheight - (maxheight / 2));
		_field->setMaxHeight(maxheight - kbheight);

		_kbReplyTo = (false
			|| _peer->isChat()
			|| _peer->isChannel()
			|| forceReplyPending())
			? session().data().message(_keyboard->forMsgId())
			: nullptr;
		if (_kbReplyTo && !_editMsgId && !_replyTo) {
			updateReplyToName();
			updateReplyEditText(_kbReplyTo);
		}
		if (manual && _history) {
			_history->lastKeyboardHiddenId = 0;
		}
	}
	updateControlsGeometry();
	updateAiButtonVisibility();
	updateSendAsFileVisibility();
	updateExpandButtonVisibility();
	updateFieldPlaceholder();
	if (_botKeyboardHide->isHidden()
		&& canWriteMessage()
		&& !_showAnimation) {
		_tabbedSelectorToggle->show();
	} else {
		_tabbedSelectorToggle->hide();
	}
	updateField();
}

void HistoryWidget::startBotCommand() {
	setFieldText(
		{ u"/"_q, TextWithTags::Tags() },
		0,
		Ui::InputField::HistoryAction::NewEntry);
}

void HistoryWidget::setMembersShowAreaActive(bool active) {
	if (!active) {
		_membersDropdownShowTimer.cancel();
	}
	if (active && _peer && (_peer->isChat() || _peer->isMegagroup())) {
		if (_membersDropdown) {
			_membersDropdown->otherEnter();
		} else if (!_membersDropdownShowTimer.isActive()) {
			_membersDropdownShowTimer.callOnce(kShowMembersDropdownTimeoutMs);
		}
	} else if (_membersDropdown) {
		_membersDropdown->otherLeave();
	}
}

void HistoryWidget::showMembersDropdown() {
	if (!_peer) {
		return;
	}
	if (!_membersDropdown) {
		_membersDropdown.create(this, st::membersInnerDropdown);
		_membersDropdown->setOwnedWidget(
			object_ptr<HistoryView::GroupMembersWidget>(this, controller(), _peer));
		_membersDropdown->resizeToWidth(st::membersInnerWidth);

		_membersDropdown->setMaxHeight(countMembersDropdownHeightMax());
		_membersDropdown->moveToLeft(0, _topBar->height());
		_membersDropdown->setHiddenCallback([this] {
			_membersDropdown.destroyDelayed();
		});
	}
	_membersDropdown->otherEnter();
}

bool HistoryWidget::pushTabbedSelectorToThirdSection(
		not_null<Data::Thread*> thread,
		const Window::SectionShow &params) {
	if (!_tabbedPanel) {
		return true;
	} else if (!Data::CanSendAnyOf(
			thread,
			Data::TabbedPanelSendRestrictions())) {
		controller()->columns().setTabbedReplacedWithInfo(true);
		controller()->showPeerInfo(thread, params.withThirdColumn());
		return false;
	}
	controller()->columns().setTabbedReplacedWithInfo(false);
	controller()->resizeForThirdSection();
	controller()->showSection(
		std::make_shared<ChatHelpers::TabbedMemento>(),
		params.withThirdColumn());
	return true;
}

bool HistoryWidget::returnTabbedSelector() {
	createTabbedPanel();
	moveFieldControls();
	return true;
}

void HistoryWidget::createTabbedPanel() {
	setTabbedPanel(std::make_unique<TabbedPanel>(
		this,
		controller(),
		controller()->tabbedSelector()));
}

void HistoryWidget::setTabbedPanel(std::unique_ptr<TabbedPanel> panel) {
	_tabbedPanel = std::move(panel);
	if (const auto raw = _tabbedPanel.get()) {
		_tabbedSelectorToggle->installEventFilter(raw);
		_tabbedSelectorToggle->setColorOverrides(nullptr, nullptr, nullptr);
	} else {
		_tabbedSelectorToggle->setColorOverrides(
			&st::historyAttachEmojiActive,
			&st::historyRecordVoiceFgActive,
			&st::historyRecordVoiceRippleBgActive);
	}
}

void HistoryWidget::toggleTabbedSelectorMode() {
	if (!_history) {
		return;
	}
	if (_tabbedPanel) {
		if (controller()->canShowThirdSection()
			&& !controller()->adaptive().isOneColumn()) {
			controller()->columns().setTabbedSelectorSectionEnabled(true);
			Core::App().saveSettingsDelayed();
			pushTabbedSelectorToThirdSection(
				_history,
				Window::SectionShow::Way::ClearStack);
		} else {
			_tabbedPanel->toggleAnimated();
		}
	} else {
		controller()->closeThirdSection();
	}
}

void HistoryWidget::recountChatWidth() {
	const auto layout = (width() < st::adaptiveChatWideWidth)
		? Window::Adaptive::ChatLayout::Normal
		: Window::Adaptive::ChatLayout::Wide;
	controller()->adaptive().setChatLayout(layout);
}

int HistoryWidget::fieldHeight() const {
	if (!_richDraftPreview->isHidden()) {
		return _richDraftPreview->height();
	}
	return (_canSendTexts || _editMsgId)
		? _field->height()
		: (st::historySendSize.height() - 2 * st::historySendPadding);
}

bool HistoryWidget::fieldOrDisabledShown() const {
	return !_field->isHidden() || !_richDraftPreview->isHidden() || _fieldDisabled;
}

bool HistoryWidget::fieldHasSendText() const {
	return !_field->isHidden() && HasSendText(_field);
}

bool HistoryWidget::hasSendableContent() const {
	return fieldHasSendText() || shouldShowRichDraftPreview();
}

bool HistoryWidget::hideExtraButtons() const {
	return _fieldCharsCountManager.isLimitExceeded()
		|| shouldShowRichDraftPreview();
}

bool HistoryWidget::hasEnoughLinesForAi() const {
	return _history
		&& !_voiceRecordBar->isActive()
		&& Ui::HasEnoughLinesForAi(&session(), _field);
}

bool HistoryWidget::hasEnoughLinesForExpand() const {
	return _history
		&& !_voiceRecordBar->isActive()
		&& Ui::HasEnoughLinesForExpand(_field);
}

bool HistoryWidget::textExceedsMaxSize() const {
	return _history
		&& !_voiceRecordBar->isActive()
		&& (_field->getLastText().size()
			> Data::PremiumLimits(&session()).messageLengthCurrent());
}

void HistoryWidget::updateAiButtonVisibility() {
	const auto hidden = !hasEnoughLinesForAi()
		|| !_send->isVisible()
		|| !_field->isVisible();
	if (_aiButton->isHidden() == hidden) {
		return;
	}
	const auto shown = !hidden;
	_aiButton->setVisible(shown);
	if (shown) {
		updateAiButtonGeometry();
	}
	if (_aiTooltipManager) {
		_aiTooltipManager->updateVisibility(shown);
	}
}

bool HistoryWidget::canShowRichEditor() const {
	return _history
		&& _send->isVisible()
		&& _field->isVisible()
		&& !_voiceRecordBar->isActive()
		&& (editingMessage() || _canSendTexts)
		&& (!textExceedsMaxSize() || editingMessage())
		&& !(_editMsgId
			&& _replyEditMsg
			&& _replyEditMsg->media()
			&& !_replyEditMsg->media()->webpage())
		&& Iv::Editor::CanAuthorRichMessages(&session());
}

void HistoryWidget::updateExpandButtonVisibility() {
	const auto hidden = !canShowRichEditor() || !hasEnoughLinesForExpand();
	if (_expand->isHidden() != hidden) {
		_expand->setVisible(!hidden);
	}
	updateExpandButtonGeometry();
}

void HistoryWidget::updateExpandButtonGeometry() {
	if (_expand->isHidden()) {
		return;
	}
	const auto x = _send->x() + _send->width() - _expand->width();
	_expand->move(QPoint(x, _field->y()) + st::historyAiComposeButtonPosition);
}

void HistoryWidget::initDiscardRichDraftButton() {
	_discardRichDraft->hide();
	_richDraftPreview->shownValue(
	) | rpl::on_next([=] {
		updateDiscardRichDraftVisibility();
	}, lifetime());
	_discardRichDraft->setAccessibleName(
		tr::lng_record_lock_discard(tr::now));
	_discardRichDraft->setClickedCallback([=] {
		if (!shouldShowRichDraftPreview()) {
			return;
		} else if (base::IsCtrlPressed()) {
			clearRichDraft();
			return;
		}
		controller()->show(Ui::MakeConfirmBox({
			.text = tr::lng_iv_editor_discard_draft_sure(tr::now),
			.confirmed = crl::guard(this, [=](Fn<void()> close) {
				clearRichDraft();
				close();
			}),
			.confirmText = tr::lng_record_lock_discard(),
			.confirmStyle = &st::attentionBoxButton,
		}));
	});
}

void HistoryWidget::updateDiscardRichDraftVisibility() {
	const auto top = _richDraftPreview->y()
		+ st::historyAiComposeButtonPosition.y();
	const auto hidden = _richDraftPreview->isHidden()
		|| !_send->isVisible()
		|| _voiceRecordBar->isActive()
		|| (top + _discardRichDraft->height() > _send->y());
	if (_discardRichDraft->isHidden() != hidden) {
		_discardRichDraft->setVisible(!hidden);
	}
	updateDiscardRichDraftGeometry();
}

void HistoryWidget::updateDiscardRichDraftGeometry() {
	if (_discardRichDraft->isHidden()) {
		return;
	}
	const auto anchor = _attachToggle->geometry();
	const auto x = anchor.x()
		+ (anchor.width() - _discardRichDraft->width()) / 2;
	const auto y = _richDraftPreview->y()
		+ st::historyAiComposeButtonPosition.y();
	_discardRichDraft->move(x, y);
}

void HistoryWidget::updateAiButtonGeometry() {
	if (_aiButton->isHidden()) {
		return;
	}
	const auto x = _attachToggle->x() - st::historyAiComposeButtonPosition.x();
	const auto y = _field->y() + st::historyAiComposeButtonPosition.y();
	_aiButton->move(x, y);
	if (_aiTooltipManager) {
		_aiTooltipManager->updateGeometry();
	}
}

void HistoryWidget::updateSendAsFileVisibility() {
	const auto hidden = !textExceedsMaxSize()
		|| _send->isHidden()
		|| _field->isHidden()
		|| editingMessage();
	if (_sendAsFile->isHidden() == hidden) {
		return;
	}
	_sendAsFile->setVisible(!hidden);
	if (!hidden) {
		updateSendAsFileGeometry();
	}
	if (_sendAsFileTooltipManager) {
		_sendAsFileTooltipManager->updateVisibility(!hidden);
	}
}

void HistoryWidget::updateSendAsFileGeometry() {
	if (_sendAsFile->isHidden()) {
		return;
	}
	const auto x = _attachToggle->x() - st::historyAiComposeButtonPosition.x();
	const auto y = _field->y() + st::historyAiComposeButtonPosition.y();
	_sendAsFile->move(x, y);
	if (_sendAsFileTooltipManager) {
		_sendAsFileTooltipManager->updateGeometry();
	}
}

void HistoryWidget::moveFieldControls() {
	auto keyboardHeight = 0;
	auto bottom = height();
	auto maxKeyboardHeight = computeMaxFieldHeight() - fieldHeight();
	_keyboard->resizeToWidth(width(), maxKeyboardHeight);
	if (_kbShown) {
		keyboardHeight = std::min(_keyboard->height(), maxKeyboardHeight);
		bottom -= keyboardHeight;
		_kbScroll->setGeometryToLeft(0, bottom, width(), keyboardHeight);
	}


	auto buttonsBottom = bottom - _attachToggle->height();
	auto left = st::historySendRight;
	if (_botMenu) {
		const auto skip = st::historyBotMenuSkip;
		_botMenu->moveToLeft(left + skip, buttonsBottom + skip);
		left += skip + _botMenu->width();
	}
	if (_replaceMedia) {
		_replaceMedia->moveToLeft(left, buttonsBottom);
	}
	_attachToggle->moveToLeft(left, buttonsBottom);
	left += _attachToggle->width();
	if (_sendAs) {
		_sendAs->moveToLeft(left, buttonsBottom);
		left += _sendAs->width();
	}
	const auto fieldTop = bottom - fieldHeight() - st::historySendPadding;
	_field->moveToLeft(left, fieldTop);
	_richDraftPreview->moveToLeft(left, fieldTop);
	if (_fieldDisabled) {
		_fieldDisabled->moveToLeft(
			left,
			bottom - fieldHeight() - st::historySendPadding);
	}
	auto right = st::historySendRight;
	_send->moveToRight(right, buttonsBottom); right += _send->width();
	_voiceRecordBar->moveToLeft(0, bottom - _voiceRecordBar->height());
	_tabbedSelectorToggle->moveToRight(right, buttonsBottom);
	_botKeyboardHide->moveToRight(right, buttonsBottom);
	right += _botKeyboardHide->width();
	_botKeyboardShow->moveToRight(right, buttonsBottom);
	_botCommandStart->moveToRight(right, buttonsBottom);
	if (_silent) {
		_silent->moveToRight(right, buttonsBottom);
	}
	const auto kbShowShown = _history && !_kbShown && _keyboard->hasMarkup();
	if (kbShowShown || _cmdStartShown || _silent) {
		right += _botCommandStart->width();
	}
	if (_toggleSuggestPost) {
		_toggleSuggestPost->moveToRight(right, buttonsBottom);
		right += _toggleSuggestPost->width();
	}
	if (_giftToUser) {
		_giftToUser->moveToRight(right, buttonsBottom);
		right += _giftToUser->width();
	}
	if (_scheduled) {
		_scheduled->moveToRight(right, buttonsBottom);
		right += _scheduled->width();
	}
	if (_ttlInfo) {
		_ttlInfo->move(width() - right - _ttlInfo->width(), buttonsBottom);
	}
	updateAiButtonGeometry();
	updateSendAsFileGeometry();
	updateExpandButtonGeometry();
	updateDiscardRichDraftGeometry();

	_fieldBarCancel->moveToRight(
		0,
		_field->y() - st::historySendPadding - _fieldBarCancel->height());
	if (_inlineResults) {
		_inlineResults->moveBottom(_field->y() - st::historySendPadding);
	}
	if (_tabbedPanel) {
		_tabbedPanel->moveBottomRight(buttonsBottom, width());
	}
	if (_attachBotsMenu) {
		_attachBotsMenu->moveToLeft(
			0,
			buttonsBottom - _attachBotsMenu->height());
	}

	const auto fullWidthButtonRect = myrtlrect(
		0,
		bottom - _botStart->height(),
		width(),
		_botStart->height());
	_botStart->setGeometry(fullWidthButtonRect);
	_unblock->setGeometry(fullWidthButtonRect);
	_joinChannel->setGeometry(fullWidthButtonRect);
	_muteUnmute->setGeometry(fullWidthButtonRect);
	_discardSecretChat->setGeometry(fullWidthButtonRect);
	_reportMessages->setGeometry(fullWidthButtonRect);
	if (_sendRestriction) {
		_sendRestriction->setGeometry(fullWidthButtonRect);
	}
}

void HistoryWidget::updateFieldSize() {
	const auto kbShowShown = _history && !_kbShown && _keyboard->hasMarkup();
	auto fieldWidth = width()
		- _attachToggle->width()
		- st::historySendRight
		- _send->width()
		- _tabbedSelectorToggle->width();
	if (_botMenu) {
		fieldWidth -= st::historyBotMenuSkip + _botMenu->width();
	}
	if (_sendAs) {
		fieldWidth -= _sendAs->width();
	}
	if (kbShowShown) {
		fieldWidth -= _botKeyboardShow->width();
	}
	if (_cmdStartShown) {
		fieldWidth -= _botCommandStart->width();
	}
	if (_silent && !_silent->isHidden()) {
		fieldWidth -= _silent->width();
	}
	if (_toggleSuggestPost && !_toggleSuggestPost->isHidden()) {
		fieldWidth -= _toggleSuggestPost->width();
	}
	if (_giftToUser && !_giftToUser->isHidden()) {
		fieldWidth -= _giftToUser->width();
	}
	if (_scheduled && !_scheduled->isHidden()) {
		fieldWidth -= _scheduled->width();
	}
	if (_ttlInfo && _ttlInfo->isVisible()) {
		fieldWidth -= _ttlInfo->width();
	}

	if (_fieldDisabled) {
		_fieldDisabled->resize(width(), st::historySendSize.height());
	}
	if (_field->width() != fieldWidth) {
		_field->resize(fieldWidth, _field->height());
	}
	[[maybe_unused]] const auto previewHeight = _richDraftPreview->resizeGetHeight(
		fieldWidth,
		st::historyComposeField.heightMin,
		computeMaxFieldHeight());
	moveFieldControls();
}

void HistoryWidget::clearInlineBot() {
	if (_inlineBot || _inlineLookingUpBot) {
		_inlineBot = nullptr;
		_inlineLookingUpBot = false;
		inlineBotChanged();
		_field->finishAnimating();
	}
	if (_inlineResults) {
		_inlineResults->clearInlineBot();
	}
	if (_autocomplete) {
		_autocomplete->requestRefresh();
	}
}

void HistoryWidget::inlineBotChanged() {
	bool isInlineBot = showInlineBotCancel();
	if (_isInlineBot != isInlineBot) {
		_isInlineBot = isInlineBot;
		updateFieldPlaceholder();
		updateFieldSubmitSettings();
		updateControlsVisibility();
	}
}

void HistoryWidget::fieldResized() {
	moveFieldControls();
	updateAiButtonVisibility();
	updateSendAsFileVisibility();
	updateExpandButtonVisibility();
	updateHistoryGeometry();
	updateField();
}

void HistoryWidget::fieldFocused() {
	if (_list) {
		_list->clearSelected(true);
		_list->hideElementOverlay();
	}
}

void HistoryWidget::updateFieldPlaceholder() {
	_voiceRecordBar->setPauseInsteadSend(_history
		&& _history->peer->starsPerMessageChecked() > 0);

	if (!_editMsgId && _inlineBot && !_inlineLookingUpBot) {
		_field->setPlaceholder(
			rpl::single(_inlineBot->botInfo->inlinePlaceholder.mid(1)),
			_inlineBotUsername.size() + 2);
		return;
	}

	const auto ephemeralReply = session().ephemeralMessages()
		.isEphemeralBotReply(replyTo().messageId);
	_field->setPlaceholder([&]() -> rpl::producer<QString> {
		const auto peer = _history ? _history->peer.get() : nullptr;
		if (_editMsgId) {
			return tr::lng_edit_message_text();
		} else if (!peer) {
			return tr::lng_message_ph();
		} else if ((_kbShown || _keyboard->forceReply())
			&& !_keyboard->placeholder().isEmpty()) {
			return rpl::single(_keyboard->placeholder());
		} else if (const auto stars = ephemeralReply
			? 0
			: peer->starsPerMessageChecked()) {
			return tr::lng_message_stars_ph(
				lt_count,
				rpl::single(stars * 1.));
		} else if (const auto channel = peer->asChannel()
			; channel
			|| (peer->isForum() && Data::IsBotCreatesTopics(peer))) {
			const auto topicRootId = peer->forum()
				? resolveReplyToTopicRootId()
				: MsgId();
			if (!channel
				&& (!topicRootId
					|| topicRootId == Data::ForumTopic::kGeneralId)) {
				return tr::lng_bot_off_thread_ph();
			} else if (topicRootId) {
				const auto topic = peer->forumTopicFor(topicRootId);
				auto title = rpl::single((topic && !topic->title().isEmpty())
					? topic->title()
					: (topicRootId == Data::ForumTopic::kGeneralId)
					? u"General"_q
					: u"Topic"_q
				) | rpl::then(session().changes().topicUpdates(
					Data::TopicUpdate::Flag::Title
				) | rpl::filter([=](const Data::TopicUpdate &update) {
					return (update.topic->peer() == peer)
						&& (update.topic->rootId() == topicRootId);
				}) | rpl::map([=](const Data::TopicUpdate &update) {
					return update.topic->title();
				}));
				const auto phrase = replyTo().messageId
					? tr::lng_forum_reply_in
					: tr::lng_forum_message_in;
				return phrase(lt_topic, std::move(title));
			} else if (channel->isBroadcast()) {
				return session().data().notifySettings().silentPosts(channel)
					? tr::lng_broadcast_silent_ph()
					: tr::lng_broadcast_ph();
			} else if (channel->adminRights() & ChatAdminRight::Anonymous) {
				return tr::lng_send_anonymous_ph();
			} else {
				return tr::lng_message_ph();
			}
		} else {
			return tr::lng_message_ph();
		}
	}());
	updateSendButtonType();
}

bool HistoryWidget::showSendingFilesError(
		const Ui::PreparedList &list) const {
	const auto show = controller()->uiShow();
	const auto ephemeralReply = session().ephemeralMessages()
		.isEphemeralBotReply(replyTo().messageId);
	return Data::ShowSendError(
		show,
		_peer,
		list,
		std::nullopt,
		false,
		ephemeralReply);
}

MsgId HistoryWidget::resolveReplyToTopicRootId() {
	Expects(_peer != nullptr);

	const auto replyToInfo = replyTo();
	const auto replyToMessage = (replyToInfo.messageId.peer == _peer->id)
		? session().data().message(replyToInfo.messageId)
		: nullptr;
	const auto result = replyToMessage
		? replyToMessage->topicRootId()
		: replyToInfo.topicRootId;
	if (result
		&& _peer->isForum()
		&& !_peer->forumTopicFor(result)
		&& _topicsRequested.emplace(result).second) {
		_peer->forum()->requestTopic(result, crl::guard(_list, [=] {
			updateCanSendMessage();
			updateFieldPlaceholder();
			_topicsRequested.remove(result);
		}));
	}
	return result;
}

Data::ForumTopic *HistoryWidget::resolveReplyToTopic() {
	return _peer
		? _peer->forumTopicFor(resolveReplyToTopicRootId())
		: nullptr;
}

bool HistoryWidget::showSendMessageError(
		const TextWithTags &textWithTags,
		bool ignoreSlowmodeCountdown,
		Fn<void(int starsApproved)> withPaymentApproved,
		Api::SendOptions options,
		bool ephemeral) {
	if (!_canSendMessages) {
		return false;
	}
	const auto topicRootId = resolveReplyToTopicRootId();
	auto request = SendingErrorRequest{
		.topicRootId = topicRootId,
		.forward = &_forwardPanel->items(),
		.text = &textWithTags,
		.ignoreSlowmodeCountdown = ignoreSlowmodeCountdown,
		.ignoreRestrictions = ephemeral,
	};
	request.messagesCount = ComputeSendingMessagesCount(_history, request);
	const auto error = GetErrorForSending(_peer, request);
	if (error) {
		Data::ShowSendErrorToast(controller(), _peer, error);
		return true;
	}

	return withPaymentApproved
		&& !ephemeral
		&& !checkSendPayment(
			request.messagesCount,
			options,
			withPaymentApproved);
}

bool HistoryWidget::showSendRichDraftError(
		bool ignoreSlowmodeCountdown,
		Fn<void(int starsApproved)> withPaymentApproved,
		Api::SendOptions options,
		bool ephemeral) {
	if (!_canSendMessages || !_history || !_peer) {
		return false;
	}
	const auto topicRootId = resolveReplyToTopicRootId();
	auto request = SendingErrorRequest{
		.topicRootId = topicRootId,
		.forward = &_forwardPanel->items(),
		.messagesCount = 1,
		.ignoreSlowmodeCountdown = ignoreSlowmodeCountdown,
		.richMessage = true,
		.ignoreRestrictions = ephemeral,
	};
	request.messagesCount = ComputeSendingMessagesCount(_history, request);
	const auto error = GetErrorForSending(_peer, request);
	if (error) {
		Data::ShowSendErrorToast(controller(), _peer, error);
		return true;
	}

	return withPaymentApproved
		&& !ephemeral
		&& !checkSendPayment(
			request.messagesCount,
			options,
			withPaymentApproved);
}

bool HistoryWidget::confirmSendingFiles(const QStringList &files) {
	return confirmSendingFiles(files, QString());
}

bool HistoryWidget::confirmSendingFiles(not_null<const QMimeData*> data) {
	return confirmSendingFiles(data, std::nullopt);
}

bool HistoryWidget::confirmSendingFiles(
		const QStringList &files,
		const QString &insertTextOnCancel) {
	const auto premium = controller()->session().user()->isPremium();
	return confirmSendingFiles(
		Storage::PrepareMediaList(files, st::sendMediaPreviewSize, premium),
		insertTextOnCancel);
}

bool HistoryWidget::confirmSendingFiles(
		Ui::PreparedList &&list,
		const QString &insertTextOnCancel,
		const TextWithTags *caption) {
	if (_editMsgId) {
		if (_canReplaceMedia || _canAddMedia) {
			EditCaptionBox::StartMediaReplace(
				controller(),
				{ _history->peer->id, _editMsgId },
				std::move(list),
				_field->getTextWithTags(),
				suggestOptions(),
				_mediaEditManager.spoilered(),
				_mediaEditManager.invertCaption(),
				crl::guard(_list, [=] { cancelEdit(); }));
			return true;
		}
		controller()->showToast(tr::lng_edit_caption_attach(tr::now));
		return false;
	} else if (!_peer || showSendingFilesError(list)) {
		return false;
	}

	const auto cursor = _field->textCursor();
	const auto position = cursor.position();
	const auto anchor = cursor.anchor();
	const auto text = _field->getTextWithTags();
	auto box = Box<SendFilesBox>(
		controller(),
		std::move(list),
		caption ? *caption : text,
		_peer,
		Api::SendType::Normal,
		sendMenuDetails());
	setupSendFilesConfirmation(box.data());
	_sendFilesBox = box.data();
	_field->setTextWithTags({});
	_stash->setupBox(box.data());
	box->setCancelledCallback(crl::guard(this, [=] {
		restoreFieldText(text, anchor, position, insertTextOnCancel);
	}));
	box->takeTextWithTagsRequests() | rpl::on_next([=](TextWithTags &&text) {
		const auto length = int(text.text.size());
		restoreFieldText(text, length, length, QString());
	}, box->lifetime());

	Window::ActivateWindow(controller());
	controller()->show(std::move(box));

	return true;
}

void HistoryWidget::setupSendFilesConfirmation(
		not_null<SendFilesBox*> box) {
	const auto reply = replyTo();
	const auto keyboardId = _replyTo ? FullMsgId() : reply.messageId;
	box->setReplyTo(reply);
	box->setComposerReplyTo(crl::guard(this, [=] {
		return SendFilesComposerReply{
			.explicitReply = _replyTo.messageId,
			.sendReply = replyTo().messageId,
		};
	}));
	box->setConfirmedCallback(crl::guard(_list, [=](
			std::shared_ptr<Ui::PreparedBundle> bundle,
			Api::SendOptions options,
			FullReplyTo currentReplyTo) {
		if (!currentReplyTo.messageId && replyTo().messageId) {
			cancelReply();
			if (keyboardId
				&& (box->dismissedReplyId() == keyboardId)
				&& _kbReplyTo) {
				toggleKeyboard();
				_kbReplyTo = nullptr;
			}
		}
		options.suggest = suggestOptions();
		sendingFilesConfirmed(
			std::move(bundle),
			options,
			currentReplyTo.messageId ? currentReplyTo : EmptyReplyTo(_peer));
	}), true);
}

void HistoryWidget::sendingFilesConfirmed(
		std::shared_ptr<Ui::PreparedBundle> bundle,
		Api::SendOptions options,
		FullReplyTo reply) {
	if (!_peer) {
		return;
	}
	const auto ephemeralReply = session().ephemeralMessages()
		.isEphemeralBotReply(reply.messageId);
	if (Data::ShowSendError(
			controller()->uiShow(),
			_peer,
			*bundle,
			false,
			ephemeralReply)) {
		return;
	}
	if (bundle->totalCount > 1 && ephemeralReply) {
		controller()->showToast(
			tr::lng_ephemeral_reply_single_message(tr::now));
		return;
	}

	const auto compress = bundle->way.sendImagesAsPhotos();
	const auto type = compress ? SendMediaType::Photo : SendMediaType::File;
	auto action = prepareSendAction(options, reply);
	action.clearDraft = false;
	if (options.skipComposerCleanup) {
		action.options.sendAs = options.sendAs;
	}

	const auto ephemeralCaption = IsEphemeralCommandFile(
		_history,
		*bundle,
		options);
	if (!ephemeralReply && !ephemeralCaption) {
		const auto withPaymentApproved = [=](int approved) {
			auto copy = options;
			copy.starsApproved = approved;
			sendingFilesConfirmed(bundle, copy, reply);
		};
		const auto resendDisplaced = [=](int approved) {
			auto copy = action.options;
			copy.starsApproved = approved;
			copy.skipComposerCleanup = true;
			sendingFilesConfirmed(bundle, copy, reply);
		};
		const auto checked = checkSendPayment(
			bundle->totalCount,
			action.options,
			(options.skipComposerCleanup
				? Fn<void(int)>()
				: crl::guard(_list, withPaymentApproved)),
			crl::guard(_list, resendDisplaced));
		if (!checked) {
			return;
		}
	}

	auto &api = session().api();
	for (auto &group : bundle->groups) {
		const auto album = (group.type != Ui::AlbumType::None)
			? std::make_shared<SendingAlbum>()
			: nullptr;
		api.sendFiles(std::move(group.list), type, album, action);
	}
	if ((_replyTo || action.options.suggest) && cancelReplyOrSuggest()) {
		saveCloudDraft();
	}
}

bool HistoryWidget::confirmSendingFiles(
		QImage &&image,
		QByteArray &&content,
		std::optional<bool> overrideSendImagesAsPhotos,
		const QString &insertTextOnCancel) {
	if (image.isNull()) {
		return false;
	}

	auto list = Storage::PrepareMediaFromImage(
		std::move(image),
		std::move(content),
		st::sendMediaPreviewSize);
	list.overrideSendImagesAsPhotos = overrideSendImagesAsPhotos;
	return confirmSendingFiles(std::move(list), insertTextOnCancel);
}

bool HistoryWidget::canSendFiles(not_null<const QMimeData*> data) const {
	if (!canWriteMessage()) {
		return false;
	} else if (data->hasImage()) {
		return true;
	} else if (const auto urls = Core::ReadMimeUrls(data); !urls.empty()) {
		if (ranges::all_of(urls, &QUrl::isLocalFile)) {
			return true;
		}
	}
	return false;
}

bool HistoryWidget::confirmSendingFiles(
		not_null<const QMimeData*> data,
		std::optional<bool> overrideSendImagesAsPhotos,
		const QString &insertTextOnCancel) {
	if (!canWriteMessage()) {
		if (_composeSearch) {
			_composeSearch->hideAnimated();
		} else {
			return false;
		}
	}

	const auto hasImage = data->hasImage();
	const auto premium = controller()->session().user()->isPremium();

	if (const auto urls = Core::ReadMimeUrls(data); !urls.empty()) {
		const auto folder = Storage::SingleFolderPath(urls);
		if (!folder.isEmpty()) {
			if (overrideSendImagesAsPhotos == false && !_editMsgId) {
				const auto files = Storage::FolderFilesForSending(folder);
				if (!files.isEmpty()) {
					auto list = Storage::PrepareMediaList(
						files,
						st::sendMediaPreviewSize,
						premium);
					confirmSendingFiles(std::move(list), QString());
				}
			} else {
				auto list = Ui::PreparedList();
				list.files.push_back(Storage::PrepareFolderArchive(folder));
				confirmSendingFiles(std::move(list), QString());
			}
			return true;
		}
		auto list = Storage::PrepareMediaList(
			urls,
			st::sendMediaPreviewSize,
			premium);
		if (list.error != Ui::PreparedList::Error::NonLocalUrl) {
			if (list.error == Ui::PreparedList::Error::None
				|| !hasImage) {
				const auto emptyTextOnCancel = QString();
				list.overrideSendImagesAsPhotos = overrideSendImagesAsPhotos;
				confirmSendingFiles(std::move(list), emptyTextOnCancel);
				return true;
			}
		}
	}

	if (auto read = Core::ReadMimeImage(data)) {
		confirmSendingFiles(
			std::move(read.image),
			std::move(read.content),
			overrideSendImagesAsPhotos,
			insertTextOnCancel);
		return true;
	}
	return false;
}

void HistoryWidget::uploadFile(
		const QByteArray &fileContent,
		SendMediaType type) {
	if (!canWriteMessage()) return;

	session().api().sendFile(fileContent, type, prepareSendAction({}));
}

void HistoryWidget::handleHistoryChange(not_null<const History*> history) {
	if (_list && (_history == history || _migrated == history)) {
		handlePendingHistoryUpdate();
		updateBotKeyboard();
		if (!_scroll->isHidden()) {
			const auto unblock = isBlocked();
			const auto botStart = isBotStart();
			const auto joinChannel = isJoinChannel();
			const auto muteUnmute = isMuteUnmute();
			const auto reportMessages = isReportMessages();
			const auto update = false
				|| (_reportMessages->isHidden() == reportMessages)
				|| (!reportMessages && _unblock->isHidden() == unblock)
				|| (!reportMessages
					&& !unblock
					&& _botStart->isHidden() == botStart)
				|| (!reportMessages
					&& !unblock
					&& !botStart
					&& _joinChannel->isHidden() == joinChannel)
				|| (!reportMessages
					&& !unblock
					&& !botStart
					&& !joinChannel
					&& _muteUnmute->isHidden() == muteUnmute);
			if (update) {
				updateControlsVisibility();
				updateControlsGeometry();
			}
		}
	}
}

QPixmap HistoryWidget::grabForShowAnimation(
		const Window::SectionSlideParams &params) {
	if (params.withTopBarShadow) {
		_topShadow->hide();
	}
	_inGrab = true;
	updateControlsGeometry();
	auto result = Ui::GrabWidget(this);
	_inGrab = false;
	updateControlsGeometry();
	if (params.withTopBarShadow) {
		_topShadow->show();
	}
	return result;
}

bool HistoryWidget::skipItemRepaint() {
	auto ms = crl::now();
	if (_lastScrolled + kSkipRepaintWhileScrollMs <= ms) {
		return false;
	}
	_updateHistoryItems.callOnce(
		_lastScrolled + kSkipRepaintWhileScrollMs - ms);
	return true;
}

void HistoryWidget::updateHistoryItemsByTimer() {
	if (!_list) {
		return;
	}

	auto ms = crl::now();
	if (_lastScrolled + kSkipRepaintWhileScrollMs <= ms) {
		_list->update();
	} else {
		_updateHistoryItems.callOnce(
			_lastScrolled + kSkipRepaintWhileScrollMs - ms);
	}
}

void HistoryWidget::handlePendingHistoryUpdate() {
	if (hasPendingResizedItems() || _updateHistoryGeometryRequired) {
		updateHistoryGeometry();
		_list->update();
	}
}

void HistoryWidget::resizeEvent(QResizeEvent *e) {
	//updateTabbedSelectorSectionShown();
	recountChatWidth();
	updateControlsGeometry();
}

void HistoryWidget::updateControlsGeometry() {
	const auto width = this->width();

	_topBar->resizeToWidth(width);
	_topBar->moveToLeft(0, 0);

	const auto tabsLeftSkip = _subsectionTabs
		? _subsectionTabs->leftSkip()
		: 0;
	const auto innerWidth = width - tabsLeftSkip;

	_voiceRecordBar->resizeToWidth(width);

	moveFieldControls();

	_topBars->move(tabsLeftSkip, _topBar->bottomNoMargins()
		+ (_subsectionTabs ? _subsectionTabs->topSkip() : 0));
	const auto groupCallTop = 0;
	if (_groupCallBar) {
		_groupCallBar->move(0, groupCallTop);
		_groupCallBar->resizeToWidth(innerWidth);
	}
	const auto requestsTop = groupCallTop
		+ (_groupCallBar ? _groupCallBar->height() : 0);
	if (_requestsBar) {
		_requestsBar->move(0, requestsTop);
		_requestsBar->resizeToWidth(innerWidth);
	}
	const auto pinnedBarTop = requestsTop
		+ (_requestsBar ? _requestsBar->height() : 0);
	const auto pinnedBar = visiblePinnedBar();
	if (pinnedBar) {
		pinnedBar->move(0, pinnedBarTop);
		pinnedBar->resizeToWidth(innerWidth);
	}
	const auto sponsoredMessageBarTop = pinnedBarTop
		+ (pinnedBar ? pinnedBar->height() : 0);
	if (_sponsoredMessageBar) {
		_sponsoredMessageBar->move(0, sponsoredMessageBarTop);
		_sponsoredMessageBar->resizeToWidth(innerWidth);
	}
	const auto translateTop = sponsoredMessageBarTop
		+ (_sponsoredMessageBar ? _sponsoredMessageBar->height() : 0);
	if (_translateBar) {
		_translateBar->move(0, translateTop);
		_translateBar->resizeToWidth(innerWidth);
	}
	const auto paysStatusTop = translateTop
		+ (_translateBar ? _translateBar->height() : 0);
	if (_paysStatus) {
		_paysStatus->bar().move(0, paysStatusTop);
	}
	const auto contactStatusTop = paysStatusTop
		+ (_paysStatus ? _paysStatus->bar().height() : 0);
	if (_contactStatus) {
		_contactStatus->bar().move(tabsLeftSkip, contactStatusTop);
	}
	const auto businessBotTop = contactStatusTop
		+ (_contactStatus ? _contactStatus->bar().height() : 0);
	if (_businessBotStatus) {
		_businessBotStatus->bar().move(tabsLeftSkip, businessBotTop);
	}
	const auto scrollAreaTop = _topBars->y()
		+ businessBotTop
		+ (_businessBotStatus ? _businessBotStatus->bar().height() : 0);
	_topBars->resize(
		innerWidth,
		scrollAreaTop - _topBars->y() + st::lineWidth);
	if (_scroll->y() != scrollAreaTop || _scroll->x() != tabsLeftSkip) {
		_scroll->moveToLeft(tabsLeftSkip, scrollAreaTop);
		if (_autocomplete) {
			_autocomplete->setBoundings(_scroll->geometry());
		}
		if (_supportAutocomplete) {
			_supportAutocomplete->setBoundings(_scroll->geometry());
		}
	}

	updateHistoryGeometry(
		false,
		false,
		{ ScrollChangeAdd, base::take(_topDelta) });

	updateFieldSize();

	_cornerButtons.updatePositions();
	_pullToNext->updateGeometry();

	if (_membersDropdown) {
		_membersDropdown->setMaxHeight(countMembersDropdownHeightMax());
	}

	const auto isOneColumn = controller()->adaptive().isOneColumn();
	const auto isThreeColumn = controller()->adaptive().isThreeColumn();
	const auto topShadowLeft = (isOneColumn || _inGrab)
		? 0
		: st::lineWidth;
	const auto topShadowRight = (isThreeColumn && !_inGrab && _peer)
		? st::lineWidth
		: 0;
	_topShadow->setGeometryToLeft(
		topShadowLeft,
		_topBar->bottomNoMargins(),
		width - topShadowLeft - topShadowRight,
		st::lineWidth);
}

void HistoryWidget::itemRemoved(not_null<const HistoryItem*> item) {
	if (item == _replyEditMsg && _editMsgId) {
		cancelEdit();
	}
	if (item == _replyEditMsg && _replyTo) {
		cancelReply();
	}
	if (item == _processingReplyItem) {
		_processingReplyTo = {};
		_processingReplyItem = nullptr;
	}
	if (_kbReplyTo && item == _kbReplyTo) {
		toggleKeyboard();
		_kbReplyTo = nullptr;
	}
	const auto i = _itemRevealAnimations.find(item);
	if (i != end(_itemRevealAnimations)) {
		_itemRevealAnimations.erase(i);
		revealItemsCallback();
	}
	const auto j = _itemRevealPending.find(item);
	if (j != _itemRevealPending.end()) {
		_itemRevealPending.erase(j);
	}
}

void HistoryWidget::itemEdited(not_null<HistoryItem*> item) {
	if (item.get() == _replyEditMsg) {
		if (_replyTo && !_editMsgId && IsAnchoredEphemeral(item)) {
			cancelReply();
			return;
		}
		updateReplyEditTexts(true);
	}
}

FullReplyTo HistoryWidget::replyTo() const {
	return _replyTo
		? _replyTo
		: _kbReplyTo
		? FullReplyTo{ _kbReplyTo->fullId() }
		: EmptyReplyTo(_peer);
}

SuggestOptions HistoryWidget::suggestOptions(
		bool skipNoAdminCheck) const {
	const auto checked = skipNoAdminCheck
		|| (_history && _history->suggestDraftAllowed());
	return (checked && _suggestOptions)
		? _suggestOptions->values()
		: SuggestOptions();
}

bool HistoryWidget::hasSavedScroll() const {
	Expects(_history != nullptr);

	return _history->scrollTopItem
		|| (_migrated && _migrated->scrollTopItem);
}

int HistoryWidget::countInitialScrollTop() {
	if (hasSavedScroll()) {
		return _list->historyScrollTop();
	} else if (_showAtMsgId
		&& (IsServerMsgId(_showAtMsgId)
			|| IsClientMsgId(_showAtMsgId)
			|| IsServerMsgId(-_showAtMsgId))) {
		const auto item = getItemFromHistoryOrMigrated(_showAtMsgId);
		const auto itemTop = _list->itemTop(item);
		if (itemTop < 0) {
			if (_showAtMsgParams.silentMissingMessage) {
				const auto id = _showAtMsgId;
				if (const auto view = closestLoadedView(id)) {
					return itemTopForHighlight(view);
				}
			} else {
				controller()->showToast(
					tr::lng_message_not_found(tr::now));
			}
			setMsgId(ShowAtUnreadMsgId);
			return countInitialScrollTop();
		} else {
			const auto view = item->mainView();
			Assert(view != nullptr);

			enqueueMessageHighlight({
				item,
				base::take(_showAtMsgParams.highlight),
			});
			const auto result = itemTopForHighlight(view);
			createUnreadBarIfBelowVisibleArea(result);
			return result;
		}
	} else if (_showAtMsgId == ShowAtTheEndMsgId) {
		return ScrollMax;
	} else if (_showAtMsgId == ShowAtUnreadMsgId
		&& _history->loadedAtTop()
		&& (_history->loadAroundId() == 1)
		&& (!_migrated || !_migrated->unreadCount())) {
		createUnreadBarIfBelowVisibleArea(0);
		return 0;
	} else if (const auto top = unreadBarTop()) {
		return *top;
	} else {
		_history->calculateFirstUnreadMessage();
		return countAutomaticScrollTop();
	}
}

void HistoryWidget::createUnreadBarIfBelowVisibleArea(int withScrollTop) {
	Expects(_history != nullptr);

	if (_history->unreadBar()) {
		return;
	}
	_history->calculateFirstUnreadMessage();
	if (const auto unread = _history->firstUnreadMessage()) {
		if (_list->itemTop(unread) > withScrollTop) {
			createUnreadBarAndResize();
		}
	}
}

void HistoryWidget::createUnreadBarAndResize() {
	if (!_history->firstUnreadMessage()) {
		return;
	}
	const auto was = base::take(_historyInited);
	_history->addUnreadBar();
	if (hasPendingResizedItems()) {
		updateListSize();
	}
	_historyInited = was;
}

int HistoryWidget::countAutomaticScrollTop() {
	Expects(_history != nullptr);
	Expects(_list != nullptr);

	if (const auto unread = _history->firstUnreadMessage()) {
		const auto firstUnreadTop = _list->itemTop(unread);
		const auto possibleUnreadBarTop = _scroll->scrollTopMax()
			+ HistoryView::UnreadBar::height()
			- HistoryView::UnreadBar::marginTop();
		if (firstUnreadTop < possibleUnreadBarTop) {
			createUnreadBarAndResize();
			if (_history->unreadBar() != nullptr) {
				setMsgId(ShowAtUnreadMsgId);
				return countInitialScrollTop();
			}
		}
	}
	return ScrollMax;
}

Data::SendError HistoryWidget::computeSendRestriction() const {
	if (const auto secretChat = _peer ? _peer->asSecretChat() : nullptr) {
		if (secretChat->valid()) {
			switch (secretChat->state()) {
			case SecretChatState::Pending:
				return Data::SendError(
					tr::lng_secret_chat_waiting(
					tr::now,
					lt_user,
					secretChat->user()->shortName()));
			case SecretChatState::Closed:
				return Data::SendError(
					tr::lng_secret_chat_closed(tr::now));
			case SecretChatState::Ready:
				return Data::SendError();
			}
		}
		return Data::SendError(u"Secret chat is not ready."_q);
	}
	if (!_canSendMessages
		&& _peer->amMonoforumAdmin()
		&& !_peer->asChannel()->monoforumDisabled()) {
		return Data::SendError({
			.text = tr::lng_monoforum_choose_to_reply(tr::now),
			.monoforumAdmin = true,
		});
	}
	const auto allWithoutPolls = Data::AllSendRestrictions()
		& ~ChatRestriction::SendPolls;
	return (_peer && !Data::CanSendAnyOf(_peer, allWithoutPolls))
		? Data::RestrictionError(_peer, ChatRestriction::SendOther)
		: Data::SendError();
}

void HistoryWidget::updateSendRestriction() {
	const auto restriction = computeSendRestriction();
	auto key = restriction.text;
	if (const auto lifting = restriction.boostsToLift) {
		key += u":%1:%2"_q.arg(_peer->id.value).arg(lifting);
	}
	if (_sendRestrictionKey == key) {
		return;
	}
	_sendRestrictionKey = key;
	if (!restriction) {
		_sendRestriction = nullptr;
	} else if (restriction.frozen) {
		const auto show = controller()->uiShow();
		_sendRestriction = FrozenWriteRestriction(
			this,
			show,
			FrozenWriteRestrictionType::MessageField);
	} else if (restriction.premiumToLift) {
		_sendRestriction = PremiumRequiredSendRestriction(
			this,
			_peer->asUser(),
			controller());
	} else if (const auto lifting = restriction.boostsToLift) {
		const auto show = controller()->uiShow();
		_sendRestriction = BoostsToLiftWriteRestriction(
			this,
			show,
			_peer,
			lifting);
	} else {
		_sendRestriction = TextErrorSendRestriction(this, restriction.text);
	}
	if (_sendRestriction) {
		_sendRestriction->show();
		moveFieldControls();
	}
}

void HistoryWidget::updateHistoryGeometry(
		bool initial,
		bool loadedDown,
		const ScrollChange &change) {
	const auto guard = gsl::finally([&] {
		_itemRevealPending.clear();
	});
	if (!_history
		|| (initial && _historyInited)
		|| (!initial && !_historyInited && !_firstLoadRequest)) {
		return;
	}
	if (_showAnimation) {
		_updateHistoryGeometryRequired = true;
		return;
	}

	const auto newScrollWidth = width()
		- (_subsectionTabs ? _subsectionTabs->leftSkip() : 0);
	const auto subsectionTabsTop = _topBar->bottomNoMargins();
	auto newScrollHeight = height()
		- subsectionTabsTop
		- (_subsectionTabs ? _subsectionTabs->topSkip() : 0)
		- (_subsectionTabs ? _subsectionTabs->bottomSkip() : 0);
	if (_translateBar) {
		newScrollHeight -= _translateBar->height();
	}
	if (_sponsoredMessageBar) {
		newScrollHeight -= _sponsoredMessageBar->height();
	}
	if (const auto pinnedBar = visiblePinnedBar()) {
		newScrollHeight -= pinnedBar->height();
	}
	if (_groupCallBar) {
		newScrollHeight -= _groupCallBar->height();
	}
	if (_requestsBar) {
		newScrollHeight -= _requestsBar->height();
	}
	if (_paysStatus) {
		newScrollHeight -= _paysStatus->bar().height();
	}
	if (_contactStatus) {
		newScrollHeight -= _contactStatus->bar().height();
	}
	if (_businessBotStatus) {
		newScrollHeight -= _businessBotStatus->bar().height();
	}
	if (isChoosingTheme()) {
		newScrollHeight -= _chooseTheme->height();
	} else if (isBotStart()
		|| (!editingMessage()
			&& (isSearching()
				|| isBlocked()
				|| isJoinChannel()
				|| isMuteUnmute()
				|| isReportMessages()
				|| isDiscardedSecretChat()))) {
		newScrollHeight -= _unblock->height();
	} else {
		if (editingMessage() || _canSendMessages) {
			newScrollHeight -= (fieldHeight() + 2 * st::historySendPadding);
		} else if (_sendRestriction) {
			newScrollHeight -= _sendRestriction->height();
		}
		if (_editMsgId
			|| replyTo()
			|| readyToForward()
			|| _previewDrawPreview
			|| _suggestOptions) {
			newScrollHeight -= st::historyReplyHeight;
		}
		if (_kbShown) {
			newScrollHeight -= _kbScroll->height();
		}
	}
	if (newScrollHeight <= 0) {
		return;
	}
	const auto wasScrollTop = _scroll->scrollTop();
	const auto wasAtBottom = (wasScrollTop >= _scroll->scrollTopMax());
	const auto needResize = (_scroll->width() != newScrollWidth)
		|| (_scroll->height() != newScrollHeight);
	if (needResize) {
		_scroll->resize(newScrollWidth, newScrollHeight);
		// on initial updateListSize we didn't put the _scroll->scrollTop
		// correctly yet so visibleAreaUpdated() call will erase it
		// with the new (undefined) value
		if (!initial) {
			visibleAreaUpdated();
		}
	}
	if (needResize || initial) {
		if (_autocomplete) {
			_autocomplete->setBoundings(_scroll->geometry());
		}
		if (_supportAutocomplete) {
			_supportAutocomplete->setBoundings(_scroll->geometry());
		}
		_cornerButtons.updatePositions();
		controller()->floatPlayerAreaUpdated();
	}
	if (_subsectionTabs) {
		const auto tabsBottomSkip = _subsectionTabs->bottomSkip();
		const auto scrollBottom = _scroll->y() + newScrollHeight;
		const auto areaHeight = scrollBottom
			+ tabsBottomSkip
			- subsectionTabsTop;
		_subsectionTabs->setBoundingRect(
			{ 0, subsectionTabsTop, width(), areaHeight });
	}
	if (_firstLoadRequest) {
		// The scroll area stays visible (and possibly focused) while the
		// first messages are being loaded, so its viewport geometry above
		// is maintained even now. The list layout and the scroll position
		// are still deferred until the requested messages arrive:
		// scrollTopMax etc are not working after recountHistoryGeometry()
		// and the initial scroll position can not be counted yet.
		_updateHistoryGeometryRequired = true;
		return;
	}
	// A pending same-chat target replaces _showAtMsgId once it loads.
	if (_list->isHidden() && (_delayedShowAtRequest || holdListReveal())) {
		_updateHistoryGeometryRequired = true;
		return;
	}

	const auto snapshot = Tgw::ListScroll::Capture(this, wasAtBottom);
	const auto leaveEnd = updateListSize(&snapshot);
	_updateHistoryGeometryRequired = false;

	auto newScrollTop = 0;
	if (initial) {
		newScrollTop = countInitialScrollTop();
		_historyInited = true;
		_scrollToAnimation.stop();
	} else if (wasAtBottom
		&& !leaveEnd
		&& !loadedDown
		&& !_history->unreadBar()) {
		newScrollTop = countAutomaticScrollTop();
	} else {
		newScrollTop = std::min(
			_list->historyScrollTop(),
			_scroll->scrollTopMax());
		if (change.type == ScrollChangeAdd) {
			newScrollTop += change.value;
		} else if (change.type == ScrollChangeNoJumpToBottom) {
			newScrollTop = wasScrollTop;
		}
	}
	const auto toY = std::clamp(newScrollTop, 0, _scroll->scrollTopMax());
	if (_list->isHidden()) {
		if (const auto hold = _listRevealHold.get()) {
			hold->timer.cancel();
			hold->lifetime.destroy();
		}
		_list->show();
	}
	synteticScrollToY(toY);
	if (initial && _showAtMsgId) {
		const auto timestamp = base::take(_showAtMsgParams.videoTimestamp);
		if (timestamp.has_value()) {
			HistoryView::OpenTimedVideo(
				controller(),
				FullMsgId(_peer->id, _showAtMsgId),
				canWriteMessage(),
				*timestamp);
		}
	}
}

bool HistoryWidget::holdListReveal() {
	Expects(_list != nullptr);

	auto hold = _listRevealHold.get();
	if (hold && hold->releasePending) {
		return true;
	}
	auto waitFor = base::flat_set<not_null<PeerData*>>();
	auto stale = false;
	for (const auto history : { _migrated, _history }) {
		if (!history) {
			continue;
		}
		for (const auto &block : history->blocks) {
			for (const auto &view : block->messages) {
				const auto item = view->data();
				if (const auto peer = HistoryView::FirstRevealWaitPeer(item)) {
					waitFor.emplace(peer);
				} else if (item->hasHiddenLinks() && !item->hideLinks()) {
					stale = true;
				}
			}
		}
	}
	if (waitFor.empty() && (!stale || (hold && hold->refreshAwaited))) {
		return false;
	} else if (!hold) {
		hold = _list->lifetime().make_state<ListRevealHold>();
		hold->timer.setCallback([=] { scheduleListReveal(hold); });
		_listRevealHold = hold;
	}
	const auto now = crl::now();
	if (!waitFor.empty()) {
		if (!hold->deadline) {
			hold->deadline = now + HistoryView::kFirstRevealTimeout;
		}
		if (now < hold->deadline) {
			for (const auto &peer : waitFor) {
				if (hold->watched.emplace(peer).second) {
					peer->barSettingsValue(
					) | rpl::to_empty | rpl::on_next([=] {
						scheduleListReveal(hold);
					}, hold->lifetime);
				}
			}
			if (!hold->timer.isActive()) {
				hold->timer.callOnce(hold->deadline - now);
			}
			return true;
		}
	}
	if (stale && !hold->refreshAwaited) {
		scheduleListReveal(hold);
		return true;
	}
	return false;
}

void HistoryWidget::scheduleListReveal(not_null<ListRevealHold*> hold) {
	hold->releasePending = true;
	const auto generation = ++hold->generation;

	// WHY: PeerData::setBarSettings() notifies before it queues the
	// hidden-links refresh, so only the second hop runs after it.
	crl::on_main(hold, [=] {
		if (hold->generation != generation) {
			return;
		}
		crl::on_main(hold, [=] {
			if (hold->generation == generation) {
				finishListReveal(hold);
			}
		});
	});
}

void HistoryWidget::finishListReveal(not_null<ListRevealHold*> hold) {
	hold->releasePending = false;
	hold->refreshAwaited = true;
	if (_listRevealHold.get() == hold.get()
		&& _list
		&& _list->isHidden()
		&& !_showAnimation) {
		doneShow();
	}
}

void HistoryWidget::resumeListReveal() {
	if (_list && _list->isHidden() && !_showAnimation) {
		doneShow();
	}
}

void HistoryWidget::revealItemsCallback() {
	auto height = 0;
	if (!_historyInited) {
		_itemRevealAnimations.clear();
	}
	for (auto i = begin(_itemRevealAnimations)
		; i != end(_itemRevealAnimations);) {
		if (!i->second.animation.animating()) {
			i = _itemRevealAnimations.erase(i);
		} else {
			height += i->second.current();
			++i;
		}
	}
	if (_itemsRevealHeight != height) {
		const auto wasScrollTop = _scroll->scrollTop();
		const auto wasAtBottom = (wasScrollTop >= _scroll->scrollTopMax());
		if (!wasAtBottom) {
			height = 0;
			_itemRevealAnimations.clear();
		}

		_itemsRevealHeight = height;
		_list->changeItemsRevealHeight(_itemsRevealHeight);

		const auto newScrollTop = (wasAtBottom && !_history->unreadBar())
			? countAutomaticScrollTop()
			: _list->historyScrollTop();
		const auto toY = std::clamp(newScrollTop, 0, _scroll->scrollTopMax());
		synteticScrollToY(toY);
		_itemsRevealHeightChanges.fire({});
	}
}

void HistoryWidget::liftItemReveal(not_null<HistoryItem*> item, int lift) {
	const auto i = _itemRevealAnimations.find(item);
	if (i != end(_itemRevealAnimations)
		&& Ui::LiftItemReveal(&i->second, nullptr, item, lift)) {
		revealItemsCallback();
	}
}

void HistoryWidget::startItemRevealAnimations() {
	for (const auto &item : base::take(_itemRevealPending)) {
		if (const auto view = item->mainView()) {
			if (const auto top = _list->itemTop(view); top >= 0) {
				if (const auto height = view->height()) {
					const auto reveal = startMessageSendingAnimation(item);
					if (!_itemRevealAnimations.contains(item)) {
						auto &animation = _itemRevealAnimations[item];
						_itemsRevealHeight += Ui::StartItemReveal(
							animation,
							height,
							reveal ? reveal->height : nullptr);
						animation.animation.start(
							[=] { revealItemsCallback(); },
							0.,
							1.,
							reveal ? reveal->duration : st::itemRevealDuration,
							reveal ? anim::linear : anim::easeOutCirc);
						if (item->out() || _history->peer->isSelf()) {
							_list->theme()->rotateComplexGradientBackground();
						}
					}
				}
			}
		}
	}
}

auto HistoryWidget::startMessageSendingAnimation(
		not_null<HistoryItem*> item)
-> std::optional<Ui::MessageSendingReveal> {
	if (Ui::TooWideForTextSending(_list->elementChatMode(), width(), item)) {
		controller()->sendingAnimation().dropPendingSnapshot(item);
		return std::nullopt;
	}
	auto &sendingAnimation = controller()->sendingAnimation();
	if (!sendingAnimation.checkExpectedType(item)) {
		return std::nullopt;
	}
	Assert(item->mainView() != nullptr);

	auto changes = rpl::merge(
		_scroll->innerResizes() | rpl::to_empty,
		session().data().newItemAdded() | rpl::to_empty,
		geometryValue() | rpl::to_empty,
		_scroll->geometryValue() | rpl::to_empty,
		_list->geometryValue() | rpl::to_empty);
	const auto globalTopLeft = [=](bool live) -> std::optional<QPoint> {
		const auto view = item->mainView();
		const auto top = view ? _list->itemTop(view) : -1;
		if (top < 0) {
			return std::nullopt;
		}
		const auto shortList = (_list->height() == _scroll->height());
		const auto additional = (!live && shortList) ? view->height() : 0;
		return _list->mapToGlobal(QPoint(0, top - additional));
	};

	return sendingAnimation.startAnimation({
		.globalTopLeft = globalTopLeft,
		.changes = std::move(changes),
		.revealChanges = _itemsRevealHeightChanges.events(),
		.view = [=] { return item->mainView(); },
		.paintContext = [=] { return _list->preparePaintContext({}); },
	});
}

bool HistoryWidget::updateListSize(const Tgw::ScrollSnapshot *restore) {
	Expects(_list != nullptr);

	const auto direct = restore
		? Tgw::ScrollSnapshot()
		: Tgw::ListScroll::CaptureDirect(this);
	_list->recountHistoryGeometry(!_historyInited);
	auto washidden = _scroll->isHidden();
	if (washidden) {
		_scroll->show();
	}
	startItemRevealAnimations();
	_list->setItemsRevealHeight(_itemsRevealHeight);
	_list->updateSize();
	if (washidden) {
		_scroll->hide();
	}
	_updateHistoryGeometryRequired = true;
	return Tgw::ListScroll::Keep(this, restore ? *restore : direct);
}

bool HistoryWidget::hasPendingResizedItems() const {
	if (!_list) {
		// Based on the crash reports there is a codepath (at least on macOS)
		// that leads from _list = _scroll->setOwnedWidget(...) right into
		// the HistoryWidget::paintEvent (by sending fake mouse move events
		// inside scroll area -> hiding tooltip window -> exposing the main
		// window -> syncing it backing store synchronously).
		//
		// So really we could get here with !_list && (_history != nullptr).
		return false;
	}
	return (_history && _history->hasPendingResizedItems())
		|| (_migrated && _migrated->hasPendingResizedItems());
}

std::optional<int> HistoryWidget::unreadBarTop() const {
	const auto bar = [&]() -> HistoryView::Element* {
		if (const auto bar = _migrated ? _migrated->unreadBar() : nullptr) {
			return bar;
		}
		return _history->unreadBar();
	}();
	if (bar) {
		const auto result = _list->itemTop(bar)
			+ HistoryView::UnreadBar::marginTop();
		if (bar->Has<HistoryView::DateBadge>()) {
			return result + bar->Get<HistoryView::DateBadge>()->height();
		}
		return result;
	}
	return std::nullopt;
}

void HistoryWidget::addMessagesToFront(
		not_null<PeerData*> peer,
		const QVector<MTPMessage> &messages) {
	_list->messagesReceived(peer, messages);
	if (!_firstLoadRequest) {
		updateHistoryGeometry();
		updateBotKeyboard();
	}
}

void HistoryWidget::addMessagesToBack(
		not_null<PeerData*> peer,
		const QVector<MTPMessage> &messages) {
	const auto checkForUnreadStart = [&] {
		if (_history->unreadBar() || !_history->trackUnreadMessages()) {
			return false;
		}
		_history->calculateFirstUnreadMessage();
		return !_history->firstUnreadMessage();
	}();
	_list->messagesReceivedDown(peer, messages);
	if (checkForUnreadStart) {
		_history->calculateFirstUnreadMessage();
		createUnreadBarAndResize();
	}
	if (!_firstLoadRequest) {
		updateHistoryGeometry(false, true, { ScrollChangeNoJumpToBottom, 0 });
	}
	injectSponsoredMessages();
}

void HistoryWidget::updateBotKeyboard(History *h, bool force) {
	if (h && h != _history && h != _migrated) {
		return;
	}

	const auto wasVisible = _kbShown || _kbReplyTo;
	const auto wasMsgId = _keyboard->forMsgId();
	auto changed = false;
	if ((_replyTo && !_replyEditMsg) || _editMsgId || !_history) {
		changed = _keyboard->updateMarkup(nullptr, force);
	} else if (_replyTo && _replyEditMsg) {
		changed = _keyboard->updateMarkup(_replyEditMsg, force);
	} else {
		const auto keyboardItem = _history->lastKeyboardId
			? session().data().message(
				_history->peer,
				_history->lastKeyboardId)
			: nullptr;
		changed = _keyboard->updateMarkup(keyboardItem, force);
	}
	const auto controlsChanged = updateCmdStartShown();
	if (!changed) {
		if (controlsChanged) {
			updateControlsGeometry();
		}
		return;
	} else if (_keyboard->forMsgId() != wasMsgId) {
		_kbScroll->scrollTo({ 0, 0 });
	}

	const auto hasMarkup = _keyboard->hasMarkup();
	const auto forceReply = _keyboard->forceReply()
		&& (!_replyTo || !_replyEditMsg);
	if (hasMarkup || forceReply) {
		if (_keyboard->singleUse()
			&& _keyboard->hasMarkup()
			&& (_keyboard->forMsgId()
				== FullMsgId(_history->peer->id, _history->lastKeyboardId))
			&& _history->lastKeyboardUsed) {
			_history->lastKeyboardHiddenId = _history->lastKeyboardId;
		}
		if (!isSearching()
			&& !isBotStart()
			&& !isBlocked()
			&& _canSendMessages
			&& (wasVisible
				|| (_replyTo && _replyEditMsg)
				|| (!hasSendableContent() && !kbWasHidden()))) {
			if (!_showAnimation) {
				if (hasMarkup) {
					_kbScroll->show();
					_tabbedSelectorToggle->hide();
					showKeyboardHideButton();
				} else {
					_kbScroll->hide();
					_tabbedSelectorToggle->show();
					_botKeyboardHide->hide();
				}
				_botKeyboardShow->hide();
				_botCommandStart->hide();
			}
			const auto maxheight = computeMaxFieldHeight();
			const auto kbheight = hasMarkup
				? std::min(_keyboard->height(), maxheight - (maxheight / 2))
				: 0;
			_field->setMaxHeight(maxheight - kbheight);
			_kbShown = hasMarkup;
			_kbReplyTo = (_peer->isChat()
					|| _peer->isChannel()
					|| forceReplyPending())
				? session().data().message(_keyboard->forMsgId())
				: nullptr;
			if (_kbReplyTo && !_replyTo) {
				updateReplyToName();
				updateReplyEditText(_kbReplyTo);
			}
		} else {
			if (!_showAnimation) {
				_kbScroll->hide();
				_tabbedSelectorToggle->show();
				_botKeyboardHide->hide();
				_botKeyboardShow->show();
				_botCommandStart->hide();
			}
			_field->setMaxHeight(computeMaxFieldHeight());
			_kbShown = false;
			_kbReplyTo = nullptr;
			if (!readyToForward()
				&& !_previewDrawPreview
				&& !_replyTo
				&& !_suggestOptions) {
				_fieldBarCancel->hide();
				updateMouseTracking();
			}
		}
	} else {
		if (!_scroll->isHidden()) {
			_kbScroll->hide();
			_tabbedSelectorToggle->show();
			_botKeyboardHide->hide();
			_botKeyboardShow->hide();
			_botCommandStart->setVisible(!_editMsgId);
		}
		_field->setMaxHeight(computeMaxFieldHeight());
		_kbShown = false;
		_kbReplyTo = nullptr;
		if (!readyToForward()
			&& !_previewDrawPreview
			&& !_replyTo
			&& !_editMsgId
			&& !_suggestOptions) {
			_fieldBarCancel->hide();
			updateMouseTracking();
		}
	}
	refreshTopBarActiveChat();
	updateFieldPlaceholder();
	updateControlsGeometry();
	update();
}

void HistoryWidget::botCallbackSent(not_null<HistoryItem*> item) {
	if (!item->isRegular() || _peer != item->history()->peer) {
		return;
	}

	const auto keyId = _keyboard->forMsgId();
	const auto lastKeyboardUsed = (keyId == FullMsgId(_peer->id, item->id))
		&& (keyId == FullMsgId(_peer->id, _history->lastKeyboardId));

	session().data().requestItemRepaint(item);

	if (_replyTo.messageId == item->fullId()) {
		cancelReply();
	}
	if (_keyboard->singleUse()
		&& _keyboard->hasMarkup()
		&& lastKeyboardUsed) {
		if (_kbShown) {
			toggleKeyboard(false);
		}
		_history->lastKeyboardUsed = true;
	}
}

int HistoryWidget::computeMaxFieldHeight() const {
	const auto pinnedBar = visiblePinnedBar();
	const auto available = height()
		- _topBar->height()
		- (_paysStatus ? _paysStatus->bar().height() : 0)
		- (_contactStatus ? _contactStatus->bar().height() : 0)
		- (_businessBotStatus ? _businessBotStatus->bar().height() : 0)
		- (_sponsoredMessageBar ? _sponsoredMessageBar->height() : 0)
		- (pinnedBar ? pinnedBar->height() : 0)
		- (_groupCallBar ? _groupCallBar->height() : 0)
		- (_requestsBar ? _requestsBar->height() : 0)
		- ((_editMsgId
			|| replyTo()
			|| readyToForward()
			|| _previewDrawPreview)
			? st::historyReplyHeight
			: 0)
		- (2 * st::historySendPadding)
		- st::historyReplyHeight; // at least this height for history.
	return std::min(st::historyComposeFieldMaxHeight, available);
}

bool HistoryWidget::cornerButtonsIgnoreVisibility() {
	return _showAnimation != nullptr;
}

std::optional<bool> HistoryWidget::cornerButtonsDownShown() {
	if (!_list || _firstLoadRequest) {
		return false;
	}
	if (_voiceRecordBar->isLockPresent()
		|| _voiceRecordBar->isTTLButtonShown()) {
		return false;
	}
	if (!_history->loadedAtBottom() || _cornerButtons.replyReturn()) {
		return true;
	}
	const auto top = _scroll->scrollTop() + st::historyToDownShownAfter;
	if (top < _scroll->scrollTopMax()) {
		return true;
	}

	const auto haveUnreadBelowBottom = [&](History *history) {
		if (!_list
			|| !history
			|| history->unreadCount() <= 0
			|| !history->trackUnreadMessages()) {
			return false;
		}
		const auto unread = history->firstUnreadMessage();
		if (!unread) {
			return false;
		}
		const auto top = _list->itemTop(unread);
		return (top >= _scroll->scrollTop() + _scroll->height());
	};
	if (haveUnreadBelowBottom(_history)
		|| haveUnreadBelowBottom(_migrated)) {
		return true;
	}
	return false;
}

bool HistoryWidget::cornerButtonsUnreadMayBeShown() {
	return !_firstLoadRequest && !_voiceRecordBar->isLockPresent();
}

bool HistoryWidget::cornerButtonsHas(HistoryView::CornerButtonType type) {
	return true;
}

void HistoryWidget::mousePressEvent(QMouseEvent *e) {
	if (!_list) {
		// Remove focus from the chats list search.
		setFocus();

		// Set it back to the chats list so that typing filter chats.
		controller()->widget()->setInnerFocus();
		return;
	}
	const auto isReadyToForward = readyToForward();
	if (_editMsgId
		&& (_inDetails || _inMediaEdit)
		&& (e->button() == Qt::RightButton)) {
		_mediaEditManager.showMenu(
			_list,
			fieldHasSendText(),
			controller()->uiShow());
	} else if (_inMediaEdit && canEditMediaPreview()) {
		EditCaptionBox::StartMediaEdit(
			controller(),
			_photoEditMedia,
			{ _history->peer->id, _editMsgId },
			_field->getTextWithTags(),
			suggestOptions(),
			_mediaEditManager.spoilered(),
			_mediaEditManager.invertCaption(),
			crl::guard(_list, [=] { cancelEdit(); }));
	} else if (!_inDetails) {
		return;
	} else if (_previewDrawPreview) {
		editDraftOptions();
	} else if (_editMsgId) {
		if (_suggestOptions) {
			_suggestOptions->edit();
		} else {
			controller()->showPeerHistory(
				_peer,
				Window::SectionShow::Way::Forward,
				_editMsgId);
		}
	} else if (_replyTo
		&& ((e->modifiers() & Qt::ControlModifier)
			|| (e->button() != Qt::LeftButton))) {
		jumpToReply(_replyTo);
	} else if (_replyTo
		|| (isReadyToForward && e->button() == Qt::LeftButton)) {
		editDraftOptions();
	} else if (isReadyToForward) {
		_forwardPanel->editToNextOption();
	} else if (_kbReplyTo) {
		controller()->showPeerHistory(
			_kbReplyTo->history()->peer->id,
			Window::SectionShow::Way::Forward,
			_kbReplyTo->id);
	} else if (_suggestOptions) {
		_suggestOptions->edit();
	}
}

void HistoryWidget::editDraftOptions() {
	Expects(_history != nullptr);

	const auto history = _history;
	const auto reply = _replyTo;
	const auto suggest = suggestOptions();
	const auto webpage = _preview->draft();
	const auto forward = _forwardPanel->draft();

	const auto done = [=](
			FullReplyTo replyTo,
			Data::WebPageDraft webpage,
			Data::ForwardDraft forward) {
		if (replyTo) {
			replyToMessage(replyTo);
		} else {
			cancelReply();
		}
		history->setForwardDraft(MsgId(), PeerId(), std::move(forward));
		_preview->apply(webpage);
	};
	const auto replyToId = reply.messageId;
	const auto highlight = crl::guard(this, [=](FullReplyTo to) {
		jumpToReply(to);
	});

	using namespace HistoryView::Controls;
	EditDraftOptions({
		.show = controller()->uiShow(),
		.history = history,
		.draft = Data::Draft(_field, reply, suggest, _preview->draft()),
		.usedLink = _preview->link(),
		.forward = _forwardPanel->draft(),
		.links = _preview->links(),
		.resolver = _preview->resolver(),
		.done = done,
		.highlight = highlight,
		.clearOldDraft = [=] {
			ClearDraftReplyTo(history, MsgId(), PeerId(), replyToId);
		},
	});
}

void HistoryWidget::jumpToReply(FullReplyTo to) {
	if (const auto item = session().data().message(to.messageId)) {
		JumpToMessageClickHandler(item, {}, to.highlight())->onClick({});
	}
}

void HistoryWidget::keyPressEvent(QKeyEvent *e) {
	if (!_history) return;

	const auto commonModifiers = e->modifiers() & kCommonModifiers;
	const auto scrollByKey = [&] {
		Tgw::ListScroll::Input(this);
		_scroll->keyPressEvent(e);
	};
	if (e->key() == Qt::Key_Escape) {
		if (hasFocus()) {
			escape();
		} else {
			e->ignore();
		}
	} else if (e->key() == Qt::Key_Back) {
		_cancelRequests.fire({});
	} else if (e->key() == Qt::Key_PageDown) {
		scrollByKey();
	} else if (e->key() == Qt::Key_PageUp) {
		scrollByKey();
	} else if (e->key() == Qt::Key_Down && !commonModifiers) {
		scrollByKey();
	} else if (e->key() == Qt::Key_Up && !commonModifiers) {
		if (!_field->empty()
			|| !canWriteMessage()
			|| _editMsgId
			|| _replyTo) {
			scrollByKey();
		} else {
			const auto last = _history->lastMessage();
			if (last && last->isLocal()) {
				if (last->media() && last->media()->allowsEdit()) {
					if (const auto view = last->mainView()) {
						controller()->show(Box(Ui::EditCaptionBox, view));
					}
				} else {
					scrollByKey();
				}
				return;
			}
			const auto item = _history
				? _history->lastEditableMessage()
				: nullptr;
			if (item) {
				editMessage(item, {});
			} else {
				scrollByKey();
			}
		}
	} else if (e->key() == Qt::Key_Up
		&& commonModifiers == Qt::ControlModifier) {
		if (!replyToPreviousMessage()) {
			e->ignore();
		}
	} else if (e->key() == Qt::Key_Down
		&& commonModifiers == Qt::ControlModifier) {
		if (!replyToNextMessage()) {
			e->ignore();
		}
	} else if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
		if (!_botStart->isHidden()) {
			sendBotStartCommand();
		}
		if (!_canSendMessages) {
			const auto submitting = Ui::InputField::ShouldSubmit(
				Core::App().settings().sendSubmitWay(),
				e->modifiers());
			if (submitting) {
				sendWithModifiers(e->modifiers());
			}
		}
	} else if ((e->key() == Qt::Key_O)
		&& (e->modifiers() == Qt::ControlModifier)) {
		chooseAttach();
	} else {
		e->ignore();
	}
}

void HistoryWidget::handlePeerMigration() {
	const auto current = _peer->migrateToOrMe();
	const auto chat = current->migrateFrom();
	if (!chat) {
		return;
	}
	const auto channel = current->asChannel();
	Assert(channel != nullptr);

	if (_peer != channel) {
		showHistory(
			channel->id,
			(_showAtMsgId > 0) ? (-_showAtMsgId) : _showAtMsgId);
		channel->session().api().chatParticipants().requestCountDelayed(
			channel);
	} else {
		_migrated = _history->migrateFrom();
		_list->notifyMigrateUpdated();
		setupPinnedTracker();
		setupGroupCallBar();
		setupRequestsBar();
		updateHistoryGeometry();
	}
	const auto from = chat->owner().historyLoaded(chat);
	const auto to = channel->owner().historyLoaded(channel);
	if (from
		&& to
		&& !from->isEmpty()
		&& (!from->loadedAtBottom() || !to->loadedAtTop())) {
		from->clear(History::ClearType::Unload);
	}
}

HistoryItem *HistoryWidget::lookupReplyNavItem(FullMsgId itemId) const {
	if (!_history) {
		return nullptr;
	} else if (const auto regular = session().data().message(itemId)) {
		return regular;
	}
	for (const auto &item : _history->clientSideMessages()) {
		if (item->fullId() == itemId) {
			return item;
		}
	}
	return nullptr;
}

bool HistoryWidget::replyToPreviousMessage() {
	if (!_history
		|| _editMsgId
		|| _history->isForum()
		|| (_replyTo && _replyTo.messageId.peer != _history->peer->id)) {
		return false;
	}
	const auto fullId = FullMsgId(
		_history->peer->id,
		(_field->isVisible()
			? _replyTo.messageId.msg
			: _highlighter.latestSingleHighlightedMsgId()));
	const auto skipLocal = [](HistoryView::Element *from) {
		auto view = from;
		while (view
			&& !CanReplyToItem(view->data())) {
			view = view->previousDisplayedInBlocks();
		}
		return view;
	};
	if (const auto item = lookupReplyNavItem(fullId)) {
		if (const auto view = item->mainView()) {
			if (const auto target = skipLocal(
					view->previousDisplayedInBlocks())) {
				const auto previous = target->data();
				controller()->showMessage(previous);
				if (_field->isVisible()) {
					replyToMessage(previous);
				}
				return true;
			}
		}
	} else if (const auto target = skipLocal(
			_history->findLastDisplayed())) {
		const auto previous = target->data();
		controller()->showMessage(previous);
		if (_field->isVisible()) {
			replyToMessage(previous);
		}
		return true;
	}
	return false;
}

bool HistoryWidget::replyToNextMessage() {
	if (!_history
		|| _editMsgId
		|| _history->isForum()
		|| (_replyTo && _replyTo.messageId.peer != _history->peer->id)) {
		return false;
	}
	const auto fullId = FullMsgId(
		_history->peer->id,
		(_field->isVisible()
			? _replyTo.messageId.msg
			: _highlighter.latestSingleHighlightedMsgId()));
	if (const auto item = lookupReplyNavItem(fullId)) {
		if (const auto view = item->mainView()) {
			auto next = view->nextDisplayedInBlocks();
			while (next
				&& !CanReplyToItem(next->data())) {
				next = next->nextDisplayedInBlocks();
			}
			if (next) {
				const auto item = next->data();
				controller()->showMessage(item);
				if (_field->isVisible()) {
					replyToMessage(item);
				}
			} else {
				_highlighter.clear();
				cancelReply(false);
			}
			return true;
		}
	}
	return false;
}

bool HistoryWidget::showSlowmodeError() {
	const auto text = [&] {
		if (const auto left = _peer->slowmodeSecondsLeft()) {
			return tr::lng_slowmode_enabled(
				tr::now,
				lt_left,
				Ui::FormatDurationWordsSlowmode(left));
		} else if (_peer->slowmodeApplied()) {
			if (const auto item = _history->latestSendingMessage()) {
				if (item->mainView()) {
					animatedScrollToItem(item->id);
					enqueueMessageHighlight({ item });
				}
				return tr::lng_slowmode_no_many(tr::now);
			}
		}
		return QString();
	}();
	if (text.isEmpty()) {
		return false;
	}
	controller()->showToast(text);
	return true;
}

void HistoryWidget::sendInlineResult(InlineBots::ResultSelected result) {
	if (!_peer || !_canSendMessages) {
		return;
	} else if (showSlowmodeError()) {
		return;
	} else if (const auto error = result.result->getErrorOnSend(_history)) {
		Data::ShowSendErrorToast(controller(), _peer, error);
		return;
	} else if (closeModesHidingReply()
		|| ShowEphemeralReplyTextOnlyError(
			controller()->uiShow(),
			&session(),
			replyTo().messageId)) {
		return;
	}

	const auto reply = replyTo();
	const auto withPaymentApproved = [=](int approved) {
		if (CanRetryPaidMedia(&session(), reply, replyTo())) {
			auto copy = result;
			copy.options.starsApproved = approved;
			sendInlineResult(copy);
		}
	};

	auto action = prepareSendAction(result.options);
	action.generateLocal = true;

	const auto checked = checkSendPayment(
		1,
		action.options,
		crl::guard(_list, withPaymentApproved));
	if (!checked) {
		return;
	}

	controller()->sendingAnimation().appendSending(
		result.messageSendingFrom);
	session().api().sendInlineResult(
		result.bot,
		result.result.get(),
		action,
		result.messageSendingFrom.localId);

	clearFieldText();
	saveDraftWithTextNow();

	session().recentInlineBots().bump(result.bot);

	hideSelectorControlsAnimated();

	setInnerFocus();
}

void HistoryWidget::updatePinnedViewer() {
	if (_firstLoadRequest
		|| _delayedShowAtRequest
		|| _scroll->isHidden()
		|| !_history
		|| !_historyInited
		|| !_pinnedTracker) {
		return;
	}
	const auto visibleBottom = _scroll->scrollTop() + _scroll->height();
	auto [view, offset] = _list->findViewForPinnedTracking(visibleBottom);
	const auto lessThanId = !view
		? (ServerMaxMsgId - 1)
		: (view->history() != _history)
		? (view->data()->id + (offset > 0 ? 1 : 0) - ServerMaxMsgId)
		: (view->data()->id + (offset > 0 ? 1 : 0));
	const auto lastClickedId = !_pinnedClickedId
		? (ServerMaxMsgId - 1)
		: (!_migrated || peerIsChannel(_pinnedClickedId.peer))
		? _pinnedClickedId.msg
		: (_pinnedClickedId.msg - ServerMaxMsgId);
	if (_pinnedClickedId
		&& lessThanId <= lastClickedId
		&& !_scrollToAnimation.animating()) {
		_pinnedClickedId = FullMsgId();
	}
	if (_pinnedClickedId && !_minPinnedId) {
		_minPinnedId = Data::ResolveMinPinnedId(
			_peer,
			MsgId(0), // topicRootId
			PeerId(0), // monoforumPeerId
			_migrated ? _migrated->peer.get() : nullptr);
	}
	if (_pinnedClickedId
		&& _minPinnedId
		&& (_minPinnedId >= _pinnedClickedId)) {
		// After click on the last pinned message we should the top one.
		_pinnedTracker->trackAround(ServerMaxMsgId - 1);
	} else {
		_pinnedTracker->trackAround(std::min(lessThanId, lastClickedId));
	}
}

void HistoryWidget::checkLastPinnedClickedIdReset(
		int wasScrollTop,
		int nowScrollTop) {
	if (_firstLoadRequest
		|| _delayedShowAtRequest
		|| _scroll->isHidden()
		|| !_history
		|| !_historyInited) {
		return;
	}
	if (wasScrollTop < nowScrollTop && _pinnedClickedId) {
		// User scrolled down.
		_pinnedClickedId = FullMsgId();
		_minPinnedId = std::nullopt;
		updatePinnedViewer();
	}
}

void HistoryWidget::setupTranslateBar() {
	Expects(_history != nullptr);

	_translateBar = std::make_unique<HistoryView::TranslateBar>(
		_topBars.get(),
		controller(),
		_history);

	controller()->adaptive().oneColumnValue(
	) | rpl::on_next([=, raw = _translateBar.get()](bool one) {
		raw->setShadowGeometryPostprocess([=](QRect geometry) {
			if (!one) {
				geometry.setLeft(geometry.left() + st::lineWidth);
			}
			return geometry;
		});
	}, _translateBar->lifetime());

	_translateBarHeight = 0;
	_translateBar->heightValue(
	) | rpl::on_next([=](int height) {
		_topDelta = _preserveScrollTop ? 0 : (height - _translateBarHeight);
		_translateBarHeight = height;
		updateHistoryGeometry();
		updateControlsGeometry();
		_topDelta = 0;
	}, _translateBar->lifetime());

	orderWidgets();
}

void HistoryWidget::setupPinnedTracker() {
	Expects(_history != nullptr);

	_pinnedTracker = std::make_unique<HistoryView::PinnedTracker>(_history);
	_pinnedBar = nullptr;
	checkPinnedBarState();
}

void HistoryWidget::checkPinnedBarState() {
	Expects(_pinnedTracker != nullptr);
	Expects(_list != nullptr);

	const auto hiddenId = _peer->canPinMessages()
		? MsgId(0)
		: session().settings().hiddenPinnedMessageId(_peer->id);
	const auto currentPinnedId = Data::ResolveTopPinnedId(
		_peer,
		MsgId(0), // topicRootId
		PeerId(0), // monoforumPeerId
		_migrated ? _migrated->peer.get() : nullptr);
	const auto universalPinnedId = !currentPinnedId
		? int32(0)
		: (_migrated && !peerIsChannel(currentPinnedId.peer))
		? (currentPinnedId.msg - ServerMaxMsgId)
		: currentPinnedId.msg;
	if (_history->unpinningAll() || universalPinnedId == hiddenId) {
		if (_pinnedBar) {
			_pinnedBar->setContent(rpl::single(Ui::MessageBarContent()));
			_pinnedTracker->reset();
			_list->setShownPinned(nullptr);
			_hidingPinnedBar = base::take(_pinnedBar);
			const auto raw = _hidingPinnedBar.get();
			base::call_delayed(st::defaultMessageBar.duration, this, [=] {
				if (_hidingPinnedBar.get() == raw) {
					clearHidingPinnedBar();
				}
			});
		}
		return;
	}
	if (_pinnedBar || !universalPinnedId) {
		return;
	}

	clearHidingPinnedBar();
	_pinnedBar = std::make_unique<Ui::PinnedBar>(_topBars.get(), [=] {
		return controller()->isGifPausedAtLeastFor(
			Window::GifPauseReason::Any);
	}, controller()->gifPauseLevelChanged());
	auto pinnedRefreshed = Info::Profile::SharedMediaCountValue(
		_peer,
		MsgId(0), // topicRootId
		PeerId(0), // monoforumPeerId
		nullptr,
		Storage::SharedMediaType::Pinned
	) | rpl::distinct_until_changed(
	) | rpl::map([=](int count) {
		if (_pinnedClickedId) {
			_pinnedClickedId = FullMsgId();
			_minPinnedId = std::nullopt;
			updatePinnedViewer();
		}
		return (count > 1);
	}) | rpl::distinct_until_changed();
	auto customButtonItem = HistoryView::PinnedBarItemWithCustomButton(
		&session(),
		_pinnedTracker->shownMessageId());
	rpl::combine(
		rpl::duplicate(pinnedRefreshed),
		rpl::duplicate(customButtonItem)
	) | rpl::on_next([=](bool many, HistoryItem *item) {
		refreshPinnedBarButton(many, item);
	}, _pinnedBar->lifetime());

	_pinnedBar->setContent(rpl::combine(
		HistoryView::PinnedBarContent(
			&session(),
			_pinnedTracker->shownMessageId(),
			[bar = _pinnedBar.get()] { bar->customEmojiRepaint(); }),
		std::move(pinnedRefreshed),
		std::move(customButtonItem)
	) | rpl::map([=](Ui::MessageBarContent &&content, bool, HistoryItem*) {
		const auto id = (!content.title.isEmpty() || !content.text.empty())
			? _pinnedTracker->currentMessageId().message
			: FullMsgId();
		if (const auto list = _list.data()) {
			// Sometimes we get here with non-empty content and id of
			// message that is being deleted right now. We get here in
			// the moment when _itemRemoved was already fired (so in
			// the _list the _pinnedItem is already cleared) and the
			// MessageUpdate::Flag::Destroyed being fired right now,
			// so the message is still in Data::Session. So we need to
			// call data().message() async, otherwise we get a nearly-
			// destroyed message from it and save the pointer in _list.
			crl::on_main(list, [=] {
				list->setShownPinned(session().data().message(id));
			});
		}
		return std::move(content);
	}));

	controller()->adaptive().oneColumnValue(
	) | rpl::on_next([=, raw = _pinnedBar.get()](bool one) {
		raw->setShadowGeometryPostprocess([=](QRect geometry) {
			if (!one) {
				geometry.setLeft(geometry.left() + st::lineWidth);
			}
			return geometry;
		});
	}, _pinnedBar->lifetime());

	_pinnedBar->barClicks(
	) | rpl::on_next([=] {
		const auto id = _pinnedTracker->currentMessageId();
		if (const auto item = session().data().message(id.message)) {
			controller()->showPeerHistory(
				item->history()->peer,
				Window::SectionShow::Way::Forward,
				item->id);
			if (const auto group = session().data().groups().find(item)) {
				// Hack for the case when a non-first item of an album
				// is pinned and we still want the 'show last after first'.
				_pinnedClickedId = group->items.front()->fullId();
			} else {
				_pinnedClickedId = id.message;
			}
			_minPinnedId = std::nullopt;
			updatePinnedViewer();
		}
	}, _pinnedBar->lifetime());

	_pinnedBar->barRightClicks(
	) | rpl::on_next([=] {
		if (_pinnedBarHasCustomButton) {
			return;
		}
		const auto reference = _pinnedClickedId
			? _pinnedClickedId
			: _pinnedTracker->currentMessageId().message;
		if (!reference) {
			return;
		}
		const auto universal = [&](FullMsgId id) {
			return (!id || !_migrated || peerIsChannel(id.peer))
				? id.msg
				: (id.msg - ServerMaxMsgId);
		};
		const auto migrated = _migrated ? _migrated->peer.get() : nullptr;
		const auto referenceId = universal(reference);
		const auto top = Data::ResolveTopPinnedId(
			_peer,
			MsgId(0), // topicRootId
			PeerId(0), // monoforumPeerId
			migrated);
		const auto targetId = (top && referenceId >= universal(top))
			? Data::ResolveMinPinnedId(
				_peer,
				MsgId(0), // topicRootId
				PeerId(0), // monoforumPeerId
				migrated)
			: _pinnedTracker->nextPinnedId(referenceId);
		if (!targetId) {
			return;
		}
		controller()->showPeerHistory(
			session().data().peer(targetId.peer),
			Window::SectionShow::Way::Forward,
			targetId.msg);
		_pinnedClickedId = FullMsgId();
		_minPinnedId = std::nullopt;
		updatePinnedViewer();
	}, _pinnedBar->lifetime());

	_pinnedBarHeight = 0;
	_pinnedBar->heightValue(
	) | rpl::on_next([=](int height) {
		_topDelta = _preserveScrollTop ? 0 : (height - _pinnedBarHeight);
		_pinnedBarHeight = height;
		updateHistoryGeometry();
		updateControlsGeometry();
		_topDelta = 0;
	}, _pinnedBar->lifetime());

	orderWidgets();
}

void HistoryWidget::clearHidingPinnedBar() {
	if (!_hidingPinnedBar) {
		return;
	}
	if (const auto delta = -_pinnedBarHeight) {
		_pinnedBarHeight = 0;
		setGeometryWithTopMoved(geometry(), delta);
	}
	_hidingPinnedBar = nullptr;
}

Ui::PinnedBar *HistoryWidget::visiblePinnedBar() const {
	return _pinnedBar ? _pinnedBar.get() : _hidingPinnedBar.get();
}

void HistoryWidget::checkMessagesTTL() {
	const auto secretChat = _peer ? _peer->asSecretChat() : nullptr;
	const auto shown = _peer
		&& (_peer->messagesTTL()
			|| (secretChat
				&& secretChat->state()
					== SecretChatState::Ready));
	if (!shown) {
		if (_ttlInfo) {
			_ttlInfo = nullptr;
			updateControlsGeometry();
			updateControlsVisibility();
		}
	} else if (!_ttlInfo || _ttlInfo->peer() != _peer) {
		_ttlInfo = std::make_unique<HistoryView::Controls::TTLButton>(
			this,
			controller()->uiShow(),
			_peer);
		orderWidgets();
		updateControlsGeometry();
		updateControlsVisibility();
	}
}

void HistoryWidget::setChooseReportMessagesDetails(
		Data::ReportInput reportInput,
		Fn<void(std::vector<MsgId>)> callback) {
	if (!callback) {
		const auto refresh = _chooseForReport && _chooseForReport->active;
		_chooseForReport = nullptr;
		if (_list) {
			_list->clearChooseReportReason();
		}
		if (refresh) {
			clearSelected();
			updateControlsVisibility();
			updateControlsGeometry();
			updateTopBarChooseForReport();
		}
	} else {
		_chooseForReport = std::make_unique<ChooseMessagesForReport>(
			ChooseMessagesForReport{
				.reportInput = reportInput,
				.callback = std::move(callback) });
	}
}

void HistoryWidget::refreshPinnedBarButton(bool many, HistoryItem *item) {
	if (!_pinnedBar) {
		return; // It can be in process of hiding.
	}
	const auto openSection = [=] {
		const auto id = _pinnedTracker
			? _pinnedTracker->currentMessageId()
			: HistoryView::PinnedId();
		if (!id.message) {
			return;
		}
		controller()->showSection(
			std::make_shared<HistoryView::PinnedMemento>(
				_history,
				((!_migrated || peerIsChannel(id.message.peer))
					? id.message.msg
					: (id.message.msg - ServerMaxMsgId))));
	};
	const auto context = [copy = _list](FullMsgId itemId) {
		if (const auto raw = copy.data()) {
			return raw->prepareClickHandlerContext(itemId);
		}
		return ClickHandlerContext();
	};
	auto customButton = CreatePinnedBarCustomButton(this, item, context);
	if (customButton) {
		_pinnedBarHasCustomButton = true;
		struct State {
			base::unique_qptr<Ui::PopupMenu> menu;
		};
		const auto buttonRaw = customButton.data();
		const auto state = buttonRaw->lifetime().make_state<State>();
		_pinnedBar->contextMenuRequested(
		) | rpl::on_next([=] {
			state->menu = base::make_unique_q<Ui::PopupMenu>(buttonRaw);
			state->menu->addAction(
				tr::lng_settings_events_pinned(tr::now),
				openSection);
			state->menu->popup(QCursor::pos());
		}, buttonRaw->lifetime());
		_pinnedBar->setRightButton(std::move(customButton));
		return;
	}
	_pinnedBarHasCustomButton = false;

	const auto close = !many;
	auto button = object_ptr<Ui::IconButton>(
		this,
		close ? st::historyReplyCancel : st::historyPinnedShowAll);
	button->setAccessibleName(close
		? tr::lng_pinned_unpin(tr::now)
		: tr::lng_settings_events_pinned(tr::now));
	button->clicks(
	) | rpl::on_next([=] {
		if (close) {
			hidePinnedMessage();
		} else {
			openSection();
		}
	}, button->lifetime());
	_pinnedBar->setRightButton(std::move(button));
}

void HistoryWidget::setupGroupCallBar() {
	Expects(_history != nullptr);

	const auto peer = _history->peer;
	if (!peer->isChannel() && !peer->isChat()) {
		_groupCallBar = nullptr;
		return;
	}
	_groupCallBar = std::make_unique<Ui::GroupCallBar>(
		_topBars.get(),
		HistoryView::GroupCallBarContentByPeer(
			peer,
			st::historyGroupCallUserpics.size,
			false),
		Core::App().appDeactivatedValue());

	controller()->adaptive().oneColumnValue(
	) | rpl::on_next([=](bool one) {
		_groupCallBar->setShadowGeometryPostprocess([=](QRect geometry) {
			if (!one) {
				geometry.setLeft(geometry.left() + st::lineWidth);
			}
			return geometry;
		});
	}, _groupCallBar->lifetime());

	rpl::merge(
		_groupCallBar->barClicks(),
		_groupCallBar->joinClicks()
	) | rpl::on_next([=] {
		const auto peer = _history->peer;
		if (peer->groupCall()) {
			controller()->startOrJoinGroupCall(peer, {});
		}
	}, _groupCallBar->lifetime());

	_groupCallBarHeight = 0;
	_groupCallBar->heightValue(
	) | rpl::on_next([=](int height) {
		_topDelta = _preserveScrollTop ? 0 : (height - _groupCallBarHeight);
		_groupCallBarHeight = height;
		updateHistoryGeometry();
		updateControlsGeometry();
		_topDelta = 0;
	}, _groupCallBar->lifetime());

	orderWidgets();
}

void HistoryWidget::setupRequestsBar() {
	Expects(_history != nullptr);

	const auto peer = _history->peer;
	if (!peer->isChannel() && !peer->isChat()) {
		_requestsBar = nullptr;
		return;
	}
	_requestsBar = std::make_unique<Ui::RequestsBar>(
		_topBars.get(),
		HistoryView::RequestsBarContentByPeer(
			peer,
			st::historyRequestsUserpics.size,
			false));

	controller()->adaptive().oneColumnValue(
	) | rpl::on_next([=](bool one) {
		_requestsBar->setShadowGeometryPostprocess([=](QRect geometry) {
			if (!one) {
				geometry.setLeft(geometry.left() + st::lineWidth);
			}
			return geometry;
		});
	}, _requestsBar->lifetime());

	_requestsBar->barClicks(
	) | rpl::on_next([=] {
		RequestsBoxController::Start(controller(), _peer);
	}, _requestsBar->lifetime());

	_requestsBarHeight = 0;
	_requestsBar->heightValue(
	) | rpl::on_next([=](int height) {
		_topDelta = _preserveScrollTop ? 0 : (height - _requestsBarHeight);
		_requestsBarHeight = height;
		updateHistoryGeometry();
		updateControlsGeometry();
		_topDelta = 0;
	}, _requestsBar->lifetime());

	orderWidgets();
}

void HistoryWidget::requestMessageData(FullMsgId id) {
	const auto callback = crl::guard(_list, [=] {
		messageDataReceived(id);
	});
	session().api().requestMessageData(
		session().data().peer(id.peer),
		id.msg,
		callback);
}

bool HistoryWidget::checkSponsoredMessageBarVisibility() const {
	const auto h = _list->height()
		- (_kbScroll->isHidden() ? 0 : _kbScroll->height());
	return (h > _scroll->height());
}

void HistoryWidget::requestSponsoredMessageBar() {
	if (!_history || !session().sponsoredMessages().isTopBarFor(_history)) {
		return;
	}
	const auto checkState = [=, this] {
		using State = Data::SponsoredMessages::State;
		const auto state = session().sponsoredMessages().state(
			_history);
		_sponsoredMessagesStateKnown = (state != State::None);
		if (state == State::AppendToTopBar) {
			createSponsoredMessageBar();
			if (checkSponsoredMessageBarVisibility()) {
				_sponsoredMessageBar->toggle(true, anim::type::normal);
			} else {
				auto &lifetime = _sponsoredMessageBar->lifetime();
				const auto heightLifetime
					= lifetime.make_state<rpl::lifetime>();
				_list->heightValue(
				) | rpl::on_next([=, this] {
					if (_sponsoredMessageBar->toggled()) {
						heightLifetime->destroy();
					} else if (checkSponsoredMessageBarVisibility()) {
						_sponsoredMessageBar->toggle(
							true,
							anim::type::normal);
						heightLifetime->destroy();
					}
				}, *heightLifetime);
			}
		}
	};
	const auto history = _history;
	session().sponsoredMessages().request(
		_history,
		crl::guard(this, [=, this] {
			if (history == _history) {
				checkState();
			}
		}));
}

void HistoryWidget::checkSponsoredMessageBar() {
	if (!_history || !session().sponsoredMessages().isTopBarFor(_history)) {
		return;
	}
	const auto state = session().sponsoredMessages().state(_history);
	if (state == Data::SponsoredMessages::State::AppendToTopBar) {
		if (checkSponsoredMessageBarVisibility()) {
			if (!_sponsoredMessageBar) {
				createSponsoredMessageBar();
			}
			_sponsoredMessageBar->toggle(true, anim::type::instant);
		}
	}
}

void HistoryWidget::createSponsoredMessageBar() {
	_sponsoredMessageBar = base::make_unique_q<Ui::SlideWrap<>>(
		_topBars.get(),
		object_ptr<Ui::RpWidget>(this));

	_sponsoredMessageBar->entity()->resizeToWidth(_scroll->width());
	const auto maybeFullId = session().sponsoredMessages().fillTopBar(
		_history,
		_sponsoredMessageBar->entity());
	session().sponsoredMessages().itemRemoved(
		maybeFullId
	) | rpl::on_next([this] {
		_sponsoredMessageBar->toggle(false, anim::type::normal);
		_sponsoredMessageBar->shownValue() | rpl::filter(
			!rpl::mappers::_1
		) | rpl::on_next([this] {
			_sponsoredMessageBar = nullptr;
		}, _sponsoredMessageBar->lifetime());
	}, _sponsoredMessageBar->lifetime());

	if (maybeFullId) {
		const auto viewLifetime
			= _sponsoredMessageBar->lifetime().make_state<rpl::lifetime>();
		rpl::combine(
			_sponsoredMessageBar->entity()->heightValue(),
			_sponsoredMessageBar->heightValue()
		) | rpl::filter(
			rpl::mappers::_1 == rpl::mappers::_2
		) | rpl::on_next([=] {
			session().sponsoredMessages().view(maybeFullId);
			viewLifetime->destroy();
		}, *viewLifetime);
	}

	_sponsoredMessageBarHeight = 0;
	_sponsoredMessageBar->heightValue(
	) | rpl::on_next([=](int height) {
		_topDelta = _preserveScrollTop
			? 0
			: (height - _sponsoredMessageBarHeight);
		_sponsoredMessageBarHeight = height;
		updateHistoryGeometry();
		updateControlsGeometry();
		_topDelta = 0;
	}, _sponsoredMessageBar->lifetime());
	_sponsoredMessageBar->toggle(false, anim::type::instant);
}

bool HistoryWidget::sendExistingDocument(
		not_null<DocumentData*> document,
		Api::MessageToSend messageToSend,
		std::optional<MsgId> localId) {
	const auto ephemeralReply = session().ephemeralMessages()
		.isEphemeralBotReply(messageToSend.action.replyTo.messageId);
	const auto error = (_peer && !ephemeralReply)
		? Data::RestrictionError(_peer, ChatRestriction::SendStickers)
		: Data::SendError();
	if (error) {
		Data::ShowSendErrorToast(controller(), _peer, error);
		return false;
	} else if (!_peer
		|| !_canSendMessages
		|| (!ephemeralReply && showSlowmodeError())
		|| ShowSendPremiumError(controller(), document)
		|| (messageToSend.textWithTags.text.isEmpty()
			&& closeModesHidingReply())) {
		return false;
	}
	const auto ephemeralCaption = !ephemeralReply
		&& Api::IsEphemeralCommandMedia(messageToSend);
	if (ephemeralCaption) {
		_sendPayment.clearRetry();
	} else if (!ephemeralReply) {
		const auto withPaymentApproved = [=](int approved) {
			auto copy = messageToSend;
			copy.action.options.starsApproved = approved;
			sendExistingDocument(document, std::move(copy), localId);
		};
		const auto checked = checkSendPayment(
			1,
			messageToSend.action.options,
			withPaymentApproved);
		if (!checked) {
			return false;
		}
	}

	Api::SendExistingDocument(
		std::move(messageToSend),
		document,
		localId);

	if (_autocomplete && _autocomplete->stickersShown()) {
		clearFieldText();
		//saveDraftWithTextNow();

		// won't be needed if SendInlineBotResult will clear the cloud draft
		saveCloudDraft();
	}

	hideSelectorControlsAnimated();

	setInnerFocus();
	return true;
}

bool HistoryWidget::sendExistingPhoto(
		not_null<PhotoData*> photo,
		Api::SendOptions options) {
	const auto reply = replyTo();
	const auto ephemeralReply = session().ephemeralMessages()
		.isEphemeralBotReply(reply.messageId);
	const auto error = (_peer && !ephemeralReply)
		? Data::RestrictionError(_peer, ChatRestriction::SendPhotos)
		: Data::SendError();
	if (error) {
		Data::ShowSendErrorToast(controller(), _peer, error);
		return false;
	} else if (!_peer || !_canSendMessages) {
		return false;
	} else if ((!ephemeralReply && showSlowmodeError())
		|| closeModesHidingReply()) {
		return false;
	}
	const auto action = prepareSendAction(options);

	if (!ephemeralReply) {
		const auto withPaymentApproved = [=](int approved) {
			if (CanRetryPaidMedia(&session(), reply, replyTo())) {
				auto copy = options;
				copy.starsApproved = approved;
				sendExistingPhoto(photo, copy);
			}
		};
		const auto checked = checkSendPayment(
			1,
			action.options,
			crl::guard(_list, withPaymentApproved));
		if (!checked) {
			return false;
		}
	}

	Api::SendExistingPhoto(Api::MessageToSend(action), photo);

	hideSelectorControlsAnimated();

	setInnerFocus();
	return true;
}

void HistoryWidget::showInfoTooltip(
		const TextWithEntities &text,
		Fn<void()> hiddenCallback) {
	_topToast.show(
		_scroll.data(),
		&session(),
		text,
		std::move(hiddenCallback));
}

void HistoryWidget::showHiddenSenderTooltip(
		QRect globalArea,
		const TextWithEntities &text) {
	_hiddenSenderTooltip.show(
		_scroll.data(),
		_scroll->scrolls(),
		globalArea,
		text);
}

void HistoryWidget::showPremiumStickerTooltip(
		not_null<const HistoryView::Element*> view) {
	if (const auto media = view->data()->media()) {
		if (const auto document = media->document()) {
			showPremiumToast(document);
		}
	}
}

void HistoryWidget::showPremiumToast(not_null<DocumentData*> document) {
	if (!_stickerToast) {
		_stickerToast = std::make_unique<HistoryView::StickerToast>(
			controller(),
			this,
			[=] { _stickerToast = nullptr; });
	}
	_stickerToast->showFor(document);
}

void HistoryWidget::validateSubsectionTabs() {
	if (!_subsectionCheckLifetime && _history) {
		if (const auto group = _history->peer->asMegagroup()) {
			_subsectionCheckLifetime = group->flagsValue(
			) | rpl::skip(
				1
			) | rpl::filter([=](Data::Flags<ChannelDataFlags>::Change change) {
				const auto mask = ChannelDataFlag::Forum
					| ChannelDataFlag::ForumTabs
					| ChannelDataFlag::MonoforumAdmin;
				return change.diff & mask;
			}) | rpl::on_next([=] {
				validateSubsectionTabs();
			});
		} else if (const auto user = _history->peer->asBot()) {
			_subsectionCheckLifetime = user->flagsValue(
			) | rpl::skip(
				1
			) | rpl::filter([=](Data::Flags<UserDataFlags>::Change change) {
				return change.diff & UserDataFlag::Forum;
			}) | rpl::on_next([=] {
				_subsectionTopicsLifetime.destroy();
				validateSubsectionTabs();
			});
		}
	}
	if (_history && !_subsectionTopicsLifetime) {
		if (const auto user = _history->peer->asBot()) {
			if (const auto forum = user->forum()) {
				_subsectionTopicsLifetime = forum->topicsList()->fullSize().value(
				) | rpl::map([](int size) {
					return size > 0;
				}) | rpl::distinct_until_changed(
				) | rpl::skip(
					1
				) | rpl::on_next([=] {
					validateSubsectionTabs();
				});
			}
		}
	}
	if (!_history || !HistoryView::SubsectionTabs::UsedFor(_history)) {
		if (_subsectionTabs) {
			_subsectionTabsLifetime.destroy();
			_subsectionTabs = nullptr;
			updateControlsGeometry();

			const auto forum = _history ? _history->asForum() : nullptr;
			if (forum && !_history->peer->isUser()) {
				controller()->showForum(forum, {
					Window::SectionShow::Way::Backward,
					anim::type::normal,
					anim::activation::background,
				});
			}
		}
		return;
	} else if (_subsectionTabs) {
		return;
	}
	_subsectionTabs = controller()->restoreSubsectionTabsFor(this, _history);
	if (!_subsectionTabs) {
		_subsectionTabs = std::make_unique<HistoryView::SubsectionTabs>(
			controller(),
			this,
			_history);
	}
	_subsectionTabs->removeRequests() | rpl::on_next([=] {
		_subsectionTabsLifetime.destroy();
		_subsectionTabs = nullptr;
		updateControlsGeometry();
	}, _subsectionTabsLifetime);
	_subsectionTabs->layoutRequests() | rpl::on_next([=] {
		_list->toggleRemoveFromUserpics(_subsectionTabs->leftSkip() > 0);
		updateControlsGeometry();
		orderWidgets();
	}, _subsectionTabsLifetime);
	_list->toggleRemoveFromUserpics(_subsectionTabs->leftSkip() > 0);
	updateControlsGeometry();
	orderWidgets();
}

void HistoryWidget::checkCharsCount() {
	_fieldCharsCountManager.setCount(Ui::ComputeFieldCharacterCount(_field));
	checkCharsLimitation();
}

void HistoryWidget::checkCharsLimitation() {
	if (!_history || !_editMsgId) {
		_charsLimitation = nullptr;
		return;
	}
	const auto item = session().data().message(_history->peer, _editMsgId);
	if (!item) {
		_charsLimitation = nullptr;
		return;
	}
	const auto hasMediaWithCaption = item->media()
		&& item->media()->allowsEditCaption();
	const auto limits = Data::PremiumLimits(&session());
	const auto maxTextSize = hasMediaWithCaption
		? limits.captionLengthCurrent()
		: limits.messageLengthCurrent();
	const auto remove = _fieldCharsCountManager.count() - maxTextSize;
	if (remove > 0) {
		if (!_charsLimitation) {
			_charsLimitation = base::make_unique_q<CharactersLimitLabel>(
				this,
				_send.get(),
				style::al_bottom);
			_charsLimitation->show();
		}
		_charsLimitation->setLeft(remove);
	} else {
		_charsLimitation = nullptr;
	}
}

void HistoryWidget::setFieldText(
		const TextWithTags &textWithTags,
		TextUpdateEvents events,
		FieldHistoryAction fieldHistoryAction) {
	_textUpdateEvents = events;
	_field->setTextWithTags(textWithTags, fieldHistoryAction);
	auto cursor = _field->textCursor();
	cursor.movePosition(QTextCursor::End);
	_field->setTextCursor(cursor);
	_textUpdateEvents = TextUpdateEvent::SaveDraft
		| TextUpdateEvent::SendTyping;

	checkCharsCount();

	if (_preview) {
		_preview->checkNow(false);
	}
}

void HistoryWidget::clearFieldText(
		TextUpdateEvents events,
		FieldHistoryAction fieldHistoryAction) {
	setFieldText(TextWithTags(), events, fieldHistoryAction);
}

void HistoryWidget::restoreFieldText(
		const TextWithTags &text,
		int anchor,
		int position,
		const QString &insertTextOnCancel) {
	const auto normal = _history
		&& !_editMsgId
		&& !bypassNormalDraftHandling();
	const auto held = normal && _draftHeldWithoutField;
	const auto pending = normal
		&& session().changes().cloudDraftAwaitsField(_history);
	const auto stored = (held || pending)
		? _history->localDraft(MsgId(), PeerId())
		: nullptr;
	if (held && !stored) {
		_draftHeldWithoutField = false;
	}
	const auto reload = (stored != nullptr);
	const auto arrived = reload
		? stored->textWithTags
		: pending
		? TextWithTags()
		: _field->getTextWithTags();
	const auto restored = RestoreFieldText(
		_field,
		text,
		anchor,
		position,
		insertTextOnCancel,
		arrived);
	if (pending && !reload && !restored) {
		_field->setTextWithTags({});
	}
	if (restored && reload && (held || !localDraftHeld())) {
		if (const auto draft = _history->localDraft(MsgId(), PeerId())) {
			draft->textWithTags = _field->getTextWithTags();
			draft->cursor = MessageCursor(_field);
		}
	}
	if (reload) {
		applyDraft(FieldHistoryAction::NewEntry);
	}
}

void HistoryWidget::replyToMessage(FullReplyTo id) {
	if (const auto item = session().data().message(id.messageId)) {
		if (IsAnchoredEphemeral(item)) {
			return;
		} else if (CanSendReply(item) && !base::IsCtrlPressed()) {
			replyToMessage(item, id);
		} else if (item->allowsForward()) {
			const auto show = controller()->uiShow();
			HistoryView::Controls::ShowReplyToChatBox(show, id);
		} else {
			controller()->showToast(
				tr::lng_error_cant_reply_other(tr::now));
		}
	}
}

void HistoryWidget::replyToMessage(
		not_null<HistoryItem*> item,
		FullReplyTo fields) {
	if (isJoinChannel()) {
		return;
	}
	fields.messageId = item->fullId();
	_processingReplyTo = fields;
	_processingReplyItem = item;
	processReply();
}

void HistoryWidget::processReply(bool passive) {
	const auto processCancel = [=] {
		_processingReplyTo = {};
		_processingReplyItem = nullptr;
	};

	if (!_peer
		|| (!_processingReplyItem
			&& !IsServerMsgId(_processingReplyTo.messageId.msg))) {
		return processCancel();
	}
	if (_peer->isSecretChat()) {
		_processingReplyTo.quote = {};
		_processingReplyTo.quoteOffset = 0;
	}
	if (!_processingReplyItem) {
		if (_peer->isSecretChat()) {
			return processCancel();
		}
		_replyTo = base::take(_processingReplyTo);
		_pendingReplyPassive = passive;
		const auto id = _replyTo.messageId;
		const auto callback = crl::guard(_list, [=] {
			const auto draft = _history->localDraft({}, {});
			if (_replyTo.messageId != id
				|| _replyEditMsg
				|| _draftHeldByRecording
				|| session().changes().cloudDraftAwaitsField(_history)
				|| (draft && draft->reply != _replyTo)) {
				return;
			}
			const auto passiveCompletion = _pendingReplyPassive;
			_processingReplyItem = session().data().message(id);
			if (_processingReplyItem) {
				_processingReplyTo = _replyTo;
				processReply(passiveCompletion);
			}
			if (!passiveCompletion && !_replyEditMsg) {
				cancelReply();
			}
		});
		session().api().requestMessageData(
			session().data().peer(id.peer),
			id.msg,
			callback);
		cancelSuggestPost();
		updateCanSendMessage();
		updateBotKeyboard();
		updateControlsVisibility();
		refreshTopBarActiveChat();
		return;
	}
	cancelSuggestPost();
	if (_peer->isSecretChat()
		? _processingReplyItem->isService()
		: !CanReplyToItem(_processingReplyItem)) {
		return processCancel();
	} else if (const auto forum = _peer->forum()
		; forum && _processingReplyItem->history() == _history) {
		const auto topicRootId = _processingReplyItem->topicRootId();
		using namespace Data;
		if (forum->topicDeleted(topicRootId)
			&& !(topicRootId == ForumTopic::kGeneralId && _peer->isBot())) {
			return processCancel();
		} else if (const auto topic = forum->topicFor(topicRootId)) {
			if (!Data::CanSendAnything(topic)) {
				return processCancel();
			}
		} else if (!passive) {
			forum->requestTopic(topicRootId);
		}
	} else if (!Data::CanSendAnything(_peer)) {
		return processCancel();
	}
	if (!passive && _composeSearch) {
		_composeSearch->hideAnimated();
	}
	setReplyFieldsFromProcessing();
	if (!passive) {
		saveDraftWithTextNow();
		setInnerFocus();
	}
}

void HistoryWidget::setReplyFieldsFromProcessing() {
	if (!_processingReplyTo || !_processingReplyItem) {
		return;
	}

	const auto id = base::take(_processingReplyTo);
	const auto item = base::take(_processingReplyItem);
	if (_editMsgId) {
		if (const auto localDraft = _history->localDraft({}, {})) {
			localDraft->reply = id;
			localDraft->suggest = SuggestOptions();
		} else {
			_history->setLocalDraft(std::make_unique<Data::Draft>(
				TextWithTags(),
				id,
				SuggestOptions(),
				MessageCursor(),
				Data::WebPageDraft()));
		}
	} else {
		_replyEditMsg = item;
		_replyTo = id;
		if (_replyTo) {
			if (const auto i = session().data().message(_replyTo.messageId)) {
				if (const auto media = i->media()) {
					using namespace SendMenu;
					const auto type = media->hasSpoiler()
						? Action{ .type = Action::Type::SpoilerOn }
						: Action{ .type = Action::Type::SpoilerOff };
					_mediaEditManager.apply(type);
				}
			}
		} else {
			_mediaEditManager.cancel();
		}
		cancelSuggestPost();
		updateReplyEditText(_replyEditMsg);
		updateCanSendMessage();
		updateBotKeyboard();
		updateReplyToName();
		updateControlsVisibility();
		updateControlsGeometry();
		updateField();
		refreshTopBarActiveChat();
	}
}

void HistoryWidget::editMessage(
		not_null<HistoryItem*> item,
		const TextSelection &selection) {
	if (Iv::Editor::ActivateEditWindowFor(&session(), item->fullId())) {
		return;
	}
	if (item->richPage()) {
		Iv::Editor::ShowEditBox(controller(), item);
		return;
	} else if (_chooseTheme) {
		toggleChooseChatTheme(_peer);
	} else if (_voiceRecordBar->isActive()) {
		controller()->showToast(tr::lng_edit_caption_voice(tr::now));
		return;
	} else if (const auto media = item->media()) {
		if (media->todolist()) {
			Window::PeerMenuEditTodoList(controller(), item);
			return;
		}
	}
	if (_composeSearch) {
		_composeSearch->hideAnimated();
	}

	if (isRecording()) {
		// Just fix some strange inconsistency.
		_send->clearState();
	}
	_aiRewrite->cancel();
	if (!_editMsgId && !localDraftHeld()) {
		const auto suggest = suggestOptions();
		if (_replyTo || suggest.exists || !_field->empty()) {
			auto draft = std::make_unique<Data::Draft>(
				_field,
				_replyTo,
				suggest,
				_preview->draft());
			draft->aiApplied = _aiRewrite->appliedFromEditor();
			_history->setLocalDraft(std::move(draft));
		} else {
			_history->clearLocalDraft(MsgId(), PeerId());
		}
	}

	const auto editData = PrepareEditText(item);
	const auto length = uint16(editData.text.size());
	const auto position = EditFieldSelection(editData, { length, length }).from;
	const auto cursor = MessageCursor {
		position,
		position,
		Ui::kQFixedMax
	};
	const auto previewDraft = Data::WebPageDraft::FromItem(item);
	_history->setLocalEditDraft(std::make_unique<Data::Draft>(
		editData,
		FullReplyTo{ item->fullId() },
		SuggestOptions(),
		cursor,
		previewDraft));
	applyDraft();
	if (_preview
		&& _preview->draft().manual
		&& !previewDraft.manual
		&& !previewDraft.removed) {
		_preview->replaceManual(previewDraft);
	}

	updateBotKeyboard();

	if (fieldOrDisabledShown()) {
		_fieldBarCancel->show();
	}
	updateFieldPlaceholder();
	updateMouseTracking();
	updateReplyToName();
	updateControlsGeometry();
	updateField();
	SelectTextInFieldWithMargins(_field, EditFieldSelection(editData, selection));

	saveDraftWithTextNow();
	setInnerFocus();
}

void HistoryWidget::fillSenderUserpicMenu(
		not_null<Ui::PopupMenu*> menu,
		not_null<PeerData*> peer) {
	if (!_peer || _peer->isUser()) {
		// No need to offer View Profile / Send Message in private chat.
		return;
	}
	const auto inGroup = _peer && (_peer->isChat() || _peer->isMegagroup());
	Window::FillSenderUserpicMenu(
		controller(),
		peer,
		inGroup ? _peer : nullptr,
		(inGroup && _canSendTexts) ? _field.data() : nullptr,
		inGroup ? _peer->owner().history(_peer) : Dialogs::Key(),
		Ui::Menu::CreateAddActionCallback(menu));
}

void HistoryWidget::hidePinnedMessage() {
	Expects(_pinnedBar != nullptr);

	const auto id = _pinnedTracker->currentMessageId();
	if (!id.message) {
		return;
	}
	if (_peer->canPinMessages()) {
		Window::ToggleMessagePinned(controller(), id.message, false);
	} else {
		const auto callback = [=] {
			if (_pinnedTracker) {
				checkPinnedBarState();
			}
		};
		Window::HidePinnedBar(
			controller(),
			_peer,
			MsgId(0), // topicRootId
			PeerId(0), // monoforumPeerId
			crl::guard(this, callback));
	}
}

bool HistoryWidget::lastForceReplyReplied(const FullMsgId &replyTo) const {
	return _peer
		&& (replyTo.peer == _peer->id)
		&& _keyboard->forceReply()
		&& (_keyboard->forMsgId()
			== FullMsgId(_peer->id, _history->lastKeyboardId))
		&& _keyboard->forMsgId().msg == replyTo.msg;
}

bool HistoryWidget::cancelReplyOrSuggest(bool lastKeyboardUsed) {
	const auto ok1 = cancelReply(lastKeyboardUsed);
	const auto ok2 = cancelSuggestPost();
	return ok1 || ok2;
}

bool HistoryWidget::cancelReply(bool lastKeyboardUsed) {
	bool wasReply = false;
	if (_replyTo) {
		wasReply = true;

		_processingReplyItem = _replyEditMsg = nullptr;
		_processingReplyTo = _replyTo = FullReplyTo();
		mouseMoveEvent(0);
		if (!readyToForward()
			&& !_previewDrawPreview
			&& !_kbReplyTo
			&& !_suggestOptions) {
			_fieldBarCancel->hide();
			updateMouseTracking();
		}
		updateBotKeyboard();
		refreshTopBarActiveChat();
		updateCanSendMessage();
		updateControlsVisibility();
		updateControlsGeometry();
		update();
	}
	if (const auto localDraft = (_history && !_draftHeldWithoutField)
			? _history->localDraft({}, {})
			: nullptr) {
		if (localDraft->reply && !shouldShowRichDraftPreview()) {
			if (localDraft->textWithTags.text.isEmpty()) {
				_history->clearLocalDraft(MsgId(), PeerId());
			} else {
				localDraft->reply = {};
			}
		}
	}
	if (wasReply) {
		saveDraftWithTextNow();
	}
	if (!_editMsgId
		&& _keyboard->forceReply()
		&& lastKeyboardUsed) {
		if (!_keyboard->hasMarkup()) {
			if (_kbReplyTo) {
				toggleKeyboard(false);
			}
		} else if (_history) {
			_history->lastKeyboardUsed = true;
			if (_keyboard->singleUse() && _kbShown) {
				toggleKeyboard(false);
			} else if (base::take(_kbReplyTo)) {
				if (!readyToForward()
					&& !_previewDrawPreview
					&& !_replyTo
					&& !_suggestOptions) {
					_fieldBarCancel->hide();
					updateMouseTracking();
				}
				updateControlsGeometry();
				update();
			}
		}
	}
	return wasReply;
}

int HistoryWidget::countMembersDropdownHeightMax() const {
	auto result = height()
		- rect::m::sum::v(st::membersInnerDropdown.padding);
	result -= _tabbedSelectorToggle->height();
	accumulate_min(result, st::membersInnerHeightMax);
	return result;
}

void HistoryWidget::cancelEdit() {
	if (!_editMsgId) {
		return;
	}

	_canReplaceMedia = _canAddMedia = false;
	_photoEditMedia = nullptr;
	updateReplaceMediaButton();
	_replyEditMsg = nullptr;
	setEditMsgId(0);
	_history->clearLocalEditDraft(MsgId(), PeerId());
	cancelSuggestPost();
	if (_preview && _preview->draft().manual) {
		const auto draft = _history->localDraft(MsgId(), PeerId());
		if (draft && !draft->webpage.manual && !draft->webpage.removed) {
			_preview->dropManual();
		}
	}
	applyDraft();

	if (_saveEditMsgRequestId) {
		_history->session().api().request(_saveEditMsgRequestId).cancel();
		_saveEditMsgRequestId = 0;
	}

	saveDraftWithTextNow();

	mouseMoveEvent(nullptr);
	if (!readyToForward()
		&& !_previewDrawPreview
		&& !replyTo()
		&& !_suggestOptions) {
		_fieldBarCancel->hide();
		updateMouseTracking();
	}

	auto old = _textUpdateEvents;
	_textUpdateEvents = 0;
	fieldChanged();
	_textUpdateEvents = old;

	updateControlsVisibility();
	updateBotKeyboard();
	updateFieldPlaceholder();

	updateControlsGeometry();
	update();
}

void HistoryWidget::cancelFieldAreaState() {
	controller()->hideLayer();
	if (_previewDrawPreview) {
		_preview->apply({ .removed = true });
	} else if (_editMsgId) {
		cancelEdit();
	} else if (_replyTo) {
		cancelReply();
	} else if (readyToForward()) {
		_history->setForwardDraft(MsgId(), PeerId(), {});
	} else if (_kbReplyTo) {
		toggleKeyboard();
	} else if (_suggestOptions) {
		cancelSuggestPost();
	}
}

bool HistoryWidget::cancelSuggestPost() {
	if (!_suggestOptions) {
		return false;
	}
	_suggestOptions = nullptr;
	updateControlsVisibility();
	updateControlsGeometry();
	saveDraftWithTextNow();
	return true;
}

void HistoryWidget::fullInfoUpdated() {
	auto refresh = false;
	if (_list) {
		if (updateCanSendMessage()) {
			refresh = true;
		}
		if (_autocomplete) {
			_autocomplete->requestRefresh();
		}
		_list->refreshAboutView();
		_list->updateBotInfo();

		handlePeerUpdate();
		checkSuggestToGigagroup();

		const auto hasNonEmpty = _history->findFirstNonEmpty();
		const auto readyForBotStart = hasNonEmpty
			|| (_history->loadedAtTop() && _history->loadedAtBottom());
		if (readyForBotStart && clearMaybeSendStart() && hasNonEmpty) {
			sendBotStartCommand();
		}
		refreshGiftToChannelShown();
		refreshDirectMessageShown();
	}
	if (updateCmdStartShown()) {
		refresh = true;
	} else if (!_scroll->isHidden() && _unblock->isHidden() == isBlocked()) {
		refresh = true;
	}
	if (_history
			&& HistoryView::SubsectionTabs::UsedFor(_history)
			&& !_subsectionTabs) {
		validateSubsectionTabs();
	}
	if (refresh) {
		updateControlsVisibility();
		updateControlsGeometry();
	}
}

void HistoryWidget::handlePeerUpdate() {
	bool resize = false;
	updateSendRestriction();
	updateHistoryGeometry();
	if (_peer->isSecretChat()) {
		checkMessagesTTL();
	}
	if (_peer->isChat() && _peer->asChat()->noParticipantInfo()) {
		session().api().requestFullPeer(_peer);
	} else if (_peer->isUser()
		&& ((_peer->asUser()->blockStatus() == UserData::BlockStatus::Unknown)
			|| (_peer->asUser()->callsStatus()
				== UserData::CallsStatus::Unknown))) {
		session().api().requestFullPeer(_peer);
	} else if (auto channel = _peer->asMegagroup()) {
		if (channel->mgInfo->botStatus == Data::BotStatus::Unknown) {
			session().api().chatParticipants().requestBots(channel);
		}
		if (!channel->mgInfo->adminsLoaded) {
			session().api().chatParticipants().requestAdmins(channel);
		}
	}
	if (!_showAnimation) {
		const auto blockChanged = (_unblock->isHidden() == isBlocked());
		if (blockChanged
			|| (!isBlocked()
				&& (_joinChannel->isHidden() == isJoinChannel()))) {
			resize = true;
		}
		if (updateCanSendMessage()) {
			resize = true;
		}
		if (blockChanged) {
			_list->refreshAboutView(true);
			_list->updateBotInfo();
		}
		updateControlsVisibility();
		if (resize) {
			updateControlsGeometry();
		}
	}
}

bool HistoryWidget::updateCanSendMessage() {
	if (!_peer) {
		return false;
	}
	const auto topic = resolveReplyToTopic();
	const auto forbidInForums = !_replyTo.messageId || _replyEditMsg;
	const auto allWithoutPolls = Data::AllSendRestrictions()
		& ~ChatRestriction::SendPolls;
	const auto onlyReplies = _peer->amMonoforumAdmin();
	const auto restrictedOnlyReplies = onlyReplies
		&& (!_replyTo.messageId || _replyTo.messageId.peer != _peer->id);
	const auto newCanSendMessages = restrictedOnlyReplies
		? false
		: topic
		? Data::CanSendAnyOf(topic, allWithoutPolls)
		: Data::CanSendAnyOf(_peer, allWithoutPolls, forbidInForums);
	const auto newCanSendTexts = restrictedOnlyReplies
		? false
		: topic
		? Data::CanSend(topic, ChatRestriction::SendOther)
		: Data::CanSend(_peer, ChatRestriction::SendOther, forbidInForums);
	if (_canSendMessages == newCanSendMessages
		&& _canSendTexts == newCanSendTexts) {
		return false;
	}
	_canSendMessages = newCanSendMessages;
	_canSendTexts = newCanSendTexts;
	if (!_canSendMessages) {
		cancelReplyOrSuggest();
	}
	refreshSuggestPostToggle();
	refreshScheduledToggle();
	refreshSendGiftToggle();
	refreshSilentToggle();
	return true;
}

void HistoryWidget::forwardSelected() {
	if (!_list) {
		return;
	}
	const auto weak = base::make_weak(this);
	Window::ShowForwardMessagesBox(
		controller(),
		_list->getSelectedForwardItems(),
		[=] {
			if (const auto strong = weak.get()) {
				strong->clearSelected();
			}
		});
}

void HistoryWidget::confirmDeleteSelected() {
	if (!_list) return;

	auto ids = _list->getSelectedItems();
	auto ephemeral = _list->getSelectedEphemeral();
	if (ids.empty()) {
		if (!ephemeral.empty()) {
			ConfirmDeleteSelectedEphemeral(
				controller()->uiShow(),
				std::move(ephemeral),
				crl::guard(this, [=] { clearSelected(); }));
		}
		return;
	}
	for (const auto &item : ephemeral) {
		ids.push_back(item->fullId());
	}
	const auto items = session().data().idsToItems(ids);
	if (ephemeral.empty() && CanCreateModerateMessagesBox(items)) {
		const auto opt = DefaultModerateMessagesBoxOptions();
		controller()->show(Box(
			CreateModerateMessagesBox,
			ModerateMessagesBoxEntry{ .items = items },
			crl::guard(this, [=] { clearSelected(); }),
			opt));
	} else {
		auto box = Box<DeleteMessagesBox>(&session(), std::move(ids));
		box->setDeleteConfirmedCallback(crl::guard(this, [=] {
			clearSelected();
		}));
		controller()->show(std::move(box));
	}
}

void HistoryWidget::escape() {
	if (_composeSearch) {
		if (_nonEmptySelection) {
			clearSelected();
		} else {
			_composeSearch->hideAnimated();
		}
	} else if (_chooseForReport) {
		controller()->clearChooseReportMessages();
	} else if (_nonEmptySelection && _list) {
		clearSelected();
	} else if (!_botStart->isHidden()) {
		_cancelRequests.fire({});
	} else if (_isInlineBot) {
		cancelInlineBot();
	} else if (_editMsgId) {
		if (_replyEditMsg
			&& EditTextChanged(_replyEditMsg, _field->getTextWithTags())) {
			controller()->show(Ui::MakeConfirmBox({
				.text = tr::lng_cancel_edit_post_sure(),
				.confirmed = crl::guard(this, [this](Fn<void()> &&close) {
					if (_editMsgId) {
						cancelEdit();
						close();
					}
				}),
				.confirmText = tr::lng_cancel_edit_post_yes(),
				.cancelText = tr::lng_cancel_edit_post_no(),
			}));
		} else {
			cancelEdit();
		}
	} else if (readyToForward() && _history) {
		_history->setForwardDraft(MsgId(), PeerId(), {});
	} else if (_autocomplete && !_autocomplete->isHidden()) {
		_autocomplete->hideAnimated();
	} else if (_attachBotsMenu && !_attachBotsMenu->isHidden()) {
		_attachBotsMenu->hideAnimated();
	} else if ((_replyTo || _suggestOptions)
		&& _field->getTextWithTags().empty()) {
		cancelReplyOrSuggest();
	} else if (auto &voice = _voiceRecordBar; voice->isActive()) {
		voice->showDiscardBox(nullptr, anim::type::normal);
	} else {
		_cancelRequests.fire({});
	}
}

void HistoryWidget::clearSelected() {
	if (_list) {
		_list->clearSelected();
	}
}

HistoryItem *HistoryWidget::getItemFromHistoryOrMigrated(
		MsgId genericMsgId) const {
	return (genericMsgId < 0 && -genericMsgId < ServerMaxMsgId && _migrated)
		? session().data().message(_migrated->peer, -genericMsgId)
		: _peer
		? session().data().message(_peer, genericMsgId)
		: nullptr;
}

MessageIdsList HistoryWidget::getSelectedItems() const {
	return _list ? _list->getSelectedItems() : MessageIdsList();
}

void HistoryWidget::updateTopBarChooseForReport() {
	if (_chooseForReport && _chooseForReport->active) {
		_topBar->showChooseMessagesForReport(
			_chooseForReport->reportInput);
	} else {
		_topBar->clearChooseMessagesForReport();
	}
	updateTopBarSelection();
	updateControlsVisibility();
	updateControlsGeometry();
}

void HistoryWidget::updateTopBarSelection(bool keepFocus) {
	if (!_list) {
		_topBar->showSelected(HistoryView::TopBarWidget::SelectedState {});
		return;
	}

	auto selectedState = _list->getSelectionState();
	_nonEmptySelection = (selectedState.count > 0)
		|| selectedState.textSelected;
	_topBar->showSelected(selectedState);

	if ((selectedState.count > 0) && _composeSearch) {
		_composeSearch->hideAnimated();
	}

	const auto transparent = Qt::WA_TransparentForMouseEvents;
	if (selectedState.count == 0) {
		_reportMessages->clearState();
		_reportMessages->setAttribute(transparent);
		_reportMessages->setColorOverride(st::windowSubTextFg->c);
	} else if (_reportMessages->testAttribute(transparent)) {
		_reportMessages->setAttribute(transparent, false);
		_reportMessages->setColorOverride(std::nullopt);
	}
	_reportMessages->setText(selectedState.count
		? tr::lng_report_messages_count(
			tr::now,
			lt_count,
			selectedState.count,
			tr::upper)
		: tr::lng_report_messages_none(tr::now, tr::upper));
	updateControlsVisibility();
	updateHistoryGeometry();
	if (!keepFocus
		&& !controller()->isLayerShown()
		&& !Core::App().passcodeLocked()) {
		if (isSearching() && !_nonEmptySelection) {
			_composeSearch->setInnerFocus();
		} else if (_nonEmptySelection
			|| (_list && _list->wasSelectedText())
			|| isRecording()
			|| isBotStart()
			|| isBlocked()
			|| !_richDraftPreview->isHidden()
			|| (!_canSendTexts && !_editMsgId)
			|| (_list
				&& _list->hasFocus()
				&& Ui::ScreenReaderModeActive())) {
			_list->setFocus();
		} else {
			_field->setFocus();
		}
	}
	_topBar->update();
	update();
}

void HistoryWidget::messageDataReceived(FullMsgId id) {
	if (!_peer) {
		return;
	} else if (id == FullMsgId(_peer->id, _editMsgId)
		|| (id == _replyTo.messageId && shouldShowRichDraftPreview())) {
		updateReplyEditTexts(true);
		if (_editMsgId == id.msg) {
			_preview->setDisabled(_editMsgId
				&& _replyEditMsg
				&& _replyEditMsg->media()
				&& !_replyEditMsg->media()->webpage());
		}
	}
}

void HistoryWidget::updateReplyEditText(not_null<HistoryItem*> item) {
	const auto context = Core::TextContext({
		.session = &session(),
		.repaint = [=] { updateField(); },
	});
	const auto text = [&] {
		if (!_editMsgId && !item->computeUnavailableReason().isEmpty()) {
			return item->inReplyText();
		}
		const auto media = (_replyTo.todoItemId
				|| !_replyTo.pollOption.isEmpty())
			? item->media()
			: nullptr;
		if (const auto todolist = media ? media->todolist() : nullptr) {
			const auto i = ranges::find(
				todolist->items,
				_replyTo.todoItemId,
				&TodoListItem::id);
			if (i != end(todolist->items)) {
				return i->text;
			}
		}
		if (const auto poll = media ? media->poll() : nullptr) {
			if (const auto answer = poll->answerByOption(
					_replyTo.pollOption)) {
				return answer->text;
			}
		}
		const auto &quote = HistoryView::Reply::ComposePreviewQuote(_replyTo);
		return (_editMsgId || quote.empty())
			? item->inReplyText()
			: quote;
	}();
	_replyEditMsgText.setMarkedText(
		st::defaultTextStyle,
		text,
		Ui::DialogTextOptions(),
		context);
	if (fieldOrDisabledShown() || isRecording()) {
		_fieldBarCancel->show();
		updateMouseTracking();
	}
}

void HistoryWidget::updateReplyEditTexts(bool force) {
	if (!force) {
		if (_replyEditMsg || (!_editMsgId && !_replyTo)) {
			return;
		}
	}
	if (!_replyEditMsg && _peer) {
		_replyEditMsg = session().data().message(
			_editMsgId ? _peer->id : _replyTo.messageId.peer,
			_editMsgId ? _editMsgId : _replyTo.messageId.msg);
		if (!_editMsgId) {
			updateFieldPlaceholder();
		}
	}
	if (_replyEditMsg) {
		const auto richPage = _replyEditMsg->richPage();
		const auto editMedia = _editMsgId
			? _replyEditMsg->media()
			: nullptr;
		if (_editMsgId && _replyEditMsg && !richPage) {
			_mediaEditManager.start(_replyEditMsg);
		} else {
			_mediaEditManager.cancel();
		}
		_canReplaceMedia = _editMsgId
			&& !richPage
			&& _replyEditMsg->allowsEditMedia();
		if (_canReplaceMedia && editMedia && editMedia->allowsEditMedia()) {
			_canAddMedia = false;
		} else {
			_canAddMedia = base::take(_canReplaceMedia);
		}
		if (_canReplaceMedia || _canAddMedia) {
			// Invalidate the button, maybe icon has changed.
			_replaceMedia.destroy();
		}
		_photoEditMedia = (_canReplaceMedia
			&& editMedia->photo()
			&& !editMedia->photo()->isNull())
			? editMedia->photo()->createMediaView()
			: nullptr;
		if (_photoEditMedia) {
			_photoEditMedia->wanted(
				Data::PhotoSize::Large,
				_replyEditMsg->fullId());
		}
		const auto restoreSuggest = _editMsgId
			&& !_suggestOptions
			&& (_replyEditMsg->computeSuggestionActions()
				== SuggestionActions::AcceptAndDecline);
		if (restoreSuggest) {
			applySuggestOptions(
				Api::SuggestOptionsFromItem(_replyEditMsg),
				HistoryView::SuggestMode::Change);
		}
		if (updateReplaceMediaButton() || restoreSuggest) {
			updateControlsVisibility();
			updateControlsGeometry();
		}
		updateReplyEditText(_replyEditMsg);
		updateBotKeyboard();
		updateReplyToName();
		updateField();
	} else if (force) {
		if (_editMsgId) {
			cancelEdit();
		} else {
			cancelReply();
		}
	}
}

void HistoryWidget::updateForwarding() {
	_forwardPanel->update(_history, _history
		? _history->resolveForwardDraft(MsgId(), PeerId())
		: Data::ResolvedForwardDraft());
	updateControlsVisibility();
	updateControlsGeometry();
}

void HistoryWidget::updateReplyToName() {
	if (!_history || _editMsgId) {
		return;
	} else if (!_replyEditMsg && (_replyTo || !_kbReplyTo)) {
		return;
	}
	const auto context = Core::TextContext({
		.session = &_history->session(),
		.customEmojiLoopLimit = 1,
	});
	const auto to = _replyEditMsg ? _replyEditMsg : _kbReplyTo;
	_replyToName.setMarkedText(
		st::fwdTextStyle,
		HistoryView::Reply::ComposePreviewName(_history, to, _replyTo),
		Ui::NameTextOptions(),
		context);
}

void HistoryWidget::updateField() {
	if (_repaintFieldScheduled) {
		return;
	}
	_repaintFieldScheduled = true;
	const auto fieldAreaTop = _scroll->y() + _scroll->height();
	rtlupdate(0, fieldAreaTop, width(), height() - fieldAreaTop);
}

void HistoryWidget::drawField(QPainter &p, const QRect &rect) {
	_repaintFieldScheduled = false;

	auto backy = _field->y() - st::historySendPadding;
	auto backh = fieldHeight() + 2 * st::historySendPadding;
	auto hasForward = readyToForward();
	auto drawMsgText = (_editMsgId || _replyTo) ? _replyEditMsg : _kbReplyTo;
	if (_editMsgId
		|| _replyTo
		|| hasForward
		|| _kbReplyTo
		|| _previewDrawPreview
		|| _suggestOptions) {
		backy -= st::historyReplyHeight;
		backh += st::historyReplyHeight;
	}
	const auto paused = controller()->isGifPausedAtLeastFor(
		Window::GifPauseReason::Any);
	p.fillRect(myrtlrect(0, backy, width(), backh), st::historyReplyBg);

	const auto media = (!_previewDrawPreview
			&& drawMsgText
			&& drawMsgText->computeUnavailableReason().isEmpty())
		? drawMsgText->media()
		: nullptr;
	const auto poll = media ? media->poll() : nullptr;
	const auto pollAnswer = poll
		? poll->answerByOption(_replyTo.pollOption)
		: nullptr;
	const auto pollMediaPtr = pollAnswer
		? &pollAnswer->media
		: (poll && _replyTo.pollOption.isEmpty())
		? &poll->attachedMedia
		: nullptr;
	const auto pollMediaHasPreview = pollMediaPtr
		&& (pollMediaPtr->photo || pollMediaPtr->document);
	const auto hasMediaPreview = media && media->hasReplyPreview();
	const auto preview = _mediaEditManager
		? _mediaEditManager.mediaPreview()
		: pollMediaHasPreview
		? (pollMediaPtr->photo
			? pollMediaPtr->photo->getReplyPreview(drawMsgText)
			: pollMediaPtr->document->getReplyPreview(drawMsgText))
		: hasMediaPreview
		? media->replyPreview()
		: nullptr;
	const auto hasPreview = preview || pollMediaHasPreview || hasMediaPreview;
	const auto spoilered = _mediaEditManager.spoilered();
	if (!spoilered) {
		_replySpoiler = nullptr;
	} else if (!_replySpoiler) {
		_replySpoiler = std::make_unique<Ui::SpoilerAnimation>([=] {
			updateField();
		});
	}

	if (_previewDrawPreview) {
		st::historyLinkIcon.paint(
			p,
			st::historyReplyIconPosition + QPoint(0, backy),
			width());
		const auto textTop = backy + st::msgReplyPadding.top();
		auto previewLeft = st::historyReplySkip;

		const auto to = QRect(
			previewLeft,
			backy + (st::historyReplyHeight - st::historyReplyPreview) / 2,
			st::historyReplyPreview,
			st::historyReplyPreview);
		if (_previewDrawPreview(p, to)) {
			previewLeft += st::historyReplyPreview + st::msgReplyBarSkip;
		}
		p.setPen(st::historyReplyNameFg);
		const auto elidedWidth = width()
			- previewLeft
			- _fieldBarCancel->width()
			- st::msgReplyPadding.right();

		_previewTitle.draw(
			p,
			{
				.position = { previewLeft, textTop },
				.availableWidth = elidedWidth,
				.paused = paused,
				.elisionLines = 1,
			});
		p.setPen(st::historyComposeAreaFg);
		_previewDescription.draw(
			p,
			{
				.position = QPoint(
					previewLeft,
					textTop + st::msgServiceNameFont->height),
				.availableWidth = elidedWidth,
				.paused = paused,
				.elisionLines = 1,
			});
	} else if (_editMsgId || _replyTo || (!hasForward && _kbReplyTo)) {
		const auto now = crl::now();
		const auto pausedSpoiler = paused || On(PowerSaving::kChatSpoiler);
		auto replyLeft = st::historyReplySkip;
		if (_suggestOptions) {
			_suggestOptions->paintIcon(p, 0, backy, width());
		} else {
			const auto quoted = _replyTo
				&& !HistoryView::Reply::ComposePreviewQuote(_replyTo).empty();
			(_editMsgId
				? st::historyEditIcon
				: quoted
				? st::historyQuoteIcon
				: st::historyReplyIcon).paint(
					p,
					st::historyReplyIconPosition + QPoint(0, backy),
					width());
		}
		if (drawMsgText) {
			if (hasPreview) {
				if (preview) {
					const auto overEdit
						= canEditMediaPreview()
						? _inMediaEditOver.value(
							float64(_inMediaEdit))
						: 0.;
					auto to = QRect(
						replyLeft,
						(st::historyReplyHeight - st::historyReplyPreview) / 2
							+ backy,
						st::historyReplyPreview,
						st::historyReplyPreview);
					p.drawPixmap(to.x(), to.y(), preview->pixSingle(
						preview->size() / style::DevicePixelRatio(),
						{
							.options = Images::Option::RoundSmall,
							.outer = to.size(),
						}));
					if (_replySpoiler) {
						if (overEdit > 0.) {
							p.setOpacity(1. - overEdit);
						}
						Ui::FillSpoilerRect(
							p,
							to,
							Ui::DefaultImageSpoiler().frame(
								_replySpoiler->index(now, pausedSpoiler)));
					}
					using HistoryView::MediaEditManager;
					MediaEditManager::PaintPreviewHover(
						p,
						to,
						overEdit);
					_mediaEditManager.paintCoverUpload(p, to);
				}
				replyLeft += st::historyReplyPreview + st::msgReplyBarSkip;
			}
			if (_suggestOptions) {
				_suggestOptions->paintLines(p, replyLeft, backy, width());
			} else {
				p.setPen(st::historyReplyNameFg);
				if (_editMsgId) {
					paintEditHeader(p, rect, replyLeft, backy);
				} else {
					_replyToName.draw(
						p,
						{
							.position = QPoint(
								replyLeft,
								backy + st::msgReplyPadding.top()),
							.availableWidth = width()
								- replyLeft
								- _fieldBarCancel->width()
								- st::msgReplyPadding.right(),
							.paused = paused,
							.elisionLines = 1,
						});
				}
				p.setPen(st::historyComposeAreaFg);
				_replyEditMsgText.draw(p, {
					.position = QPoint(
						replyLeft,
						st::msgReplyPadding.top()
							+ st::msgServiceNameFont->height
							+ backy),
					.availableWidth = width()
						- replyLeft
						- _fieldBarCancel->width()
						- st::msgReplyPadding.right(),
					.palette = &st::historyComposeAreaPalette,
					.spoiler = Ui::Text::DefaultSpoilerCache(),
					.now = now,
					.pausedEmoji = paused || On(PowerSaving::kEmojiChat),
					.pausedSpoiler = pausedSpoiler,
					.elisionLines = 1,
				});
			}
		} else {
			p.setFont(st::msgDateFont);
			p.setPen(st::historyComposeAreaFgService);
			p.drawText(
				replyLeft,
				backy
					+ (st::historyReplyHeight - st::msgDateFont->height) / 2
					+ st::msgDateFont->ascent,
				st::msgDateFont->elided(
					tr::lng_profile_loading(tr::now),
					width()
						- replyLeft
						- _fieldBarCancel->width()
						- st::msgReplyPadding.right()));
		}
	} else if (hasForward) {
		st::historyForwardIcon.paint(
			p,
			st::historyReplyIconPosition + QPoint(0, backy), width());
		const auto x = st::historyReplySkip;
		const auto available = width()
			- x
			- _fieldBarCancel->width()
			- st::msgReplyPadding.right();
		_forwardPanel->paint(p, x, backy, available, width(), paused);
	} else if (_suggestOptions) {
		_suggestOptions->paintBar(p, 0, backy, width());
	}
}

void HistoryWidget::paintEditHeader(
		QPainter &p,
		const QRect &rect,
		int left,
		int top) const {
	if (!rect.intersects(
			myrtlrect(left, top, width() - left, st::normalFont->height))) {
		return;
	}

	p.setFont(st::msgServiceNameFont);
	Ui::DrawTextLeft(
		p,
		left,
		top + st::msgReplyPadding.top(),
		width(),
		tr::lng_edit_message(tr::now));

	if (!_replyEditMsg
		|| _replyEditMsg->history()->peer->canEditMessagesIndefinitely()) {
		return;
	}

	auto editTimeLeftText = QString();
	auto updateIn = int(-1);
	auto timeSinceMessage = ItemDateTime(_replyEditMsg).msecsTo(
		QDateTime::currentDateTime());
	auto editTimeLeft = (session().serverConfig().editTimeLimit * 1000LL)
		- timeSinceMessage;
	if (editTimeLeft < 2) {
		editTimeLeftText = u"0:00"_q;
	} else if (editTimeLeft > kDisplayEditTimeWarningMs) {
		updateIn = static_cast<int>(std::min(
			editTimeLeft - kDisplayEditTimeWarningMs,
			qint64(kFullDayInMs)));
	} else {
		updateIn = static_cast<int>(editTimeLeft % 1000);
		if (!updateIn) {
			updateIn = 1000;
		}
		++updateIn;

		editTimeLeft = (editTimeLeft - 1) / 1000; // seconds
		editTimeLeftText = u"%1:%2"_q
			.arg(editTimeLeft / 60)
			.arg(editTimeLeft % 60, 2, 10, QChar('0'));
	}

	// Restart timer only if we are sure that we've painted the whole timer.
	if (rect.contains(
			myrtlrect(left, top, width() - left, st::normalFont->height))
		&& (updateIn > 0)) {
		_updateEditTimeLeftDisplay.callOnce(updateIn);
	}

	if (!editTimeLeftText.isEmpty()) {
		p.setFont(st::normalFont);
		p.setPen(st::historyComposeAreaFgService);
		p.drawText(
			left
				+ st::msgServiceNameFont->width(tr::lng_edit_message(tr::now))
				+ st::normalFont->spacew,
			top + st::msgReplyPadding.top() + st::msgServiceNameFont->ascent,
			editTimeLeftText);
	}
}

bool HistoryWidget::paintShowAnimationFrame() {
	if (_showAnimation) {
		auto p = QPainter(this);
		_showAnimation->paintContents(p);
		return true;
	}
	return false;
}

void HistoryWidget::paintEvent(QPaintEvent *e) {
	if (paintShowAnimationFrame()
		|| controller()->contentOverlapped(this, e)) {
		return;
	}
	if (hasPendingResizedItems()) {
		updateListSize();
	}

	Window::SectionWidget::PaintBackground(
		controller(),
		controller()->currentChatTheme(),
		this,
		e->rect());

	auto p = QPainter(this);
	const auto clip = e->rect();
	if (_list) {
		const auto restrictionHidden = fieldOrDisabledShown()
			|| isRecording();
		if (restrictionHidden
			|| (replyTo() && !isBotStart())
			|| readyToForward()
			|| _kbShown
			|| _suggestOptions) {
			if (!isSearching()) {
				drawField(p, clip);
			}
		}
	} else {
		const auto w = 0
			+ st::msgServiceFont->width(tr::lng_willbe_history(tr::now))
			+ st::msgPadding.left()
			+ st::msgPadding.right();
		const auto h = st::msgServiceFont->height
			+ st::msgServicePadding.top()
			+ st::msgServicePadding.bottom();
		const auto tr = QRect(
			(width() - w) / 2,
			st::msgServiceMargin.top() + (height()
				- fieldHeight()
				- 2 * st::historySendPadding
				- h
				- st::msgServiceMargin.top()
				- st::msgServiceMargin.bottom()) / 2,
			w,
			h);
		const auto st = controller()->chatStyle();
		HistoryView::ServiceMessagePainter::PaintBubble(p, st, tr);

		p.setPen(st->msgServiceFg());
		p.setFont(st::msgServiceFont->f);
		Ui::DrawTextLeft(
			p,
			tr.left() + st::msgPadding.left(),
			tr.top() + st::msgServicePadding.top(),
			width(),
			tr::lng_willbe_history(tr::now));
	}
}

QPoint HistoryWidget::clampMousePosition(QPoint point) {
	if (point.x() < 0) {
		point.setX(0);
	} else if (point.x() >= _scroll->width()) {
		point.setX(_scroll->width() - 1);
	}
	if (point.y() < _scroll->scrollTop()) {
		point.setY(_scroll->scrollTop());
	} else if (point.y() >= _scroll->scrollTop() + _scroll->height()) {
		point.setY(_scroll->scrollTop() + _scroll->height() - 1);
	}
	return point;
}

bool HistoryWidget::touchScroll(const QPoint &delta) {
	const auto scTop = _scroll->scrollTop();
	const auto scMax = _scroll->scrollTopMax();
	const auto scNew = std::clamp(scTop - delta.y(), 0, scMax);
	if (scNew == scTop) {
		return false;
	}
	_scroll->scrollToY(scNew);
	return true;
}

void HistoryWidget::synteticScrollToY(int y) {
	_synteticScrollEvent = true;
	if (_scroll->scrollTop() == y) {
		visibleAreaUpdated();
	} else {
		_scroll->scrollToY(y);
	}
	_synteticScrollEvent = false;
}

HistoryWidget::~HistoryWidget() {
	_aiRewrite->cancel();
	if (_history) {
		// Saving a draft on account switching.
		saveFieldToHistoryLocalDraft();
		session().api().saveDraftToCloudDelayed(_history);
		setHistory(nullptr);

		session().data().itemVisibilitiesUpdated();
	}
	// Destroy the list while our own children are still alive: ~HistoryInner
	// destroys the about view item, which fires itemRemoved() and reenters
	// updateTopBarSelection(). Left to ~QWidget's deleteChildren() that
	// happens after _topBar, an earlier child, was already deleted.
	_list = nullptr;
	_scroll->takeWidget<HistoryInner>().destroy();

	_subsectionTabsLifetime.destroy();
	_subsectionTopicsLifetime.destroy();
	_subsectionTabs = nullptr;
	setTabbedPanel(nullptr);
}
