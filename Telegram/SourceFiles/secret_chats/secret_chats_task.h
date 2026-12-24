#pragma once

#include <coroutine>
#include <exception>
#include <optional>
#include <utility>

namespace SecretChats {
namespace details {

template <typename T>
struct TaskResult {
	std::optional<T> result;

	void return_value(T value) {
		result.emplace(std::move(value));
	}

	T take() {
		return std::move(*result);
	}
};

template <>
struct TaskResult<void> {
	void return_void() {
	}

	void take() {
	}
};

} // namespace details

template <typename T = void>
class [[nodiscard]] Task final {
public:
	struct promise_type;
	using Handle = std::coroutine_handle<promise_type>;

	struct promise_type : details::TaskResult<T> {
		std::coroutine_handle<> next;

		Task get_return_object() {
			return Task(Handle::from_promise(*this));
		}

		std::suspend_always initial_suspend() noexcept {
			return {};
		}

		auto final_suspend() noexcept {
			struct Finish : std::suspend_always {
				void await_suspend(Handle h) noexcept {
					if (const auto next = h.promise().next) {
						next.resume();
					}
				}
			};
			return Finish();
		}

		[[noreturn]] void unhandled_exception() {
			std::terminate();
		}
	};

	Task(Task &&other) noexcept
	: _handle(std::exchange(other._handle, {})) {
	}
	~Task() {
		if (_handle) {
			_handle.destroy();
		}
	}

	[[nodiscard]] bool await_ready() const noexcept {
		return _handle.done();
	}
	// MSVC with LTCG can't always do the tail call of a symmetric transfer.
	bool await_suspend(std::coroutine_handle<> next) noexcept {
		_handle.resume();
		if (_handle.done()) {
			return false;
		}
		_handle.promise().next = next;
		return true;
	}
	T await_resume() {
		return _handle.promise().take();
	}
	void start() {
		_handle.resume();
	}

private:
	explicit Task(Handle handle) : _handle(handle) {
	}

	Handle _handle;

};

} // namespace SecretChats
