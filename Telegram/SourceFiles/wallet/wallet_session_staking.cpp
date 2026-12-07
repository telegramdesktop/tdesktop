/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "wallet/wallet_session_staking.h"

#include "main/main_session.h"
#include "wallet/wallet_session.h"
#include "wallet/wallet_session_served.h"

#include <limits>

namespace Wallet {
namespace {

[[nodiscard]] std::optional<StakingInfo> ParseStakingInfo(
		const MTPwallet_StakingInfo &result) {
	const auto &data = result.data();
	auto info = StakingInfo{
		.stakedNano = int64(data.vstaked().v),
		.availableNano = int64(data.vavailable().v),
		.pendingNano = int64(data.vpending_ton().v),
		.apr = data.vapr().v,
		.roundClosesAt = data.vround_closes_at().v,
		.halted = data.is_halted(),
		.depositsClosed = data.is_deposits_closed(),
	};
	const auto yearly = StakingYearlyNano(info.stakedNano, info.apr);
	if (!yearly || info.pendingNano < 0 || info.availableNano < 0) {
		LOG(("Wallet Error: wallet.getStakingInfo sent an unusable answer."));
		return std::nullopt;
	}
	info.yearlyNano = *yearly;
	return info;
}

[[nodiscard]] std::optional<ServedOperation> StakingOperation(
		const MTPwallet_StakingPrepared &result,
		StakingKind kind,
		int64 amountNano,
		bool all) {
	const auto &data = result.data();
	const auto value = int64(data.vvalue().v);
	const auto &body = data.vbody().v;
	const auto stake = (kind == StakingKind::Stake);
	if (body.isEmpty()
		|| value <= 0
		|| (stake && value <= kStakeGasNano)
		|| (stake && !all && value != amountNano)) {
		return std::nullopt;
	}
	return ServedOperation{
		.messages = { ServedMessage{
			.destination = qs(data.vdestination()),
			.value = value,
			.body = body,
		} },
	};
}

} // namespace

std::optional<int64> StakingYearlyNano(int64 nanos, double apr) {
	if (nanos < 0 || apr < 0. || !std::isfinite(apr * 1000.)) {
		return std::nullopt;
	}
	const auto yearly = base::SafeRound(double(nanos) * apr);
	if (yearly >= std::ldexp(1., std::numeric_limits<int64>::digits)) {
		return std::nullopt;
	}
	return int64(yearly);
}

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

rpl::lifetime Session::requestStakingTransfer(
		StakingKind kind,
		int64 amountNano,
		bool all,
		Fn<void(ServedOperation)> done,
		Fn<void(const MTP::Error &)> fail) {
	using StakeFlag = MTPwallet_Stake::Flag;
	using UnstakeFlag = MTPwallet_Unstake::Flag;
	const auto method = (kind == StakingKind::Stake)
		? u"wallet.stake"_q
		: u"wallet.unstake"_q;
	const auto generation = _networkGeneration;
	const auto answered = [=](const MTPwallet_StakingPrepared &result) {
		if (generation != _networkGeneration) {
			fail(MTP::Error::Local(u"WALLET_CHANGED"_q, method));
			return;
		}
		auto operation = StakingOperation(result, kind, amountNano, all);
		if (!operation) {
			LOG(("Wallet Error: %1 sent an unusable answer.").arg(method));
			fail(MTP::Error::Local(u"STAKING_ANSWER_INVALID"_q, method));
			return;
		}
		done(std::move(*operation));
	};
	const auto failed = [=](const MTP::Error &error) {
		LOG(("Wallet Error: %1 failed: %2").arg(method, error.type()));
		fail(error);
	};
	const auto send = [&](auto request) {
		return _stateApi.request(
			std::move(request)
		).done(answered).fail(failed).handleAllErrors().send();
	};
	const auto requestId = (kind == StakingKind::Stake)
		? send(MTPwallet_Stake(
			MTP_flags(all ? StakeFlag::f_stake_all : StakeFlag()),
			MTP_long(amountNano)))
		: send(MTPwallet_Unstake(
			MTP_flags(all ? UnstakeFlag::f_withdraw_all : UnstakeFlag()),
			MTP_long(amountNano)));
	return rpl::lifetime(crl::guard(_session, [=, this] {
		_stateApi.request(requestId).cancel();
	}));
}

} // namespace Wallet
