/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "test/test_call_microphone.h"

#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "webrtc/webrtc_create_adm.h"

#include <tgcalls/group/GroupInstanceImpl.h>
#include <tgcalls/platform/PlatformInterface.h>
#include <api/environment/environment_factory.h>
#include <api/make_ref_counted.h>
#include <modules/audio_device/include/test_audio_device.h>

namespace Test {
namespace {

constexpr auto kSampleRate = 48000;
constexpr auto kPartSamples = kSampleRate / 100;
constexpr auto kBurstSamples = kSampleRate * 300 / 1000;
constexpr auto kPeriodSamples = 2 * kBurstSamples;
constexpr auto kRampSamples = kSampleRate * 5 / 1000;
constexpr auto kAmplitude = 0.25 * 32767.;

int ToneFrequency = 0;

class ToneCapturer final : public webrtc::TestAudioDeviceModule::Capturer {
public:
	explicit ToneCapturer(int frequency);

	int SamplingFrequency() const override;
	int NumChannels() const override;
	bool Capture(webrtc::BufferT<int16_t> *buffer) override;

private:
	const int _frequency = 0;
	int _position = 0;

};

// Recording goes to the test module, everything else - playout included -
// to the call's own device. Both deliver through the same transport.
class ToneMicrophone : public tgcalls::DefaultWrappedAudioDeviceModule {
public:
	ToneMicrophone(
		Webrtc::AudioDeviceModulePtr device,
		Webrtc::AudioDeviceModulePtr recording);

	int32_t RegisterAudioCallback(webrtc::AudioTransport *transport) override;
	int32_t InitRecording() override;
	bool RecordingIsInitialized() const override;
	int32_t StartRecording() override;
	int32_t StopRecording() override;
	bool Recording() const override;

private:
	const Webrtc::AudioDeviceModulePtr _recording;

};

// A sine burst with linear ramps, then silence, so the phase may start over
// with each burst.
[[nodiscard]] int16_t ToneSample(int frequency, int position) {
	if (position >= kBurstSamples) {
		return 0;
	}
	const auto envelope = std::min({
		1.,
		position / float64(kRampSamples),
		(kBurstSamples - position) / float64(kRampSamples),
	});
	const auto phase = 2. * M_PI * frequency * position / kSampleRate;
	return int16_t(std::lround(envelope * kAmplitude * std::sin(phase)));
}

[[nodiscard]] Webrtc::AudioDeviceModulePtr CreateToneMicrophone(
		webrtc::TaskQueueFactory *factory,
		Webrtc::AudioDeviceModulePtr device,
		int frequency) {
	if (!device) {
		return nullptr;
	}
	auto recording = webrtc::TestAudioDeviceModule::Create(
		webrtc::CreateEnvironment(factory),
		std::make_unique<ToneCapturer>(frequency),
		nullptr);
	if (!recording || recording->Init() != 0) {
		LOG(("Test Info: Call microphone tone unavailable, "
			"the capture device is kept."));
		return device;
	}
	return webrtc::make_ref_counted<ToneMicrophone>(
		std::move(device),
		std::move(recording));
}

ToneCapturer::ToneCapturer(int frequency)
: _frequency(frequency) {
}

int ToneCapturer::SamplingFrequency() const {
	return kSampleRate;
}

int ToneCapturer::NumChannels() const {
	return 1;
}

bool ToneCapturer::Capture(webrtc::BufferT<int16_t> *buffer) {
	buffer->SetData(kPartSamples, [&](std::span<int16_t> samples) {
		for (auto &sample : samples) {
			sample = ToneSample(_frequency, _position);
			_position = (_position + 1) % kPeriodSamples;
		}
		return samples.size();
	});
	return true;
}

ToneMicrophone::ToneMicrophone(
	Webrtc::AudioDeviceModulePtr device,
	Webrtc::AudioDeviceModulePtr recording)
: DefaultWrappedAudioDeviceModule(std::move(device))
, _recording(std::move(recording)) {
}

int32_t ToneMicrophone::RegisterAudioCallback(
		webrtc::AudioTransport *transport) {
	const auto result = WrappedInstance()->RegisterAudioCallback(transport);
	return result ? result : _recording->RegisterAudioCallback(transport);
}

int32_t ToneMicrophone::InitRecording() {
	return _recording->InitRecording();
}

bool ToneMicrophone::RecordingIsInitialized() const {
	return _recording->RecordingIsInitialized();
}

int32_t ToneMicrophone::StartRecording() {
	return _recording->StartRecording();
}

int32_t ToneMicrophone::StopRecording() {
	return _recording->StopRecording();
}

bool ToneMicrophone::Recording() const {
	return _recording->Recording();
}

} // namespace

void ApplyCallMicrophoneTone(tgcalls::GroupInstanceDescriptor &descriptor) {
	const auto frequency = ToneFrequency;
	if (!frequency) {
		return;
	}
	LOG(("Test Info: Call microphone replaced by a %1 Hz tone."
		).arg(frequency));
	auto create = std::move(descriptor.createAudioDeviceModule);
	descriptor.createAudioDeviceModule = [=](
			webrtc::TaskQueueFactory *factory) {
		return CreateToneMicrophone(factory, create(factory), frequency);
	};
}

void SetCallMicrophoneTone(int frequency) {
	ToneFrequency = frequency;
}

} // namespace Test

#else // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS

namespace Test {

void ApplyCallMicrophoneTone(tgcalls::GroupInstanceDescriptor &) {
}

} // namespace Test

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
