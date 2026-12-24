/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace Gram {
struct NftItem;
} // namespace Gram

namespace Main {
class SessionShow;
} // namespace Main

namespace Ui {
class GenericBox;
class PopupMenu;
} // namespace Ui

namespace Wallet {

class CollectibleMedia;

void CollectibleUsernameBox(
	not_null<Ui::GenericBox*> box,
	std::shared_ptr<Main::SessionShow> show,
	std::shared_ptr<CollectibleMedia> media,
	const Gram::NftItem &item,
	const QString &sellUrl,
	const MTPfragment_CollectibleInfo &info);

void CollectibleUsernameInfoBox(
	not_null<Ui::GenericBox*> box,
	std::shared_ptr<Main::SessionShow> show,
	const QString &username,
	const MTPfragment_CollectibleInfo &info);

void FillCollectibleUsernameMenu(
	not_null<Ui::PopupMenu*> menu,
	std::shared_ptr<Main::SessionShow> show,
	std::shared_ptr<CollectibleMedia> media,
	const Gram::NftItem &item,
	Fn<void()> open);

void ShowCollectibleUsernameTargets(
	not_null<QObject*> guard,
	std::shared_ptr<Main::SessionShow> show,
	const Gram::NftItem &item,
	const MTPfragment_CollectibleInfo &info);

} // namespace Wallet
