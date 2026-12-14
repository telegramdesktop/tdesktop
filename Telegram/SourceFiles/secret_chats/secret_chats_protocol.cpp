#include "secret_chats/secret_chats_protocol.h"

namespace SecretChats {

bool ProtocolTransaction::active() const {
	return _effects != nullptr;
}

bool ProtocolTransaction::commit(
		not_null<base::has_weak_ptr*> owner,
		ChatState &state,
		base::flat_map<uint64, int> &sendRetries,
		const Fn<bool()> &operation,
		const Fn<bool()> &persist,
		const Fn<bool(const Fn<bool()>&)> &transaction) {
	const auto apply = [&] { return operation() && persist(); };
	if (active()) {
		return transaction(apply);
	}

	auto previous = state;
	const auto wipe = gsl::finally([&] { WipeState(previous); });
	auto retries = sendRetries;
	auto effects = std::vector<Fn<void()>>();
	const auto committed = transaction([&] {
		_effects = &effects;
		const auto reset = gsl::finally([&] { _effects = nullptr; });
		return apply();
	});
	if (!committed) {
		std::swap(state, previous);
		std::swap(sendRetries, retries);
		return false;
	}
	const auto weak = base::make_weak(owner);
	for (auto &effect : effects) {
		if (!weak) {
			break;
		}
		effect();
	}
	return true;
}

void ProtocolTransaction::afterCommit(Fn<void()> effect) {
	if (_effects) {
		_effects->push_back(std::move(effect));
	} else {
		effect();
	}
}

} // namespace SecretChats
