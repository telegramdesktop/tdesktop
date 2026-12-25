/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "api/api_agent_providers.h"

#include "apiwrap.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_app_config.h"
#include "main/main_session.h"

namespace Api {
namespace {

constexpr auto kModelsMaxLimit = 50;

struct EffortId {
	AgentEffort effort = AgentEffort::Unknown;
	QStringView id;
};

constexpr auto kEffortIds = std::array{
	EffortId{ AgentEffort::Fast, u"fast" },
	EffortId{ AgentEffort::Medium, u"medium" },
	EffortId{ AgentEffort::Expert, u"expert" },
	EffortId{ AgentEffort::Ultra, u"ultra" },
};

[[nodiscard]] AgentEffort ParseEffort(
		const tl::conditional<MTPstring> &effort) {
	if (!effort) {
		return AgentEffort::Medium;
	}
	const auto value = qs(*effort);
	for (const auto &[known, id] : kEffortIds) {
		if (value == id) {
			return known;
		}
	}
	return AgentEffort::Unknown;
}

[[nodiscard]] QString SerializeEffort(AgentEffort effort) {
	for (const auto &[known, id] : kEffortIds) {
		if (known == effort) {
			return id.toString();
		}
	}
	return QString();
}

[[nodiscard]] MTP::Error NoAccessError() {
	return MTP::Error::Local(u"AGENT_NOT_AVAILABLE"_q, {});
}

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

[[nodiscard]] AgentModel ParseModel(const MTPagent_Model &model) {
	const auto &data = model.data();
	return {
		.id = qs(data.vid()),
		.name = qs(data.vname()),
		.description = qs(data.vdescription().value_or_empty()),
		.iconEmojiId = data.vicon_emoji_id().value_or_empty(),
		.effortSupported = data.is_effort_supported(),
	};
}

[[nodiscard]] AgentModelsPage ParseModelsPage(const MTPagent_Models &page) {
	const auto &data = page.data();
	return {
		.models = ranges::views::all(
			data.vmodels().v
		) | ranges::views::transform(
			ParseModel
		) | ranges::to_vector,
		.nextOffset = qs(data.vnext_offset().value_or_empty()),
	};
}

[[nodiscard]] AgentError ParseError(const MTP::Error &error) {
	const auto known = std::array{
		std::pair(u"AGENT_KEY_INVALID"_q, AgentError::KeyInvalid),
		std::pair(
			u"AGENT_PROVIDER_UNAVAILABLE"_q,
			AgentError::ProviderUnavailable),
		std::pair(u"AGENT_KEY_MISSING"_q, AgentError::KeyMissing),
		std::pair(u"AGENT_MODEL_INVALID"_q, AgentError::ModelInvalid),
		std::pair(u"AGENT_EFFORT_INVALID"_q, AgentError::EffortInvalid),
		std::pair(u"AGENT_PROVIDER_INVALID"_q, AgentError::ProviderInvalid),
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

	return rpl::merge(
		_session->appConfig().value(),
		_session->data().userIsBotChanges(
		) | rpl::filter([=](not_null<UserData*> user) {
			return (user.get() == peer.get());
		}) | rpl::to_empty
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

rpl::producer<AgentModelsPage, AgentFailure> AgentProviders::modelsPage(
		AgentModelsQuery query) {
	return [=](auto consumer) {
		if (settings().noAccess) {
			consumer.put_error(AgentFailure{
				.reason = AgentError::NoAccess,
				.error = NoAccessError(),
			});
			return rpl::lifetime();
		}
		using Flag = MTPagent_GetModels::Flag;
		const auto requestId = _api.request(MTPagent_GetModels(
			MTP_flags((query.query.isEmpty() ? Flag() : Flag::f_query)
				| (query.offset.isEmpty() ? Flag() : Flag::f_offset)),
			MTP_string(query.provider),
			MTP_string(query.query),
			MTP_string(query.offset),
			MTP_int(std::clamp(query.limit, 1, kModelsMaxLimit))
		)).done([=](const MTPagent_Models &result) {
			consumer.put_next(ParseModelsPage(result));
			consumer.put_done();
		}).fail([=](const MTP::Error &error) {
			consumer.put_error(AgentFailure{
				.reason = processFailure(error),
				.error = error,
			});
		}).handleAllErrors().send();

		auto lifetime = rpl::lifetime();
		lifetime.add([weak = base::make_weak(this), requestId] {
			if (const auto strong = weak.get()) {
				strong->_api.request(requestId).cancel();
			}
		});
		return lifetime;
	};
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

void AgentProviders::setModel(
		const QString &model,
		Fn<void()> done,
		Fail fail) {
	if (rejectWithoutAccess(fail)) {
		return;
	}
	sendChange(
		MTPagent_SetModel(MTP_string(model)),
		std::move(done),
		std::move(fail));
}

void AgentProviders::setEffort(
		AgentEffort effort,
		Fn<void()> done,
		Fail fail) {
	Expects(ranges::contains(kAgentEfforts, effort));

	if (rejectWithoutAccess(fail)) {
		return;
	}
	sendChange(
		MTPagent_SetEffort(MTP_string(SerializeEffort(effort))),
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
		fail(AgentError::NoAccess, NoAccessError());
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
		.model = qs(data.vmodel().value_or_empty()),
		.modelName = qs(data.vmodel_name().value_or_empty()),
		.effort = ParseEffort(data.veffort()),
		.effortSupported = data.is_effort_supported(),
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
