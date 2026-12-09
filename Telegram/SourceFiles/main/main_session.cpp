/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "main/main_session.h"

#include "api/api_peer_colors.h"
#include "api/api_updates.h"
#include "api/api_user_privacy.h"
#include "apiwrap.h"
#include "base/unixtime.h"
#include "calls/calls_instance.h"
#include "chat_helpers/stickers_dice_pack.h"
#include "chat_helpers/stickers_emoji_pack.h"
#include "chat_helpers/stickers_gift_box_pack.h"
#include "core/application.h"
#include "data/components/credits.h"
#include "data/components/ephemeral_messages.h"
#include "data/components/factchecks.h"
#include "data/components/gift_auctions.h"
#include "data/components/location_pickers.h"
#include "data/components/passkeys.h"
#include "data/components/promo_suggestions.h"
#include "data/components/recent_inline_bots.h"
#include "data/components/recent_money_recipients.h"
#include "data/components/recent_peers.h"
#include "data/components/recent_shared_media_gifts.h"
#include "data/components/scheduled_messages.h"
#include "data/components/sponsored_messages.h"
#include "data/components/top_peers.h"
#include "data/components/welcome_messages.h"
#include "data/stickers/data_stickers.h"
#include "data/data_changes.h"
#include "data/data_download_manager.h"
#include "data/data_histories.h"
#include "data/data_session.h"
#include "data/data_stories.h"
#include "data/data_story_drafts.h"
#include "data/data_story_edit_sources.h"
#include "data/data_user.h"
#include "history/view/reactions/history_view_reactions_strip.h"
#include "history/history.h"
#include "history/history_item.h"
#include "inline_bots/bot_attach_web_view.h"
#include "lang/lang_keys.h"
#include "main/session/send_as_peers.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session_settings.h"
#include "mtproto/mtproto_config.h"
#include "settings/settings_faq_suggestions.h"
#include "settings/settings_recent_searches.h"
#include "storage/download_manager_mtproto.h"
#include "storage/file_download.h"
#include "storage/file_upload.h"
#include "storage/storage_account.h"
#include "storage/storage_facade.h"
#include "support/support_helper.h"
#include "tgw/tgw_storage.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "wallet/wallet_panel.h"
#include "wallet/wallet_session.h"
#include "window/window_controller.h"
#include "window/window_lock_widgets.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"

#include "chat_helpers/spellchecker_common.h"

#ifdef Q_OS_MACOS
#include <malloc/malloc.h>
#endif // Q_OS_MACOS

namespace Main {
namespace {

constexpr auto kTmpPasswordReserveTime = TimeId(10);
constexpr auto kIdleAccountUnloadTimeout = 120 * crl::time(1000);

[[nodiscard]] QString ValidatedInternalLinksDomain(
		not_null<const Session*> session) {
	// This domain should start with 'http[s]://' and end with '/'.
	// Like 'https://telegram.me/' or 'https://t.me/'.
	const auto &domain = session->serverConfig().internalLinksDomain;
	const auto prefixes = {
		u"https://"_q,
		u"http://"_q,
	};
	for (const auto &prefix : prefixes) {
		if (domain.startsWith(prefix, Qt::CaseInsensitive)) {
			return domain.endsWith('/')
				? domain
				: MTP::ConfigFields(
					session->mtp().environment()
				).internalLinksDomain;
		}
	}
	return MTP::ConfigFields(
		session->mtp().environment()
	).internalLinksDomain;
}

} // namespace

Session::Session(
	not_null<Account*> account,
	const MTPUser &user,
	std::unique_ptr<SessionSettings> settings)
: _userId(user.c_user().vid())
, _account(account)
, _settings(std::move(settings))
, _changes(std::make_unique<Data::Changes>(this))
, _api(std::make_unique<ApiWrap>(this))
, _updates(std::make_unique<Api::Updates>(this))
, _sendProgressManager(std::make_unique<Api::SendProgressManager>(this))
, _downloader(std::make_unique<Storage::DownloadManagerMtproto>(_api.get()))
, _uploader(std::make_unique<Storage::Uploader>(_api.get()))
, _storage(std::make_unique<Storage::Facade>())
, _data(std::make_unique<Data::Session>(this))
, _user(_data->processUser(user))
, _emojiStickersPack(std::make_unique<Stickers::EmojiPack>(this))
, _diceStickersPacks(std::make_unique<Stickers::DicePacks>(this))
, _giftBoxStickersPacks(std::make_unique<Stickers::GiftBoxPack>(this))
, _sendAsPeers(std::make_unique<SendAsPeers>(this))
, _attachWebView(std::make_unique<InlineBots::AttachWebView>(this))
, _recentPeers(std::make_unique<Data::RecentPeers>(this))
, _recentMoneyRecipients(std::make_unique<Data::RecentMoneyRecipients>(this))
, _recentSharedGifts(std::make_unique<Data::RecentSharedMediaGifts>(this))
, _giftAuctions(std::make_unique<Data::GiftAuctions>(this))
, _scheduledMessages(std::make_unique<Data::ScheduledMessages>(this))
, _welcomeMessages(std::make_unique<Data::WelcomeMessages>(this))
, _ephemeralMessages(std::make_unique<Data::EphemeralMessages>(this))
, _sponsoredMessages(std::make_unique<Data::SponsoredMessages>(this))
, _topPeers(std::make_unique<Data::TopPeers>(this, Data::TopPeerType::Chat))
, _topBotApps(
	std::make_unique<Data::TopPeers>(this, Data::TopPeerType::BotApp))
, _topGuestChatBots(std::make_unique<Data::TopPeers>(
	this,
	Data::TopPeerType::BotGuestChat))
, _recentInlineBots(std::make_unique<Data::RecentInlineBots>(this))
, _factchecks(std::make_unique<Data::Factchecks>(this))
, _locationPickers(std::make_unique<Data::LocationPickers>())
, _credits(std::make_unique<Data::Credits>(this))
, _wallet(std::make_unique<Wallet::Session>(this))
, _promoSuggestions(std::make_unique<Data::PromoSuggestions>(this, [=] {
	using State = Data::SetupEmailState;
	if (_promoSuggestions->setupEmailState() == State::Setup
		|| _promoSuggestions->setupEmailState() == State::SetupNoSkip) {
		if (_settings->setupEmailState() == State::Setup
			|| _settings->setupEmailState() == State::SetupNoSkip) {
			crl::on_main([=] {
			// base::call_delayed(5000, [=] {
				Core::App().lockBySetupEmail();
			});
			const auto weak = base::make_weak(this);
			const auto unlockLifetime = std::make_shared<rpl::lifetime>();
			_promoSuggestions->setupEmailStateValue(
			) | rpl::filter([](Data::SetupEmailState s) {
				return s == Data::SetupEmailState::None;
			}) | rpl::take(1) | rpl::on_next_done([=] {
				unlockLifetime->destroy();
				if (!weak) {
					return;
				}
				Core::App().unlockSetupEmail();
				_settings->setSetupEmailState(State::None);
				saveSettingsDelayed(200);
			}, [=] {
				unlockLifetime->destroy();
			}, *unlockLifetime);
		} else {
			_settings->setSetupEmailState(
				_promoSuggestions->setupEmailState());
			saveSettingsDelayed(200);
		}
	} else {
		if (_settings->setupEmailState() == State::Setup
			|| _settings->setupEmailState() == State::SetupNoSkip) {
			_settings->setSetupEmailState(State::None);
			saveSettingsDelayed(200);
		}
	}
}))
, _passkeys(std::make_unique<Data::Passkeys>(this))
, _faqSuggestions(std::make_unique<Settings::FaqSuggestions>(this))
, _recentSettingsSearches(std::make_unique<Settings::RecentSearches>(this))
, _cachedReactionIconFactory(std::make_unique<ReactionIconFactory>())
, _supportHelper(Support::Helper::Create(this))
, _fastButtonsBots(std::make_unique<Support::FastButtonsBots>(this))
, _saveSettingsTimer([=] { saveSettings(); })
, _idleUnloadTimer([=] { unloadIdleData(); }) {
	Expects(_settings != nullptr);

	_api->requestTermsUpdate();
	_api->requestFullPeer(_user);

	_api->instance().setUserPhone(_user->phone());

	// Load current userpic and keep it loaded.
	_user->loadUserpic();
	changes().peerFlagsValue(
		_user,
		Data::PeerUpdate::Flag::Photo
	) | rpl::on_next([=] {
		auto view = Ui::PeerUserpicView{ .cloud = _selfUserpicView };
		[[maybe_unused]] const auto image = _user->userpicCloudImage(view);
		_selfUserpicView = view.cloud;
	}, lifetime());

	crl::on_main(this, [=] {
		using Flag = Data::PeerUpdate::Flag;
		changes().peerUpdates(
			_user,
			Flag::Name
			| Flag::Username
			| Flag::Photo
			| Flag::About
			| Flag::PhoneNumber
		) | rpl::on_next([=](const Data::PeerUpdate &update) {
			local().writeSelf();

			if (update.flags & Flag::PhoneNumber) {
				const auto phone = _user->phone();
				_api->instance().setUserPhone(phone);
				if (!phone.isEmpty()) {
					_api->instance().requestConfig();
				}
			}
		}, _lifetime);

		if (_settings->hadLegacyCallsPeerToPeerNobody()) {
			api().userPrivacy().save(
				Api::UserPrivacy::Key::CallsPeer2Peer,
				Api::UserPrivacy::Rule{
					.option = Api::UserPrivacy::Option::Nobody
				});
			saveSettingsDelayed();
		}
	});

	_api->requestNotifySettings(MTP_inputNotifyUsers());
	_api->requestNotifySettings(MTP_inputNotifyChats());
	_api->requestNotifySettings(MTP_inputNotifyBroadcasts());

	Core::App().downloadManager().trackSession(this);
	Tgw::StartStorage(this);

	appConfig().value(
	) | rpl::on_next([=] {
		appConfigRefreshed();
	}, _lifetime);
}

void Session::appConfigRefreshed() {
	const auto &config = appConfig();

	_frozen = FreezeInfo{
		.since = config.get<int>(u"freeze_since_date"_q, 0),
		.until = config.get<int>(u"freeze_until_date"_q, 0),
		.appealUrl = config.get<QString>(u"freeze_appeal_url"_q, QString()),
	};

#ifndef OS_MAC_STORE
	_premiumPossible = !config.get<bool>(
		u"premium_purchase_blocked"_q,
		true);
#endif // OS_MAC_STORE

	_messagePrimaryEditedDate = config.get<bool>(
		u"message_primary_edited_date"_q,
		false);
}

void Session::setTmpPassword(const QByteArray &password, TimeId validUntil) {
	if (_tmpPassword.isEmpty() || validUntil > _tmpPasswordValidUntil) {
		_tmpPassword = password;
		_tmpPasswordValidUntil = validUntil;
	}
}

void Session::dropTmpPassword(const QByteArray &password) {
	if (_tmpPassword == password) {
		_tmpPassword = QByteArray();
		_tmpPasswordValidUntil = 0;
	}
}

QByteArray Session::validTmpPassword() const {
	return (_tmpPasswordValidUntil
		>= base::unixtime::now() + kTmpPasswordReserveTime)
		? _tmpPassword
		: QByteArray();
}

// Can be called only right before ~Session.
void Session::finishLogout() {
	Wallet::CloseWallet(this);
	unlockTerms();
	data().stories().drafts().clear();
	data().stories().editSources().clear();
	data().clear();
	data().clearLocalStorage();
}

Session::~Session() {
	Wallet::CloseWallet(this);
	unlockTerms();
	data().clear();
	ClickHandler::clearActive();
	ClickHandler::unpressed();
}

Account &Session::account() const {
	return *_account;
}

Storage::Account &Session::local() const {
	return _account->local();
}

Domain &Session::domain() const {
	return _account->domain();
}

Storage::Domain &Session::domainLocal() const {
	return _account->domainLocal();
}

AppConfig &Session::appConfig() const {
	return _account->appConfig();
}

void Session::notifyDownloaderTaskFinished() {
	downloader().notifyTaskFinished();
}

rpl::producer<> Session::downloaderTaskFinished() const {
	return downloader().taskFinished();
}

bool Session::premium() const {
	return _user->isPremium();
}

bool Session::premiumPossible() const {
	return premium() || premiumCanBuy();
}

bool Session::premiumBadgesShown() const {
	return supportMode() || premiumPossible();
}

rpl::producer<bool> Session::premiumPossibleValue() const {
	using namespace rpl::mappers;

	auto premium = _user->flagsValue(
	) | rpl::filter([=](UserData::Flags::Change change) {
		return (change.diff & UserDataFlag::Premium);
	}) | rpl::map([=] {
		return _user->isPremium();
	});
	return rpl::combine(
		std::move(premium),
		_premiumPossible.value(),
		_1 || _2);
}

bool Session::premiumCanBuy() const {
	return _premiumPossible.current();
}

bool Session::isTestMode() const {
	return mtp().isTestMode();
}

uint64 Session::uniqueId() const {
	// See also Account::willHaveSessionUniqueId.
	return userId().bare
		| (isTestMode() ? 0x0100'0000'0000'0000ULL : 0ULL);
}

UserId Session::userId() const {
	return _userId;
}

PeerId Session::userPeerId() const {
	return _userId;
}

bool Session::validateSelf(UserId id) {
	if (id != userId()) {
		LOG(("Auth Error: wrong self user received."));
		crl::on_main(this, [=] { _account->logOut(); });
		return false;
	}
	return true;
}

void Session::saveSettings() {
	local().writeSessionSettings();
}

void Session::saveSettingsDelayed(crl::time delay) {
	_saveSettingsTimer.callOnce(delay);
}

void Session::saveSettingsNowIfNeeded() {
	if (_saveSettingsTimer.isActive()) {
		_saveSettingsTimer.cancel();
		saveSettings();
	}
}

MTP::DcId Session::mainDcId() const {
	return _account->mtp().mainDcId();
}

MTP::Instance &Session::mtp() const {
	return _account->mtp();
}

const MTP::ConfigFields &Session::serverConfig() const {
	return _account->mtp().configValues();
}

void Session::lockByTerms(const Window::TermsLock &data) {
	if (!_termsLock || *_termsLock != data) {
		_termsLock = std::make_unique<Window::TermsLock>(data);
		_termsLockChanges.fire(true);
	}
}

void Session::unlockTerms() {
	if (_termsLock) {
		_termsLock = nullptr;
		_termsLockChanges.fire(false);
	}
}

void Session::termsDeleteNow() {
	api().request(MTPaccount_DeleteAccount(
		MTP_flags(0),
		MTP_string("Decline ToS update"),
		MTPInputCheckPasswordSRP()
	)).send();
}

std::optional<Window::TermsLock> Session::termsLocked() const {
	return _termsLock ? base::make_optional(*_termsLock) : std::nullopt;
}

rpl::producer<bool> Session::termsLockChanges() const {
	return _termsLockChanges.events();
}

rpl::producer<bool> Session::termsLockValue() const {
	return rpl::single(
		_termsLock != nullptr
	) | rpl::then(termsLockChanges());
}

QString Session::createInternalLink(const QString &query) const {
	return createInternalLink(TextWithEntities{ .text = query }).text;
}

QString Session::createInternalLinkFull(const QString &query) const {
	return createInternalLinkFull(TextWithEntities{ .text = query }).text;
}

TextWithEntities Session::createInternalLink(
		const TextWithEntities &query) const {
	const auto result = createInternalLinkFull(query);
	const auto prefixes = {
		u"https://"_q,
		u"http://"_q,
	};
	for (auto &prefix : prefixes) {
		if (result.text.startsWith(prefix, Qt::CaseInsensitive)) {
			return Ui::Text::Mid(result, prefix.size());
		}
	}
	LOG(("Warning: bad internal url '%1'").arg(result.text));
	return result;
}

TextWithEntities Session::createInternalLinkFull(
		TextWithEntities query) const {
	return TextWithEntities::Simple(ValidatedInternalLinksDomain(this))
		.append(std::move(query));
}

bool Session::supportMode() const {
	return (_supportHelper != nullptr);
}

Support::Helper &Session::supportHelper() const {
	Expects(supportMode());

	return *_supportHelper;
}

Support::Templates& Session::supportTemplates() const {
	return supportHelper().templates();
}

Support::FastButtonsBots &Session::fastButtonsBots() const {
	return *_fastButtonsBots;
}

FreezeInfo Session::frozen() const {
	return _frozen.current();
}

rpl::producer<FreezeInfo> Session::frozenValue() const {
	return _frozen.value();
}

void Session::scheduleStoredDataLoad() {
	if (_storedDataQueued || _storedDataLoadStep >= kStoredDataLoadSteps) {
		return;
	}
	_storedDataQueued = true;
	struct QueueGuard final : base::has_weak_ptr {};
	const auto guard = _storedDataQueueLifetime.make_state<QueueGuard>();
	crl::on_main_queue(guard, { [=] {
		runStoredDataLoadStep(0);
	}, [=] {
		runStoredDataLoadStep(1);
	}, [=] {
		runStoredDataLoadStep(2);
	}, [=] {
		runStoredDataLoadStep(3);
	}, [=] {
		runStoredDataLoadStep(4);
	}, [=] {
		runStoredDataLoadStep(5);
	}, [=] {
		runStoredDataLoadStep(6);
	} }).dispatch();
}

void Session::runStoredDataLoadStep(int step) {
	if (step < _storedDataLoadStep || step >= kStoredDataLoadSteps) {
		return;
	}
	_storedDataLoadStep = step + 1;
	switch (step) {
	case 0:
		local().readInstalledStickers();
		break;
	case 1:
		local().readInstalledMasks();
		break;
	case 2:
		local().readInstalledCustomEmoji();
		break;
	case 3:
		local().readFeaturedStickers();
		break;
	case 4:
		local().readFeaturedCustomEmoji();
		break;
	case 5:
		local().readRecentStickers();
		local().readRecentMasks();
		local().readFavedStickers();
		local().readSavedGifs();
		break;
	case 6:
		_storedDataQueued = false;
		_storedDataQueueLifetime.destroy();
		data().stickers().notifyUpdated(Data::StickersType::Stickers);
		data().stickers().notifyUpdated(Data::StickersType::Masks);
		data().stickers().notifyUpdated(Data::StickersType::Emoji);
		data().stickers().notifySavedGifsUpdated();
		DEBUG_LOG(("Init: Account stored data load finished."));
		break;
	}
}

void Session::ensureStoredDataLoaded() {
	if (_storedDataLoadStep >= kStoredDataLoadSteps) {
		return;
	}
	_storedDataQueued = false;
	_storedDataQueueLifetime.destroy();
	while (_storedDataLoadStep < kStoredDataLoadSteps) {
		runStoredDataLoadStep(_storedDataLoadStep);
	}
}

void Session::ensureSpellcheckerStarted() {
	if (_spellcheckerStarted) {
		return;
	}
	_spellcheckerStarted = true;
	Spellchecker::Start(this);
}

void Session::unloadIdleData() {
	if (!_windows.empty() || uploadsInProgress()) {
		return;
	}
	_idleUnloadTimer.cancel();
	_data->unloadAllHeavyViewParts();
	_data->histories().unloadAll();
#ifdef Q_OS_MACOS
	malloc_zone_pressure_relief(nullptr, 0);
#endif // Q_OS_MACOS
}

void Session::addWindow(not_null<Window::SessionController*> controller) {
	_idleUnloadTimer.cancel();
	_windows.emplace(controller);
	controller->lifetime().add([=] {
		_windows.remove(controller);
		if (_windows.empty()) {
			_data->unloadAllHeavyViewParts();
			_idleUnloadTimer.callOnce(kIdleAccountUnloadTimeout);
		}
	});
	scheduleStoredDataLoad();
	ensureSpellcheckerStarted();
	_emojiStickersPack->ensureRefreshed();
	updates().addActiveChat(controller->activeChatChanges(
	) | rpl::map([=](Dialogs::Key chat) {
		return chat.peer();
	}) | rpl::distinct_until_changed());
	_windowAdded.fire({});
}

bool Session::uploadsInProgress() const {
	return !!_uploader->currentUploadId();
}

void Session::uploadsStopWithConfirmation(Fn<void()> done) {
	const auto id = _uploader->currentUploadId();
	const auto message = data().message(id);
	const auto exists = (message != nullptr);
	const auto window = message
		? Core::App().windowFor(message->history()->peer)
		: Core::App().activePrimaryWindow();
	if (!window) {
		done();
		return;
	}
	auto box = Box([=](not_null<Ui::GenericBox*> box) {
		box->addRow(
			object_ptr<Ui::FlatLabel>(
				box.get(),
				tr::lng_upload_sure_stop(),
				st::boxLabel),
			st::boxPadding + QMargins(0, 0, 0, st::boxPadding.bottom()));
		box->setStyle(st::defaultBox);
		box->addButton(tr::lng_selected_upload_stop(), [=] {
			box->closeBox();

			uploadsStop();
			if (done) {
				done();
			}
		}, st::attentionBoxButton);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
		if (exists) {
			box->addLeftButton(tr::lng_upload_show_file(), [=] {
				box->closeBox();

				if (const auto item = data().message(id)) {
					if (const auto window = tryResolveWindow()) {
						window->showMessage(item);
					}
				}
			});
		}
	});
	window->show(std::move(box));
	window->activate();
}

void Session::uploadsStop() {
	_uploader->cancelAll();
}

auto Session::windows() const
-> const base::flat_set<not_null<Window::SessionController*>> & {
	return _windows;
}

rpl::producer<> Session::windowAdded() const {
	return _windowAdded.events();
}

Window::SessionController *Session::tryResolveWindow(
		PeerData *forPeer) const {
	if (forPeer) {
		auto primary = (Window::SessionController*)nullptr;
		for (const auto &window : _windows) {
			const auto thread = window->windowId().thread;
			if (thread && thread->peer() == forPeer) {
				return window;
			} else if (window->isPrimary()) {
				primary = window;
			}
		}
		if (primary) {
			return primary;
		}
	}
	if (_windows.empty() || forPeer) {
		domain().activate(_account);
		if (_windows.empty()) {
			return nullptr;
		}
	}
	for (const auto &window : _windows) {
		if (window->isPrimary()) {
			return window;
		}
	}
	return _windows.front();
}

auto Session::colorIndicesValue()
-> rpl::producer<Ui::ColorIndicesCompressed> {
	return api().peerColors().indicesValue();
}

} // namespace Main
