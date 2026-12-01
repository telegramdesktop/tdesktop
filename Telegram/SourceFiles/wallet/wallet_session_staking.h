/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Wallet {

struct TransferItem;

enum class TransferStaking : uchar {
	None,
	Deposit,
	Withdraw,
	WithdrawPending,
};

struct StakingInfo {
	int64 stakedNano = 0;
	int64 pendingNano = 0;
	int64 yearlyNano = 0;
	double apr = 0.;
	TimeId roundClosesAt = 0;
	bool halted = false;
	bool depositsClosed = false;

	friend bool operator==(const StakingInfo &, const StakingInfo &) = default;
};

void ReadStakingAction(
	TransferItem &result,
	const MTPWalletStakingAction &action);

} // namespace Wallet
