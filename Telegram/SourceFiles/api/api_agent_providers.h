/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "mtproto/sender.h"

class ApiWrap;
class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Api {

struct AgentProvider {
	QString id;
	QString title;
	QString vendor;
	QString keyUrl;
	DocumentId iconEmojiId = 0;
	bool modelsSearchable = false;

	friend inline bool operator==(
		const AgentProvider &,
		const AgentProvider &) = default;
};

struct AgentProviderKey {
	QString provider;
	QString keyLast4;
	TimeId dateConnected = 0;

	friend inline bool operator==(
		const AgentProviderKey &,
		const AgentProviderKey &) = default;
};

struct AgentSettings {
	std::vector<AgentProviderKey> keys;
	QString activeProvider;
	bool loaded = false;
	bool noAccess = false;

	friend inline bool operator==(
		const AgentSettings &,
		const AgentSettings &) = default;
};

struct AgentCatalog {
	std::vector<AgentProvider> providers;
	bool loaded = false;

	friend inline bool operator==(
		const AgentCatalog &,
		const AgentCatalog &) = default;
};

enum class AgentError : uchar {
	KeyInvalid,
	ProviderUnavailable,
	KeyMissing,
	NoAccess,
	Other,
};

class AgentProviders final {
public:
	explicit AgentProviders(not_null<ApiWrap*> api);

	// Without access fail(NoAccess) runs synchronously: show nothing for it.
	using Fail = Fn<void(AgentError, const MTP::Error &)>;

	[[nodiscard]] bool isAgentBot(not_null<PeerData*> peer) const;
	[[nodiscard]] rpl::producer<bool> isAgentBotValue(
		not_null<PeerData*> peer) const;

	void requestSettings();
	void reloadSettings();
	[[nodiscard]] const AgentSettings &settings() const;
	[[nodiscard]] rpl::producer<AgentSettings> settingsValue() const;

	void requestCatalog();
	[[nodiscard]] const AgentCatalog &catalog() const;
	[[nodiscard]] rpl::producer<AgentCatalog> catalogValue() const;

	// Answers are applied after the caller is gone, so guard done / fail.
	void connectProvider(
		const QString &provider,
		const QString &key,
		Fn<void()> done,
		Fail fail);
	void disconnectProvider(
		const QString &provider,
		Fn<void()> done,
		Fail fail);
	void setActiveProvider(
		const QString &provider,
		Fn<void()> done,
		Fail fail);

	void apply(const MTPDupdateAgentSettings &update);

private:
	template <typename Request>
	void sendChange(Request &&request, Fn<void()> done, Fail fail);
	[[nodiscard]] bool rejectWithoutAccess(const Fail &fail);
	void applySettings(const MTPagent_settings &value);
	AgentError processFailure(const MTP::Error &error);
	void markNoAccess();

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	rpl::variable<AgentSettings> _settings;
	rpl::variable<AgentCatalog> _catalog;
	uint64 _catalogHash = 0;
	mtpRequestId _settingsRequestId = 0;
	mtpRequestId _catalogRequestId = 0;

};

} // namespace Api
