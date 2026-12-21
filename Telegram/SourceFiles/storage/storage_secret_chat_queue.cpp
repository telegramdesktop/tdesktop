#include "storage/storage_secret_chat_queue.h"

#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_store.h"

#include <array>
#include <list>

namespace Storage {

struct SecretChatQueue::State {
	struct Entry {
		Job job;
		size_t bytes = 0;
		Kind kind = Kind::Regular;
		uint64 ticket = 0;
		size_t count = 1;
		std::optional<SecretChats::Task<>> active;
		std::coroutine_handle<> next;
	};

	struct Usage {
		size_t count = 0;
		size_t bytes = 0;
	};

	std::array<Usage, size_t(Kind::Recovery) + 1> usage = {};
	std::list<Entry> jobs;
	uint64 lastTicket = 0;
	size_t bytes = 0;
	bool cancelled = false;
	bool finishing = false;
	Fn<void()> drained;
	bool yielding = false;
	bool servingLocal = false;

	[[nodiscard]] Usage &usedBy(Kind kind) {
		return usage[size_t(kind == Kind::Live ? Kind::Regular : kind)];
	}

	bool promoteLocal(std::list<Entry>::iterator first) {
		if (!usedBy(Kind::View).count && !usedBy(Kind::Maintenance).count) {
			return false;
		}
		auto i = first;
		while (i != jobs.end() && i->kind == Kind::Live && !i->active) {
			++i;
		}
		if (i == jobs.end()
			|| i->active
			|| (i->kind != Kind::View && i->kind != Kind::Maintenance)) {
			return false;
		}
		jobs.splice(jobs.begin(), jobs, i);
		return true;
	}

	static void run(const std::shared_ptr<State> &state) {
		auto &s = *state;
		auto &job = s.jobs.front();
		if (job.active) {
			std::exchange(job.next, {}).resume();
		} else {
			job.active.emplace(job.job());
			job.active->start();
		}
		if (s.cancelled) {
			return;
		} else if (std::exchange(s.servingLocal, false)) {
			crl::on_main(continuation(state));
			return;
		} else if (std::exchange(s.yielding, false)) {
			s.jobs.splice(s.jobs.end(), s.jobs, s.jobs.begin());
		} else if (job.active->await_ready()) {
			job.active.reset();
			auto &used = s.usedBy(job.kind);
			used.count -= job.count;
			used.bytes -= job.bytes;
			s.bytes -= job.bytes;
			const auto live = (job.kind == Kind::Live);
			s.jobs.pop_front();
			if (live) {
				s.promoteLocal(s.jobs.begin());
			}
		} else {
			return;
		}
		if (!s.jobs.empty()) {
			crl::on_main(continuation(state));
		} else if (!s.cancelled && s.drained) {
			auto drained = std::move(s.drained);
			drained();
		}
	}

	static FnMut<void()> continuation(const std::shared_ptr<State> &state) {
		return [weak = std::weak_ptr<State>(state)] {
			if (const auto strong = weak.lock()
				; strong && !strong->cancelled) {
				run(strong);
			}
		};
	}
};

SecretChatQueue::SecretChatQueue() : _state(std::make_shared<State>()) {
}

SecretChatQueue::~SecretChatQueue() {
	_state->cancelled = true;
}

void SecretChatQueue::cancel() {
	_state->cancelled = true;
	_state = std::make_shared<State>();
}

void SecretChatQueue::finish(Fn<void()> drained) {
	_state->finishing = true;
	if (size()) {
		_state->drained = std::move(drained);
	} else if (drained) {
		drained();
	}
}

size_t SecretChatQueue::size() const {
	return _state->jobs.size();
}

size_t SecretChatQueue::bytes() const {
	return _state->bytes;
}

uint64 SecretChatQueue::lastTicket() const {
	return _state->lastTicket;
}

bool SecretChatQueue::extendLast(uint64 ticket, size_t bytes) {
	auto &used = _state->usedBy(Kind::Live);
	if (_state->finishing
		|| _state->jobs.empty()
		|| ticket != _state->lastTicket
		|| used.count >= kMaxJobs
		|| bytes > kMaxBytes - used.bytes) {
		return false;
	}
	auto &entry = _state->jobs.back();
	if (entry.ticket != ticket
		|| entry.active
		|| entry.kind != Kind::Live) {
		return false;
	}
	++entry.count;
	++used.count;
	entry.bytes += bytes;
	used.bytes += bytes;
	_state->bytes += bytes;
	return true;
}

bool SecretChatQueue::canPost(size_t bytes, Kind kind) const {
	constexpr auto mb = size_t(1024 * 1024);
	const auto limit = [&]() -> State::Usage {
		switch (kind) {
		case Kind::Live:
		case Kind::Maintenance:
		case Kind::Regular: return { kMaxJobs, kMaxBytes };
		case Kind::View: return { 64, kMaxBytes };
		case Kind::Control: return { 1024, 8 * mb };
		case Kind::Difference: return { 1, 128 * mb };
		case Kind::File: return { 32, 128 * mb };
		case Kind::FilePreparation: return { 128, 128 * mb };
		case Kind::Recovery: return { 1, 0 };
		}
		Unexpected("Storage job type.");
	}();
	auto &used = _state->usedBy(kind);
	const auto singleFile = (kind == Kind::File
			|| kind == Kind::FilePreparation)
		&& !used.count
		&& bytes <= 4000 * mb;
	if (_state->finishing
		|| used.count >= limit.count
		|| (!singleFile
			&& (used.bytes > limit.bytes
				|| bytes > limit.bytes - used.bytes))
		|| bytes > std::numeric_limits<size_t>::max() - _state->bytes) {
		return false;
	}
	return true;
}

bool SecretChatQueue::post(Job job, size_t bytes, Kind kind) {
	if (!canPost(bytes, kind)) {
		return false;
	}
	auto &used = _state->usedBy(kind);
	++used.count;
	used.bytes += bytes;
	_state->bytes += bytes;
	_state->jobs.push_back({
		.job = std::move(job),
		.bytes = bytes,
		.kind = kind,
		.ticket = ++_state->lastTicket,
	});
	if (size() == 1) {
		crl::on_main(State::continuation(_state));
	}
	return true;
}

FnMut<void()> SecretChatQueue::suspend(std::coroutine_handle<> next) {
	auto &job = _state->jobs.front();
	Expects(job.active && !job.next);
	job.next = next;
	return State::continuation(_state);
}

bool SecretChatQueue::LocalTurn::await_suspend(
		std::coroutine_handle<> next) {
	if (!queue) {
		return false;
	}
	auto &state = *queue->_state;
	auto &job = state.jobs.front();
	Expects(job.active && !job.next);
	Expects(job.kind != Kind::View && job.kind != Kind::Maintenance);
	if (!state.promoteLocal(std::next(state.jobs.begin()))) {
		return false;
	}
	job.next = next;
	state.servingLocal = true;
	return true;
}

void SecretChatQueue::Callback::await_suspend(
		std::coroutine_handle<> next) {
	start([resume = queue->suspend(next)]() mutable {
		crl::on_main(std::move(resume));
	});
}

void SecretChatQueue::Yield::await_suspend(std::coroutine_handle<> next) {
	auto &state = *queue->_state;
	auto &job = state.jobs.front();
	Expects(job.active && !job.next);
	job.next = next;
	state.yielding = true;
}

void SecretChatQueue::wipe(std::optional<QByteArray> &data) {
	if (data) {
		SecretChats::WipeAndClear(*data);
	}
}

void SecretChatQueue::wipe(std::optional<std::vector<QByteArray>> &data) {
	if (data) {
		for (auto &row : *data) {
			SecretChats::WipeAndClear(row);
		}
	}
}

void SecretChatQueue::wipe(
		std::optional<std::pair<QByteArray, QByteArray>> &session) {
	if (session) {
		SecretChats::WipeAndClear(session->first);
		SecretChats::WipeAndClear(session->second);
	}
}

void SecretChatQueue::wipe(std::pair<bool, std::vector<QByteArray>> &rows) {
	for (auto &row : rows.second) {
		SecretChats::WipeAndClear(row);
	}
}

void SecretChatQueue::wipe(
		std::pair<bool, std::vector<SecretChats::OutboxOp>> &outbox) {
	for (auto &op : outbox.second) {
		SecretChats::WipeAndClear(op.wrapper);
	}
}

} // namespace Storage
