#include "secret_chats/secret_chats_protocol.h"

namespace SecretChats {

bool ProtocolTransaction::active() const {
	return _effects != nullptr;
}

Task<bool> ProtocolTransaction::commit(
		not_null<base::has_weak_ptr*> owner,
		ChatState &state,
		base::flat_map<uint64, int> &sendRetries,
		const Fn<Task<bool>()> &operation,
		const Fn<Task<bool>()> &persist,
		const Fn<Task<bool>(Fn<Task<bool>()>)> &transaction) {
	const auto apply = [&]() -> Task<bool> {
		if (!co_await operation()) {
			co_return false;
		}
		co_return co_await persist();
	};
	if (active()) {
		co_return co_await transaction(apply);
	}

	auto previous = state;
	const auto wipe = gsl::finally([&] { WipeState(previous); });
	auto retries = sendRetries;
	auto effects = std::vector<Fn<Task<>()>>();
	{
		_previous = &previous;
		_effects = &effects;
		const auto reset = gsl::finally([&] {
			_previous = nullptr;
			_effects = nullptr;
		});
		if (!co_await transaction(apply)) {
			std::swap(state, previous);
			std::swap(sendRetries, retries);
			co_return false;
		}
	}
	const auto weak = base::make_weak(owner);
	for (auto &effect : effects) {
		if (!weak) {
			break;
		}
		co_await effect();
	}
	co_return true;
}

void ProtocolTransaction::afterCommit(Fn<void()> effect) {
	if (_effects) {
		defer([effect = std::move(effect)]() -> Task<> {
			effect();
			co_return;
		});
	} else {
		effect();
	}
}

void ProtocolTransaction::defer(Fn<Task<>()> effect) {
	Expects(_effects != nullptr);
	_effects->push_back(std::move(effect));
}

} // namespace SecretChats
