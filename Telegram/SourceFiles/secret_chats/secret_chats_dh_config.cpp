#include "secret_chats/secret_chats_dh_config.h"

#include "apiwrap.h"
#include "base/openssl_help.h"
#include "main/main_session.h"
#include "mtproto/mtproto_dh_utils.h"
#include "secret_chats/secret_chats_instance.h"
#include "storage/storage_account.h"

namespace SecretChats {

Task<bool> CheckDhConfig(
		not_null<Main::Session*> session,
		bytes::const_span prime,
		int g) {
	const auto result = std::make_shared<bool>(false);
	co_await session->local().secretChatQueue().wait([
		result,
		value = bytes::make_vector(prime),
		g
	](FnMut<void()> done) mutable {
		crl::async([
			result,
			value = std::move(value),
			g,
			done = std::move(done)
		]() mutable {
			*result = MTP::IsPrimeAndGood(value, g);
			done();
		});
	});
	co_return *result;
}

void Instance::withDhConfig(
		DhConfigUser done,
		Fn<void(const QString &)> fail) {
	if (_dhWaiters.size() >= Storage::SecretChatQueue::kMaxJobs) {
		fail(u"Too many pending secret chat requests."_q);
		return;
	}
	_dhWaiters.emplace_back(std::move(done), std::move(fail));
	if (!_dhRequestId) {
		requestDhConfig();
	}
}

void Instance::failDhConfig(const QString &error) {
	_dhRequestId = 0;
	const auto waiters = base::take(_dhWaiters);
	for (const auto &[done, fail] : waiters) {
		fail(error);
	}
}

void Instance::requestDhConfig() {
	Expects(!_dhWaiters.empty());

	_dhRequestId = _session->api().request(
		MTPmessages_GetDhConfig(
			MTP_int(_dhConfig.version),
			MTP_int(MTP::ModExpFirst::kRandomPowerSize)
		)).done([=](const MTPmessages_DhConfig &result) {
		const auto size = result.match([](const MTPDmessages_dhConfig &data) {
			return size_t(data.vp().v.size())
				+ size_t(data.vrandom().v.size());
		}, [](const MTPDmessages_dhConfigNotModified &data) {
			return size_t(data.vrandom().v.size());
		});
		const auto submit = [=] { return processDhConfig(result); };
		if (!_closing
			&& !postControl(submit, size)
			&& !enqueue(submit, size)) {
			if (size > Storage::SecretChatQueue::kMaxBytes) {
				failDhConfig(u"Bad DH config received."_q);
			} else {
				_pendingDhConfig = std::make_unique<MTPmessages_DhConfig>(
					result);
				scheduleDeletionRetry();
			}
		}
	}).fail([=](const MTP::Error &error) {
		failDhConfig(error.type());
	}).send();
}

Task<> Instance::processDhConfig(const MTPmessages_DhConfig &result) {
	const auto bad = [&] { failDhConfig(u"Bad DH config received."_q); };
	const auto random = result.match([](const auto &data) {
		return bytes::make_span(data.vrandom().v);
	});
	if (random.size() != MTP::ModExpFirst::kRandomPowerSize) {
		bad();
		co_return;
	}
	if (result.type() == mtpc_messages_dhConfig) {
		const auto &data = result.c_messages_dhConfig();
		auto prime = bytes::make_vector(data.vp().v);
		const auto g = data.vg().v;
		const auto digest = openssl::Sha256(bytes::object_as_span(&g), prime);
		const auto hash = QByteArray(
			reinterpret_cast<const char*>(digest.data()),
			digest.size());
		auto &local = _session->local();
		if (local.secretChatsDhVerified() != hash) {
			if (!co_await CheckDhConfig(_session, prime, g)) {
				LOG(("SecretChats Error: bad p/g in dhConfig."));
				bad();
				co_return;
			}
			co_await local.setSecretChatsDhVerified(hash);
		}
		_dhConfig.g = g;
		_dhConfig.p = std::move(prime);
		_dhConfig.version = data.vversion().v;
	} else if (!_dhConfig.g || _dhConfig.p.empty()) {
		bad();
		co_return;
	}

	Assert(!_dhWaiters.empty());
	auto done = std::move(_dhWaiters.front().first);
	_dhWaiters.erase(_dhWaiters.begin());
	_dhRequestId = 0;
	if (!_dhWaiters.empty()) {
		requestDhConfig();
	}
	auto copy = bytes::make_vector(random);
	const auto wipe = gsl::finally([&] {
		bytes::set_with_const(copy, gsl::byte());
	});
	co_await done(_dhConfig, copy);
}

} // namespace SecretChats
