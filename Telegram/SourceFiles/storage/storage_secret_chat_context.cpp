#include "storage/storage_secret_chat_context.h"

#include "base/flat_set.h"

namespace Storage {

struct SecretChatClosing {
	std::shared_ptr<SecretChatContext::Worker> worker;
	FnMut<void()> done;
	bool finished = false;
};

namespace {

struct Stores {
	base::flat_map<QString, std::weak_ptr<SecretChatClosing>> closing;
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

void Close(
		const QString &path,
		const std::shared_ptr<SecretChatClosing> &closing,
		bool logout) {
	closing->worker->with([=](SecretChatStore &store) {
		if (logout) {
			store.logout(path);
		} else {
			store.close();
		}
		crl::on_main([=] {
			auto &stores = Registry();
			const auto i = stores.closing.find(path);
			if (i != stores.closing.end() && i->second.lock() == closing) {
				stores.closing.erase(i);
			}
			closing->finished = true;
			if (auto done = std::move(closing->done)) {
				done();
			}
			--stores.pending;
			CheckExit();
		});
	});
}

} // namespace

SecretChatContext::SecretChatContext(const QString &path)
: _path(path)
, _worker(std::make_shared<Worker>()) {
	auto &stores = Registry();
	stores.active.emplace(this);
	if (auto previous = stores.closing.take(path)) {
		_previous = *previous;
		const auto queued = queue.post([=]() -> SecretChats::Task<> {
			if (const auto wait = _previous.lock(); wait && !wait->finished) {
				co_await queue.wait([&](FnMut<void()> done) {
					wait->done = std::move(done);
				});
			}
			_previous.reset();
		});
		Assert(queued);
	}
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
	const auto closing = std::make_shared<SecretChatClosing>();
	closing->worker = std::move(_worker);
	Registry().closing[_path] = closing;
	++Registry().pending;
	auto start = [
		path = _path,
		closing,
		logout,
		drain = std::move(drainMedia)
	]() mutable {
		if (drain) {
			drain([=] { Close(path, closing, logout); });
		} else {
			Close(path, closing, logout);
		}
	};
	if (const auto previous = _previous.lock()
		; previous && !previous->finished) {
		previous->done = std::move(start);
	} else {
		start();
	}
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
