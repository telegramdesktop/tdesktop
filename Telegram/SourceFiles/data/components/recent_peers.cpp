/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/components/recent_peers.h"

#include "apiwrap.h"
#include "core/version.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_thread.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "storage/serialize_common.h"
#include "storage/serialize_peer.h"
#include "storage/storage_account.h"

namespace Data {
namespace {

constexpr auto kLimit = 48;
constexpr auto kMaxRememberedOpenChats = 32;
constexpr auto kRequestTimeLimit = 60 * crl::time(1000);
constexpr auto kUsersPerRequest = 100;

} // namespace

RecentPeers::RecentPeers(not_null<Main::Session*> session)
: _session(session) {
}

RecentPeers::~RecentPeers() = default;

const std::vector<not_null<PeerData*>> &RecentPeers::list() const {
	_session->local().readSearchSuggestions();

	return _list;
}

rpl::producer<> RecentPeers::updates() const {
	return _updates.events();
}

void RecentPeers::remove(not_null<PeerData*> peer) {
	const auto i = ranges::find(_list, peer);
	if (i != end(_list)) {
		_list.erase(i);
		_updates.fire({});
	}
	_session->local().writeSearchSuggestionsDelayed();
}

void RecentPeers::bump(not_null<PeerData*> peer) {
	if (peer->isSecretChat()) {
		return;
	}
	_session->local().readSearchSuggestions();

	if (!_list.empty() && _list.front() == peer) {
		return;
	}
	auto i = ranges::find(_list, peer);
	if (i == end(_list)) {
		_list.push_back(peer);
		i = end(_list) - 1;
	}
	ranges::rotate(begin(_list), i, i + 1);
	_updates.fire({});

	_session->local().writeSearchSuggestionsDelayed();
}

void RecentPeers::clear() {
	_session->local().readSearchSuggestions();

	_list.clear();
	_updates.fire({});

	_session->local().writeSearchSuggestionsDelayed();
}

void RecentPeers::refreshStatuses() {
	const auto now = crl::now();
	if (now < _nextStatusesRequest) {
		return;
	}
	auto users = QVector<MTPInputUser>();
	for (const auto &peer : list()) {
		const auto user = peer->asUser();
		if (!user
			|| user->isSelf()
			|| user->isRepliesChat()
			|| user->isBot()
			|| user->isSupport()
			|| user->isServiceUser()
			|| user->isInaccessible()) {
			continue;
		}
		users.push_back(user->inputUser());
	}
	if (users.isEmpty()) {
		return;
	}
	_nextStatusesRequest = now + kRequestTimeLimit;
	for (auto offset = 0; offset < users.size(); offset += kUsersPerRequest) {
		_session->api().request(MTPusers_GetUsers(
			MTP_vector<MTPInputUser>(users.mid(offset, kUsersPerRequest))
		)).done([session = _session](const MTPVector<MTPUser> &result) {
			session->data().processUsers(result);
		}).send();
	}
}

QByteArray RecentPeers::serialize() const {
	_session->local().readSearchSuggestions();

	auto list = _list | ranges::views::filter([](const auto &peer) {
		return !peer->isSecretChat();
	}) | ranges::views::take(kLimit);
	auto size = 2 * sizeof(quint32);
	auto count = 0;
	for (const auto &peer : list) {
		size += Serialize::peerSize(peer);
		++count;
	}
	if (!count) {
		return {};
	}
	auto stream = Serialize::ByteArrayWriter(size);
	stream
		<< quint32(AppVersion)
		<< quint32(count);
	for (const auto &peer : list) {
		Serialize::writePeer(stream, peer);
	}
	return std::move(stream).result();
}

void RecentPeers::applyLocal(QByteArray serialized) {
	_list.clear();
	if (serialized.isEmpty()) {
		DEBUG_LOG(("Suggestions: Bad RecentPeers local, empty."));
		return;
	}
	auto stream = Serialize::ByteArrayReader(serialized);
	auto streamAppVersion = quint32();
	auto count = quint32();
	stream >> streamAppVersion >> count;
	if (!stream.ok()) {
		DEBUG_LOG(("Suggestions: Bad RecentPeers local, not ok."));
		return;
	}
	DEBUG_LOG(("Suggestions: "
		"Start RecentPeers read, count: %1, version: %2."
		).arg(count
		).arg(streamAppVersion));
	_list.reserve(count);
	for (auto i = 0; i != int(count); ++i) {
		const auto streamPosition = stream.underlying().device()->pos();
		auto skipped = false;
		const auto peer = Serialize::readPeer(
			_session,
			streamAppVersion,
			stream,
			&skipped);
		if (stream.ok() && skipped) {
			continue;
		} else if (stream.ok() && peer) {
			_list.push_back(peer);
		} else {
			_list.clear();
			DEBUG_LOG(("Suggestions: Failed RecentPeers reading %1 / %2."
				).arg(i + 1
				).arg(count));
			DEBUG_LOG(("Failed bytes: %1.").arg(
				QString::fromUtf8(serialized.mid(streamPosition).toHex())));
			return;
		}
	}
	DEBUG_LOG(
		("Suggestions: RecentPeers read OK, count: %1").arg(_list.size()));
}

std::vector<not_null<Thread*>> RecentPeers::collectChatOpenHistory() const {
	_session->local().readSearchSuggestions();
	auto result = std::vector<not_null<Thread*>>();
	result.reserve(_opens.size());
	for (const auto &weak : _opens) {
		if (const auto thread = weak.get()) {
			result.push_back(thread);
		}
	}
	return result;
}

void RecentPeers::chatOpenPush(not_null<Thread*> thread) {
	_opens.erase(
		ranges::remove(_opens, nullptr, &base::weak_ptr<Thread>::get),
		end(_opens));
	const auto i = ranges::find(
		_opens,
		thread.get(),
		&base::weak_ptr<Thread>::get);
	if (i == end(_opens)) {
		while (_opens.size() >= kMaxRememberedOpenChats) {
			_opens.pop_back();
		}
		_opens.insert(begin(_opens), base::make_weak(thread));
	} else if (i != begin(_opens)) {
		ranges::rotate(begin(_opens), i, i + 1);
	}
}

void RecentPeers::chatOpenRemove(not_null<Thread*> thread) {
	_opens.erase(
		ranges::remove(_opens, thread.get(), &base::weak_ptr<Thread>::get),
		end(_opens));
}

void RecentPeers::chatOpenKeepUserpics(
		base::flat_map<not_null<PeerData*>, Ui::PeerUserpicView> userpics) {
	_chatOpenUserpicsCache = std::move(userpics);
}

} // namespace Data
