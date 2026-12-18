#include "storage/storage_secret_chat_queue.h"

#include "secret_chats/secret_chats_encryption.h"

#include <list>

namespace Storage {

struct SecretChatQueue::State {
	struct Entry {
		Job job;
		size_t bytes = 0;
		std::optional<SecretChats::Task<>> active;
		std::coroutine_handle<> next;
	};

	std::list<Entry> jobs;
	size_t bytes = 0;
	bool cancelled = false;
	bool finishing = false;
	Fn<void()> drained;
	bool yielding = false;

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
		} else if (std::exchange(s.yielding, false)) {
			s.jobs.splice(s.jobs.end(), s.jobs, s.jobs.begin());
		} else if (job.active->await_ready()) {
			job.active.reset();
			s.bytes -= job.bytes;
			s.jobs.pop_front();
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

bool SecretChatQueue::post(Job job, size_t bytes) {
	if (_state->finishing
		|| size() >= kMaxJobs
		|| bytes > kMaxBytes - _state->bytes) {
		return false;
	}
	_state->bytes += bytes;
	_state->jobs.push_back({ std::move(job), bytes });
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

} // namespace Storage
