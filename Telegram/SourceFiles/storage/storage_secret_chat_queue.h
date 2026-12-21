#pragma once

#include "base/basic_types.h"
#include "secret_chats/secret_chats_task.h"

#include <crl/crl_object_on_queue.h>
#include <tuple>

namespace SecretChats {
struct OutboxOp;
} // namespace SecretChats

namespace Storage {

class SecretChatQueue final {
public:
	using Job = FnMut<SecretChats::Task<>()>;
	static constexpr auto kMaxJobs = size_t(1024);
	static constexpr auto kMaxBytes = size_t(16 * 1024 * 1024);

	SecretChatQueue();
	SecretChatQueue(const SecretChatQueue &) = delete;
	SecretChatQueue &operator=(const SecretChatQueue &) = delete;
	~SecretChatQueue();

	enum class Kind {
		Regular,
		Live,
		View,
		Maintenance,
		Control,
		Difference,
		File,
		FilePreparation,
		Recovery,
	};

	[[nodiscard]] bool canPost(size_t bytes, Kind kind) const;
	[[nodiscard]] bool post(
		Job job,
		size_t bytes = 0,
		Kind kind = Kind::Regular);
	[[nodiscard]] size_t size() const;
	[[nodiscard]] size_t bytes() const;
	[[nodiscard]] uint64 lastTicket() const;
	[[nodiscard]] bool extendLast(uint64 ticket, size_t bytes);
	void cancel();
	void finish(Fn<void()> drained);

	struct Yield : std::suspend_always {
		SecretChatQueue *queue = nullptr;

		void await_suspend(std::coroutine_handle<> next);
	};

	[[nodiscard]] Yield yield() {
		return { {}, this };
	}

	struct LocalTurn : std::suspend_always {
		SecretChatQueue *queue = nullptr;

		bool await_suspend(std::coroutine_handle<> next);
	};

	[[nodiscard]] LocalTurn allowLocalWork(bool enabled = true) {
		return { {}, enabled ? this : nullptr };
	}

	struct Callback : std::suspend_always {
		SecretChatQueue *queue = nullptr;
		FnMut<void(FnMut<void()>)> start;

		void await_suspend(std::coroutine_handle<> next);
	};

	[[nodiscard]] Callback wait(FnMut<void(FnMut<void()>)> start) {
		return { {}, this, std::move(start) };
	}

	template <typename Object, typename Method, typename ...Args>
	[[nodiscard]] auto call(
			crl::object_on_queue<Object> &object,
			Method method,
			Args ...args) {
		static_assert(std::is_member_function_pointer_v<Method>
			|| std::is_empty_v<Method>);
		static_assert((!std::is_pointer_v<Args> && ...));
		using Result = std::invoke_result_t<Method, Object&, Args...>;
		using Stored = std::conditional_t<
			std::is_void_v<Result>,
			bool,
			Result>;
		static_assert(!std::is_reference_v<Result>);
		struct Request {
			SecretChatQueue *queue = nullptr;
			crl::object_on_queue<Object> *object = nullptr;
			Method method;
			std::tuple<Args...> arguments;
			std::shared_ptr<Reply<Stored>> result;

			bool await_ready() const noexcept {
				return false;
			}
			void await_suspend(std::coroutine_handle<> next) {
				object->with([
					resume = queue->suspend(next),
					method = method,
					args = std::move(arguments),
					out = result
				](Object &store) mutable {
					std::apply(
						[&](auto &&...values) {
						if constexpr (std::is_void_v<Result>) {
							std::invoke(method, store, std::move(values)...);
						} else {
							out->value.emplace(
								std::invoke(
									method,
									store,
									std::move(values)...));
						}
					},
						std::move(args));
					crl::on_main(std::move(resume));
				});
			}
			Result await_resume() {
				if constexpr (!std::is_void_v<Result>) {
					return std::move(*result->value);
				}
			}
		};
		return Request{
			this,
			&object,
			method,
			std::make_tuple(std::move(args)...),
			std::make_shared<Reply<Stored>>(),
		};
	}

private:
	struct State;

	static void wipe(std::optional<QByteArray> &data);
	static void wipe(std::optional<std::vector<QByteArray>> &data);
	static void wipe(
		std::optional<std::pair<QByteArray, QByteArray>> &session);
	static void wipe(std::pair<bool, std::vector<QByteArray>> &rows);
	static void wipe(
		std::pair<bool, std::vector<SecretChats::OutboxOp>> &outbox);

	template <typename T>
	struct Reply {
		std::optional<T> value;

		~Reply() {
			if constexpr (requires(T &data) { wipe(data); }) {
				if (value) {
					wipe(*value);
				}
			}
		}
	};

	[[nodiscard]] FnMut<void()> suspend(std::coroutine_handle<> next);

	std::shared_ptr<State> _state;

};

} // namespace Storage
