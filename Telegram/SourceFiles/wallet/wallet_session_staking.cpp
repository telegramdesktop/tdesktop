/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_session_staking.h"

#include "wallet/wallet_session.h"

#include <limits>

namespace Wallet {
namespace {

[[nodiscard]] std::optional<int64> YearlyNano(int64 stakedNano, double apr) {
	if (stakedNano < 0 || apr < 0. || !std::isfinite(apr * 1000.)) {
		return std::nullopt;
	}
	const auto yearly = base::SafeRound(double(stakedNano) * apr);
	if (yearly >= std::ldexp(1., std::numeric_limits<int64>::digits)) {
		return std::nullopt;
	}
	return int64(yearly);
}

[[nodiscard]] std::optional<StakingInfo> ParseStakingInfo(
		const MTPwallet_StakingInfo &result) {
	const auto &data = result.data();
	auto info = StakingInfo{
		.stakedNano = int64(data.vstaked().v),
		.pendingNano = int64(data.vpending_ton().v),
		.apr = data.vapr().v,
		.roundClosesAt = data.vround_closes_at().v,
		.halted = data.is_halted(),
		.depositsClosed = data.is_deposits_closed(),
	};
	const auto yearly = YearlyNano(info.stakedNano, info.apr);
	if (!yearly || info.pendingNano < 0) {
		LOG(("Wallet Error: wallet.getStakingInfo sent an unusable answer."));
		return std::nullopt;
	}
	info.yearlyNano = *yearly;
	return info;
}

} // namespace

void ReadStakingAction(
		TransferItem &result,
		const MTPWalletStakingAction &action) {
	switch (action.type()) {
	case mtpc_walletStakingActionDeposit:
		result.staking = TransferStaking::Deposit;
		break;
	case mtpc_walletStakingActionWithdraw:
		result.staking = TransferStaking::Withdraw;
		break;
	case mtpc_walletStakingActionWithdrawPending:
		result.staking = TransferStaking::WithdrawPending;
		break;
	}
}

void Session::requestStakingInfo(
		Fn<void(std::optional<StakingInfo>)> done) {
	cancelStakingInfoRequest();
	const auto generation = _networkGeneration;
	_stakingInfoRequestId = _stateApi.request(
		MTPwallet_GetStakingInfo()
	).done([=](const MTPwallet_StakingInfo &result) {
		_stakingInfoRequestId = 0;
		done((generation == _networkGeneration)
			? ParseStakingInfo(result)
			: std::nullopt);
	}).fail([=](const MTP::Error &error) {
		_stakingInfoRequestId = 0;
		LOG(("Wallet Error: wallet.getStakingInfo failed: %1"
			).arg(error.type()));
		done(std::nullopt);
	}).handleAllErrors().send();
}

void Session::cancelStakingInfoRequest() {
	_stateApi.request(base::take(_stakingInfoRequestId)).cancel();
}

} // namespace Wallet
