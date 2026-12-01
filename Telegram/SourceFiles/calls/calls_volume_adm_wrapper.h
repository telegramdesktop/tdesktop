/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "webrtc/webrtc_create_adm.h"

#include <atomic>
#include <memory>
#include <functional>

namespace Calls {

void ApplyVolumeWithLimiter(int16_t *samples, size_t count, float gain);

[[nodiscard]] Webrtc::AudioDeviceModulePtr WrapAudioDeviceModule(
	Webrtc::AudioDeviceModulePtr impl,
	std::shared_ptr<std::atomic<float>> gain);

[[nodiscard]] auto WrapAudioDeviceModuleCreator(
	std::function<Webrtc::AudioDeviceModulePtr(webrtc::TaskQueueFactory*)> creator,
	std::shared_ptr<std::atomic<float>> gain)
-> std::function<Webrtc::AudioDeviceModulePtr(webrtc::TaskQueueFactory*)>;

} // namespace Calls
