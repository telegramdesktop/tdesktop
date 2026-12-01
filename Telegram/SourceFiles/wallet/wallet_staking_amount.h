/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "wallet/wallet_session_staking.h"

namespace Main {
class SessionShow;
} // namespace Main

namespace Ui {
class GenericBox;
} // namespace Ui

namespace Wallet {

struct StakingAmountArgs {
	StakingKind kind = StakingKind::Stake;
	std::shared_ptr<Main::SessionShow> show;
	rpl::producer<std::optional<StakingInfo>> info;
	Fn<void()> about;
	Fn<void()> accepted;
};

[[nodiscard]] bool StakingAmountOffered(
	const std::optional<StakingInfo> &info,
	StakingKind kind);

void StakingAmountBox(
	not_null<Ui::GenericBox*> box,
	StakingAmountArgs &&args);

} // namespace Wallet
