/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;

namespace Data {
struct UniqueGiftBackdrop;
} // namespace Data

namespace Main {
class SessionShow;
} // namespace Main

namespace Ui {
class GenericBox;
} // namespace Ui

namespace Wallet {

struct UsernameAssignment {
	Fn<void()> open;
	rpl::producer<PeerData*> peer;
};

[[nodiscard]] UsernameAssignment AddUsernameAssignedLine(
	not_null<Ui::GenericBox*> box,
	std::shared_ptr<Main::SessionShow> show,
	const QString &username,
	const QString &nft,
	const MTPDfragment_collectibleInfo &data,
	const Data::UniqueGiftBackdrop &backdrop);

void ShowUsernameTargets(
	not_null<QObject*> guard,
	std::shared_ptr<Main::SessionShow> show,
	const QString &username,
	const QString &nft,
	const MTPDfragment_collectibleInfo &data,
	const Data::UniqueGiftBackdrop &backdrop);

} // namespace Wallet
