/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;

namespace Data {

class PaidSend final {
public:
	explicit PaidSend(not_null<PeerData*> peer);

	[[nodiscard]] PeerId peerId() const;
	[[nodiscard]] bool empty() const;
	[[nodiscard]] bool groups(FullMsgId id) const;
	[[nodiscard]] rpl::producer<> commits() const;
	void postpone(Fn<void()> send);
	void track(uint64 randomId, FullMsgId id);
	void onCancel(Fn<void()> callback);
	void commit();
	void cancel();

private:
	const not_null<PeerData*> _peer;
	std::vector<Fn<void()>> _sends;
	std::vector<Fn<void()>> _cancel;
	std::vector<std::pair<uint64, FullMsgId>> _local;
	rpl::event_stream<> _commits;

};

} // namespace Data
