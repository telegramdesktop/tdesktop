/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace tgcalls {
class GroupInstanceInterface;
struct GroupInstanceDescriptor;
} // namespace tgcalls

namespace Main {
class Session;
} // namespace Main

namespace Calls::Group {

[[nodiscard]] std::unique_ptr<tgcalls::GroupInstanceInterface> CreateInstance(
	not_null<Main::Session*> session,
	tgcalls::GroupInstanceDescriptor &&descriptor);

[[nodiscard]] bool KeepsTransportOnRejoin(
	not_null<const tgcalls::GroupInstanceInterface*> instance);

} // namespace Calls::Group
