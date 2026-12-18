#include "storage/storage_secret_chat_context.h"

#include "base/flat_set.h"

namespace Storage {
namespace {

using Worker = SecretChatContext::Worker;

struct ClosingStore {
	std::shared_ptr<Worker> worker;
};

struct Stores {
	base::flat_map<QString, std::weak_ptr<ClosingStore>> closing;
	base::flat_set<SecretChatContext*> active;
	int pending = 0;
	Fn<void()> exit;
};

[[nodiscard]] Stores &Registry() {
	static auto stores = Stores();
	return stores;
}

void CheckExit() {
	auto &stores = Registry();
	if (stores.active.empty() && !stores.pending && stores.exit) {
		crl::on_main(std::move(stores.exit));
	}
}

[[nodiscard]] std::shared_ptr<Worker> Acquire(const QString &path) {
	if (auto previous = Registry().closing.take(path)) {
		if (auto closing = previous->lock()) {
			return closing->worker;
		}
	}
	return std::make_shared<Worker>();
}

} // namespace

SecretChatContext::SecretChatContext(const QString &path)
: _path(path)
, _worker(Acquire(path)) {
	Registry().active.emplace(this);
}

SecretChatContext::~SecretChatContext() {
	reset(false);
}

void SecretChatContext::reset(bool logout) {
	if (!_worker) {
		return;
	}
	Registry().active.remove(this);
	queue.cancel();
	queue.finish(nullptr);
	const auto closing = std::make_shared<ClosingStore>(std::move(_worker));
	Registry().closing[_path] = closing;
	++Registry().pending;
	closing->worker->with([path = _path, closing, logout](
			SecretChatStore &store) {
		if (logout) {
			store.logout(path);
		} else {
			store.close();
		}
		crl::on_main([path, closing] {
			const auto i = Registry().closing.find(path);
			if (i != Registry().closing.end()
				&& i->second.lock() == closing) {
				Registry().closing.erase(i);
			}
			--Registry().pending;
			CheckExit();
		});
	});
}

FnMut<void()> SecretChatContext::HoldExit() {
	++Registry().pending;
	return [] {
		--Registry().pending;
		CheckExit();
	};
}

bool SecretChatContext::PreventExit(Fn<void()> retry) {
	auto &stores = Registry();
	if (!stores.pending && stores.active.empty()) {
		return false;
	}
	stores.exit = std::move(retry);
	const auto active = stores.active;
	for (const auto context : active) {
		context->queue.finish([=] { context->reset(false); });
	}
	return true;
}

} // namespace Storage
