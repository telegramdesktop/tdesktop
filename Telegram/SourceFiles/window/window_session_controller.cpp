/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "window/window_session_controller.h"

#include "api/api_cloud_password.h"
#include "api/api_text_entities.h"
#include "apiwrap.h"
#include "boxes/peers/add_bot_to_chat_box.h"
#include "boxes/peers/community_box.h"
#include "boxes/peers/edit_peer_info_box.h"
#include "boxes/peers/replace_boost_box.h"
#include "boxes/add_contact_box.h"
#include "boxes/delete_messages_box.h"
#include "boxes/star_gift_auction_box.h"
#include "history/view/reactions/history_view_reactions.h"
#include "history/history.h"
#include "history/history_item.h"
#include "info/channel_statistics/earn/info_channel_earn_list.h"
#include "info/peer_gifts/info_peer_gifts_widget.h"
#include "info/stories/info_stories_widget.h"
#include "info/info_controller.h"
#include "info/info_memento.h"
#include "inline_bots/bot_attach_web_view.h"
#include "window/section_widget.h"
#include "window/window_chat_preview.h"
#include "window/window_chat_switch_process.h"
#include "window/window_columns.h"
#include "window/window_controller.h"
#include "window/window_filters_menu.h"
#include "window/window_separate_id.h"
//#include "history/view/reactions/history_view_reactions_button.h"
#include "api/api_blocked_peers.h"
#include "api/api_chat_invite.h"
#include "api/api_global_privacy.h"
#include "api/api_news_feed.h"
#include "api/api_premium.h"
#include "api/api_transcribes.h"
#include "apiwrap.h"
#include "base/platform/base_platform_info.h"
#include "base/options.h"
#include "base/unixtime.h"
#include "boxes/star_gift_craft_box.h"
#include "calls/group/calls_group_call.h"
#include "calls/group/calls_group_common.h"
#include "calls/group/calls_group_invite_controller.h"
#include "calls/calls_instance.h" // Core::App().calls().inCall().
#include "chat_helpers/emoji_interactions.h"
#include "chat_helpers/tabbed_selector.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/core_screenshot_protection.h"
#include "core/file_utilities.h"
#include "core/shortcuts.h"
#include "core/ui_integration.h"
#include "data/components/gift_auctions.h"
#include "data/components/recent_peers.h"
#include "data/stickers/data_custom_emoji.h"
#include "data/data_changes.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_chat_filters.h"
#include "data/data_chat_participant_status.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_document_resolver.h"
#include "data/data_download_manager.h"
#include "data/data_file_click_handler.h"
#include "data/data_file_origin.h"
#include "data/data_flags.h"
#include "data/data_folder.h"
#include "data/data_forum.h"
#include "data/data_forum_topic.h"
#include "data/data_group_call.h"
#include "data/data_peer_values.h"
#include "data/data_photo_media.h"
#include "data/data_premium_limits.h"
#include "data/data_replies_list.h"
#include "data/data_report.h"
#include "data/data_saved_messages.h"
#include "data/data_saved_sublist.h"
#include "data/data_search_calendar.h"
#include "data/data_session.h"
#include "data/data_thread.h"
#include "data/data_user.h"
#include "data/data_web_page.h"
#include "dialogs/ui/chat_search_in.h"
#include "dialogs/dialogs_news_section.h"
#include "history/view/history_view_chat_section.h"
#include "history/view/history_view_scheduled_section.h"
#include "history/view/history_view_secret_section.h"
#include "history/view/history_view_subsection_tabs.h"
#include "info/channel_statistics/earn/earn_icons.h"
#include "lang/lang_keys.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "main/main_session_settings.h"
#include "mainwidget.h"
#include "media/player/media_player_instance.h"
#include "media/stories/media_stories_link.h"
#include "media/stories/media_stories_post.h"
#include "media/view/media_view_open_common.h"
#include "passport/passport_form_controller.h"
#include "secret_chats/secret_chats_box.h"
#include "secret_chats/secret_chats_instance.h"
#include "settings/cloud_password/settings_cloud_password_email_confirm.h"
#include "settings/cloud_password/settings_cloud_password_input.h"
#include "settings/cloud_password/settings_cloud_password_start.h"
#include "settings/sections/settings_credits.h"
#include "settings/sections/settings_main.h"
#include "settings/sections/settings_premium.h"
#include "settings/sections/settings_privacy_security.h"
#include "storage/download_manager_mtproto.h"
#include "storage/file_upload.h"
#include "storage/storage_account.h"
#include "support/support_helper.h"
#include "ui/boxes/boost_box.h"
#include "ui/boxes/calendar_box.h"
#include "ui/boxes/collectible_info_box.h"
#include "ui/boxes/confirm_box.h"
#include "ui/chat/chat_style.h"
#include "ui/chat/chat_theme.h"
#include "ui/controls/userpic_button.h"
#include "ui/effects/message_sending_animation_controller.h"
#include "ui/style/style_palette_colorizer.h"
#include "ui/text/format_values.h" // Ui::FormatPhone.
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/delayed_activation.h"
#include "ui/dynamic_thumbnails.h"
#include "ui/ui_utility.h"
#include "wallet/wallet_collectible_username.h"
#include "window/themes/window_theme.h"
#include "window/themes/window_themes_chat.h"
#include "window/window_no_paid_token.h"
#include "window/window_peer_menu.h"
#include "window/window_session_controller_link_info.h"

#include "styles/style_chat_helpers.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h" // st::boxLabel
#include "styles/style_window.h"

#include <QtWidgets/QApplication>

namespace Window {
namespace {

constexpr auto kCustomThemesInMemory = 5;
constexpr auto kMaxChatEntryHistorySize = 50;

base::options::toggle OptionExternalMediaViewer({
	.id = kOptionExternalMediaViewer,
	.name = "External media viewer",
	.description = "Use system media viewer instead of the internal one.",
});

[[nodiscard]] bool HasSavingRestriction(HistoryItem *item) {
	return item
		&& (item->forbidsSaving()
			|| !item->history()->peer->allowsForwarding());
}

[[nodiscard]] not_null<SessionController*> ActivatePrimaryForList(
		not_null<Main::Account*> account) {
	const auto window = Core::App().ensureSeparateWindowFor(account);
	window->hideSettingsAndLayer();
	return window->sessionController();
}

class MainWindowShow final : public ChatHelpers::Show {
public:
	explicit MainWindowShow(not_null<SessionController*> controller);

	void activate() override;

	void showOrHideBoxOrLayer(
		std::variant<
			v::null_t,
			object_ptr<Ui::BoxContent>,
			std::unique_ptr<Ui::LayerWidget>> &&layer,
		Ui::LayerOptions options,
		anim::type animated) const override;

	not_null<QWidget*> toastParent() const override;
	bool valid() const override;
	operator bool() const override;

	Main::Session &session() const override;
	bool paused(ChatHelpers::PauseReason reason) const override;
	rpl::producer<> pauseChanged() const override;

	rpl::producer<bool> adjustShadowLeft() const override;
	SendMenu::Details sendMenuDetails() const override;

	bool showMediaPreview(
		Data::FileOrigin origin,
		not_null<DocumentData*> document) const override;
	bool showMediaPreview(
		Data::FileOrigin origin,
		not_null<PhotoData*> photo) const override;

	void processChosenSticker(
		ChatHelpers::FileChosen &&chosen) const override;

private:
	const base::weak_ptr<SessionController> _window;

};

[[nodiscard]] bool DownloadingDocument(not_null<DocumentData*> document) {
	for (const auto id : Core::App().downloadManager().loadingList()) {
		if (id->object.document == document.get()) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] Ui::CollectibleInfo Parse(
		const QString &entity,
		not_null<PeerData*> owner,
		const MTPfragment_CollectibleInfo &info) {
	const auto &data = info.data();
	return {
		.entity = entity,
		.ownerUserpic = Ui::MakeUserpicThumbnail(owner, true),
		.ownerName = owner->name(),
		.cryptoAmount = data.vcrypto_amount().v,
		.amount = data.vamount().v,
		.cryptoCurrency = qs(data.vcrypto_currency()),
		.currency = qs(data.vcurrency()),
		.url = qs(data.vurl()),
		.date = data.vpurchase_date().v,
	};
}

MainWindowShow::MainWindowShow(not_null<SessionController*> controller)
: _window(base::make_weak(controller)) {
}

void MainWindowShow::activate() {
	if (const auto window = _window.get()) {
		Window::ActivateWindow(window);
	}
}

void MainWindowShow::showOrHideBoxOrLayer(
		std::variant<
			v::null_t,
			object_ptr<Ui::BoxContent>,
			std::unique_ptr<Ui::LayerWidget>> &&layer,
		Ui::LayerOptions options,
		anim::type animated) const {
	if (const auto window = _window.get()) {
		window->window().widget()->showOrHideBoxOrLayer(
			std::move(layer),
			options,
			animated);
	}
}

not_null<QWidget*> MainWindowShow::toastParent() const {
	const auto window = _window.get();
	Assert(window != nullptr);
	return window->widget()->bodyWidget();
}

bool MainWindowShow::valid() const {
	return !_window.empty();
}

MainWindowShow::operator bool() const {
	return valid();
}

Main::Session &MainWindowShow::session() const {
	const auto window = _window.get();
	Assert(window != nullptr);
	return window->session();
}

bool MainWindowShow::paused(ChatHelpers::PauseReason reason) const {
	const auto window = _window.get();
	return window && window->isGifPausedAtLeastFor(reason);
}

rpl::producer<> MainWindowShow::pauseChanged() const {
	const auto window = _window.get();
	if (!window) {
		return rpl::never<>();
	}
	return window->gifPauseLevelChanged();
}

rpl::producer<bool> MainWindowShow::adjustShadowLeft() const {
	const auto window = _window.get();
	if (!window) {
		return rpl::single(false);
	}
	return window->adaptive().value(
	) | rpl::map([=] {
		return !window->adaptive().isOneColumn();
	});
}

SendMenu::Details MainWindowShow::sendMenuDetails() const {
	const auto window = _window.get();
	if (!window) {
		return SendMenu::Details();
	}
	if (const auto section = window->activeLayerSection()) {
		return section->sendMenuDetails();
	}
	return window->content()->sendMenuDetails();
}

bool MainWindowShow::showMediaPreview(
		Data::FileOrigin origin,
		not_null<DocumentData*> document) const {
	const auto window = _window.get();
	return window && window->widget()->showMediaPreview(origin, document);
}

bool MainWindowShow::showMediaPreview(
		Data::FileOrigin origin,
		not_null<PhotoData*> photo) const {
	const auto window = _window.get();
	return window && window->widget()->showMediaPreview(origin, photo);
}

void MainWindowShow::processChosenSticker(
		ChatHelpers::FileChosen &&chosen) const {
	if (const auto window = _window.get()) {
		Ui::PostponeCall(window, [=, chosen = std::move(chosen)]() mutable {
			if (const auto section = window->activeLayerSection()) {
				section->processChosenSticker(std::move(chosen));
			} else {
				window->content()->processChosenSticker(std::move(chosen));
			}
		});
	}
}

} // namespace

const char kOptionExternalMediaViewer[] = "external-media-viewer";

void ActivateWindow(not_null<SessionController*> controller) {
	Ui::ActivateWindow(controller->widget());
}

bool IsPaused(
		not_null<SessionController*> controller,
		GifPauseReason level) {
	return controller->isGifPausedAtLeastFor(level);
}

Fn<bool()> PausedIn(
		not_null<SessionController*> controller,
		GifPauseReason level) {
	return [=] { return IsPaused(controller, level); };
}

bool operator==(const PeerThemeOverride &a, const PeerThemeOverride &b) {
	return (a.peer == b.peer) && (a.theme == b.theme);
}

bool operator!=(const PeerThemeOverride &a, const PeerThemeOverride &b) {
	return !(a == b);
}

DateClickHandler::DateClickHandler(Dialogs::Key chat, QDate date)
: _chat(chat)
, _weak(chat.topic())
, _date(date) {
}

void DateClickHandler::setDate(QDate date) {
	_date = date;
}

void DateClickHandler::onClick(ClickContext context) const {
	const auto my = context.other.value<ClickHandlerContext>();
	if (const auto window = my.sessionWindow.get()) {
		if (!_chat.topic()) {
			window->showCalendar({ _chat, _date, true, true });
		} else if (const auto strong = _weak.get()) {
			window->showCalendar({ strong, _date, true, true });
		}
	}
}

ForumThreadClickHandler::ForumThreadClickHandler(not_null<HistoryItem*> item)
: _thread(resolveThread(item)) {
}

void ForumThreadClickHandler::update(not_null<HistoryItem*> item) {
	_thread = resolveThread(item);
}

void ForumThreadClickHandler::onClick(ClickContext context) const {
	const auto my = context.other.value<ClickHandlerContext>();
	if (const auto window = my.sessionWindow.get()) {
		if (const auto strong = _thread.get()) {
			window->showThread(strong, 0, SectionShow::Way::ClearStack);
		}
	}
}

base::weak_ptr<Data::Thread> ForumThreadClickHandler::resolveThread(
		not_null<HistoryItem*> item) const {
	if (const auto sublist = item->savedSublist()) {
		return sublist;
	} else if (const auto topic = item->topic()) {
		return topic;
	}
	return nullptr;
}

MessageHighlightId SearchHighlightId(const QString &query) {
	auto result = MessageHighlightId{ .quote = { query } };
	if (!result.quote.empty()) {
		result.quoteOffset = kSearchQueryOffsetHint;
	}
	return result;
}

SessionNavigation::SessionNavigation(not_null<Main::Session*> session)
: _session(session)
, _api(&_session->mtp()) {
}

SessionNavigation::~SessionNavigation() = default;

Main::Session &SessionNavigation::session() const {
	return *_session;
}

bool SessionNavigation::showFrozenError() {
	return uiShow()->showFrozenError();
}

void SessionNavigation::showPeerByLink(const PeerByLinkInfo &info) {
	Core::App().hideMediaView();
	if (!info.contactToken.isEmpty()) {
		_api.request(base::take(_resolveRequestId)).cancel();
		resolveContactToken(info.contactToken, [=](not_null<PeerData*> peer) {
			ApplyNoPaidToken(this, peer, info.noPaidToken, [=] {
				showPeerByLinkResolved(peer, info);
			});
		});
		return;
	}
	cancelContactTokenResolve();
	if (!info.phone.isEmpty()) {
		resolvePhone(info.phone, [=](not_null<PeerData*> peer) {
			ApplyNoPaidToken(this, peer, info.noPaidToken, [=] {
				showPeerByLinkResolved(peer, info);
			});
		});
	} else if (!info.chatLinkSlug.isEmpty()) {
		resolveChatLink(info.chatLinkSlug, [=](
				not_null<PeerData*> peer,
				TextWithEntities draft) {
			Data::SetChatLinkDraft(peer, draft);
			showPeerByLinkResolved(peer, info);
		});
	} else if (const auto name = std::get_if<QString>(&info.usernameOrId)) {
		resolveUsername(*name, [=](not_null<PeerData*> peer) {
			ApplyNoPaidToken(this, peer, info.noPaidToken, [=] {
				if (info.startAutoSubmit) {
					peer->session().api().blockedPeers().unblock(
						peer,
						crl::guard(this, [=](bool) {
							showPeerByLinkResolved(peer, info);
						}),
						true);
				} else if (const auto channel = info.joinChannel
						? peer->asChannel()
						: nullptr) {
					using Mode = ApiWrap::JoinChannelMode;
					channel->session().api().joinChannel(
						channel,
						channel->isBroadcast() ? Mode::News : Mode::Chats);
				} else {
					showPeerByLinkResolved(peer, info);
				}
			});
		}, info.referral);
	} else if (const auto id = std::get_if<ChannelId>(&info.usernameOrId)) {
		resolveChannelById(*id, [=](not_null<ChannelData*> channel) {
			showPeerByLinkResolved(channel, info);
		});
	}
}

void SessionNavigation::showPeerByLink(not_null<PeerData*> peer) {
	Core::App().hideMediaView();
	cancelContactTokenResolve();
	showPeerByLinkResolved(peer, PeerByLinkInfo{});
}

void SessionNavigation::fullInfoLoadedHook(not_null<PeerData*> peer) {
	if (_waitingBotMenuApp && _waitingBotMenuApp == peer.get()) {
		openBotMenuApp(_waitingBotMenuApp);
	}
	if (!_waitingDirectChannel || _waitingDirectChannel != peer) {
		return;
	}
	_waitingDirectChannel = nullptr;
	const auto monoforum = peer->broadcastMonoforum();
	const auto open = monoforum ? monoforum : peer.get();
	showPeerHistory(open, SectionShow::Way::Forward, ShowAtUnreadMsgId);
}

void SessionNavigation::openBotMenuApp(not_null<UserData*> bot) {
	if (!bot->isFullLoaded()) {
		_waitingBotMenuApp = bot;
		bot->updateFull();
		return;
	}
	_waitingBotMenuApp = nullptr;
	const auto url = bot->isBot()
		? bot->botInfo->botMenuButtonUrl
		: QString();
	if (url.isEmpty()) {
		return;
	}
	bot->session().attachWebView().open({
		.bot = bot,
		.context = {
			.controller = parentController(),
			.action = Api::SendAction(bot->owner().history(bot)),
		},
		.button = { .url = url.toUtf8() },
		.source = InlineBots::WebViewSourceBotMenu(),
	});
}

void SessionNavigation::resolvePhone(
		const QString &phone,
		Fn<void(not_null<PeerData*>)> done) {
	if (const auto peer = _session->data().userByPhone(phone)) {
		done(peer);
		return;
	}
	_api.request(base::take(_resolveRequestId)).cancel();
	_resolveRequestId = _api.request(MTPcontacts_ResolvePhone(
		MTP_string(phone)
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		resolveDone(result, done);
	}).fail([=](const MTP::Error &error) {
		_resolveRequestId = 0;
		if (error.code() == 400) {
			parentController()->show(
				Ui::MakeInformBox(tr::lng_username_by_phone_not_found(
					tr::now,
					lt_phone,
					Ui::FormatPhone(phone))),
				Ui::LayerOption::CloseOther);
		}
	}).send();
}

void SessionNavigation::resolveChatLink(
		const QString &slug,
		Fn<void(not_null<PeerData*> peer, TextWithEntities draft)> done) {
	_api.request(base::take(_resolveRequestId)).cancel();
	_resolveRequestId = _api.request(MTPaccount_ResolveBusinessChatLink(
		MTP_string(slug)
	)).done([=](const MTPaccount_ResolvedBusinessChatLinks &result) {
		_resolveRequestId = 0;
		parentController()->hideLayer();
		const auto &data = result.data();
		const auto weak = base::make_weak(this);
		const auto owner = &_session->data();
		owner->processUsers(data.vusers());
		owner->processChats(data.vchats());
		if (!weak) {
			return;
		}

		using namespace Api;
		const auto peerId = peerFromMTP(data.vpeer());
		done(_session->data().peer(peerId), {
			qs(data.vmessage()),
			EntitiesFromMTP(_session, data.ventities().value_or_empty())
		});
	}).fail([=](const MTP::Error &error) {
		_resolveRequestId = 0;
		if (error.code() == 400) {
			showToast(tr::lng_confirm_phone_link_invalid(tr::now));
		}
	}).send();
}

void SessionNavigation::resolveUsername(
		const QString &username,
		Fn<void(not_null<PeerData*>)> done,
		const QString &referral) {
	if (referral.isEmpty()) {
		if (const auto peer = _session->data().peerByUsername(username)) {
			done(peer);
			return;
		}
	}
	_api.request(base::take(_resolveRequestId)).cancel();
	using Flag = MTPcontacts_ResolveUsername::Flag;
	_resolveRequestId = _api.request(MTPcontacts_ResolveUsername(
		MTP_flags(referral.isEmpty() ? Flag() : Flag::f_referer),
		MTP_string(username),
		MTP_string(referral)
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		resolveDone(result, done);
	}).fail([=](const MTP::Error &error) {
		_resolveRequestId = 0;
		if (error.type() == u"STARREF_EXPIRED"_q) {
			parentController()->showToast(tr::lng_star_ref_stopped(tr::now));
		} else if (error.code() == 400) {
			parentController()->show(
				Ui::MakeInformBox(
					tr::lng_username_not_found(tr::now, lt_user, username)),
				Ui::LayerOption::CloseOther);
		}
	}).send();
}

void SessionNavigation::resolveDone(
		const MTPcontacts_ResolvedPeer &result,
		Fn<void(not_null<PeerData*>)> done) {
	_resolveRequestId = 0;
	parentController()->hideLayer();
	result.match([&](const MTPDcontacts_resolvedPeer &data) {
		const auto weak = base::make_weak(this);
		const auto owner = &_session->data();
		owner->processUsers(data.vusers());
		owner->processChats(data.vchats());
		if (!weak) {
			return;
		}
		if (const auto peerId = peerFromMTP(data.vpeer())) {
			done(_session->data().peer(peerId));
		}
	});
}

void SessionNavigation::resolveChannelById(
		ChannelId channelId,
		Fn<void(not_null<ChannelData*>)> done) {
	if (const auto channel = _session->data().channelLoaded(channelId)) {
		if (!channel->isForbidden() || channel->isPublic()) {
			done(channel);
			return;
		}
	}
	const auto fail = crl::guard(this, [=] {
		uiShow()->showToast(tr::lng_error_post_link_invalid(tr::now));
	});
	_api.request(base::take(_resolveRequestId)).cancel();
	_resolveRequestId = _api.request(MTPchannels_GetChannels(
		MTP_vector<MTPInputChannel>(
			1,
			MTP_inputChannel(MTP_long(channelId.bare), MTP_long(0)))
	)).done([=](const MTPmessages_Chats &result) {
		result.match([&](const auto &data) {
			const auto weak = base::make_weak(this);
			const auto peer = _session->data().processChats(data.vchats());
			if (!weak) {
				return;
			}
			if (peer && peer->id == peerFromChannel(channelId)) {
				const auto channel = peer->asChannel();
				if (channel->isForbidden() && !channel->isPublic()) {
					fail();
				} else {
					done(channel);
				}
			} else {
				fail();
			}
		});
	}).fail(fail).send();
}

void SessionNavigation::showMessageByLinkResolved(
		not_null<HistoryItem*> item,
		const SectionShow &params) {
	const auto peer = item->history()->peer;
	const auto topicId = peer->isForum() ? item->topicRootId() : 0;
	if (topicId && !(peer->isBot() && peer->forum()->topicDeleted(topicId))) {
		const auto messageId = (item->id == topicId) ? MsgId() : item->id;
		showRepliesForMessage(item->history(), topicId, messageId, params);
	} else {
		showPeerHistory(peer, params, item->id);
	}
}

namespace {

void OpenPeerWithSidebar(
		not_null<SessionNavigation*> navigation,
		not_null<PeerData*> peer,
		std::optional<Storage::SharedMediaType> media,
		const SectionShow &params,
		MsgId msgId) {
	const auto controller = navigation->parentController();
	auto &columns = controller->columns();
	const auto tabbedPinned = columns.tabbedSelectorSectionEnabled();
	columns.setThirdSectionInfoEnabled(true);
	if (tabbedPinned) {
		columns.setTabbedSelectorSectionEnabled(true);
	}
	Core::App().saveSettingsDelayed();
	if (!controller->adaptive().isThreeColumn()) {
		controller->resizeForThirdSection();
	}
	if (tabbedPinned) {
		columns.setTabbedReplacedWithInfo(true);
	}
	if (const auto forum = peer->forum()) {
		controller->showForum(forum, params, msgId);
	} else {
		navigation->showPeerHistory(peer, params, msgId);
	}
	auto memento = media
		? std::make_shared<Info::Memento>(peer, Info::Section(*media))
		: Info::Memento::Default(peer);
	navigation->showSection(std::move(memento), params.withThirdColumn());
	controller->updateColumnLayout();
}

} // namespace

void SessionNavigation::showPeerByLinkResolved(
		not_null<PeerData*> peer,
		const PeerByLinkInfo &info) {
	auto params = SectionShow{
		SectionShow::Way::Forward
	};
	params.origin = SectionShow::OriginMessage{
		info.clickFromMessageId
	};
	params.highlight.pollOption = info.pollOption;
	auto messageParams = params;
	messageParams.videoTimestamp = info.videoTimestamp;
	if (info.voicechatHash && peer->isChannel()) {
		// First show the channel itself.
		crl::on_main(this, [=] {
			showPeerHistory(peer, params, ShowAtUnreadMsgId);
		});

		// Then try to join the voice chat.
		joinVoiceChatFromLink(peer, info);
		return;
	}
	using Scope = AddBotToGroupBoxController::Scope;
	const auto user = peer->asUser();
	const auto bot = (user && user->isBot()) ? user : nullptr;
	const auto applyBotStartToken = [&] {
		if (bot && bot->botInfo->startToken != info.startToken) {
			bot->botInfo->startToken = info.startToken;
			bot->session().changes().peerUpdated(
				bot,
				Data::PeerUpdate::Flag::BotStartToken);
		}
	};
	const auto botForumPost = bot
		&& bot->isForum()
		&& (info.resolveType == ResolveType::Default)
		&& IsServerMsgId(info.messageId)
		&& !info.attachBotToggleCommand;
	const auto botLinkAction = bot
		&& !botForumPost
		&& (info.attachBotToggleCommand || !info.text.isEmpty());

	// t.me/username/012345 - we thought it was a channel post link, but
	// after resolving the username we found out it is a bot.
	const auto resolveType = (bot
		&& !botForumPost
		&& !info.botAppName.isEmpty()
		&& info.resolveType == ResolveType::Default)
		? ResolveType::BotApp
		: info.resolveType;

	// Show specific posts only in channels / supergroups / bot forums.
	const auto useRequestedMessageId = peer->isChannel() || botForumPost;
	const auto fromSameChat = (info.clickFromMessageId.peer == peer->id);
	const auto msgId = useRequestedMessageId
		? info.messageId
		: info.startAutoSubmit
		? ShowAndStartBotMsgId
		: (bot && !info.startToken.isEmpty())
		? (fromSameChat ? ShowAndMaybeStartBotMsgId : ShowAtTheEndMsgId)
		: ShowAtUnreadMsgId;

	const auto &replies = info.repliesInfo;
	if (const auto threadId = std::get_if<ThreadId>(&replies)) {
		const auto history = peer->owner().history(peer);
		const auto controller = parentController();
		if (const auto forum = peer->forum()) {
			if (controller->windowId().hasChatsList()
				&& (controller->windowId().type != SeparateType::News)
				&& !controller->adaptive().isOneColumn()
				&& controller->shownForum().current() != forum
				&& !forum->peer()->useSubsectionTabs()) {
				controller->showForum(forum);
			}
		}
		showRepliesForMessage(history, threadId->id, msgId, messageParams);
	} else if (const auto commentId = std::get_if<CommentId>(&replies)) {
		const auto history = peer->owner().history(peer);
		showRepliesForMessage(history, msgId, commentId->id, messageParams);
	} else if (info.sidebar && resolveType == ResolveType::Default) {
		OpenPeerWithSidebar(this, peer, info.sharedMediaTab, params, msgId);
	} else if (resolveType == ResolveType::Profile) {
		if (const auto media = info.sharedMediaTab) {
			showSection(
				Info::Memento::ProfileWithMediaTab(peer, *media),
				params);
		} else {
			showPeerInfo(peer, params);
		}
	} else if (resolveType == ResolveType::Default
		&& info.sharedMediaTab) {
		showSection(
			std::make_shared<Info::Memento>(
				peer,
				Info::Section(*info.sharedMediaTab)),
			params);
	} else if (resolveType == ResolveType::HashtagSearch) {
		searchMessages(info.text, peer->owner().history(peer));
	} else if (info.storyParam == u"live"_q) {
		const auto controller = parentController();
		Media::Stories::ConfirmLinkView(controller, peer, [=] {
			controller->openPeerStories(peer->id, std::nullopt, true);
		});
	} else if (const auto storyId = info.storyParam.toInt()) {
		const auto id = FullStoryId{ peer->id, storyId };
		const auto context = (info.storyAlbumId > 0)
			? Data::StoriesContext{ Data::StoriesContextAlbum{
				info.storyAlbumId,
			} }
			: Data::StoriesContext{ Data::StoriesContextSingle() };
		peer->owner().stories().resolve(id, crl::guard(this, [=] {
			if (peer->owner().stories().lookup(id)) {
				const auto controller = parentController();
				Media::Stories::ConfirmLinkView(controller, peer, [=] {
					controller->openPeerStory(peer, id.story, context);
				});
			} else {
				showToast(tr::lng_stories_link_invalid(tr::now));
			}
		}));
	} else if (info.storyAlbumId > 0) {
		showSection(Info::Stories::Make(peer, info.storyAlbumId));
	} else if (info.giftCollectionId > 0) {
		showSection(Info::PeerGifts::Make(peer, info.giftCollectionId));
	} else if (bot && resolveType == ResolveType::BotApp) {
		const auto itemId = info.clickFromMessageId;
		const auto item = _session->data().message(itemId);
		const auto contextPeer = item
			? item->history()->peer
			: bot;
		const auto action = info.clickFromBotWebviewContext
			? info.clickFromBotWebviewContext->action
			: Api::SendAction(bot->owner().history(contextPeer));
		crl::on_main(this, [=] {
			bot->session().attachWebView().open({
				.bot = bot,
				.context = {
					.controller = parentController(),
					.action = action,
					.fullscreen = info.botAppFullScreen,
					.maySkipConfirmation = !info.botAppForceConfirmation,
				},
				.button = { .startCommand = info.startToken },
				.source = InlineBots::WebViewSourceLinkApp{
					.appname = info.botAppName,
					.token = info.startToken,
				},
			});
		});
	} else if (bot && resolveType == ResolveType::ShareGame) {
		Window::ShowShareGameBox(parentController(), bot, info.startToken);
	} else if (bot
		&& (resolveType == ResolveType::AddToGroup
			|| resolveType == ResolveType::AddToChannel)) {
		const auto scope = (resolveType == ResolveType::AddToGroup)
			? (info.startAdminRights ? Scope::GroupAdmin : Scope::All)
			: (resolveType == ResolveType::AddToChannel)
			? Scope::ChannelAdmin
			: Scope::None;
		Assert(scope != Scope::None);

		AddBotToGroupBoxController::Start(
			parentController(),
			bot,
			scope,
			info.startToken,
			info.startAdminRights);
	} else if (resolveType == ResolveType::Boost && peer->isChannel()) {
		resolveBoostState(peer->asChannel());
	} else if (peer->isForum() && !botLinkAction) {
		if (!msgId || !useRequestedMessageId) {
			applyBotStartToken();
			parentController()->showForum(peer->forum(), params, msgId);
		} else if (const auto item = peer->owner().message(peer, msgId)) {
			showMessageByLinkResolved(item, messageParams);
		} else {
			const auto callback = crl::guard(this, [=] {
				if (const auto item = peer->owner().message(peer, msgId)) {
					showMessageByLinkResolved(item, messageParams);
				} else if (bot) {
					const auto history = peer->owner().history(peer);
					showRepliesForMessage(
						history,
						msgId,
						MsgId(),
						messageParams);
				} else {
					showPeerHistory(peer, messageParams, msgId);
				}
			});
			peer->session().api().requestMessageData(peer, msgId, callback);
		}
	} else if (resolveType == ResolveType::Mention) {
		if (bot || peer->isChannel()) {
			crl::on_main(this, [=] {
				showPeerHistory(peer, params);
			});
		} else {
			showPeerInfo(peer, params);
		}
	} else if (resolveType == ResolveType::ChannelDirect
		&& !peer->isFullLoaded()) {
		_waitingDirectChannel = peer;
		peer->updateFull();
	} else if (const auto monoforum = peer->broadcastMonoforum()
		; monoforum && resolveType == ResolveType::ChannelDirect) {
		showPeerHistory(monoforum, params, ShowAtUnreadMsgId);
	} else {
		const auto attachBotUsername = info.attachBotUsername;
		applyBotStartToken();
		if (!attachBotUsername.isEmpty()) {
			crl::on_main(this, [=] {
				const auto history = peer->owner().history(peer);
				showPeerHistory(history, params, msgId);

				peer->session().attachWebView().openByUsername(
					parentController(),
					Api::SendAction(history),
					attachBotUsername,
					info.attachBotToggleCommand.value_or(QString()),
					info.botAppFullScreen);
			});
		} else if (bot
			&& info.attachBotMainOpen
			&& !bot->botInfo->hasMainApp
			&& bot->isLoaded()) {
			crl::on_main(this, [=] {
				showPeerHistory(peer, params, msgId);
				openBotMenuApp(bot);
			});
		} else if (bot && info.attachBotMainOpen) {
			const auto startCommand = info.attachBotToggleCommand.value_or(
				QString());
			bot->session().attachWebView().open({
				.bot = bot,
				.context = {
					.controller = parentController(),
					.fullscreen = info.botAppFullScreen,
					.maySkipConfirmation = !info.botAppForceConfirmation,
				},
				.button = { .startCommand = startCommand },
				.source = InlineBots::WebViewSourceLinkBotProfile{
					.token = startCommand,
					.compact = info.attachBotMainCompact,
				},
			});
		} else if (bot && info.attachBotToggleCommand) {
			const auto itemId = info.clickFromMessageId;
			const auto item = _session->data().message(itemId);
			const auto contextPeer = item
				? item->history()->peer.get()
				: nullptr;
			const auto contextUser = contextPeer
				? contextPeer->asUser()
				: nullptr;
			bot->session().attachWebView().open({
				.bot = bot,
				.context = {
					.controller = parentController(),
					.action = (contextUser
						? Api::SendAction(
							contextUser->owner().history(contextUser))
						: std::optional<Api::SendAction>()),
					.fullscreen = info.botAppFullScreen,
				},
				.button = { .startCommand = *info.attachBotToggleCommand },
				.source = InlineBots::WebViewSourceLinkAttachMenu{
					.choose = info.attachBotChooseTypes,
					.token = *info.attachBotToggleCommand,
				},
			});
		} else {
			const auto draft = info.text;
			const auto historyInNewWindow = info.historyInNewWindow;
			crl::on_main(this, [=] {
				if (peer->isUser() && !draft.isEmpty()) {
					Data::SetChatLinkDraft(peer, { draft });
				}
				const auto id = SeparateId(peer);
				const auto separate = (historyInNewWindow
					&& CanShowSeparateWindow(id))
					? Core::App().ensureSeparateWindowFor(id).get()
					: nullptr;
				if (separate) {
					separate->sessionController()->showPeerHistory(
						peer,
						messageParams,
						msgId);
				} else {
					showPeerHistory(peer, messageParams, msgId);
				}
			});
		}
	}
}

void SessionNavigation::resolveBoostState(
		not_null<ChannelData*> channel,
		int boostsToLift) {
	_boostsToLift = boostsToLift;
	if (_boostStateResolving == channel) {
		return;
	}
	_boostStateResolving = channel;
	_api.request(MTPpremium_GetBoostsStatus(
		channel->input()
	)).done([=](const MTPpremium_BoostsStatus &result) {
		if (base::take(_boostStateResolving) != channel) {
			return;
		}
		const auto boosted = std::make_shared<bool>();
		channel->updateLevelHint(result.data().vlevel().v);
		const auto submit = [=](Fn<void(Ui::BoostCounters)> done) {
			applyBoost(channel, [=](Ui::BoostCounters counters) {
				*boosted = true;
				done(counters);
			});
		};
		const auto lifting = base::take(_boostsToLift);
		const auto box = uiShow()->show(Box(Ui::BoostBox, Ui::BoostBoxData{
			.name = channel->name(),
			.boost = ParseBoostCounters(result),
			.features = LookupBoostFeatures(channel),
			.lifting = lifting,
			.allowMulti = (BoostsForGift(_session) > 0),
			.group = channel->isMegagroup(),
		}, submit));
		if (lifting) {
			box->boxClosing() | rpl::on_next([=] {
				if (*boosted) {
					channel->updateFullForced();
				}
			}, box->lifetime());
		}
	}).fail([=](const MTP::Error &error) {
		_boostStateResolving = nullptr;
		showToast(u"Error: "_q + error.type());
	}).send();
}

void SessionNavigation::resolveCollectible(
		PeerId ownerId,
		const QString &entity,
		Fn<void(QString)> fail) {
	if (_collectibleEntity == entity) {
		return;
	}
	_collectibleEntity = entity;
	_api.request(base::take(_collectibleRequestId)).cancel();
	const auto phone = (Ui::DetectCollectibleType(entity)
		== Ui::CollectibleType::Phone);
	_collectibleRequestId = _api.request(MTPfragment_GetCollectibleInfo(
		(phone
			? MTP_inputCollectiblePhone(MTP_string(entity))
			: MTP_inputCollectibleUsername(MTP_string(entity)))
	)).done([=](const MTPfragment_CollectibleInfo &result) {
		const auto entity = base::take(_collectibleEntity);
		_collectibleRequestId = 0;
		const auto show = uiShow();
		if (phone) {
			show->show(Box(
				Ui::CollectibleInfoBox,
				Parse(entity, _session->data().peer(ownerId), result)));
		} else {
			show->show(Box(
				Wallet::CollectibleUsernameInfoBox,
				show,
				entity,
				result));
		}
	}).fail([=](const MTP::Error &error) {
		_collectibleEntity = QString();
		_collectibleRequestId = 0;
		if (fail) {
			fail(error.type());
		}
	}).send();
}

void SessionNavigation::resolveConferenceCall(
		QString slug,
		FullMsgId contextId) {
	resolveConferenceCall(std::move(slug), 0, contextId);
}

void SessionNavigation::resolveConferenceCall(
		MsgId inviteMsgId,
		FullMsgId contextId) {
	resolveConferenceCall({}, inviteMsgId, contextId);
}

[[nodiscard]] std::vector<not_null<UserData*>> ExtractParticipantsForInvite(
		HistoryItem *item) {
	if (!item) {
		return {};
	}
	auto result = std::vector<not_null<UserData*>>();
	const auto add = [&](not_null<PeerData*> peer) {
		if (const auto user = peer->asUser()) {
			if (!user->isSelf()
				&& !ranges::contains(result, not_null(user))) {
				result.push_back(user);
			}
		}
	};
	add(item->from());
	const auto media = item->media();
	if (const auto call = media ? media->call() : nullptr) {
		for (const auto &peer : call->otherParticipants) {
			add(peer);
		}
	}
	return result;
}

void SessionNavigation::resolveConferenceCall(
		QString slug,
		MsgId inviteMsgId,
		FullMsgId contextId) {
	_conferenceCallResolveContextId = contextId;
	if (_conferenceCallSlug == slug
		&& _conferenceCallInviteMsgId == inviteMsgId) {
		return;
	}
	_api.request(base::take(_conferenceCallRequestId)).cancel();
	_conferenceCallSlug = slug;
	_conferenceCallInviteMsgId = inviteMsgId;

	const auto limit = 5;
	_conferenceCallRequestId = _api.request(MTPphone_GetGroupCall(
		(inviteMsgId
			? MTP_inputGroupCallInviteMessage(MTP_int(inviteMsgId.bare))
			: MTP_inputGroupCallSlug(MTP_string(slug))),
		MTP_int(limit)
	)).done([=](const MTPphone_GroupCall &result) {
		_conferenceCallRequestId = 0;
		const auto slug = base::take(_conferenceCallSlug);
		const auto inviteMsgId = base::take(_conferenceCallInviteMsgId);
		const auto contextId = base::take(_conferenceCallResolveContextId);
		const auto context = session().data().message(contextId);
		result.data().vcall().match([&](const MTPDgroupCall &data) {
			const auto call = session().data().sharedConferenceCall(
				data.vid().v,
				data.vaccess_hash().v);
			const auto weak = base::make_weak(this);
			call->processFullCall(result);
			if (!weak) {
				return;
			}
			const auto join = [=](Fn<void()> close) {
				const auto &appConfig = call->session().appConfig();
				const auto conferenceLimit = appConfig.confcallSizeLimit();
				if (call->fullCount() >= conferenceLimit) {
					showToast(tr::lng_confcall_participants_limit(tr::now));
				} else {
					//parentController()->window().openInMediaView(
					//	Media::View::OpenRequest(
					//		parentController(),
					//		call,
					//		slug,
					//		inviteMsgId));
					//AssertIsDebug();
					Core::App().calls().startOrJoinConferenceCall({
						.call = call,
						.linkSlug = slug,
						.joinMessageId = inviteMsgId,
					});
					close();
				}
			};
			const auto inviter = context
				? context->from()->asUser()
				: nullptr;
			if (inviteMsgId && call->participants().empty()) {
				uiShow()->show(Calls::Group::PrepareInviteToEmptyBox(
					call,
					inviteMsgId,
					ExtractParticipantsForInvite(context)));
			} else {
				uiShow()->show(Box(
					Calls::Group::ConferenceCallJoinConfirm,
					call,
					(inviter && !inviter->isSelf()) ? inviter : nullptr,
					join));
			}
		}, [&](const MTPDgroupCallDiscarded &data) {
			if (inviteMsgId) {
				uiShow()->show(
					Calls::Group::PrepareCreateCallBox(
						parentController(),
						nullptr,
						inviteMsgId,
						ExtractParticipantsForInvite(context)));
			} else {
				showToast(tr::lng_confcall_link_inactive(tr::now));
			}
		});
	}).fail([=] {
		_conferenceCallRequestId = 0;
		_conferenceCallSlug = QString();
		const auto contextId = base::take(_conferenceCallResolveContextId);
		const auto context = session().data().message(contextId);
		const auto inviteMsgId = base::take(_conferenceCallInviteMsgId);
		if (inviteMsgId) {
			uiShow()->show(
				Calls::Group::PrepareCreateCallBox(
					parentController(),
					nullptr,
					inviteMsgId,
					ExtractParticipantsForInvite(context)));
		} else {
			showToast(tr::lng_confcall_link_inactive(tr::now));
		}
	}).send();
}

void SessionNavigation::applyBoost(
		not_null<ChannelData*> channel,
		Fn<void(Ui::BoostCounters)> done) {
	_api.request(MTPpremium_GetMyBoosts(
	)).done([=](const MTPpremium_MyBoosts &result) {
		const auto &data = result.data();
		const auto weak = base::make_weak(this);
		const auto owner = &_session->data();
		owner->processUsers(data.vusers());
		owner->processChats(data.vchats());
		if (!weak) {
			return;
		}
		const auto slots = ParseForChannelBoostSlots(
			channel,
			data.vmy_boosts().v);
		if (!slots.free.empty()) {
			applyBoostsChecked(channel, { slots.free.front() }, done);
		} else if (slots.other.empty()) {
			if (!slots.already.empty()) {
				if (const auto receive = BoostsForGift(_session)) {
					const auto again = true;
					const auto name = channel->name();
					uiShow()->show(
						Box(Ui::GiftForBoostsBox, name, receive, again));
				} else {
					uiShow()->show(
						Box(Ui::BoostBoxAlready, channel->isMegagroup()));
				}
			} else if (!_session->premium()) {
				const auto group = channel->isMegagroup();
				uiShow()->show(Box(Ui::PremiumForBoostsBox, group, [=] {
					const auto id = peerToChannel(channel->id).bare;
					Settings::ShowPremium(
						parentController(),
						"channel_boost__" + QString::number(id));
				}));
			} else if (const auto receive = BoostsForGift(_session)) {
				const auto again = false;
				const auto name = channel->name();
				uiShow()->show(
					Box(Ui::GiftForBoostsBox, name, receive, again));
			} else {
				uiShow()->show(
					Box(Ui::GiftedNoBoostsBox, channel->isMegagroup()));
			}
			done({});
		} else {
			const auto weak = std::make_shared<base::weak_qptr<Ui::BoxContent>>();
			const auto reassign = [=](
					std::vector<int> slots,
					int groups,
					int channels) {
				const auto count = int(slots.size());
				const auto callback = [=](Ui::BoostCounters counters) {
					if (const auto strong = weak->get()) {
						strong->closeBox();
					}
					done(counters);
					uiShow()->showToast(tr::lng_boost_reassign_done(
						tr::now,
						lt_count,
						count,
						lt_channels,
						(!groups
							? tr::lng_boost_reassign_channels
							: !channels
							? tr::lng_boost_reassign_groups
							: tr::lng_boost_reassign_mixed)(
									tr::now,
									lt_count,
									groups + channels)));
				};
				applyBoostsChecked(
					channel,
					slots,
					crl::guard(this, callback));
			};
			*weak = uiShow()->show(ReassignBoostsBox(
				channel,
				slots.other,
				reassign,
				[=] { done({}); }));
		}
	}).fail([=](const MTP::Error &error) {
		const auto type = error.type();
		showToast(u"Error: "_q + type);
		done({});
	}).handleFloodErrors().send();
}

void SessionNavigation::applyBoostsChecked(
		not_null<ChannelData*> channel,
		std::vector<int> slots,
		Fn<void(Ui::BoostCounters)> done) {
	auto mtp = MTP_vector_from_range(ranges::views::all(
		slots
	) | ranges::views::transform([](int slot) {
		return MTP_int(slot);
	}));
	_api.request(MTPpremium_ApplyBoost(
		MTP_flags(MTPpremium_ApplyBoost::Flag::f_slots),
		std::move(mtp),
		channel->input()
	)).done([=](const MTPpremium_MyBoosts &result) {
		_api.request(MTPpremium_GetBoostsStatus(
			channel->input()
		)).done([=](const MTPpremium_BoostsStatus &result) {
			channel->updateLevelHint(result.data().vlevel().v);
			done(ParseBoostCounters(result));
		}).fail([=](const MTP::Error &error) {
			showToast(u"Error: "_q + error.type());
			done({});
		}).send();
	}).fail([=](const MTP::Error &error) {
		showToast(u"Error: "_q + error.type());
		done({});
	}).send();
}

void SessionNavigation::joinVoiceChatFromLink(
		not_null<PeerData*> peer,
		const PeerByLinkInfo &info) {
	Expects(info.voicechatHash.has_value());

	const auto bad = crl::guard(this, [=] {
		uiShow()->showToast(tr::lng_group_invite_bad_link(tr::now));
	});
	const auto hash = *info.voicechatHash;
	_api.request(base::take(_resolveRequestId)).cancel();
	_resolveRequestId = _api.request(
		MTPchannels_GetFullChannel(peer->asChannel()->inputChannel())
	).done([=](const MTPmessages_ChatFull &result) {
		const auto weak = base::make_weak(this);
		const auto requestId = _resolveRequestId;
		const auto current = [=] {
			return weak && (_resolveRequestId == requestId);
		};
		_session->api().processFullPeer(peer, result);
		if (!current()) {
			return;
		}
		const auto call = peer->groupCall();
		if (!call) {
			bad();
			return;
		}
		const auto join = [=] {
			parentController()->startOrJoinGroupCall(
				peer,
				{ hash, Calls::StartGroupCallArgs::JoinConfirm::Always });
		};
		if (call->loaded()) {
			join();
			return;
		}
		const auto id = call->id();
		call->reload([=](bool success) {
			if (!current()) {
				return;
			}
			const auto now = peer->groupCall();
			if (success && now && now->id() == id && now->loaded()) {
				join();
			} else {
				bad();
			}
		});
	}).send();
}

void SessionNavigation::showRepliesForMessage(
		not_null<History*> history,
		MsgId rootId,
		MsgId commentId,
		const SectionShow &params) {
	const auto activation = params.activation;
	const auto refuseUnavailable = [=](not_null<PeerData*> peer) {
		if (peer->isBroadcast()) {
			return false;
		}
		const auto reason = peer->computeUnavailableReason();
		if (reason.isEmpty()) {
			return false;
		} else if (activation != anim::activation::background
			&& !parentController()->window().locked()) {
			parentController()->show(Ui::MakeInformBox(reason));
			parentController()->window().activate();
		}
		return true;
	};
	if (refuseUnavailable(history->peer)) {
		return;
	}
	if (const auto topic = history->peer->forumTopicFor(rootId)) {
		auto replies = topic->replies();
		if (replies->unreadCountKnown()) {
			using namespace HistoryView;
			auto memento = std::make_shared<ChatMemento>(
				ChatViewId{
					.history = history,
					.repliesRootId = rootId,
				},
				commentId,
				params.highlight);
			memento->setFromTopic(topic);
			memento->setVideoTimestamp(params.videoTimestamp);
			showSection(std::move(memento), params);
			return;
		}
	}
	const auto bot = history->peer->asBot();
	if (_showingRepliesRequestId
		&& _showingRepliesHistory == history.get()
		&& _showingRepliesRootId == rootId) {
		return;
	} else if (bot && bot->isForum() && IsServerMsgId(rootId)) {
		loadAndShowBotTopic(history, rootId, commentId, params);
		return;
	} else if (!history->peer->asChannel()) {
		// HistoryView::ChatWidget replies right now handles only channels.
		return;
	}
	_api.request(base::take(_showingRepliesRequestId)).cancel();

	const auto postPeer = history->peer;
	_showingRepliesHistory = history;
	_showingRepliesRootId = rootId;
	_showingRepliesRequestId = _api.request(
		MTPmessages_GetDiscussionMessage(
			history->peer->input(),
			MTP_int(rootId))
	).done([=](const MTPmessages_DiscussionMessage &result) {
		_showingRepliesRequestId = 0;
		result.match([&](const MTPDmessages_discussionMessage &data) {
			const auto weak = base::make_weak(this);
			const auto owner = &_session->data();
			owner->processUsers(data.vusers());
			owner->processChats(data.vchats());
			owner->processMessages(
				data.vmessages(),
				NewMessageType::Existing);
			const auto list = data.vmessages().v;
			const auto deleted = list.isEmpty();
			const auto comments = history->peer->isBroadcast();
			if (comments && deleted) {
				return;
			}
			const auto id = deleted ? rootId : IdFromMessage(list.front());
			const auto peer = deleted
				? history->peer->id
				: PeerFromMessage(list.front());
			if (!peer || !id) {
				return;
			}
			auto item = deleted
				? nullptr
				: owner->message(peer, id);
			if (comments && !item) {
				return;
			}
			const auto &groups = owner->groups();
			if (const auto group = item ? groups.find(item) : nullptr) {
				item = group->items.front();
			}
			if (comments) {
				const auto post = owner->message(postPeer, rootId);
				if (post) {
					post->setCommentsItemId(item->fullId());
					if (const auto maxId = data.vmax_id()) {
						post->setCommentsMaxId(maxId->v);
					}
					post->setCommentsInboxReadTill(
						data.vread_inbox_max_id().value_or_empty());
				}
			}
			if (!weak) {
				return;
			}
			if (deleted || item) {
				using namespace HistoryView;
				const auto viewId = ChatViewId{
					.history = item ? item->history() : history,
					.repliesRootId = item ? item->id : rootId,
				};
				if (refuseUnavailable(viewId.history->peer)) {
					return;
				}
				auto memento = std::make_shared<ChatMemento>(
					viewId,
					commentId,
					params.highlight);
				memento->setReadInformation(
					data.vread_inbox_max_id().value_or_empty(),
					data.vunread_count().v,
					data.vread_outbox_max_id().value_or_empty());
				memento->setVideoTimestamp(params.videoTimestamp);
				showSection(std::move(memento), params);
			}
		});
	}).fail([=](const MTP::Error &error) {
		_showingRepliesRequestId = 0;
		if (error.type() == u"CHANNEL_PRIVATE"_q
			|| error.type() == u"USER_BANNED_IN_CHANNEL"_q) {
			showToast(tr::lng_group_not_accessible(tr::now));
		} else if (error.type() == u"MSG_ID_INVALID"_q) {
			showToast(tr::lng_message_not_found(tr::now));
		}
	}).send();
}

void SessionNavigation::showPeerInfo(
		PeerId peerId,
		const SectionShow &params) {
	showPeerInfo(_session->data().peer(peerId), params);
}

void SessionNavigation::showTopic(
		not_null<Data::ForumTopic*> topic,
		MsgId itemId,
		const SectionShow &params) {
	return showRepliesForMessage(
		topic->history(),
		topic->rootId(),
		itemId,
		params);
}

void SessionNavigation::showSublist(
		not_null<Data::SavedSublist*> sublist,
		MsgId itemId,
		const SectionShow &params) {
	using namespace HistoryView;
	auto memento = std::make_shared<ChatMemento>(
		ChatViewId{
			.history = sublist->owningHistory(),
			.sublist = sublist,
		},
		itemId,
		params.highlight);
	showSection(std::move(memento), params);
}

void SessionNavigation::showSecretChat(
		not_null<History*> history,
		MsgId itemId,
		const SectionShow &params) {
	auto memento = std::make_shared<HistoryView::SecretMemento>(
		history,
		itemId);
	showSection(std::move(memento), params);
}

void SessionNavigation::showThread(
		not_null<Data::Thread*> thread,
		MsgId itemId,
		const SectionShow &params) {
	if (const auto topic = thread->asTopic()) {
		showTopic(topic, itemId, params);
	} else if (const auto sublist = thread->asSublist()) {
		showSublist(sublist, itemId, params);
	} else if (thread->peer()->isSecretChat()) {
		showSecretChat(thread->asHistory(), itemId, params);
	} else {
		showPeerHistory(thread->asHistory(), params, itemId);
	}
	if (parentController()->activeChatCurrent().thread() == thread) {
		parentController()->content()->hideDragForwardInfo();
	}
}

void SessionNavigation::showPeerInfo(
		not_null<PeerData*> peer,
		const SectionShow &params) {
	//if (Adaptive::ThreeColumn()
	//	&& !Core::App().settings().thirdSectionInfoEnabled()) {
	//	Core::App().settings().setThirdSectionInfoEnabled(true);
	//	Core::App().saveSettingsDelayed();
	//}
	showSection(std::make_shared<Info::Memento>(peer), params);
}

void SessionNavigation::showPeerInfo(
		not_null<Data::Thread*> thread,
		const SectionShow &params) {
	if (const auto topic = thread->asTopic()) {
		showSection(std::make_shared<Info::Memento>(topic), params);
	} else if (const auto sublist = thread->asSublist()
		; sublist && sublist->parentChat()) {
		showPeerInfo(sublist->sublistPeer()->id, params);
	} else {
		showPeerInfo(thread->peer()->id, params);
	}
}

void SessionNavigation::showPeerHistory(
		not_null<PeerData*> peer,
		const SectionShow &params,
		MsgId msgId) {
	showPeerHistory(peer->id, params, msgId);
}

void SessionNavigation::showPeerHistory(
		not_null<History*> history,
		const SectionShow &params,
		MsgId msgId) {
	showPeerHistory(history->peer->id, params, msgId);
}

void SessionNavigation::showByInitialId(
		const SectionShow &params,
		MsgId msgId) {
	const auto parent = parentController();
	const auto id = parent->window().id();
	auto instant = params;
	instant.animated = anim::type::instant;
	switch (id.type) {
	case SeparateType::Archive:
		clearSectionStack(instant);
		parent->openFolder(id.folder());
		break;
	case SeparateType::News: {
		clearSectionStack(instant);
		const auto shown = Dialogs::FindNewsSection(&parent->session());
		if (shown && shown->controller() != parent) {
			shown->controller()->closeNews();
		}
		parent->content()->showFirstSection(
			std::make_shared<Dialogs::NewsMemento>(),
			anim::type::instant);
		break;
	}
	case SeparateType::Forum:
		clearSectionStack(instant);
		parent->showForum(id.forum(), instant);
		break;
	case SeparateType::Community:
		clearSectionStack(instant);
		if (const auto info = id.community()) {
			parent->openCommunity(info);
		}
		break;
	case SeparateType::Primary:
		clearSectionStack(instant);
		break;
	case SeparateType::Chat:
		showThread(id.thread, msgId, instant);
		break;
	case SeparateType::SharedMedia: {
		clearSectionStack(instant);
		const auto type = id.sharedMediaType;
		const auto topic = id.thread->asTopic();
		const auto sublist = id.thread->asSublist();
		showSection(
			(topic
				? std::make_shared<Info::Memento>(topic, type)
				: sublist
				? std::make_shared<Info::Memento>(sublist, type)
				: std::make_shared<Info::Memento>(id.thread->peer(), type)),
			instant);
		parent->widget()->setMaximumWidth(st::maxWidthSharedMediaWindow);
		break;
	}
	case SeparateType::SavedSublist:
		using namespace HistoryView;
		showSection(
			std::make_shared<ChatMemento>(ChatViewId{
				.history = id.sublist()->owningHistory(),
				.sublist = id.sublist(),
			}),
			instant);
		break;
	}
}

void SessionNavigation::showSettings(
		Settings::Type type,
		const SectionShow &params) {
	showSection(
		std::make_shared<Info::Memento>(
			Info::Settings::Tag{ _session->user() },
			Info::Section(type)),
		params);
}

void SessionNavigation::showSettings(const SectionShow &params) {
	showSettings(Settings::MainId(), params);
}

void SessionNavigation::showPollResults(
		not_null<PollData*> poll,
		FullMsgId contextId,
		const SectionShow &params) {
	showSection(std::make_shared<Info::Memento>(poll, contextId), params);
}

void SessionNavigation::searchInChat(
		Dialogs::Key inChat,
		PeerData *searchFrom) {
	searchMessages(QString(), inChat, searchFrom);
}

void SessionNavigation::searchMessages(
		const QString &query,
		Dialogs::Key inChat,
		PeerData *searchFrom) {
	parentController()->content()->searchMessages(query, inChat, searchFrom);
}

auto SessionNavigation::showToast(Ui::Toast::Config &&config)
-> base::weak_ptr<Ui::Toast::Instance> {
	return uiShow()->showToast(std::move(config));
}

auto SessionNavigation::showToast(const QString &text, crl::time duration)
-> base::weak_ptr<Ui::Toast::Instance> {
	return uiShow()->showToast(text, duration);
}

auto SessionNavigation::showToast(
	TextWithEntities &&text,
	crl::time duration)
-> base::weak_ptr<Ui::Toast::Instance> {
	return uiShow()->showToast(std::move(text), duration);
}

std::shared_ptr<ChatHelpers::Show> SessionNavigation::uiShow() {
	return parentController()->uiShow();
}

struct SessionController::CachedThemeKey {
	Ui::ChatThemeKey theme;
	QString paper;

	friend inline auto operator<=>(
		const CachedThemeKey&,
		const CachedThemeKey&) = default;
	[[nodiscard]] explicit operator bool() const {
		return theme || !paper.isEmpty();
	}
};

struct SessionController::CachedTheme {
	std::weak_ptr<Ui::ChatTheme> theme;
	std::shared_ptr<Data::DocumentMedia> media;
	std::unique_ptr<Ui::Text::CustomEmoji> giftSymbol;
	uint64 giftId = 0;
	Data::WallPaper paper;
	bool basedOnDark = false;
	bool caching = false;
	rpl::lifetime lifetime;
};

SessionController::SessionController(
	not_null<Main::Session*> session,
	not_null<Controller*> window)
: SessionNavigation(session)
, _window(window)
, _emojiInteractions(
	std::make_unique<ChatHelpers::EmojiInteractions>(session))
, _chatPreviewManager(std::make_unique<ChatPreviewManager>(this))
, _isPrimary(window->isPrimary())
, _hasDialogs(window->id().hasChatsList())
, _sendingAnimation(
	std::make_unique<Ui::MessageSendingAnimationController>(this))
, _tabbedSelector(
	std::make_unique<ChatHelpers::TabbedSelector>(
		_window->widget(),
		uiShow(),
		GifPauseReason::TabbedPanel))
, _invitePeekTimer([=] { checkInvitePeek(); })
, _activeChatsFilter(session->data().chatsFilters().defaultId())
, _openedFolder(window->id().folder())
, _openedCommunity(window->id().community())
, _defaultChatTheme(std::make_shared<Ui::ChatTheme>())
, _chatStyle(std::make_unique<Ui::ChatStyle>(session->colorIndicesValue())) {
	init();

	// WHY: the window keeps a raw pointer to its root topic or sublist, and
	// subscribing before its sections lets this close destroy their later
	// subscriptions before they run, so it stays the only rooted close.
	if (const auto root = window->id().thread) {
		const auto topic = root->asTopic();
		const auto sublist = root->asSublist();
		if (topic || sublist) {
			auto destroyed = topic
				? topic->destroyed()
				: sublist->destroyed();
			std::move(destroyed) | rpl::on_next([=] {
				Core::App().closeWindow(_window);
			}, _lifetime);
		}
	}

	_chatStyleTheme = _defaultChatTheme;
	_chatStyle->apply(_defaultChatTheme.get());

	pushDefaultChatBackground();
	Theme::Background()->updates(
	) | rpl::on_next([=](const Theme::BackgroundUpdate &update) {
		if (update.type == Theme::BackgroundUpdate::Type::New
			|| update.type == Theme::BackgroundUpdate::Type::Changed) {
			pushDefaultChatBackground();
		} else if (update.type
			== Theme::BackgroundUpdate::Type::ApplyingTheme) {
			refreshDefaultChatBubbles();
			if (_isPrimary) {
				Theme::CheckChatThemeWallPaper(this);
			}
		}
	}, _lifetime);
	if (_isPrimary) {
		crl::on_main(base::make_weak(this), [=] {
			Theme::CheckChatThemeWallPaper(this);
		});
		Media::Stories::SetupStoryPostToasts(this);
	}
	style::PaletteChanged(
	) | rpl::on_next([=] {
		for (auto &[key, value] : _customChatThemes) {
			if (!key.theme.id) {
				value.theme.reset();
			}
		}
	}, _lifetime);

	if (_isPrimary) {
		session->data().communityAdminPromotions(
		) | rpl::on_next([=](not_null<ChannelData*> community) {
			crl::on_main(this, [=] {
				ShowCommunityAdminBox(this, community);
			});
		}, _lifetime);
	}

	_authedName = session->user()->name();
	session->changes().peerUpdates(
		Data::PeerUpdate::Flag::FullInfo
		| Data::PeerUpdate::Flag::Name
	) | rpl::filter([=](const Data::PeerUpdate &update) {
		if (update.flags & Data::PeerUpdate::Flag::Name) {
			const auto user = session->user();
			if (update.peer == user) {
				_authedName = user->name();
				const auto &settings = Core::App().settings();
				if (!settings.windowTitleContent().hideAccountName) {
					widget()->updateTitle();
				}
			}
		}
		if (update.flags & Data::PeerUpdate::Flag::FullInfo) {
			if (update.peer->isSelf()) {
				Support::Helper::CheckIfLost(this);
			}
			fullInfoLoadedHook(update.peer);
		}
		return (update.flags & Data::PeerUpdate::Flag::FullInfo)
			&& (update.peer == _showEditPeer);
	}) | rpl::on_next([=] {
		show(Box<EditPeerInfoBox>(this, base::take(_showEditPeer)));
	}, lifetime());

	session->data().chatsListChanges(
	) | rpl::filter([=](Data::Folder *folder) {
		return (folder != nullptr)
			&& (folder == _openedFolder.current())
			&& folder->chatsList()->indexed()->empty()
			&& !folder->storiesCount();
	}) | rpl::on_next([=](Data::Folder *folder) {
		folder->updateChatListSortPosition();
		closeFolder();
	}, lifetime());

	const auto processFiltersMenu = [this] {
		if (SessionNavigation::session().data().chatsFilters().has()) {
			const auto isHorizontal
				= Core::App().settings().chatFiltersHorizontal()
					|| !enoughSpaceForFilters();
			content()->toggleFiltersMenu(isHorizontal);
			toggleFiltersMenu(!isHorizontal);
		} else {
			content()->toggleFiltersMenu(false);
			toggleFiltersMenu(false);
		}
	};
	rpl::merge(
		enoughSpaceForFiltersValue() | rpl::skip(1) | rpl::to_empty,
		Core::App().settings().chatFiltersHorizontalChanges() | rpl::to_empty,
		session->data().chatsFilters().changed()
	) | rpl::on_next([=] {
		if (!_filtersActivated) {
			const auto searching = !adaptive().isOneColumn()
				&& content()->chatsSearchOpened();
			processFiltersMenu();
			if (searching
				&& adaptive().isOneColumn()
				&& content()->isMainSectionShown()) {
				// Only one column fits now: the search stays, the chat closes.
				clearSectionStack(SectionShow(
					SectionShow::Way::ClearStack,
					anim::type::instant));
				widget()->setInnerFocus(); // checkOpenedFilter() needs it.
			}
		}
		checkOpenedFilter();
		crl::on_main(this, processFiltersMenu);
	}, lifetime());

	session->data().itemIdChanged(
	) | rpl::on_next([=](Data::Session::IdChange change) {
		const auto current = _activeChatEntry.current();
		if (const auto topic = current.key.topic()) {
			if (topic->rootId() == change.oldId) {
				setActiveChatEntry({
					Dialogs::Key(topic->forum()->topicFor(change.newId.msg)),
					current.fullId,
				});
			}
		}
		for (auto &entry : _chatEntryHistory) {
			const auto topic = entry.thread ? entry.row.key.topic() : nullptr;
			if (topic && topic->rootId() == change.oldId) {
				const auto real = topic->forum()->topicFor(change.newId.msg);
				entry.row.key = Dialogs::Key(real);
				entry.thread = real;
			}
		}
	}, lifetime());

	session->data().documentLoadProgress(
	) | rpl::filter([=](not_null<DocumentData*> document) {
		return _pendingOpenDocumentId == document->id
			&& !document->isSecretFile()
			&& !document->filepath().isEmpty();
	}) | rpl::on_next([=](not_null<DocumentData*> document) {
		_pendingOpenDocumentId = {};
		File::Launch(document->filepath(), File::LaunchMode::OnlyIfUnlocked);
	}, _lifetime);

	session->downloaderTaskFinished(
	) | rpl::filter([=] {
		return _pendingOpenPhoto.media && _pendingOpenPhoto.media->loaded();
	}) | rpl::on_next([=] {
		if (!_pendingOpenPhoto.data->isSecret()
			&& _pendingOpenPhoto.media->saveToFile(
				_pendingOpenPhoto.filepath)) {
			_pendingOpenPhoto.data->setLocation(
				Core::FileLocation(_pendingOpenPhoto.filepath));
			File::Launch(
				_pendingOpenPhoto.filepath,
				File::LaunchMode::OnlyIfUnlocked);
		}
		_pendingOpenPhoto = {};
	}, _lifetime);

	session->api().globalPrivacy().suggestArchiveAndMute(
	) | rpl::take(1) | rpl::on_next([=] {
		session->api().globalPrivacy().reload(crl::guard(this, [=] {
			if (!session->api().globalPrivacy().archiveAndMuteCurrent()) {
				suggestArchiveAndMute();
			}
		}));
	}, _lifetime);

	session->downloader().nonPremiumDelays(
	) | rpl::on_next([=](DocumentId id) {
		checkNonPremiumLimitToastDownload(id);
	}, _lifetime);

	session->uploader().nonPremiumDelays(
	) | rpl::on_next([=](FullMsgId id) {
		checkNonPremiumLimitToastUpload(id);
	}, _lifetime);

	session->addWindow(this);

	crl::on_main(this, [=] {
		// With folders loaded, the list already started on the default.
		_filtersActivated = isPrimary()
			&& session->data().chatsFilters().loaded();
		setupPremiumToast();
	});

#if _DEBUG // TEST: Auto-open craft box on startup
	constexpr auto kGiftsCount = 4;
	crl::on_main(this, [=] {
		if (rand() % 2 >= 0) {
			return;
		}
		const auto user = session->user();
		session->api().request(MTPpayments_GetSavedStarGifts(
			MTP_flags(MTPpayments_GetSavedStarGifts::Flag::f_exclude_unlimited),
			user->input(),
			MTP_int(0),
			MTP_string(QString()),
			MTP_int(50)
		)).done([=](const MTPpayments_SavedStarGifts &result) {
			const auto &data = result.data();
			session->data().processUsers(data.vusers());
			session->data().processChats(data.vchats());

			auto craftableGifts = std::vector<Ui::GiftForCraftEntry>();
			craftableGifts.reserve(kGiftsCount);

			for (const auto &gift : data.vgifts().v) {
				if (auto parsed = Api::FromTL(user, gift)) {
					const auto unique = parsed->info.unique;
					if (unique
						&& unique->craftChancePermille > 0
						&& unique->canCraftAt <= base::unixtime::now()) {
						craftableGifts.push_back({
							unique,
							parsed->manageId,
						});
						if (craftableGifts.size() >= kGiftsCount) {
							break;
						}
					}
				}
			}
			if (!craftableGifts.empty()) {
				Ui::ShowTestGiftCraftBox(this, std::move(craftableGifts));
			}
		}).send();
	});
#endif
}

bool SessionController::skipNonPremiumLimitToast(bool download) const {
	if (session().premium()) {
		return true;
	}
	const auto now = base::unixtime::now();
	const auto last = download
		? session().settings().lastNonPremiumLimitDownload()
		: session().settings().lastNonPremiumLimitUpload();
	const auto delay = session().appConfig().get<int>(
		u"upload_premium_speedup_notify_period"_q,
		3600);
	return (last && now < last + delay && now > last - delay);
}

void SessionController::checkNonPremiumLimitToastDownload(DocumentId id) {
	if (skipNonPremiumLimitToast(true)) {
		return;
	}
	const auto document = session().data().document(id);
	const auto visible = session().data().queryDocumentVisibility(document)
		|| DownloadingDocument(document);
	if (!visible) {
		return;
	}
	content()->showNonPremiumLimitToast(true);
	const auto now = base::unixtime::now();
	session().settings().setLastNonPremiumLimitDownload(now);
	session().saveSettingsDelayed();
}

void SessionController::checkNonPremiumLimitToastUpload(FullMsgId id) {
	if (skipNonPremiumLimitToast(false)) {
		return;
	} else if (const auto item = session().data().message(id)) {
		if (!session().data().queryItemVisibility(item)) {
			return;
		}
		content()->showNonPremiumLimitToast(false);
		const auto now = base::unixtime::now();
		session().settings().setLastNonPremiumLimitUpload(now);
		session().saveSettingsDelayed();
	}
}

void SessionController::suggestArchiveAndMute() {
	const auto weak = base::make_weak(this);
	_window->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_suggest_hide_new_title());
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			tr::lng_suggest_hide_new_about(tr::rich),
			st::boxLabel));
		box->addButton(tr::lng_suggest_hide_new_to_settings(), [=] {
			showSettings(Settings::PrivacySecurityId());
		});
		box->setCloseByOutsideClick(false);
		box->boxClosing(
		) | rpl::on_next([=] {
			crl::on_main(weak, [=] {
				auto &privacy = session().api().globalPrivacy();
				privacy.dismissArchiveAndMuteSuggestion();
			});
		}, box->lifetime());
		box->addButton(tr::lng_cancel(), [=] {
			box->closeBox();
		});
	}));
}

SeparateId SessionController::windowId() const {
	return _window->id();
}

bool SessionController::isPrimary() const {
	return _isPrimary;
}

not_null<::MainWindow*> SessionController::widget() const {
	return _window->widget();
}

rpl::producer<> SessionController::imeCompositionStarts() const {
	return widget()->imeCompositionStarts();
}

auto SessionController::sendingAnimation() const
-> Ui::MessageSendingAnimationController & {
	return *_sendingAnimation;
}

auto SessionController::tabbedSelector() const
-> not_null<ChatHelpers::TabbedSelector*> {
	return _tabbedSelector.get();
}

void SessionController::takeTabbedSelectorOwnershipFrom(
		not_null<QWidget*> parent) {
	if (_tabbedSelector->parent() == parent) {
		if (const auto chats = widget()->sessionContent()) {
			chats->returnTabbedSelector();
		}
		if (_tabbedSelector->parent() == parent) {
			_tabbedSelector->hide();
			_tabbedSelector->setParent(widget());
		}
	}
}

bool SessionController::hasTabbedSelectorOwnership() const {
	return (_tabbedSelector->parent() == widget());
}

void SessionController::showEditPeerBox(PeerData *peer) {
	_showEditPeer = peer;
	session().api().requestFullPeer(peer);
}

void SessionController::init() {
	if (session().supportMode()) {
		session().supportHelper().registerWindow(this);
	}
	if (_isPrimary) {
		session().secretChats().post([weak = base::make_weak(this)]()
				-> SecretChats::Task<> {
			if (weak
				&& weak->session().secretChats().takeQuarantinePrompt()) {
				SecretChats::ShowLockedBox(weak.get());
			}
			co_return;
		});
	}
	session().data().drawToReplyRequests(
	) | rpl::on_next([=](Data::DrawToReplyRequest request) {
		handleDrawToReplyRequest(std::move(request));
	}, lifetime());
	setupShortcuts();
	setupScreenshotProtection();
}

void SessionController::setupScreenshotProtection() {
	Core::App().screenshotProtection().addAmbientReason(
		widget(),
		activeChatValue(
	) | rpl::map([](Dialogs::Key key) {
		const auto peer = key.peer();
		if (peer && !peer->isSecretChat()) {
			return Data::AllowsForwardingValue(peer)
				| rpl::map(!rpl::mappers::_1)
				| rpl::type_erased;
		}
		return rpl::single(peer != nullptr) | rpl::type_erased;
	}) | rpl::flatten_latest(), lifetime());
}

void SessionController::setupShortcuts() {
	using namespace Shortcuts;

	ChatSwitchRequests(
	) | rpl::filter([=](const ChatSwitchRequest &request) {
		return !window().locked()
			&& (_chatSwitchProcess
				|| (request.started
					&& (Core::App().activeWindow() == &window())
					&& !isLayerShown()));
	}) | rpl::on_next([=](const ChatSwitchRequest &request) {
		if (!_chatSwitchProcess) {
			_chatSwitchProcess = std::make_unique<ChatSwitchProcess>(
				widget()->bodyWidget(),
				&session(),
				activeChatCurrent().thread());
			const auto close = [this, raw = _chatSwitchProcess.get()] {
				if (_chatSwitchProcess.get() == raw) {
					base::take(_chatSwitchProcess);
				}
			};

			_chatSwitchProcess->chosen(
			) | rpl::on_next([=](not_null<Data::Thread*> thread) {
				close();

				const auto id = SeparateId(thread);
				if (const auto window = Core::App().separateWindowFor(id)) {
					window->activate();
					return;
				}
				jumpToChatListEntry({ Dialogs::Key(thread), FullMsgId() });
			}, _chatSwitchProcess->lifetime());

			_chatSwitchProcess->closeRequests(
			) | rpl::on_next(close, _chatSwitchProcess->lifetime());
		}
		_chatSwitchProcess->process(request);
	}, _lifetime);

	Requests(
	) | rpl::filter([=] {
		return (Core::App().activeWindow() == &window())
			&& !isLayerShown()
			&& !window().locked();
	}) | rpl::on_next([=](not_null<Request*> request) {
		using C = Command;

		const auto app = &Core::App();
		const auto accountsCount = int(app->domain().accounts().size());
		auto &&accounts = ranges::views::zip(
			kShowAccount,
			ranges::views::ints(0, accountsCount));
		for (const auto &[command, index] : accounts) {
			request->check(command) && request->handle([=] {
				const auto list = app->domain().orderedAccounts();
				if (index >= list.size()) {
					return false;
				}
				const auto account = list[index];
				if (account == &session().account()) {
					return false;
				}
				const auto window = app->separateWindowFor(account);
				if (window) {
					window->activate();
				} else {
					app->domain().maybeActivate(account);
				}
				return true;
			});
		}

		if (!session().supportMode()) {
			return;
		}
		request->check(C::SupportHistoryBack) && request->handle([=] {
			return chatEntryHistoryMove(-1);
		});
		request->check(C::SupportHistoryForward) && request->handle([=] {
			return chatEntryHistoryMove(1);
		});
	}, lifetime());
}

void SessionController::toggleFiltersMenu(bool enabled) {
	if (!_isPrimary || (!enabled == !_filters)) {
		return;
	} else if (enabled) {
		_filters = std::make_unique<FiltersMenu>(
			widget()->bodyWidget(),
			this);
	} else {
		_filters = nullptr;
	}
	_filtersMenuChanged.fire({});
}

rpl::producer<> SessionController::filtersMenuChanged() const {
	return _filtersMenuChanged.events();
}

void SessionController::checkOpenedFilter() {
	activateFirstChatsFilter();
	if (const auto filterId = activeChatsFilterCurrent()) {
		const auto &list = session().data().chatsFilters().list();
		const auto i = ranges::find(list, filterId, &Data::ChatFilter::id);
		if (i == end(list)) {
			setActiveChatsFilter(
				0,
				{ anim::type::normal, anim::activation::background });
		}
	}
}

void SessionController::activateFirstChatsFilter() {
	if (_filtersActivated
		|| !isPrimary()
		|| !session().data().chatsFilters().loaded()) {
		return;
	}
	_filtersActivated = true;
	if (_openedFolder.current()
		|| _openedCommunity.current()
		|| _shownForum.current()
		|| content()->chatsSearchOpened()) {
		// Not the user's choice: what is open in the chats list stays.
		return;
	}
	// Not the user's choice, so an open chat or News stays over the list.
	applyActiveChatsFilter(session().data().chatsFilters().defaultId());
}

bool SessionController::uniqueChatsInSearchResults(
		const Dialogs::SearchState &state) const {
	const auto global = (state.tab == Dialogs::ChatSearchTab::MyMessages)
		|| (state.tab == Dialogs::ChatSearchTab::PublicPosts)
		|| (state.tab == Dialogs::ChatSearchTab::Archive)
		|| (state.tab == Dialogs::ChatSearchTab::ThisCommunity);
	return session().supportMode()
		&& !session().settings().supportAllSearchResults()
		&& (global || !state.inChat);
}

bool SessionController::openFolderInDifferentWindow(
		not_null<Data::Folder*> folder) {
	const auto id = SeparateId(SeparateType::Archive, &session());
	if (const auto separate = Core::App().separateWindowFor(id)) {
		if (separate == _window) {
			return false;
		}
		separate->sessionController()->showByInitialId();
		separate->activate();
		return true;
	} else if (isPrimary() || windowId().type == SeparateType::Archive) {
		return false;
	} else if (windowId().type == SeparateType::News) {
		return true;
	}
	ActivatePrimaryForList(&session().account())->openFolder(folder);
	return true;
}

void SessionController::openFolder(not_null<Data::Folder*> folder) {
	if (openFolderInDifferentWindow(folder)) {
		return;
	} else if (_openedFolder.current() != folder) {
		resetFakeUnreadWhileOpened();
	}
	closeNews();
	if (activeChatsFilterCurrent() != 0) {
		setActiveChatsFilter(0);
	} else if (adaptive().isOneColumn()) {
		clearSectionStack(SectionShow::Way::ClearStack);
	}
	closeForum();
	closeCommunity();
	_openedFolder = folder.get();
}

void SessionController::closeFolder() {
	if (_openedFolder.current()
		&& windowId().type == SeparateType::Archive) {
		Core::App().closeWindow(_window);
		return;
	}
	_openedFolder = nullptr;
}

bool SessionController::openCommunityInDifferentWindow(
		not_null<Data::CommunityInfo*> info) {
	const auto history = session().data().history(info->channel());
	const auto id = SeparateId(SeparateType::Community, history);
	if (const auto separate = Core::App().separateWindowFor(id)) {
		if (separate == _window) {
			return false;
		}
		separate->sessionController()->showByInitialId();
		separate->activate();
		return true;
	} else if (isPrimary() || windowId().type == SeparateType::Community) {
		return false;
	}
	ActivatePrimaryForList(&session().account())->openCommunity(info);
	return true;
}

void SessionController::openCommunity(not_null<Data::CommunityInfo*> info) {
	if (openCommunityInDifferentWindow(info)) {
		return;
	} else if (_openedCommunity.current() != info) {
		resetFakeUnreadWhileOpened();
	}
	closeNews();
	if (activeChatsFilterCurrent() != 0) {
		setActiveChatsFilter(0);
	} else if (adaptive().isOneColumn()) {
		clearSectionStack(SectionShow::Way::ClearStack);
	}
	closeForum();
	closeFolder();
	_openedCommunity = info.get();

	const auto community = info->channel();
	if (!community->wasFullUpdated()) {
		community->session().api().requestFullPeer(community);
	}

	_openedCommunityLifetime.destroy();
	if (windowId().type != SeparateType::Community) {
		using FlagChange = Data::Flags<ChannelDataFlags>::Change;
		info->channel()->flagsValue(
		) | rpl::on_next([=](FlagChange change) {
			if (change.diff & ChannelDataFlag::CommunityCollapsed) {
				if (!info->collapsedInDialogs()) {
					closeCommunity();
				}
			}
		}, _openedCommunityLifetime);
		info->chatsList()->fullSize().value(
		) | rpl::skip(
			1
		) | rpl::filter(
			rpl::mappers::_1 == 0
		) | rpl::on_next([=] {
			closeCommunity();
		}, _openedCommunityLifetime);
	}
}

void SessionController::closeCommunity() {
	if (_openedCommunity.current()
		&& windowId().type == SeparateType::Community) {
		Core::App().closeWindow(_window);
		return;
	}
	_openedCommunityLifetime.destroy();
	_openedCommunity = nullptr;
}

const rpl::variable<Data::CommunityInfo*> &
SessionController::openedCommunity() const {
	return _openedCommunity;
}

void SessionController::openNews() {
	if (!Api::NewsAvailable(&session())) {
		return;
	}
	const auto shown = Dialogs::FindNewsSection(&session());
	if (shown
		&& ((shown->controller() != this)
			|| (windowId().type == SeparateType::News))) {
		shown->controller()->window().activate();
		return;
	} else if (!_hasDialogs) {
		return;
	}
	content()->showFirstSection(
		std::make_shared<Dialogs::NewsMemento>(),
		anim::type::normal);
}

void SessionController::closeNews() {
	if (const auto main = widget()->sessionContent()) {
		main->closeFirstSection(anim::type::normal);
	}
}

bool SessionController::showForumInDifferentWindow(
		not_null<Data::Forum*> forum,
		const SectionShow &params,
		MsgId showAtMsgId) {
	if (windowId().forum() == forum) {
		return false;
	}
	const auto found = Core::App().windowForShowingForum(forum);

	// A separate chat window has no chats list to show the topics in.
	const auto window = (found
		&& params.forceTopicsList
		&& !found->id().hasChatsList())
		? nullptr
		: found;
	if (window == _window) {
		return false;
	} else if (window) {
		window->sessionController()->showForum(forum, params, showAtMsgId);
		window->activate();
		return true;
	} else if (windowId().hasChatsList()
		&& (windowId().type != SeparateType::News)) {
		return false;
	}
	const auto primary = EnsurePrimaryWindowFor(&session().account());
	primary->sessionController()->showForum(forum, params, showAtMsgId);
	return true;
}

void SessionController::showForum(
		not_null<Data::Forum*> forum,
		const SectionShow &params,
		MsgId showAtMsgId) {
	const auto forced = params.forceTopicsList;
	if (showForumInDifferentWindow(forum, params, showAtMsgId)) {
		return;
	} else if (!forced && forum->peer()->useSubsectionTabs()) {
		const auto active = (showAtMsgId == ShowAtUnreadMsgId)
			? forum->activeSubsectionThread()
			: nullptr;
		if (active) {
			showThread(active, showAtMsgId, params);
		} else {
			showPeerHistory(forum->peer(), params, showAtMsgId);
		}
		return;
	}
	closeNews();
	_shownForumLifetime.destroy();
	if (_shownForum.current() != forum) {
		resetFakeUnreadWhileOpened();
	}
	if (forum
		&& _activeChatEntry.current().key.peer()
		&& adaptive().isOneColumn()) {
		clearSectionStack(params);
	}
	_shownForum = forum.get();
	if (_shownForum.current() != forum) {
		return;
	}
	const auto history = forum->history();
	const auto closeAndShowHistory = [=](bool showOnlyIfEmpty) {
		const auto now = activeChatCurrent().owningHistory();
		const auto showHistory = !now
			|| (!showOnlyIfEmpty && (now == history));
		const auto weak = base::make_weak(this);
		closeForum();
		if (weak && showHistory) {
			showPeerHistory(history, {
				SectionShow::Way::Backward,
				anim::type::normal,
				anim::activation::background,
			});
		}
	};
	content()->showForum(forum, params);
	if (_shownForum.current() != forum) {
		return;
	}

	forum->destroyed(
	) | rpl::on_next([=] {
		closeAndShowHistory(false);
	}, _shownForumLifetime);
	if (!forced) {
		using FlagChange = Data::Flags<ChannelDataFlags>::Change;
		if (const auto channel = forum->channel()) {
			channel->flagsValue(
			) | rpl::on_next([=](FlagChange change) {
				if (change.diff & ChannelDataFlag::ForumTabs) {
					if (HistoryView::SubsectionTabs::UsedFor(history)) {
						closeAndShowHistory(true);
					}
				}
			}, _shownForumLifetime);
		}
	}
}

void SessionController::closeForum() {
	if (const auto forum = _shownForum.current()) {
		const auto id = windowId();
		if (id.type == SeparateType::Forum) {
			const auto initial = id.forum();
			if (!initial || initial == forum) {
				Core::App().closeWindow(_window);
			} else {
				showForum(initial);
			}
			return;
		}
	}
	_shownForumLifetime.destroy();
	_shownForum = nullptr;
}

void SessionController::setupPremiumToast() {
	rpl::combine(
		Data::AmPremiumValue(&session()),
		session().changes().peerUpdates(
			Data::PeerUpdate::Flag::FullInfo
		)
	) | rpl::filter([=] {
		return session().user()->isFullLoaded();
	}) | rpl::map([=](bool premium, const auto&) {
		return premium;
	}) | rpl::distinct_until_changed() | rpl::skip(
		1
	) | rpl::filter([=](bool premium) {
		session().mtp().requestConfig();
		return premium;
	}) | rpl::on_next([=] {
		MainWindowShow(this).showToast({
			.text = { tr::lng_premium_success(tr::now) },
			.iconLottie = u"toast/star_premium_2"_q,
			.iconLottieSize = st::toastLottieIconSize,
			.adaptive = true,
		});
	}, _lifetime);
}

const rpl::variable<Data::Folder*> &SessionController::openedFolder() const {
	return _openedFolder;
}

const rpl::variable<Data::Forum*> &SessionController::shownForum() const {
	return _shownForum;
}

void SessionController::setActiveChatEntry(Dialogs::RowDescriptor row) {
	if (windowId().type == SeparateType::SharedMedia) {
		return;
	}
	const auto was = _activeChatEntry.current();
	if (was.key && was.key != row.key) {
		session().api().saveCurrentDraftToCloud();
		if (const auto history = was.key.owningHistory()) {
			session().api().transcribes().collapseSaved(history);
		}
	}
	const auto wasHistory = was.key.history();
	const auto nowHistory = row.key.history();
	_activeHistoryLifetime.destroy();
	if (wasHistory && wasHistory != nowHistory) {
		wasHistory->setFakeUnreadWhileOpened(false);
		_invitePeekTimer.cancel();
	}
	_activeChatEntry = row;
	if (nowHistory) {
		nowHistory->setFakeUnreadWhileOpened(true);
		if (const auto channel = nowHistory->peer->asChannel()
			; channel && !channel->isForum()) {
			Data::PeerFlagValue(
				channel,
				ChannelData::Flag::Forum
			) | rpl::filter([=](bool forum) {
				return forum && !channel->useSubsectionTabs();
			}) | rpl::on_next([=] {
				clearSectionStack(
					{ anim::type::normal, anim::activation::background });
				showForum(channel->forum(),
					{ anim::type::normal, anim::activation::background });
			}, _activeHistoryLifetime);
		}
	}
	if (const auto thread = row.key.thread()) {
		session().recentPeers().chatOpenPush(thread);
	}
	if (session().supportMode()) {
		pushToChatEntryHistory(row);
	}
	checkInvitePeek();

	const auto topic = row.key.topic();
	const auto sublist = row.key.sublist();
	if (topic || sublist) {
		const auto clear = [=] { setActiveChatEntry(Dialogs::Key()); };
		session().changes().entryUpdates(
			row.key.entry(),
			Data::EntryUpdate::Flag::Destroyed
		) | rpl::on_next(clear, _activeHistoryLifetime);
		auto destroyed = topic
			? topic->forum()->destroyed()
			: sublist->parent()->destroyed();
		std::move(destroyed) | rpl::on_next(clear, _activeHistoryLifetime);
	}
}

void SessionController::checkInvitePeek() {
	const auto history = activeChatCurrent().history();
	if (!history) {
		return;
	}
	const auto channel = history->peer->asChannel();
	if (!channel) {
		return;
	}
	const auto expires = channel->invitePeekExpires();
	if (!expires) {
		return;
	}
	const auto now = base::unixtime::now();
	if (expires > now) {
		_invitePeekTimer.callOnce((expires - now) * crl::time(1000));
		return;
	}
	const auto hash = channel->invitePeekHash();
	channel->clearInvitePeek();
	Api::CheckChatInvite(this, hash, channel);
}

void SessionController::resetFakeUnreadWhileOpened() {
	if (const auto history = _activeChatEntry.current().key.history()) {
		history->setFakeUnreadWhileOpened(false);
	}
}

bool SessionController::chatEntryHistoryMove(int steps) {
	if (_chatEntryHistory.empty()) {
		return false;
	}
	const auto position = _chatEntryHistoryPosition + steps;
	if (!base::in_range(position, 0, int(_chatEntryHistory.size()))) {
		return false;
	}
	_chatEntryHistoryPosition = position;
	const auto &entry = _chatEntryHistory[position];
	return entry.thread && jumpToChatListEntry(entry.row);
}

bool SessionController::jumpToChatListEntry(Dialogs::RowDescriptor row) {
	if (const auto thread = row.key.thread()) {
		showThread(
			thread,
			row.fullId.msg,
			SectionShow::Way::ClearStack);
		return true;
	}
	return false;
}

void SessionController::setDialogsEntryState(
		Dialogs::EntryState state) {
	_dialogsEntryThread = state.key.thread();
	_dialogsEntryState = std::move(state);
}

Dialogs::EntryState SessionController::dialogsEntryStateCurrent() const {
	return _dialogsEntryThread
		? _dialogsEntryState.current()
		: Dialogs::EntryState();
}

bool SessionController::switchInlineQuery(
		Dialogs::EntryState to,
		not_null<UserData*> bot,
		const QString &query) {
	Expects(to.key.owningHistory() != nullptr);

	using Section = Dialogs::EntryState::Section;

	const auto thread = to.key.thread();
	if (!thread || !Data::CanSend(thread, ChatRestriction::SendInline)) {
		show(Ui::MakeInformBox(tr::lng_inline_switch_cant()));
		return false;
	}

	const auto history = to.key.owningHistory();
	const auto textWithTags = TextWithTags{
		'@' + bot->username() + ' ' + query,
		TextWithTags::Tags(),
	};
	MessageCursor cursor = {
		int(textWithTags.text.size()),
		int(textWithTags.text.size()),
		Ui::kQFixedMax
	};
	if (to.currentReplyTo.messageId.msg == to.currentReplyTo.topicRootId
		&& to.currentReplyTo.quote.empty()
		&& !to.currentReplyTo.richQuote) {
		to.currentReplyTo.messageId.msg = MsgId();
	}
	if (!history->suggestDraftAllowed()) {
		to.currentSuggest = SuggestOptions();
	}
	auto draft = std::make_unique<Data::Draft>(
		textWithTags,
		to.currentReplyTo,
		to.currentSuggest,
		cursor,
		Data::WebPageDraft());

	auto params = Window::SectionShow();
	params.reapplyLocalDraft = true;
	if (to.section == Section::Scheduled) {
		history->setDraft(Data::DraftKey::Scheduled(), std::move(draft));
		showSection(
			std::make_shared<HistoryView::ScheduledMemento>(history),
			params);
	} else {
		const auto topicRootId = to.currentReplyTo.topicRootId;
		const auto monoforumPeerId = to.currentReplyTo.monoforumPeerId;
		history->setLocalDraft(std::move(draft));
		history->clearLocalEditDraft(topicRootId, monoforumPeerId);
		if (to.section == Section::Replies) {
			const auto commentId = MsgId();
			showRepliesForMessage(history, topicRootId, commentId, params);
		} else if (const auto sublist = thread->asSublist()) {
			showSublist(sublist, MsgId(), params);
		} else {
			showPeerHistory(history->peer, params);
		}
	}
	return true;
}

bool SessionController::switchInlineQuery(
		not_null<Data::Thread*> thread,
		not_null<UserData*> bot,
		const QString &query) {
	const auto entryState = Dialogs::EntryState{
		.key = thread,
		.section = (thread->asTopic()
			? Dialogs::EntryState::Section::Replies
			: thread->asSublist()
			? Dialogs::EntryState::Section::SavedSublist
			: Dialogs::EntryState::Section::History),
		.currentReplyTo = {
			.topicRootId = thread->topicRootId(),
			.monoforumPeerId = thread->monoforumPeerId(),
		},
	};
	return switchInlineQuery(entryState, bot, query);
}

Dialogs::RowDescriptor SessionController::resolveChatNext(
		Dialogs::RowDescriptor from) const {
	return content()->resolveChatNext(from);
}

Dialogs::RowDescriptor SessionController::resolveChatPrevious(
		Dialogs::RowDescriptor from) const {
	return content()->resolveChatPrevious(from);
}

void SessionController::pushToChatEntryHistory(Dialogs::RowDescriptor row) {
	const auto thread = row.key.thread();
	if (!_chatEntryHistory.empty()) {
		const auto &current = _chatEntryHistory[_chatEntryHistoryPosition];
		// A new topic can reuse a freed one's address.
		if (current.row == row && current.thread.get() == thread) {
			return;
		}
	}
	_chatEntryHistory.resize(++_chatEntryHistoryPosition);
	_chatEntryHistory.push_back({ row, thread });
	if (_chatEntryHistory.size() > kMaxChatEntryHistorySize) {
		_chatEntryHistory.pop_front();
		--_chatEntryHistoryPosition;
	}
}

void SessionController::setActiveChatEntry(Dialogs::Key key) {
	setActiveChatEntry({ key, FullMsgId() });
}

Dialogs::RowDescriptor SessionController::activeChatEntryCurrent() const {
	return _activeChatEntry.current();
}

Dialogs::Key SessionController::activeChatCurrent() const {
	return activeChatEntryCurrent().key;
}

auto SessionController::activeChatEntryChanges() const
-> rpl::producer<Dialogs::RowDescriptor> {
	return _activeChatEntry.changes();
}

rpl::producer<Dialogs::Key> SessionController::activeChatChanges() const {
	return activeChatEntryChanges(
	) | rpl::map([](const Dialogs::RowDescriptor &value) {
		return value.key;
	}) | rpl::distinct_until_changed();
}

auto SessionController::activeChatEntryValue() const
-> rpl::producer<Dialogs::RowDescriptor> {
	return _activeChatEntry.value();
}

rpl::producer<Dialogs::Key> SessionController::activeChatValue() const {
	return activeChatEntryValue(
	) | rpl::map([](const Dialogs::RowDescriptor &value) {
		return value.key;
	}) | rpl::distinct_until_changed();
}

rpl::lifetime SessionController::pauseGifs(GifPauseReason reason) {
	if (reason == GifPauseReason::Any) {
		return rpl::lifetime();
	}
	if (++_gifPauseCounts[reason] == 1) {
		enableGifPauseReason(reason);
	}
	auto result = rpl::lifetime();
	result.add([weak = base::make_weak(this), reason] {
		if (const auto strong = weak.get()) {
			if (const auto i = strong->_gifPauseCounts.find(reason)
				; i != end(strong->_gifPauseCounts) && --i->second == 0) {
				strong->_gifPauseCounts.erase(i);
				strong->disableGifPauseReason(reason);
			}
		}
	});
	return result;
}

void SessionController::setRoundPlayingGifsPaused(bool paused) {
	if (paused) {
		if (!_roundPlayingPause) {
			_roundPlayingPause = pauseGifs(GifPauseReason::RoundPlaying);
		}
	} else {
		_roundPlayingPause.destroy();
	}
}

void SessionController::enableGifPauseReason(GifPauseReason reason) {
	if (!(_gifPauseReasons & reason)) {
		auto notify = (static_cast<int>(_gifPauseReasons) < static_cast<int>(reason));
		_gifPauseReasons |= reason;
		if (notify) {
			_gifPauseLevelChanged.fire({});
		}
	}
}

void SessionController::disableGifPauseReason(GifPauseReason reason) {
	if (_gifPauseReasons & reason) {
		_gifPauseReasons &= ~reason;
		if (_gifPauseReasons < reason) {
			_gifPauseLevelChanged.fire({});
		}
	}
}

bool SessionController::isGifPausedAtLeastFor(GifPauseReason reason) const {
	if (reason == GifPauseReason::Any) {
		return (_gifPauseReasons != 0) || !widget()->isActive();
	}
	return (static_cast<int>(_gifPauseReasons) >= 2 * static_cast<int>(reason)) || !widget()->isActive();
}

void SessionController::floatPlayerAreaUpdated() {
	if (const auto main = widget()->sessionContent()) {
		main->floatPlayerAreaUpdated();
	}
}

int SessionController::dialogsSmallColumnWidth() const {
	return st::defaultDialogRow.padding.left()
		+ st::defaultDialogRow.photoSize
		+ st::defaultDialogRow.padding.left();
}

int SessionController::minimalThreeColumnWidth() const {
	return (_hasDialogs ? st::columnMinimalWidthLeft : 0)
		+ st::columnMinimalWidthMain
		+ st::columnMinimalWidthThird;
}

auto SessionController::computeColumnLayout() const -> ColumnLayout {
	auto layout = Adaptive::WindowLayout::OneColumn;

	auto bodyWidth = widget()->bodyWidget()->width() - filtersWidth();
	auto dialogsWidth = 0, chatWidth = 0, thirdWidth = 0;

	auto useOneColumnLayout = [&] {
		auto minimalNormal = st::columnMinimalWidthLeft
			+ st::columnMinimalWidthMain;
		if (_hasDialogs && bodyWidth < minimalNormal) {
			return true;
		}
		return false;
	};

	auto useNormalLayout = [&] {
		// Used if useSmallColumnLayout() == false.
		if (bodyWidth < minimalThreeColumnWidth()) {
			return true;
		}
		if (_extendingForThirdSection
			|| (!columns().tabbedSelectorSectionEnabled()
				&& !columns().thirdSectionInfoEnabled())) {
			return true;
		}
		return false;
	};

	if (useOneColumnLayout()) {
		dialogsWidth = chatWidth = bodyWidth;
	} else if (useNormalLayout()) {
		layout = Adaptive::WindowLayout::Normal;
		dialogsWidth = countDialogsWidthFromRatio(bodyWidth);
		accumulate_min(dialogsWidth, bodyWidth - st::columnMinimalWidthMain);
		chatWidth = bodyWidth - dialogsWidth;
	} else {
		layout = Adaptive::WindowLayout::ThreeColumn;
		dialogsWidth = countDialogsWidthFromRatio(bodyWidth);
		thirdWidth = countThirdColumnWidthFromRatio(bodyWidth);
		auto shrink = shrinkDialogsAndThirdColumns(
			dialogsWidth,
			thirdWidth,
			bodyWidth);
		dialogsWidth = shrink.dialogsWidth;
		thirdWidth = shrink.thirdWidth;

		chatWidth = bodyWidth - dialogsWidth - thirdWidth;
	}
	return { bodyWidth, dialogsWidth, chatWidth, thirdWidth, layout };
}

int SessionController::countDialogsWidthFromRatio(int bodyWidth) const {
	if (!_hasDialogs) {
		return 0;
	}
	const auto nochat = !mainSectionShown();
	const auto width = bodyWidth * columns().dialogsWidthRatio(nochat);
	auto result = int(base::SafeRound(width));
	accumulate_max(result, st::columnMinimalWidthLeft);
//	accumulate_min(result, st::columnMaximalWidthLeft);
	return result;
}

int SessionController::countThirdColumnWidthFromRatio(int bodyWidth) const {
	auto result = columns().thirdColumnWidth();
	accumulate_max(result, st::columnMinimalWidthThird);
	accumulate_min(result, st::columnMaximalWidthThird);
	return result;
}

SessionController::ShrinkResult SessionController::shrinkDialogsAndThirdColumns(
		int dialogsWidth,
		int thirdWidth,
		int bodyWidth) const {
	auto chatWidth = st::columnMinimalWidthMain;
	if (dialogsWidth + thirdWidth + chatWidth <= bodyWidth) {
		return { dialogsWidth, thirdWidth };
	}
	auto thirdWidthNew = ((bodyWidth - chatWidth) * thirdWidth)
		/ (dialogsWidth + thirdWidth);
	auto dialogsWidthNew = ((bodyWidth - chatWidth) * dialogsWidth)
		/ (dialogsWidth + thirdWidth);
	if (thirdWidthNew < st::columnMinimalWidthThird) {
		thirdWidthNew = st::columnMinimalWidthThird;
		dialogsWidthNew = bodyWidth - thirdWidthNew - chatWidth;
		Assert(!_hasDialogs || dialogsWidthNew >= st::columnMinimalWidthLeft);
	} else if (_hasDialogs && dialogsWidthNew < st::columnMinimalWidthLeft) {
		dialogsWidthNew = st::columnMinimalWidthLeft;
		thirdWidthNew = bodyWidth - dialogsWidthNew - chatWidth;
		Assert(thirdWidthNew >= st::columnMinimalWidthThird);
	}
	return { dialogsWidthNew, thirdWidthNew };
}

bool SessionController::canShowThirdSection() const {
	auto currentLayout = computeColumnLayout();
	auto minimalExtendBy = minimalThreeColumnWidth()
		- currentLayout.bodyWidth;
	return (minimalExtendBy <= widget()->maximalExtendBy());
}

bool SessionController::canShowThirdSectionWithoutResize() const {
	auto currentWidth = computeColumnLayout().bodyWidth;
	return currentWidth >= minimalThreeColumnWidth();
}

bool SessionController::takeThirdSectionFromLayer() {
	return widget()->takeThirdSectionFromLayer();
}

void SessionController::resizeForThirdSection() {
	if (adaptive().isThreeColumn()) {
		return;
	}

	auto layout = computeColumnLayout();
	const auto oneColumn
		= (layout.windowLayout == Adaptive::WindowLayout::OneColumn);
	// WHY: a one-column window grows back to three columns, so the
	// deficit covers the dialogs and chat columns (third one included).
	const auto deficit = oneColumn
		? (minimalThreeColumnWidth() - layout.bodyWidth)
		: 0;
	_extendingForThirdSection = true;
	const auto guard = gsl::finally([&] {
		_extendingForThirdSection = false;
	});

	auto wanted = countThirdColumnWidthFromRatio(layout.bodyWidth) + deficit;
	auto minimal = deficit ? deficit : st::columnMinimalWidthThird;
	auto extendBy = wanted;
	auto extendedBy = [&] {
		// Best - extend by third column without moving the window.
		// Next - extend by minimal third column without moving.
		// Next - show third column inside the window without moving.
		// Last - extend with moving.
		if (widget()->canExtendNoMove(wanted)) {
			return widget()->tryToExtendWidthBy(wanted);
		} else if (widget()->canExtendNoMove(minimal)) {
			extendBy = minimal;
			return widget()->tryToExtendWidthBy(minimal);
		} else if (layout.bodyWidth >= minimalThreeColumnWidth()) {
			return 0;
		}
		return widget()->tryToExtendWidthBy(minimal);
	}();
	if (extendedBy) {
		if (extendBy != columns().thirdColumnWidth()) {
			columns().setThirdColumnWidth(std::max(
				extendBy - deficit,
				st::columnMinimalWidthThird));
		}
		const auto nochat = !mainSectionShown();
		auto newBodyWidth = layout.bodyWidth + extendedBy;
		auto currentRatio = columns().dialogsWidthRatio(nochat);
		columns().updateDialogsWidthRatio(
			(currentRatio * layout.bodyWidth) / newBodyWidth,
			nochat);
	}
	auto savedValue = (extendedBy == extendBy && !oneColumn)
		? -1
		: extendedBy;
	columns().setThirdSectionExtendedBy(savedValue);
}

void SessionController::closeThirdSection() {
	auto newWindowSize = widget()->size();
	auto layout = computeColumnLayout();
	if (layout.windowLayout == Adaptive::WindowLayout::ThreeColumn) {
		const auto nochat = !mainSectionShown();
		auto noResize = widget()->isFullScreen()
			|| widget()->isMaximized();
		auto savedValue = columns().thirdSectionExtendedBy();
		auto extendedBy = (savedValue == -1)
			? layout.thirdWidth
			: savedValue;
		auto newBodyWidth = noResize
			? layout.bodyWidth
			: (layout.bodyWidth - extendedBy);
		auto currentRatio = columns().dialogsWidthRatio(nochat);
		columns().updateDialogsWidthRatio(
			(currentRatio * layout.bodyWidth) / newBodyWidth,
			nochat);
		newWindowSize = QSize(
			widget()->width() + (newBodyWidth - layout.bodyWidth),
			widget()->height());
	}
	columns().setTabbedSelectorSectionEnabled(false);
	columns().setThirdSectionInfoEnabled(false);
	Core::App().saveSettingsDelayed();
	if (widget()->size() != newWindowSize) {
		widget()->resize(newWindowSize);
	} else {
		updateColumnLayout();
	}
}

void SessionController::showPeer(not_null<PeerData*> peer, MsgId msgId) {
	if (const auto channel = peer->asChannel()) {
		if (channel->isCommunity()) {
			showPeerInfo(channel, SectionShow());
			return;
		}
	}
	const auto currentPeer = activeChatCurrent().peer();
	if (peer && peer->isChannel() && currentPeer != peer) {
		const auto clickedChannel = peer->asChannel();
		if (!clickedChannel->isPublic()
			&& !clickedChannel->amParticipant()
			&& (!currentPeer
				|| !currentPeer->isChannel()
				|| currentPeer->asChannel()->discussionLink()
					!= clickedChannel)) {
			MainWindowShow(this).showToast(peer->isMegagroup()
				? tr::lng_group_not_accessible(tr::now)
				: tr::lng_channel_not_accessible(tr::now));
		} else {
			showPeerHistory(peer->id, SectionShow(), msgId);
		}
	} else {
		showPeerInfo(peer, SectionShow());
	}
}

void SessionController::startOrJoinGroupCall(not_null<PeerData*> peer) {
	startOrJoinGroupCall(peer, {});
}

void SessionController::startOrJoinGroupCall(
		not_null<PeerData*> peer,
		Calls::StartGroupCallArgs args) {
	Core::App().calls().startOrJoinGroupCall(uiShow(), peer, args);
}

void SessionController::showCalendar(ShowCalendarDescriptor &&descriptor) {
	const auto chat = descriptor.chat;
	const auto requestedDate = descriptor.date;
	const auto topic = chat.topic();
	const auto sublist = chat.sublist();
	const auto history = chat.owningHistory();
	if (!history) {
		return;
	}
	const auto currentPeerDate = [&] {
		if (topic) {
			if (const auto item = topic->lastMessage()) {
				return base::unixtime::parse(item->date()).date();
			}
			return QDate();
		} else if (history->scrollTopItem) {
			return history->scrollTopItem->dateTime().date();
		} else if (history->loadedAtTop()
			&& !history->isEmpty()
			&& history->peer->migrateFrom()) {
			if (const auto migrated = history->owner().historyLoaded(history->peer->migrateFrom())) {
				if (migrated->scrollTopItem) {
					// We're up in the migrated history.
					// So current date is the date of first message here.
					return history->blocks.front()->messages.front()->dateTime().date();
				}
			}
		} else if (const auto item = history->lastMessage()) {
			return base::unixtime::parse(item->date()).date();
		}
		return QDate();
	}();
	const auto maxPeerDate = [&] {
		if (topic) {
			if (const auto item = topic->lastMessage()) {
				return base::unixtime::parse(item->date()).date();
			}
			return QDate();
		}
		const auto check = history->peer->migrateTo()
			? history->owner().historyLoaded(history->peer->migrateTo())
			: history;
		if (const auto item = check ? check->lastMessage() : nullptr) {
			return base::unixtime::parse(item->date()).date();
		}
		return QDate();
	}();
	const auto minPeerDate = [&] {
		const auto startDate = [&] {
			// Telegram was launched in August 2013 :)
			return QDate(2013, 8, 1);
		};
		if (topic) {
			return base::unixtime::parse(topic->creationDate()).date();
		} else if (const auto chat = history->peer->migrateFrom()) {
			if (const auto history = chat->owner().historyLoaded(chat)) {
				if (history->loadedAtTop()) {
					if (!history->isEmpty()) {
						return history->blocks.front()->messages.front()->dateTime().date();
					}
				} else {
					return startDate();
				}
			}
		}
		if (history->loadedAtTop()) {
			if (!history->isEmpty()) {
				return history->blocks.front()->messages.front()->dateTime().date();
			}
			return QDate::currentDate();
		}
		return startDate();
	}();
	const auto highlighted = !requestedDate.isNull()
		? requestedDate
		: !currentPeerDate.isNull()
		? currentPeerDate
		: QDate::currentDate();
	const auto performJump = descriptor.customJump;
	struct ButtonState {
		enum class Type {
			None,
			Disabled,
			Active,
		};
		Type type = Type::None;
		style::complex_color disabledFg = style::complex_color([] {
			auto result = st::attentionBoxButton.textFg->c;
			result.setAlpha(result.alpha() / 2);
			return result;
		});
		style::RoundButton disabled = st::attentionBoxButton;
	};
	const auto buttonState = std::make_shared<ButtonState>();
	buttonState->disabled.textFg
		= buttonState->disabled.textFgOver
		= buttonState->disabledFg.color();
	buttonState->disabled.ripple.color
		= buttonState->disabled.textBgOver
		= buttonState->disabled.textBg;
	const auto selectionChanged = [=](
			not_null<Ui::CalendarBox*> box,
			std::optional<int> selected) {
		if (!selected.has_value()) {
			buttonState->type = ButtonState::Type::None;
			return;
		}
		const auto type = (*selected > 0)
			? ButtonState::Type::Active
			: ButtonState::Type::Disabled;
		if (buttonState->type == type) {
			return;
		}
		buttonState->type = type;
		box->clearButtons();
		box->addButton(tr::lng_cancel(), [=] {
			box->toggleSelectionMode(false);
		});
		auto text = tr::lng_profile_clear_history();
		const auto button = box->addLeftButton(std::move(text), [=] {
			const auto firstDate = box->selectedFirstDate();
			const auto lastDate = box->selectedLastDate();
			if (!firstDate.isNull()) {
				auto confirm = Box<DeleteMessagesBox>(
					history->peer,
					firstDate,
					lastDate);
				confirm->setDeleteConfirmedCallback(crl::guard(box, [=] {
					box->closeBox();
				}));
				box->getDelegate()->show(std::move(confirm));
			}
		}, (*selected > 0) ? st::attentionBoxButton : buttonState->disabled);
		if (!*selected) {
			button->setPointerCursor(false);
		}
	};
	struct SearchCalendarResult {
		Fn<void(QDate, Ui::CalendarImageSetter)> factory;
		Fn<void(const QDate &, Fn<void()>)> customJump;
	};
	const auto searchCalendarResult = [&]() -> SearchCalendarResult {
		using Factory = Fn<void(QDate, Ui::CalendarImageSetter)>;
		using CustomJump = Fn<void(const QDate &, Fn<void()>)>;
		const auto hasMediaFilter = descriptor.mediaPhoto || descriptor.mediaVideo;
		if (!hasMediaFilter && (topic || sublist)) {
			return {};
		}
		const auto search = std::make_shared<Api::SearchCalendarController>(
			&session(),
			history->peer->id,
			(!hasMediaFilter || (descriptor.mediaPhoto && descriptor.mediaVideo))
				? Storage::SharedMediaType::PhotoVideo
				: descriptor.mediaPhoto
				? Storage::SharedMediaType::Photo
				: Storage::SharedMediaType::Video);
		const auto factory = [=](QDate date, Ui::CalendarImageSetter set) {
			search->monthThumbnails(
				base::unixtime::serialize(QDateTime(date, QTime())),
				[=](const std::vector<Api::DayThumbnail> &thumbnails) {
					for (const auto &thumb : thumbnails) {
						set(
							base::unixtime::parse(thumb.date).date(),
							thumb.image);
					}
				});
		};
		auto customJump = CustomJump(nullptr);
		if (hasMediaFilter && performJump) {
			customJump = [=](const QDate &d, Fn<void()> close) {
				const auto date = base::unixtime::serialize(
					QDateTime(d, QTime()));
				if (const auto msgId = search->resolveMsgIdByDate(date)) {
					performJump(FullMsgId(history->peer->id, *msgId), close);
				}
			};
		}
		return { Factory(factory), std::move(customJump) };
	}();
	const auto weak = base::make_weak(this);
	const auto weakThread = base::make_weak(chat.thread());
	const auto jump = [=](const QDate &date, Fn<void()> close) {
		const auto open = [=](not_null<PeerData*> peer, MsgId id) {
			if (const auto strong = weak.get()) {
				if (performJump) {
					performJump(FullMsgId(peer->id, id), close);
				} else if (!topic && !sublist) {
					strong->showPeerHistory(
						peer,
						SectionShow::Way::Forward,
						id);
				} else if (const auto strongThread = weakThread.get()) {
					strong->showThread(
						strongThread,
						id,
						SectionShow::Way::Forward);
					strong->hideLayer(anim::type::normal);
				}
			}
		};
		if ((!topic && !sublist) || weakThread) {
			session().api().resolveJumpToDate(chat, date, open);
		}
	};
	const auto requireImage = !!searchCalendarResult.customJump;
	show(Box<Ui::CalendarBox>(Ui::CalendarBoxArgs{
		.month = highlighted,
		.highlighted = highlighted,
		.callback = searchCalendarResult.customJump
			? std::move(searchCalendarResult.customJump)
			: jump,
		.minDate = minPeerDate,
		.maxDate = maxPeerDate,
		.allowsSelection = !sublist && history->peer->isUser(),
		.selectionChanged = selectionChanged,
		.dynamicImageForDate = std::move(searchCalendarResult.factory),
		.requireImage = requireImage,
	}));
}

void SessionController::showPassportForm(const Passport::FormRequest &request) {
	_passportForm = std::make_unique<Passport::FormController>(
		this,
		request);
	_passportForm->show();
}

void SessionController::clearPassportForm() {
	_passportForm = nullptr;
}

void SessionController::showChooseReportMessages(
		not_null<PeerData*> peer,
		Data::ReportInput reportInput,
		Fn<void(std::vector<MsgId>)> done) const {
	content()->showChooseReportMessages(peer, reportInput, std::move(done));
}

void SessionController::clearChooseReportMessages() const {
	content()->clearChooseReportMessages();
}

void SessionController::showInNewWindow(
		SeparateId id,
		MsgId msgId,
		const MessageHighlightId &highlight) {
	if (const auto chat = id.chat()) {
		id.thread = chat->migrateToOrMe();
		if (id.thread != chat && msgId > 0) {
			msgId = -msgId;
		}
	}
	if (!CanShowSeparateWindow(id)) {
		Assert(id.thread != nullptr);
		auto params = SectionShow(SectionShow::Way::ClearStack);
		params.highlight = highlight;
		showThread(id.thread, msgId, params);
		return;
	}
	const auto toSeparate = [=] {
		const auto widget = Core::App().ensureSeparateWindowFor(
			id,
			msgId,
			highlight)->widget();
		if (Platform::IsWindows() && widget->isActiveWindow()) {
			// Qt can delay activation or skip it while a popup is open.
			QApplication::setActiveWindow(widget);
		}
	};
	const auto history = (id.type == SeparateType::Chat)
		? id.thread->asHistory()
		: nullptr;
	if (history && !history->asForum() && !history->peer->monoforum()) {
		const auto retry = crl::guard(this, [=] {
			showInNewWindow(id, msgId, highlight);
		});
		for (const auto &controller : session().windows()) {
			const auto owner = controller->windowId().chat();
			if (controller->windowId() != id
				&& (controller == this
					|| controller->windowId().hasChatsList()
					|| owner)
				&& controller->activeChatCurrent().thread() == id.thread) {
				if (controller->content()->preventsCloseSection(retry)) {
					return;
				}
				if (owner) {
					controller->showByInitialId();
					if (controller->activeChatCurrent().thread() == id.thread) {
						return;
					}
				} else {
					controller->clearSectionStack();
				}
			}
		}
		toSeparate();
		return;
	}
	const auto active = activeChatCurrent();
	// windows check active forum / active archive
	const auto fromActive = active.thread()
		? (active.thread() == id.thread && id.type == SeparateType::Chat)
		: false;
	if (fromActive) {
		window().preventOrInvoke([=] {
			clearSectionStack();
			toSeparate();
		});
	} else {
		toSeparate();
	}
}

void SessionController::toggleChooseChatTheme(
		not_null<PeerData*> peer,
		std::optional<bool> show) {
	if (showFrozenError()) {
		return;
	}
	content()->toggleChooseChatTheme(peer, show);
}

void SessionController::finishChatThemeEdit(not_null<PeerData*> peer) {
	toggleChooseChatTheme(peer, false);
	const auto weak = base::make_weak(this);
	const auto history = activeChatCurrent().history();
	if (!history || history->peer != peer) {
		showPeerHistory(peer);
	}
	if (weak) {
		hideLayer();
	}
}

void SessionController::updateColumnLayout() const {
	content()->updateColumnLayout();
}

void SessionController::showPeerHistory(
		PeerId peerId,
		const SectionShow &params,
		MsgId msgId) {
	if (const auto peer = session().data().peerLoaded(peerId)) {
		if (const auto channel = peer->asChannel()) {
			if (channel->isCommunity()) {
				showPeerInfo(channel, SectionShow());
				return;
			}
		}
	}
	content()->showHistory(peerId, params, msgId);
}

void SessionController::showMessage(
		not_null<const HistoryItem*> item,
		const SectionShow &params) {
	_window->invokeForSessionController(
		&item->history()->session().account(),
		item->history()->peer,
		[&](not_null<SessionController*> controller) {
			if (item->isScheduled()) {
				controller->showSection(
					std::make_shared<HistoryView::ScheduledMemento>(
						item->history()),
					params);
				if (params.activation != anim::activation::background) {
					controller->window().activate();
				}
			} else {
				controller->content()->showMessage(item, params);
			}
		});
}

void SessionController::cancelUploadLayer(not_null<HistoryItem*> item) {
	const auto itemId = item->fullId();
	session().uploader().pause(itemId);
	const auto stopUpload = [=](Fn<void()> close) {
		auto &data = session().data();
		if (const auto item = data.message(itemId)) {
			if (peerIsSecretChat(itemId.peer) && !item->isEditingMedia()) {
				const auto owner = &session();
				owner->uploader().cancel(itemId);
				owner->secretChats().postUserAction([
					owner,
					itemId
				]() -> SecretChats::Task<> {
					co_await owner->secretChats().failUploadedFile(itemId);
					auto &data = owner->data();
					if (const auto failed = data.message(itemId)
						; failed && failed->hasFailed()) {
						const auto history = failed->history();
						data.destroyMessageWithCacheCleanup(failed);
						history->requestChatListMessage();
						data.sendHistoryChangeNotifications();
					}
				});
			} else if (!item->isEditingMedia()) {
				const auto history = item->history();
				data.destroyMessageWithCacheCleanup(item);
				history->requestChatListMessage();
			} else {
				item->returnSavedMedia();
				session().uploader().cancel(item->fullId());
			}
			data.sendHistoryChangeNotifications();
		}
		session().uploader().unpause();
		close();
	};
	const auto continueUpload = [=](Fn<void()> close) {
		session().uploader().unpause();
		close();
	};

	show(Ui::MakeConfirmBox({
		.text = tr::lng_selected_cancel_sure_this(),
		.confirmed = stopUpload,
		.cancelled = continueUpload,
		.confirmText = tr::lng_box_yes(),
		.cancelText = tr::lng_box_no(),
	}));
}

void SessionController::showSection(
		std::shared_ptr<SectionMemento> memento,
		const SectionShow &params) {
	_storyBoostsRequired = params.storyBoostsRequired;
	if (!params.thirdColumn
		&& widget()->showSectionInExistingLayer(memento.get(), params)) {
		return;
	}
	content()->showSection(std::move(memento), params);
}

void SessionController::showBackFromStack(const SectionShow &params) {
	_storyBoostsRequired = params.storyBoostsRequired;
	const auto bad = [&] {
		// If we show a currently-being-destroyed topic, then
		// skip it and show back one more.
		const auto topic = _activeChatEntry.current().key.topic();
		return topic && topic->forum()->topicDeleted(topic->rootId());
	};
	do {
		const auto empty = content()->stackIsEmpty();
		const auto shown = content()->showBackFromStack(params);
		if (empty && !shown && content()->stackIsEmpty() && bad()) {
			clearSectionStack(anim::type::instant);
			window().close();
			break;
		}
	} while (bad());
}

void SessionController::showSpecialLayer(
		object_ptr<Ui::LayerWidget> &&layer,
		anim::type animated) {
	widget()->showSpecialLayer(std::move(layer), animated);
}

void SessionController::showLayer(
		std::unique_ptr<Ui::LayerWidget> &&layer,
		Ui::LayerOptions options,
		anim::type animated) {
	_window->showLayer(std::move(layer), options, animated);
}

void SessionController::removeLayerBlackout() {
	widget()->ui_removeLayerBlackout();
}

bool SessionController::isLayerShown() const {
	return _window->isLayerShown();
}

rpl::producer<bool> SessionController::boxShownValue() const {
	return _window->boxShownValue();
}

void SessionController::registerActiveLayerSection(SectionWidget *section) {
	_activeLayerSection = section;
}

void SessionController::unregisterActiveLayerSection(SectionWidget *section) {
	if (_activeLayerSection == section) {
		_activeLayerSection = nullptr;
	}
}

SectionWidget *SessionController::activeLayerSection() const {
	return _activeLayerSection.data();
}

not_null<MainWidget*> SessionController::content() const {
	return widget()->sessionContent();
}

int SessionController::filtersWidth() const {
	return _filters ? st::windowFiltersWidth : 0;
}

bool SessionController::enoughSpaceForFilters() const {
	return widget()->width() >= widget()->minimumWidth() + st::windowFiltersWidth;
}

rpl::producer<bool> SessionController::enoughSpaceForFiltersValue() const {
	return widget()->widthValue() | rpl::map([=] {
		return enoughSpaceForFilters();
	}) | rpl::distinct_until_changed();
}

rpl::producer<FilterId> SessionController::activeChatsFilter() const {
	return _activeChatsFilter.value();
}

FilterId SessionController::activeChatsFilterCurrent() const {
	return _activeChatsFilter.current();
}

void SessionController::setActiveChatsFilter(
		FilterId id,
		const SectionShow &params) {
	if (!isPrimary()) {
		return;
	}
	applyActiveChatsFilter(id);
	closeNews();
	if (adaptive().isOneColumn()) {
		clearSectionStack(params);
	}
}

void SessionController::applyActiveChatsFilter(FilterId id) {
	const auto changed = (activeChatsFilterCurrent() != id);
	if (changed) {
		resetFakeUnreadWhileOpened();
	}
	_activeChatsFilter.force_assign(id);
	if (id || !changed) {
		closeForum();
		closeFolder();
		closeCommunity();
	}
}

void SessionController::showAddContact() {
	_window->show(Box<AddContactBox>(&session()));
}

void SessionController::showNewGroup() {
	_window->show(Box<GroupInfoBox>(this, GroupInfoBox::Type::Group));
}

void SessionController::showNewChannel() {
	_window->show(Box<GroupInfoBox>(this, GroupInfoBox::Type::Channel));
}

Window::Adaptive &SessionController::adaptive() const {
	return _window->adaptive();
}

Window::Columns &SessionController::columns() const {
	return _window->columns();
}

void SessionController::setConnectingBottomSkip(int skip) {
	_connectingBottomSkip = skip;
}

rpl::producer<int> SessionController::connectingBottomSkipValue() const {
	return _connectingBottomSkip.value();
}

void SessionController::stickerOrEmojiChosen(FileChosen chosen) {
	_stickerOrEmojiChosen.fire(std::move(chosen));
}

auto SessionController::stickerOrEmojiChosen() const
-> rpl::producer<FileChosen> {
	return _stickerOrEmojiChosen.events();
}

base::weak_qptr<Ui::BoxContent> SessionController::show(
		object_ptr<Ui::BoxContent> content,
		Ui::LayerOptions options,
		anim::type animated) {
	return _window->show(std::move(content), options, animated);
}

void SessionController::hideLayer(anim::type animated) {
	_window->hideLayer(animated);
}

bool SessionController::openPhotoExternal(
		not_null<PhotoData*> photo,
		Data::FileOrigin origin,
		HistoryItem *item) {
	if (!OptionExternalMediaViewer.value()
		|| photo->isSecret()
		|| HasSavingRestriction(item)) {
		return false;
	} else if (Core::App().passcodeLocked()) {
		return true;
	}
	const auto media = photo->createMediaView();
	const auto existing = photo->location(true).name();
	if (!existing.isEmpty()) {
		File::Launch(existing, File::LaunchMode::OnlyIfUnlocked);
		return true;
	}
	const auto weak = base::make_weak(this);
	const auto filepath = FileNameForSave(
		&session(),
		tr::lng_save_photo(tr::now),
		u"JPEG Image (*.jpg);;"_q + FileDialog::AllFilesFilter(),
		u"photo"_q,
		u".jpg"_q,
		false);
	if (!weak) {
		return true;
	}
	if (media->loaded()) {
		if (media->saveToFile(filepath)) {
			photo->setLocation(Core::FileLocation(filepath));
			File::Launch(filepath, File::LaunchMode::OnlyIfUnlocked);
		}
		return true;
	}
	_pendingOpenPhoto = { photo, media, filepath };
	photo->load(origin, LoadFromCloudOrLocal, true);
	return true;
}

void SessionController::openPhoto(
		not_null<PhotoData*> photo,
		MessageContext message,
		const Data::StoriesContext *stories) {
	const auto item = session().data().message(message.id);
	if (openSharedStory(item) || openFakeItemStory(message.id, stories)) {
		return;
	}
	const auto origin = item
		? Data::FileOrigin(item->fullId())
		: Data::FileOrigin();
	if (!peerIsSecretChat(message.id.peer)
		&& openPhotoExternal(photo, origin, item)) {
		return;
	}
	_window->openInMediaView(Media::View::OpenRequest(
		this,
		photo,
		item,
		message.topicRootId,
		message.monoforumPeerId,
		message.showDrawButton));
}

void SessionController::openPhoto(
		not_null<PhotoData*> photo,
		not_null<PeerData*> peer) {
	const auto origin = peer->isUser()
		? Data::FileOrigin(Data::FileOriginUserPhoto(
			peerToUser(peer->id),
			photo->id))
		: Data::FileOrigin(Data::FileOriginPeerPhoto(peer->id));
	if (!peer->isSecretChat() && openPhotoExternal(photo, origin, nullptr)) {
		return;
	}
	_window->openInMediaView(Media::View::OpenRequest(this, photo, peer));
}

void SessionController::openDocument(
		not_null<DocumentData*> document,
		bool showInMediaView,
		MessageContext message,
		const Data::StoriesContext *stories,
		std::optional<TimeId> videoTimestampOverride,
		Fn<void()> opened) {
	const auto item = session().data().message(message.id);
	if (openSharedStory(item) || openFakeItemStory(message.id, stories)) {
		return;
	} else if (showInMediaView) {
		if (OptionExternalMediaViewer.value()
			&& !peerIsSecretChat(message.id.peer)
			&& !document->isSecretFile()
			&& !document->isTheme()
			&& !HasSavingRestriction(item)) {
			if (Core::App().passcodeLocked()) {
				return;
			}
			const auto filepath = document->filepath();
			if (filepath.isEmpty()) {
				if (document->loadedInMediaCache()) {
					_pendingOpenDocumentId = document->id;
				}
				DocumentSaveClickHandler::Save(
					message.id,
					document,
					DocumentSaveClickHandler::Mode::ToFile);
				return;
			}
			File::Launch(filepath, File::LaunchMode::OnlyIfUnlocked);
			return;
		}
		using namespace Media::View;
		const auto saved = session().local().mediaLastPlaybackPosition(
			document->id);
		const auto timestamp = item ? ExtractVideoTimestamp(item) : 0;
		const auto usedTimestamp = videoTimestampOverride
			? ((*videoTimestampOverride) * crl::time(1000))
			: saved
			? saved
			: timestamp
			? (timestamp * crl::time(1000))
			: std::optional<crl::time>();
		_window->openInMediaView(OpenRequest(
			this,
			document,
			item,
			message.topicRootId,
			message.monoforumPeerId,
			false,
			usedTimestamp,
			message.showDrawButton,
			videoTimestampOverride.has_value()));
		return;
	}
	Data::ResolveDocument(
		this,
		uiShow(),
		document,
		item,
		message.topicRootId,
		message.monoforumPeerId,
		message.showDrawButton,
		std::move(opened));
}

bool SessionController::openSharedStory(HistoryItem *item) {
	if (const auto media = item ? item->media() : nullptr) {
		if (const auto storyId = media->storyId()) {
			const auto story = session().data().stories().lookup(storyId);
			if (story) {
				_window->openInMediaView(::Media::View::OpenRequest(
					this,
					*story,
					Data::StoriesContext{ Data::StoriesContextSingle() }));
			}
			return true;
		}
	}
	return false;
}

bool SessionController::openFakeItemStory(
		FullMsgId fakeItemId,
		const Data::StoriesContext *stories) {
	if (peerIsChat(fakeItemId.peer)
		|| !IsStoryMsgId(fakeItemId.msg)) {
		return false;
	}
	const auto maybeStory = session().data().stories().lookup({
		fakeItemId.peer,
		StoryIdFromMsgId(fakeItemId.msg),
	});
	if (maybeStory) {
		using namespace Data;
		const auto story = *maybeStory;
		const auto context = stories
			? *stories
			: StoriesContext{ StoriesContextSingle() };
		openPeerStory(story->peer(), story->id(), context);
	}
	return true;
}

auto SessionController::cachedChatThemeValue(
	const Data::CloudTheme &data,
	const Data::WallPaper &paper,
	Data::CloudThemeType type)
-> rpl::producer<std::shared_ptr<Ui::ChatTheme>> {
	const auto themeKey = Ui::ChatThemeKey{
		data.id,
		(type == Data::CloudThemeType::Dark),
	};
	if (!themeKey && paper.isNull()) {
		return rpl::single(_defaultChatTheme);
	}
	const auto settings = data.settings.find(type);
	if (data.id && settings == end(data.settings)) {
		return rpl::single(_defaultChatTheme);
	}
	if (paper.isNull()
		&& (!settings->second.paper
			|| settings->second.paper->backgroundColors().empty())) {
		return rpl::single(_defaultChatTheme);
	}
	const auto key = CachedThemeKey{
		themeKey,
		!paper.isNull() ? paper.key() : settings->second.paper->key(),
	};
	const auto i = _customChatThemes.find(key);
	if (i != end(_customChatThemes)) {
		if (auto strong = i->second.theme.lock()) {
			pushLastUsedChatTheme(strong);
			return rpl::single(std::move(strong));
		}
	}
	if (i == end(_customChatThemes) || !i->second.caching) {
		cacheChatTheme(key, data, paper, type);
	}
	const auto limit = Data::CloudThemes::TestingColors() ? (1 << 20) : 1;
	using namespace rpl::mappers;
	return rpl::single(
		_defaultChatTheme
	) | rpl::then(_cachedThemesStream.events(
	) | rpl::filter([=](const std::shared_ptr<Ui::ChatTheme> &theme) {
		if (theme->key() != key.theme
			|| theme->background().key != key.paper) {
			return false;
		}
		pushLastUsedChatTheme(theme);
		return true;
	}) | rpl::take(limit));
}

bool SessionController::chatThemeAlreadyCached(
		const Data::CloudTheme &data,
		const Data::WallPaper &paper,
		Data::CloudThemeType type) {
	Expects(paper.document() != nullptr);

	const auto key = CachedThemeKey{
		Ui::ChatThemeKey{
			data.id,
			(type == Data::CloudThemeType::Dark),
		},
		paper.key(),
	};
	const auto i = _customChatThemes.find(key);
	return (i != end(_customChatThemes))
		&& (i->second.theme.lock() != nullptr);
}

void SessionController::pushLastUsedChatTheme(
		const std::shared_ptr<Ui::ChatTheme> &theme) {
	const auto i = ranges::find(_lastUsedCustomChatThemes, theme);
	if (i == end(_lastUsedCustomChatThemes)) {
		if (_lastUsedCustomChatThemes.size() >= kCustomThemesInMemory) {
			_lastUsedCustomChatThemes.pop_back();
		}
		_lastUsedCustomChatThemes.push_front(theme);
	} else if (i != begin(_lastUsedCustomChatThemes)) {
		std::rotate(begin(_lastUsedCustomChatThemes), i, i + 1);
	}
}

not_null<Ui::ChatTheme*> SessionController::currentChatTheme() const {
	if (const auto custom = content()->customChatTheme()) {
		return custom;
	}
	return defaultChatTheme().get();
}

void SessionController::setChatStyleTheme(
		const std::shared_ptr<Ui::ChatTheme> &theme,
		Ui::ChatSurface surface) {
	if (_chatStyleTheme.lock() == theme
		&& _chatStyle->surface() == surface) {
		return;
	}
	_chatStyleTheme = theme;
	_chatStyle->apply(theme.get(), surface, &Theme::IsClassicTheme);
}

void SessionController::clearCachedChatThemes() {
	_customChatThemes.clear();
}

void SessionController::overridePeerTheme(
		not_null<PeerData*> peer,
		std::shared_ptr<Ui::ChatTheme> theme,
		QString token) {
	_peerThemeOverride = PeerThemeOverride{
		peer,
		theme ? theme : _defaultChatTheme,
		token,
	};
}

void SessionController::clearPeerThemeOverride(not_null<PeerData*> peer) {
	if (_peerThemeOverride.current().peer == peer.get()) {
		_peerThemeOverride = PeerThemeOverride();
	}
}

void SessionController::pushDefaultChatBackground() {
	const auto background = Theme::Background();
	const auto &paper = background->paper();
	_defaultChatTheme->setBackground({
		.prepared = background->prepared(),
		.preparedForTiled = background->preparedForTiled(),
		.gradientForFill = background->gradientForFill(),
		.colorForFill = background->colorForFill(),
		.colors = paper.backgroundColors(),
		.patternOpacity = paper.patternOpacity(),
		.gradientRotation = paper.gradientRotation(),
		.isPattern = paper.isPattern(),
		.tile = background->tile(),
	});
	refreshDefaultChatBubbles();
}

void SessionController::refreshDefaultChatBubbles() {
	const auto &cloud = Theme::Background()->themeObject().cloud;
	auto bubbles = Ui::ChatThemeBubblesData();
	if (!cloud.emoticon.isEmpty()) {
		const auto variant = Theme::ChatThemeVariant(
			cloud,
			Theme::IsNightMode());
		if (variant) {
			bubbles = Theme::PrepareBubblesData(cloud, *variant);
		}
	}
	if (bubbles.colors != _defaultChatThemeBubblesColors) {
		_defaultChatThemeBubblesColors = bubbles.colors;
		_defaultChatTheme->setBubblesBackground(
			Ui::PrepareBubblesBackground(bubbles));
		_defaultChatTheme->finishCreateOnMain();
	}
}

void SessionController::cacheChatTheme(
		CachedThemeKey key,
		const Data::CloudTheme &data,
		const Data::WallPaper &paper,
		Data::CloudThemeType type) {
	Expects(data.id != 0 || !paper.isNull());

	const auto dark = (type == Data::CloudThemeType::Dark);
	const auto i = data.settings.find(type);
	Assert((!data.id || (i != end(data.settings)))
		&& (!paper.isNull()
			|| (i->second.paper.has_value()
				&& !i->second.paper->backgroundColors().empty())));
	const auto &use = !paper.isNull() ? paper : *i->second.paper;
	const auto document = use.document();
	const auto media = document ? document->createMediaView() : nullptr;
	const auto findGiftSymbols = (data.unique != nullptr);
	const auto reportSymbolLoaded = [weak = base::make_weak(this)] {
		// We must notify async here, because we destroy emoji in
		// the handler and we can't destroy emoji in repaint callback.
		crl::on_main([weak] {
			if (const auto strong = weak.get()) {
				strong->_giftSymbolLoaded.fire({});
			}
		});
	};
	auto giftSymbol = findGiftSymbols
		? session().data().customEmojiManager().create(
			data.unique->pattern.document,
			reportSymbolLoaded,
			Data::CustomEmojiSizeTag::Large)
		: nullptr;
	const auto giftId = findGiftSymbols
		? data.unique->model.document->id
		: uint64();
	const auto giftSymbolReady = !giftSymbol || giftSymbol->ready();
	use.loadDocument();
	auto &theme = [&]() -> CachedTheme& {
		const auto i = _customChatThemes.find(key);
		if (i != end(_customChatThemes)) {
			i->second.media = media;
			i->second.giftSymbol = std::move(giftSymbol);
			i->second.giftId = giftId;
			i->second.paper = use;
			i->second.basedOnDark = dark;
			i->second.caching = true;
			return i->second;
		}
		return _customChatThemes.emplace(
			key,
			CachedTheme{
				.media = media,
				.giftSymbol = std::move(giftSymbol),
				.giftId = giftId,
				.paper = use,
				.basedOnDark = dark,
				.caching = true,
			}).first->second;
	}();
	auto descriptor = Ui::ChatThemeDescriptor{
		.key = key.theme,
		.preparePalette = (data.id
			? Theme::PreparePaletteCallback(dark, i->second.accentColor)
			: Theme::PrepareCurrentPaletteCallback()),
		.backgroundData = backgroundData(theme),
		.bubblesData = Theme::PrepareBubblesData(data, type),
		.basedOnDark = dark,
	};
	crl::async([
		this,
		descriptor = std::move(descriptor),
		weak = base::make_weak(this)
	]() mutable {
		crl::on_main(weak,[
			this,
			result = std::make_shared<Ui::ChatTheme>(std::move(descriptor))
		]() mutable {
			result->finishCreateOnMain();
			cacheChatThemeDone(std::move(result));
		});
	});
	if (media && media->loaded(true)) {
		theme.media = nullptr;
		if (giftSymbolReady) {
			theme.giftSymbol = nullptr;
		}
	}
}

void SessionController::cacheChatThemeDone(
		std::shared_ptr<Ui::ChatTheme> result) {
	Expects(result != nullptr);

	const auto key = CachedThemeKey{
		result->key(),
		result->background().key,
	};
	const auto i = _customChatThemes.find(key);
	if (i == end(_customChatThemes)) {
		return;
	}
	i->second.caching = false;
	i->second.theme = result;
	const auto media = i->second.media.get();
	const auto giftSymbol = i->second.giftSymbol.get();
	if (media || giftSymbol) {
		if ((!media || media->loaded(true))
			&& (!giftSymbol || giftSymbol->ready())) {
			updateCustomThemeBackground(i->second);
		} else {
			rpl::merge(
				session().downloaderTaskFinished(),
				((giftSymbol && !giftSymbol->ready())
					? (_giftSymbolLoaded.events() | rpl::type_erased)
					: rpl::never<rpl::empty_value>())
			) | rpl::filter([=] {
				const auto i = _customChatThemes.find(key);
				Assert(i != end(_customChatThemes));
				const auto media = i->second.media.get();
				const auto giftSymbol = i->second.giftSymbol.get();
				return (!media || media->loaded(true))
					&& (!giftSymbol || giftSymbol->ready());
			}) | rpl::on_next([=] {
				const auto i = _customChatThemes.find(key);
				Assert(i != end(_customChatThemes));
				updateCustomThemeBackground(i->second);
			}, i->second.lifetime);
		}
	}
	_cachedThemesStream.fire(std::move(result));
}

void SessionController::updateCustomThemeBackground(CachedTheme &theme) {
	const auto guard = gsl::finally([&] {
		theme.lifetime.destroy();
		theme.media = nullptr;
		theme.giftSymbol = nullptr;
	});
	const auto strong = theme.theme.lock();
	const auto media = theme.media.get();
	const auto giftSymbol = theme.giftSymbol.get();
	if (!strong
		|| (!media && !giftSymbol)
		|| (media && !media->loaded(true))
		|| (giftSymbol && !giftSymbol->ready())) {
		return;
	}
	const auto key = strong->key();
	const auto weak = base::make_weak(this);
	crl::async([=, data = backgroundData(theme, false)] {
		crl::on_main(weak, [
			=,
			result = Ui::PrepareBackgroundImage(data)
		]() mutable {
			const auto cacheKey = CachedThemeKey{ key, result.key };
			const auto i = _customChatThemes.find(cacheKey);
			if (i != end(_customChatThemes)) {
				if (const auto strong = i->second.theme.lock()) {
					strong->updateBackgroundImageFrom(std::move(result));
				}
			}
		});
	});
}

Ui::ChatThemeBackgroundData SessionController::backgroundData(
		CachedTheme &theme,
		bool generateGradient) const {
	const auto &paper = theme.paper;
	const auto &media = theme.media;
	const auto paperPath = media ? media->owner()->filepath() : QString();
	const auto paperBytes = media ? media->bytes() : QByteArray();
	const auto gzipSvg = media && media->owner()->isPatternWallPaperSVG();
	const auto &colors = paper.backgroundColors();
	const auto isPattern = paper.isPattern();
	const auto patternOpacity = paper.patternOpacity();
	const auto isBlurred = paper.isBlurred();
	const auto gradientRotation = paper.gradientRotation();
	const auto darkModeDimming = isPattern
		? 100
		: std::clamp(paper.patternIntensity(), 0, 100);
	return {
		.key = paper.key(),
		.path = paperPath,
		.bytes = paperBytes,
		.giftSymbolFrame = Ui::PrepareGiftSymbol(theme.giftSymbol),
		.giftId = theme.giftId,
		.gzipSvg = gzipSvg,
		.colors = colors,
		.isPattern = isPattern,
		.patternOpacity = patternOpacity,
		.darkModeDimming = darkModeDimming,
		.isBlurred = isBlurred,
		.forDarkMode = theme.basedOnDark,
		.generateGradient = generateGradient,
		.gradientRotation = gradientRotation,
	};
}

void SessionController::openPeerStory(
		not_null<PeerData*> peer,
		StoryId storyId,
		Data::StoriesContext context,
		bool onlyLive) {
	using namespace Media::View;
	using namespace Data;

	invalidate_weak_ptrs(&_storyOpenGuard);
	auto &stories = session().data().stories();
	const auto id = FullStoryId{ peer->id, storyId };
	const auto from = stories.lookup(id);
	if (!from && from.error() == NoStory::Unknown) {
		const auto done = crl::guard(&_storyOpenGuard, [=] {
			openPeerStory(peer, storyId, context, onlyLive);
		});
		stories.resolve(id, done);
	} else if (onlyLive || (from && (*from)->call())) {
		// Built inside a timer handler, a live viewer stalls call audio.
		InvokeQueued(widget(), crl::guard(&_storyOpenGuard, [=] {
			const auto story = session().data().stories().lookup(id);
			if (onlyLive && (!story || !(*story)->call())) {
				showToast(tr::lng_stories_live_finished(tr::now));
			} else if (story) {
				window().openInMediaView(OpenRequest(this, *story, context));
			}
		}));
	} else if (from) {
		window().openInMediaView(OpenRequest(this, *from, context));
	}
}

void SessionController::openPeerStories(
		PeerId peerId,
		std::optional<Data::StorySourcesList> list,
		bool onlyLive,
		bool afterReload) {
	using namespace Media::View;
	using namespace Data;

	invalidate_weak_ptrs(&_storyOpenGuard);
	auto &stories = session().data().stories();
	if (const auto source = stories.source(peerId)) {
		auto storyId = StoryId();
		if (onlyLive) {
			const auto reversed = ranges::views::reverse(source->ids);
			const auto live = ranges::find(
				reversed,
				true,
				&StoryIdDates::videoStream);
			if (live == reversed.end()) {
				showToast(tr::lng_stories_live_finished(tr::now));
				return;
			}
			storyId = live->id;
		} else {
			storyId = source->toOpen().id;
		}
		if (storyId) {
			openPeerStory(
				source->peer,
				storyId,
				(list
					? StoriesContext{ *list }
					: StoriesContext{ StoriesContextPeer() }),
				onlyLive);
		}
	} else if (afterReload) {
		if (onlyLive) {
			showToast(tr::lng_stories_live_finished(tr::now));
		}
	} else if (const auto peer = session().data().peerLoaded(peerId)) {
		const auto done = crl::guard(&_storyOpenGuard, [=] {
			openPeerStories(peerId, list, onlyLive, true);
		});
		stories.requestPeerStories(peer, done);
	}
}

HistoryView::PaintContext SessionController::preparePaintContext(
		Ui::ChatPaintContextArgs &&args,
		const Ui::ChatStyle *style) {
	const auto visibleAreaTopLocal = content()->mapFromGlobal(
		args.visibleAreaPositionGlobal).y();
	const auto area = QRect(
		0,
		args.visibleAreaTop,
		args.visibleAreaWidth,
		args.visibleAreaHeight);
	const auto viewport = QRect(
		0,
		args.visibleAreaTop - visibleAreaTopLocal,
		args.visibleAreaWidth,
		content()->height());
	return args.theme->preparePaintContext(
		style ? style : _chatStyle.get(),
		viewport,
		area,
		args.clip,
		isGifPausedAtLeastFor(GifPauseReason::Any));
}

void SessionController::setPremiumRef(const QString &ref) {
	_premiumRef = ref;
}

QString SessionController::premiumRef() const {
	return _premiumRef;
}

bool SessionController::showChatPreview(
		Dialogs::RowDescriptor row,
		Fn<void(bool shown)> callback,
		QPointer<QWidget> parentOverride,
		std::optional<QPoint> positionOverride) {
	return _chatPreviewManager->show(
		std::move(row),
		std::move(callback),
		std::move(parentOverride),
		positionOverride);
}

bool SessionController::scheduleChatPreview(
		Dialogs::RowDescriptor row,
		Fn<void(bool shown)> callback,
	QPointer<QWidget> parentOverride,
	std::optional<QPoint> positionOverride) {
	return _chatPreviewManager->schedule(
		std::move(row),
		std::move(callback),
		std::move(parentOverride),
		positionOverride);
}

void SessionController::cancelScheduledPreview() {
	_chatPreviewManager->cancelScheduled();
}

bool SessionController::contentOverlapped(QWidget *w, QPaintEvent *e) const {
	return widget()->contentOverlapped(w, e);
}

std::shared_ptr<ChatHelpers::Show> SessionController::uiShow() {
	if (!_cachedShow) {
		_cachedShow = std::make_shared<MainWindowShow>(this);
	}
	return _cachedShow;
}

void SessionController::saveSubsectionTabs(
		std::unique_ptr<HistoryView::SubsectionTabs> tabs) {
	_savedSubsectionTabsLifetime.destroy();
	_savedSubsectionTabs = std::move(tabs);
	_savedSubsectionTabs->extractToParent(widget());
	_savedSubsectionTabs->removeRequests() | rpl::on_next([=] {
		_savedSubsectionTabs = nullptr;
	}, _savedSubsectionTabsLifetime);
}

auto SessionController::restoreSubsectionTabsFor(
	not_null<Ui::RpWidget*> parent,
	not_null<Data::Thread*> thread)
-> std::unique_ptr<HistoryView::SubsectionTabs> {
	if (!_savedSubsectionTabs) {
		return nullptr;
	} else if (_savedSubsectionTabs->switchTo(thread, parent)) {
		_savedSubsectionTabsLifetime.destroy();
		return base::take(_savedSubsectionTabs);
	}
	return nullptr;
}

void SessionController::dropSubsectionTabs() {
	_savedSubsectionTabsLifetime.destroy();
	base::take(_savedSubsectionTabs);
}

void SessionController::showStarsTopUp() {
	if (!_buyStars) {
		_buyStars = std::make_unique<Settings::BuyStarsHandler>();
	}
	_buyStars->handler(uiShow())();
}

void SessionController::showStarGiftAuction(const QString &slug) {
	_starGiftAuctionLifetime.destroy();

	const auto requesting = _starGiftAuctionLifetime.make_state<
		base::has_weak_ptr
	>();
	const auto guard = base::make_weak(requesting);
	const auto weak = base::make_weak(this);
	session().giftAuctions().resolveSlug(slug, [=](uint64 giftId) {
		if (!guard || !weak) {
			return;
		}
		_starGiftAuctionLifetime.destroy();
		if (giftId) {
			showStarGiftAuction(giftId);
		}
	});
}

void SessionController::showStarGiftAuction(uint64 giftId) {
	_starGiftAuctionLifetime.destroy();
	_starGiftAuctionLifetime = Ui::ShowStarGiftAuction(
		this,
		nullptr,
		giftId,
		[] {},
		[=] { _starGiftAuctionLifetime.destroy(); });
}

void SessionController::showCloudPassword(const QString &highlight) {
	if (!highlight.isEmpty()) {
		setHighlightControlId(highlight);
	}
	session().api().cloudPassword().reload();

	enum class PasswordState {
		Loading,
		On,
		Off,
		Unconfirmed,
	};
	_showCloudPasswordLifetime = rpl::single(
		PasswordState::Loading
	) | rpl::then(session().api().cloudPassword().state(
	) | rpl::map([](const Core::CloudPasswordState &state) {
		return (!state.unconfirmedPattern.isEmpty())
			? PasswordState::Unconfirmed
			: state.hasPassword
			? PasswordState::On
			: PasswordState::Off;
	})) | rpl::distinct_until_changed() | rpl::filter(
		rpl::mappers::_1 != PasswordState::Loading
	) | rpl::take(1) | rpl::on_next([=](PasswordState state) {
		if (state == PasswordState::On) {
			showSettings(Settings::CloudPasswordInputId());
		} else if (state == PasswordState::Off) {
			showSettings(Settings::CloudPasswordStartId());
		} else if (state == PasswordState::Unconfirmed) {
			showSettings(Settings::CloudPasswordEmailConfirmId());
		}
	});
}

void SessionController::setHighlightControlId(const QString &id) {
	_window->setHighlightControlId(id);
}

QString SessionController::highlightControlId() const {
	return _window->highlightControlId();
}

bool SessionController::takeHighlightControlId(const QString &id) {
	return _window->takeHighlightControlId(id);
}

bool SessionController::takeStoryBoostsRequired() {
	return base::take(_storyBoostsRequired);
}

void SessionController::checkHighlightControl(
		const QString &id,
		QWidget *widget,
		Settings::HighlightArgs &&args) {
	_window->checkHighlightControl(id, widget, std::move(args));
}

void SessionController::checkHighlightControl(
		const QString &id,
		QWidget *widget) {
	_window->checkHighlightControl(id, widget);
}

SessionController::~SessionController() {
	resetFakeUnreadWhileOpened();
	if (const auto history = _activeChatEntry.current().key.owningHistory()) {
		session().api().transcribes().collapseSaved(history);
	}
	dropSubsectionTabs();
}

bool CheckAndJumpToNearChatsFilter(
		not_null<SessionController*> controller,
		bool isNext,
		bool jump) {
	const auto id = controller->activeChatsFilterCurrent();
	const auto session = &controller->session();
	const auto list = &session->data().chatsFilters().list();
	const auto index = int(ranges::find(
		*list,
		id,
		&Data::ChatFilter::id
	) - begin(*list));
	if (index == list->size() && id != 0) {
		return false;
	}
	const auto changed = index + (isNext ? 1 : -1);
	if (changed >= int(list->size()) || changed < 0) {
		return false;
	}
	if (changed > Data::PremiumLimits(session).dialogFiltersCurrent()) {
		return false;
	}
	if (jump) {
		controller->setActiveChatsFilter((changed >= 0)
			? (*list)[changed].id()
			: 0);
	}
	return true;
}

} // namespace Window
