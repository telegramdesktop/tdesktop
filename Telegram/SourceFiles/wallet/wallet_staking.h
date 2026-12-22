/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Main {
class Session;
class SessionShow;
} // namespace Main

namespace Ui {
class RpWidget;
class TableLayout;
class VerticalLayout;
} // namespace Ui

namespace Wallet {

class InfoIsland;
class StakingCountdown;
struct CollectibleRowLook;
struct TransferItem;

[[nodiscard]] QString StakingRate(double apr);
[[nodiscard]] QString StakingGrams(int64 nanos);
[[nodiscard]] not_null<Ui::RpWidget*> CreateStakingIcon(
	not_null<QWidget*> parent,
	int size,
	const style::icon &glyph);

[[nodiscard]] bool ShowsStaking(const TransferItem &item);
[[nodiscard]] bool ShowsStakingRequest(const TransferItem &item);
[[nodiscard]] CollectibleRowLook ComputeStakingRowLook(
	const TransferItem &item);

void AddStakingDetailsRows(
	not_null<Ui::TableLayout*> table,
	const TransferItem &item);

[[nodiscard]] not_null<StakingCountdown*> CreateStakingCountdown(
	not_null<Main::Session*> session,
	rpl::lifetime &lifetime);

[[nodiscard]] rpl::producer<int64> TotalBalanceNanoValue(
	not_null<Main::Session*> session,
	not_null<StakingCountdown*> countdown);

void AddStakingPendingEntry(
	not_null<InfoIsland*> island,
	std::shared_ptr<Main::SessionShow> show,
	not_null<StakingCountdown*> countdown);

void AddStakingCard(
	not_null<Ui::VerticalLayout*> container,
	std::shared_ptr<Main::SessionShow> show,
	not_null<StakingCountdown*> countdown);

} // namespace Wallet
