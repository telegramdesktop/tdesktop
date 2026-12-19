#include "storage/storage_secret_chat_context.h"

#include "base/call_delayed.h"
#include "base/flat_set.h"
#include "storage/file_download_secret.h"

namespace Storage {

struct SecretChatClosing {
	std::shared_ptr<SecretChatContext::Worker> worker;
	FnMut<void()> done;
	FnMut<void(bool)> erased;
	bool finished = false;
};

namespace {

struct Stores {
	base::flat_map<QString, std::weak_ptr<SecretChatClosing>> closing;
	base::flat_set<SecretChatContext*> active;
	base::flat_map<QString, QByteArray> failed;
	int pending = 0;
	Fn<void()> exit;
};

[[nodiscard]] Stores &Registry() {
	static auto stores = Stores();
	return stores;
}

void CheckExit() {
	auto &stores = Registry();
	if (!stores.pending && stores.exit) {
		crl::on_main(std::exchange(stores.exit, {}));
	}
}

void Close(
		const QString &path,
		const std::shared_ptr<SecretChatClosing> &closing,
		bool logout,
		int attempt = 0) {
	const auto expected = SecretChatContext::FailedLogout(path);
	closing->worker->with([=](SecretChatStore &store) {
		using Result = SecretChatStore::EraseResult;
		const auto result = logout
			? store.logout(path, expected)
			: Result::Done;
		const auto anchor = store.logoutAnchor();
		const auto retry = (result == Result::Busy && attempt < 4);
		if (!retry) {
			if (result != Result::Done) {
				store.markInterruptedLogout();
			}
			store.close();
		}
		crl::on_main([=] {
			if (retry) {
				base::call_delayed(50 << attempt, [=] {
					Close(path, closing, true, attempt + 1);
				});
				return;
			}
			auto &stores = Registry();
			if (result != Result::Done) {
				stores.failed.emplace(path, anchor);
				LOG(("SecretChats Error: logout cleanup incomplete."));
			} else if (logout) {
				stores.failed.remove(path);
			}
			const auto i = stores.closing.find(path);
			if (i != stores.closing.end() && i->second.lock() == closing) {
				stores.closing.erase(i);
			}
			closing->finished = true;
			if (auto done = std::move(closing->done)) {
				done();
			}
			if (auto erased = std::move(closing->erased)) {
				erased(result == Result::Done);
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

std::optional<QByteArray> SecretChatContext::FailedLogout(
		const QString &path) {
	const auto &failed = Registry().failed;
	const auto i = failed.find(path);
	return (i == failed.end()) ? std::nullopt : std::optional(i->second);
}

void SecretChatContext::blockInterruptedLogout(QByteArray anchor) {
	Registry().failed.emplace(_path, std::move(anchor));
}

SecretChats::Task<bool> SecretChatContext::retryLogout() {
	const auto expected = FailedLogout(_path);
	if (!expected || expected->isEmpty()) {
		co_return false;
	}
	const auto ok = co_await call(
		[](
			SecretChatStore &store,
			QString path,
			std::optional<QByteArray> expected) {
		const auto result = store.logout(path, std::move(expected));
		store.close();
		return result == SecretChatStore::EraseResult::Done;
	},
		_path,
		expected);
	if (ok && FailedLogout(_path) == expected) {
		Registry().failed.remove(_path);
		co_return true;
	}
	co_return false;
}

void SecretChatContext::reset(bool logout, FnMut<void(bool)> erased) {
	if (!_worker) {
		if (logout) {
			SecretChatContext{ _path }.reset(true, std::move(erased));
		}
		return;
	}
	Registry().active.remove(this);
	files.cancel();
	files.finish(nullptr);
	queue.cancel();
	queue.finish(nullptr);
	const auto closing = std::make_shared<SecretChatClosing>();
	closing->worker = std::move(_worker);
	closing->erased = std::move(erased);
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
	CancelSecretDownloads();
	auto &stores = Registry();
	if (!stores.pending && stores.active.empty()) {
		return false;
	}
	stores.exit = std::move(retry);
	const auto active = stores.active;
	for (const auto context : active) {
		context->files.cancel();
		context->files.finish(nullptr);
		context->queue.finish([=] { context->reset(false); });
	}
	return true;
}

} // namespace Storage
