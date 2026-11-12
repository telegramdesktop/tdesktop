/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "data/data_ai_compose_tones.h"
#include "mtproto/sender.h"

class ApiWrap;
class PeerData;

namespace Api {

class AiComposeStyles final {
public:
	explicit AiComposeStyles(not_null<ApiWrap*> api);

	void apply(not_null<PeerData*> peer, const MTPDraftMessage *draft);
	[[nodiscard]] std::optional<Data::AiComposeStyle> lookup(
		not_null<PeerData*> peer) const;
	[[nodiscard]] rpl::producer<std::optional<Data::AiComposeStyle>> value(
		not_null<PeerData*> peer) const;
	[[nodiscard]] rpl::producer<not_null<PeerData*>> updates() const;

	void save(
		not_null<PeerData*> peer,
		std::optional<Data::AiComposeStyle> style,
		Fn<void(bool current)> done,
		Fn<void(const MTP::Error &error, bool current)> fail);

private:
	void set(
		not_null<PeerData*> peer,
		std::optional<Data::AiComposeStyle> style);
	[[nodiscard]] bool finishSave(
		not_null<PeerData*> peer,
		mtpRequestId requestId);

	MTP::Sender _api;
	base::flat_map<not_null<PeerData*>, Data::AiComposeStyle> _styles;
	base::flat_map<not_null<PeerData*>, mtpRequestId> _saveRequests;
	rpl::event_stream<not_null<PeerData*>> _updates;

};

} // namespace Api
