/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "calls/group/calls_group_engine.h"

#include "calls/calls_instance.h"
#include "core/application.h"
#include "main/main_app_config.h"
#include "main/main_session.h"

#include <tgcalls/group/GroupInstanceCustomImpl.h>
#include <tgcalls/group/GroupInstanceReferenceImpl.h>

namespace Calls::Group {
namespace {

constexpr auto kDefaultDredLossPercent = 25;

[[nodiscard]] int DredLossPercent(not_null<Main::Session*> session) {
	const auto &config = session->appConfig();
	const auto key = u"group_call_dred_loss"_q;
	const auto fallback = config.get<bool>(key, true)
		? kDefaultDredLossPercent
		: 0;
	const auto value = config.get<double>(key, fallback);
	return std::isfinite(value)
		? int(base::SafeRound(std::clamp(value, 0., 100.)))
		: kDefaultDredLossPercent;
}

} // namespace

std::unique_ptr<tgcalls::GroupInstanceInterface> CreateInstance(
		not_null<Main::Session*> session,
		tgcalls::GroupInstanceDescriptor &&descriptor) {
	using tgcalls::VideoContentType;
	if (descriptor.videoContentType == VideoContentType::Generic) {
		descriptor.dredFixedPacketLossPercent
			= DredLossPercent(session);
		descriptor.dredReceiveEnabled = true;
		descriptor.opusDnnWeights
			= Core::App().calls().readVoipModel();
	}
	const auto legacy = session->appConfig().get<bool>(
		u"tdesktop_voip_legacy_calls"_q,
		false);
	if (legacy) {
		return std::make_unique<tgcalls::GroupInstanceCustomImpl>(
			std::move(descriptor));
	}
	return std::make_unique<tgcalls::GroupInstanceReferenceImpl>(
		std::move(descriptor));
}

bool KeepsTransportOnRejoin(
		not_null<const tgcalls::GroupInstanceInterface*> instance) {
	using Reference = tgcalls::GroupInstanceReferenceImpl;
	return dynamic_cast<const Reference*>(instance.get()) != nullptr;
}

} // namespace Calls::Group
