/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "mtproto/proxy_check.h"

#include "base/invoke_queued.h"
#include "base/timer.h"
#include "mtproto/connection_abstract.h"
#include "mtproto/facade.h"
#include "mtproto/mtproto_dc_options.h"

namespace MTP {
namespace {

using Connection = details::AbstractConnection;
using State = ProxyCheckResult::State;
using Variants = DcOptions::Variants;

class ProxyChecker final : public QObject {
public:
	void start(
		not_null<Instance*> mtproto,
		const ProxyData &proxy,
		bool tryIPv6,
		Fn<void(ProxyCheckResult)> done,
		crl::time timeout);

private:
	void finish(ProxyCheckResult result);

	details::ConnectionPointer _v4;
	details::ConnectionPointer _v6;
	Fn<void(ProxyCheckResult)> _done;
	base::Timer _timer;

};

void ProxyChecker::finish(ProxyCheckResult result) {
	_timer.cancel();
	_v4 = nullptr;
	_v6 = nullptr;
	if (auto done = base::take(_done)) {
		done(result);
	}
}

void ProxyChecker::start(
		not_null<Instance*> mtproto,
		const ProxyData &proxy,
		bool tryIPv6,
		Fn<void(ProxyCheckResult)> done,
		crl::time timeout) {
	_done = std::move(done);
	if (!proxy || proxy.type == ProxyData::Type::Web) {
		InvokeQueued(this, [=] { finish({}); });
		return;
	}
	if (timeout > 0) {
		_timer.setCallback([=] { finish({ State::Unavailable }); });
		_timer.callOnce(timeout);
	}
	const auto connType = (proxy.type == ProxyData::Type::Http)
		? Variants::Http
		: Variants::Tcp;
	const auto dcId = mtproto->mainDcId();
	const auto setup = [&](
			details::ConnectionPointer &checker,
			const bytes::vector &secret) {
		checker = Connection::Create(
			mtproto,
			connType,
			QThread::currentThread(),
			secret,
			proxy);
		const auto raw = checker.get();
		const auto connected = [=] {
			_timer.cancel();
			const auto ping = int(raw->pingTime());
			InvokeQueued(this, [=] { finish({ State::Available, ping }); });
		};
		const auto failed = [=, &checker] {
			checker = nullptr;
			if (!_v4 && !_v6) {
				finish({ State::Unavailable });
			}
		};
		const auto queued = Qt::QueuedConnection;
		connect(raw, &Connection::connected, this, connected);
		connect(raw, &Connection::disconnected, this, failed, queued);
		connect(raw, &Connection::error, this, failed, queued);
	};
	if (proxy.type == ProxyData::Type::Mtproto) {
		const auto secret = proxy.secretFromMtprotoPassword();
		setup(_v4, secret);
		_v4->connectToServer(proxy.host, proxy.port, secret, dcId);
		return;
	}
	const auto options = mtproto->dcOptions().lookup(
		dcId,
		DcType::Regular,
		true);
	const auto tryConnect = [&](
			details::ConnectionPointer &checker,
			Variants::Address address) {
		const auto &list = options.data[address][connType];
		if (list.empty()) {
			return;
		}
		const auto &endpoint = list.front();
		setup(checker, endpoint.secret);
		checker->connectToServer(
			QString::fromStdString(endpoint.ip),
			endpoint.port,
			endpoint.secret,
			dcId);
	};
	tryConnect(_v4, Variants::IPv4);
	if (tryIPv6) {
		tryConnect(_v6, Variants::IPv6);
	}
	if (!_v4 && !_v6) {
		InvokeQueued(this, [=] { finish({}); });
	}
}

} // namespace

rpl::lifetime StartProxyCheck(
		not_null<Instance*> mtproto,
		const ProxyData &proxy,
		bool tryIPv6,
		Fn<void(ProxyCheckResult)> done,
		crl::time timeout) {
	auto lifetime = rpl::lifetime();
	lifetime.make_state<ProxyChecker>()->start(
		mtproto,
		proxy,
		tryIPv6,
		std::move(done),
		timeout);
	return lifetime;
}

} // namespace MTP
