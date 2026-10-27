/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_agent_providers.h"

#include "apiwrap.h"
#include "data/data_peer.h"
#include "main/main_app_config.h"
#include "main/main_session.h"

namespace Api {
namespace {

[[nodiscard]] AgentProvider ParseProvider(const MTPagent_Provider &provider) {
	const auto &data = provider.data();
	return {
		.id = qs(data.vid()),
		.title = qs(data.vtitle()),
		.vendor = qs(data.vvendor()),
		.keyUrl = qs(data.vkey_url()),
		.iconEmojiId = data.vicon_emoji_id().value_or_empty(),
		.modelsSearchable = data.is_models_searchable(),
	};
}

[[nodiscard]] AgentProviderKey ParseProviderKey(
		const MTPagent_ProviderKey &entry) {
	const auto &data = entry.data();
	return {
		.provider = qs(data.vprovider()),
		.keyLast4 = qs(data.vkey_last4()),
		.dateConnected = data.vdate_connected().v,
	};
}

[[nodiscard]] AgentError ParseError(const MTP::Error &error) {
	const auto known = std::array{
		std::pair(u"AGENT_KEY_INVALID"_q, AgentError::KeyInvalid),
		std::pair(
			u"AGENT_PROVIDER_UNAVAILABLE"_q,
			AgentError::ProviderUnavailable),
		std::pair(u"AGENT_KEY_MISSING"_q, AgentError::KeyMissing),
		std::pair(u"AGENT_NOT_AVAILABLE"_q, AgentError::NoAccess),
	};
	for (const auto &[type, reason] : known) {
		if (error.type() == type) {
			return reason;
		}
	}
	return AgentError::Other;
}

} // namespace

AgentProviders::AgentProviders(not_null<ApiWrap*> api)
: _session(&api->session())
, _api(&api->instance()) {
}

bool AgentProviders::isAgentBot(not_null<PeerData*> peer) const {
	Expects(&peer->session() == _session);

	if (!peer->isBot()) {
		return false;
	}
	const auto ids = _session->appConfig().get<std::vector<int64>>(
		u"agent_bot_ids"_q,
		{});
	return ranges::contains(ids, int64(peerToUser(peer->id).bare));
}

rpl::producer<bool> AgentProviders::isAgentBotValue(
		not_null<PeerData*> peer) const {
	Expects(&peer->session() == _session);

	return _session->appConfig().value(
	) | rpl::map([=] {
		return isAgentBot(peer);
	}) | rpl::distinct_until_changed();
}

void AgentProviders::requestSettings() {
	if (!_settingsRequestId && !settings().loaded) {
		reloadSettings();
	}
}

void AgentProviders::reloadSettings() {
	if (settings().noAccess) {
		return;
	}
	_api.request(base::take(_settingsRequestId)).cancel();
	_settingsRequestId = _api.request(MTPagent_GetSettings(
	)).done([=](const MTPagent_Settings &result) {
		_settingsRequestId = 0;
		applySettings(result);
	}).fail([=](const MTP::Error &error) {
		_settingsRequestId = 0;
		processFailure(error);
	}).handleAllErrors().send();
}

const AgentSettings &AgentProviders::settings() const {
	return _settings.current();
}

rpl::producer<AgentSettings> AgentProviders::settingsValue() const {
	return _settings.value();
}

void AgentProviders::requestCatalog() {
	if (_catalogRequestId || settings().noAccess) {
		return;
	}
	_catalogRequestId = _api.request(MTPagent_GetProviders(
		MTP_long(_catalogHash)
	)).done([=](const MTPagent_Providers &result) {
		_catalogRequestId = 0;
		result.match([&](const MTPDagent_providers &data) {
			_catalogHash = data.vhash().v;
			_catalog = AgentCatalog{
				.providers = ranges::views::all(
					data.vproviders().v
				) | ranges::views::transform(
					ParseProvider
				) | ranges::to_vector,
				.loaded = true,
			};
		}, [](const MTPDagent_providersNotModified &) {
		});
	}).fail([=](const MTP::Error &error) {
		_catalogRequestId = 0;
		processFailure(error);
	}).handleAllErrors().send();
}

const AgentCatalog &AgentProviders::catalog() const {
	return _catalog.current();
}

rpl::producer<AgentCatalog> AgentProviders::catalogValue() const {
	return _catalog.value();
}

template <typename Request>
void AgentProviders::sendChange(
		Request &&request,
		Fn<void()> done,
		Fail fail) {
	_api.request(
		std::forward<Request>(request)
	).done([this, done = std::move(done)](const MTPagent_Settings &result) {
		applySettings(result);
		if (done) {
			done();
		}
	}).fail([this, fail = std::move(fail)](const MTP::Error &error) {
		const auto reason = processFailure(error);
		if (fail) {
			fail(reason, error);
		}
	}).handleAllErrors().send();
}

void AgentProviders::connectProvider(
		const QString &provider,
		const QString &key,
		Fn<void()> done,
		Fail fail) {
	if (rejectWithoutAccess(fail)) {
		return;
	}
	sendChange(
		MTPagent_Connect(MTP_string(provider), MTP_string(key)),
		std::move(done),
		std::move(fail));
}

void AgentProviders::disconnectProvider(
		const QString &provider,
		Fn<void()> done,
		Fail fail) {
	if (rejectWithoutAccess(fail)) {
		return;
	}
	sendChange(
		MTPagent_Disconnect(MTP_string(provider)),
		std::move(done),
		std::move(fail));
}

void AgentProviders::setActiveProvider(
		const QString &provider,
		Fn<void()> done,
		Fail fail) {
	if (rejectWithoutAccess(fail)) {
		return;
	}
	sendChange(
		MTPagent_SetActiveProvider(MTP_string(provider)),
		std::move(done),
		std::move(fail));
}

void AgentProviders::apply(const MTPDupdateAgentSettings &update) {
	applySettings(update.vsettings());
}

bool AgentProviders::rejectWithoutAccess(const Fail &fail) {
	if (!settings().noAccess) {
		return false;
	} else if (fail) {
		fail(
			AgentError::NoAccess,
			MTP::Error::Local(u"AGENT_NOT_AVAILABLE"_q, {}));
	}
	return true;
}

void AgentProviders::applySettings(const MTPagent_settings &value) {
	const auto &data = value.data();
	_settings = AgentSettings{
		.keys = ranges::views::all(
			data.vkeys().v
		) | ranges::views::transform(
			ParseProviderKey
		) | ranges::to_vector,
		.activeProvider = qs(data.vactive_provider().value_or_empty()),
		.loaded = true,
		.noAccess = settings().noAccess,
	};
}

AgentError AgentProviders::processFailure(const MTP::Error &error) {
	const auto reason = ParseError(error);
	if (reason == AgentError::NoAccess) {
		markNoAccess();
	}
	return reason;
}

void AgentProviders::markNoAccess() {
	auto copy = settings();
	copy.noAccess = true;
	_settings = std::move(copy);
}

} // namespace Api
