/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flat_map.h"
#include "base/flat_set.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "mtproto/sender.h"
#include "wallet/wallet_session_served.h"

class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Wallet {

struct UsernameAssignResult {
	QString username;
	not_null<PeerData*> to;
	std::optional<MTP::Error> error;
};

[[nodiscard]] bool SameUsername(const QString &a, const QString &b);

class UsernamePayments final : public base::has_weak_ptr {
public:
	explicit UsernamePayments(not_null<Main::Session*> session);

	[[nodiscard]] bool permitted(const QString &username) const;
	[[nodiscard]] bool pending(const QString &username);
	[[nodiscard]] bool unclear(const QString &username);
	[[nodiscard]] bool payable(const UsernamePayment &payment);

	[[nodiscard]] bool startAssign(const QString &username);
	void finishAssign(const QString &username);
	void refresh(
		const QString &username,
		bool permitted,
		PeerData *holder);
	void applyAssigned(
		const QString &username,
		PeerData *from,
		not_null<PeerData*> to);
	[[nodiscard]] rpl::producer<UsernameAssignResult> results() const;

	[[nodiscard]] TonConnectSendLink link(
		const UsernamePayment &payment,
		const std::string &operationId);
	void settled(const ServedResult &result);

private:
	struct Record {
		QString username;
		UserId bot;
		std::string operationId;
		TimeId posted = 0;
	};

	[[nodiscard]] std::optional<std::vector<Record>> read() const;
	[[nodiscard]] std::vector<Record> *records(); // null if unreadable
	bool save(const std::vector<Record> &records) const;
	[[nodiscard]] Record *claim(const QString &username);
	[[nodiscard]] bool add(Record record);
	void remove(const QString &username);
	void schedule();
	void check();
	void request(const QString &username);
	void permit(const QString &username, PeerData *holder);
	void assign(
		const QString &username,
		not_null<UserData*> bot,
		PeerData *holder);

	const not_null<Main::Session*> _session;
	MTP::Sender _api;
	base::Timer _checkTimer;
	std::optional<std::vector<Record>> _records;
	base::flat_set<QString> _permitted;
	base::flat_set<QString> _assigning;
	base::flat_map<QString, mtpRequestId> _requests;
	rpl::event_stream<UsernameAssignResult> _results;

};

} // namespace Wallet
