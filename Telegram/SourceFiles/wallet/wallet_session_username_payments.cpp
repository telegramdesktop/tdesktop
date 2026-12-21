/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_session_username_payments.h"

#include "apiwrap.h"
#include "base/unixtime.h"
#include "data/data_channel.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "storage/serialize_common.h"
#include "storage/storage_account.h"

namespace Wallet {
namespace {

const auto kStorageKey = u"presentation/username-payments"_q;
constexpr auto kFormatVersion = quint32(1);
constexpr auto kCheckDelayMin = 10 * crl::time(1000);
constexpr auto kCheckDelayMax = 600 * crl::time(1000);
constexpr auto kFollowPeriod = TimeId(24 * 3600);

[[nodiscard]] bool ContainsUsername(
		const std::vector<QString> &list,
		const QString &username) {
	return ranges::any_of(list, [&](const QString &name) {
		return SameUsername(name, username);
	});
}

void RemoveUsername(not_null<PeerData*> peer, const QString &username) {
	const auto &list = peer->usernames();
	if (!ContainsUsername(list, username)) {
		return;
	}
	auto updated = Data::Usernames();
	updated.reserve(list.size());
	for (const auto &name : list) {
		if (!SameUsername(name, username)) {
			updated.push_back({
				.username = name,
				.active = true,
				.editable = peer->isUsernameEditable(name),
			});
		}
	}
	if (const auto user = peer->asUser()) {
		user->setUsernames(updated);
	} else if (const auto channel = peer->asChannel()) {
		channel->setUsernames(updated);
		if (channel->username().isEmpty()) {
			channel->removeFlags(ChannelDataFlag::Username);
		}
	}
}

void MoveUsername(
		const QString &username,
		PeerData *from,
		not_null<PeerData*> to) {
	if (from && from != to.get()) {
		RemoveUsername(from, username);
		from->session().api().reloadFullPeer(from);
	}
	if (!ContainsUsername(to->usernames(), username)) {
		to->session().api().reloadFullPeer(to);
	}
}

[[nodiscard]] auto ByUsername(const QString &username) {
	return [=](const auto &record) {
		return SameUsername(record.username, username);
	};
}

} // namespace

bool SameUsername(const QString &a, const QString &b) {
	return (a.compare(b, Qt::CaseInsensitive) == 0);
}

UsernamePayments::UsernamePayments(not_null<Main::Session*> session)
: _session(session)
, _api(&session->mtp())
, _checkTimer([=] { check(); }) {
}

bool UsernamePayments::permitted(const QString &username) const {
	return _permitted.contains(username.toLower());
}

bool UsernamePayments::pending(const QString &username) {
	return !records() || claim(username);
}

bool UsernamePayments::unclear(const QString &username) {
	const auto record = claim(username);
	if (!record) {
		return false;
	}
	auto &wallet = _session->wallet();
	const auto item = wallet.submittedTransaction(record->operationId);
	if (item && item->status == TransferItem::Status::Success) {
		return false;
	}
	const auto fate = wallet.tonConnectSendFate(record->operationId);
	return (fate == TonConnectSendFate::NotExecuted)
		|| (fate == TonConnectSendFate::Absent
			&& base::unixtime::now() - record->posted >= kFollowPeriod);
}

bool UsernamePayments::payable(const UsernamePayment &payment) {
	return !permitted(payment.username)
		&& (!pending(payment.username)
			|| (payment.repeat && unclear(payment.username)));
}

bool UsernamePayments::startAssign(const QString &username) {
	return _assigning.emplace(username.toLower()).second;
}

void UsernamePayments::finishAssign(const QString &username) {
	_assigning.remove(username.toLower());
}

void UsernamePayments::refresh(
		const QString &username,
		bool permitted,
		PeerData *holder) {
	if (permitted) {
		permit(username, holder);
	} else if (claim(username)) {
		schedule();
	}
}

void UsernamePayments::applyAssigned(
		const QString &username,
		PeerData *from,
		not_null<PeerData*> to) {
	const auto key = username.toLower();
	if (const auto requestId = _requests.take(key)) {
		_api.request(*requestId).cancel();
	}
	const auto user = to->asUser();
	const auto bot = user && !user->isSelf();
	if (bot) {
		_permitted.emplace(key);
	}
	if (const auto record = claim(username)) {
		if (bot) {
			remove(username);
		} else {
			record->bot = UserId();
			save(*_records);
		}
	}
	MoveUsername(username, from, to);
}

rpl::producer<UsernameAssignResult> UsernamePayments::results() const {
	return _results.events();
}

TonConnectSendLink UsernamePayments::link(
		const UsernamePayment &payment,
		const std::string &operationId) {
	return {
		.operationId = operationId,
		.handoff = crl::guard(this, [=](const QString &) {
			return payable(payment) && add({
				.username = payment.username,
				.bot = peerToUser(payment.bot->id),
				.operationId = operationId,
				.posted = base::unixtime::now(),
			});
		}),
	};
}

void UsernamePayments::settled(const ServedResult &result) {
	if (result.outcome != ServedOutcome::Refused
		&& result.outcome != ServedOutcome::Rejected) {
		return;
	}
	const auto list = records();
	if (!list) {
		return;
	}
	const auto i = ranges::find(
		*list,
		result.operationId,
		&Record::operationId);
	if (i != end(*list)) {
		const auto username = i->username;
		remove(username);
	}
}

auto UsernamePayments::read() const
-> std::optional<std::vector<Record>> {
	using State = Storage::WalletEngineValue::State;
	const auto value = _session->local().readWalletEngineValue(kStorageKey);
	if (value.state == State::Absent) {
		return std::vector<Record>();
	} else if (value.state != State::Read) {
		return std::nullopt;
	}
	auto stream = Serialize::ByteArrayReader(value.bytes);
	auto version = quint32();
	auto count = quint32();
	stream >> version >> count;
	if (!stream.ok() || version != kFormatVersion) {
		return std::nullopt;
	}
	auto result = std::vector<Record>();
	for (auto i = quint32(0); i != count; ++i) {
		auto username = QString();
		auto bot = quint64();
		auto operationId = QByteArray();
		auto posted = qint32();
		stream >> username >> bot >> operationId >> posted;
		if (!stream.ok()) {
			return std::nullopt;
		}
		result.push_back({
			.username = username,
			.bot = UserId(bot),
			.operationId = operationId.toStdString(),
			.posted = posted,
		});
	}
	return result;
}

std::vector<UsernamePayments::Record> *UsernamePayments::records() {
	if (!_records) {
		_records = read();
		if (!_records) {
			LOG(("Wallet Error: username payments could not be read."));
			return nullptr;
		}
		schedule();
	}
	return &*_records;
}

bool UsernamePayments::save(const std::vector<Record> &records) const {
	auto stream = Serialize::ByteArrayWriter();
	stream << kFormatVersion << quint32(records.size());
	for (const auto &record : records) {
		stream
			<< record.username
			<< quint64(record.bot.bare)
			<< QByteArray::fromStdString(record.operationId)
			<< qint32(record.posted);
	}
	if (!_session->local().writeWalletEngineValue(
			kStorageKey,
			std::move(stream).result())) {
		LOG(("Wallet Error: username payments could not be stored."));
		return false;
	}
	return true;
}

UsernamePayments::Record *UsernamePayments::claim(const QString &username) {
	const auto list = records();
	if (!list) {
		return nullptr;
	}
	const auto i = ranges::find_if(*list, ByUsername(username));
	if (i == end(*list)) {
		return nullptr;
	}
	const auto item = _session->wallet().submittedTransaction(i->operationId);
	if (item && item->status == TransferItem::Status::Failure) {
		remove(username);
		return nullptr;
	}
	return &*i;
}

bool UsernamePayments::add(Record record) {
	const auto known = records();
	if (!known) {
		return false;
	}
	auto list = *known;
	list.erase(
		ranges::remove_if(list, ByUsername(record.username)),
		end(list));
	list.push_back(std::move(record));
	if (!save(list)) {
		return false;
	}
	_records = std::move(list);
	schedule();
	return true;
}

void UsernamePayments::remove(const QString &username) {
	auto &list = *_records;
	list.erase(ranges::remove_if(list, ByUsername(username)), end(list));
	save(list);
}

void UsernamePayments::schedule() {
	const auto now = base::unixtime::now();
	auto delay = crl::time(0);
	for (const auto &record : *_records) {
		const auto age = now - record.posted;
		if (age < kFollowPeriod) {
			const auto wait = std::clamp(
				age * crl::time(1000) / 10,
				kCheckDelayMin,
				kCheckDelayMax);
			delay = delay ? std::min(delay, wait) : wait;
		}
	}
	if (delay) {
		_checkTimer.callOnce(delay);
	} else {
		_checkTimer.cancel();
	}
}

void UsernamePayments::check() {
	const auto now = base::unixtime::now();
	auto usernames = std::vector<QString>();
	for (const auto &record : *_records) {
		if (now - record.posted < kFollowPeriod) {
			usernames.push_back(record.username);
		}
	}
	for (const auto &username : usernames) {
		if (claim(username) && !_requests.contains(username.toLower())) {
			request(username);
		}
	}
	schedule();
}

void UsernamePayments::request(const QString &username) {
	const auto key = username.toLower();
	_requests[key] = _api.request(MTPfragment_GetCollectibleInfo(
		MTP_inputCollectibleUsername(MTP_string(username))
	)).done([=](const MTPfragment_CollectibleInfo &result) {
		_requests.remove(key);
		const auto &data = result.data();
		const auto owner = &_session->data();
		owner->processUsers(data.vusers());
		owner->processChats(data.vchats());
		if (data.is_bot_allowed()) {
			const auto assigned = data.vassigned_to();
			const auto holder = assigned
				? owner->peerLoaded(peerFromMTP(*assigned))
				: nullptr;
			permit(username, holder);
		}
	}).fail([=](const MTP::Error &error) {
		_requests.remove(key);
		LOG(("API Error: fragment.getCollectibleInfo failed for %1: %2"
			).arg(username, error.type()));
	}).send();
}

void UsernamePayments::permit(const QString &username, PeerData *holder) {
	_permitted.emplace(username.toLower());
	const auto record = claim(username);
	if (!record || !startAssign(username)) {
		return;
	}
	const auto bot = _session->data().userLoaded(record->bot);
	remove(username);
	if (bot
		&& bot != holder
		&& bot->botInfo
		&& bot->botInfo->canEditInformation) {
		assign(username, bot, holder);
	} else {
		finishAssign(username);
	}
}

void UsernamePayments::assign(
		const QString &username,
		not_null<UserData*> bot,
		PeerData *holder) {
	_api.request(MTPfragment_AssignUsername(
		MTP_flags(MTPfragment_AssignUsername::Flag::f_peer),
		bot->input(),
		MTP_string(username)
	)).done([=](const MTPfragment_AssignUsernameResult &result) {
		if (result.type() == mtpc_fragment_assignUsernameResultAssigned) {
			applyAssigned(username, holder, bot);
			_results.fire({ .username = username, .to = bot });
		} else {
			LOG(("API Error: fragment.assignUsername asked for a payment "
				"for %1 after its permission.").arg(username));
		}
		finishAssign(username);
	}).fail([=](const MTP::Error &error) {
		LOG(("API Error: fragment.assignUsername failed for %1: %2"
			).arg(username, error.type()));
		_results.fire({ .username = username, .to = bot, .error = error });
		finishAssign(username);
	}).handleAllErrors().send();
}

} // namespace Wallet
