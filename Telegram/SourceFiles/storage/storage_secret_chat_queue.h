#pragma once

#include "base/basic_types.h"
#include "secret_chats/secret_chats_task.h"

#include <crl/crl_object_on_queue.h>
#include <tuple>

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

	[[nodiscard]] bool post(Job job, size_t bytes = 0);
	[[nodiscard]] size_t size() const;
	[[nodiscard]] size_t bytes() const;
	void cancel();
	void finish(Fn<void()> drained);

	struct Yield : std::suspend_always {
		SecretChatQueue *queue = nullptr;

		void await_suspend(std::coroutine_handle<> next);
	};

	[[nodiscard]] Yield yield() {
		return { {}, this };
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
			std::shared_ptr<std::optional<Stored>> result;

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
							out->emplace(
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
					return std::move(**result);
				}
			}
		};
		return Request{
			this,
			&object,
			method,
			std::make_tuple(std::move(args)...),
			std::make_shared<std::optional<Stored>>(),
		};
	}

private:
	struct State;

	[[nodiscard]] FnMut<void()> suspend(std::coroutine_handle<> next);

	std::shared_ptr<State> _state;

};

} // namespace Storage
