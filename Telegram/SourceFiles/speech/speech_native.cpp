/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_native.h"

#include "platform/platform_specific.h"

#ifndef TDESKTOP_DISABLE_SPEECH_NATIVE
#include <tinyasr.h>
#include <tinylid.h>
#endif // !TDESKTOP_DISABLE_SPEECH_NATIVE

#include <string_view>

namespace Speech {
namespace {

#ifndef TDESKTOP_DISABLE_SPEECH_NATIVE

constexpr auto kMaxThreads = 4;
constexpr auto kErrorLength = 256;

[[nodiscard]] uint32 Threads() {
	static const auto result = std::clamp(
		Platform::PerformanceCoreCount(),
		1,
		kMaxThreads);
	return uint32(result);
}

[[nodiscard]] const uint8_t *Bytes(const QByteArray &data) {
	return reinterpret_cast<const uint8_t*>(data.constData());
}

[[nodiscard]] bool VadError(std::string_view error) {
	// tinyasr_load parses the recognizer first, then the VAD.
	constexpr auto kPrefixes = std::array<std::string_view, 4>{
		"no VAD model",
		"not an ONNX model",
		"ONNX model:",
		"silero_vad.onnx:",
	};
	return ranges::any_of(kPrefixes, [&](std::string_view prefix) {
		return error.starts_with(prefix);
	});
}

#endif // !TDESKTOP_DISABLE_SPEECH_NATIVE

} // namespace

int32 LibraryVersion() {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return 0;
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	return int32(tinyasr_version());
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

LoadedModels LoadRecognizer(const QByteArray &model, const QByteArray &vad) {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return { .error = LoadError::Unavailable };
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	if (model.isEmpty()) {
		LOG(("Speech Error: the recognizer file is empty."));
		return { .error = LoadError::Model };
	} else if (vad.isEmpty()) {
		LOG(("Speech Error: the VAD file is empty."));
	}
	auto error = std::array<char, kErrorLength>();
	const auto models = tinyasr_load(
		Bytes(model),
		size_t(model.size()),
		Bytes(vad),
		size_t(vad.size()),
		error.data(),
		error.size());
	if (!models) {
		LOG(("Speech Error: tinyasr_load failed: %1."
			).arg(QString::fromUtf8(error.data())));
		return {
			.error = (VadError(error.data())
				? LoadError::Vad
				: LoadError::Model),
		};
	}
	tinyasr_set_threads(models, Threads());
	auto result = LoadedModels{
		.recognizer = std::shared_ptr<tinyasr_models>(models, tinyasr_free),
	};
	const auto count = tinyasr_lang_count(models);
	for (auto i = uint32(); i != count; ++i) {
		if (const auto code = tinyasr_lang(models, i)) {
			result.codes.push_back(QString::fromUtf8(code));
		}
	}
	return result;
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

LoadedModels LoadLanguageIdentifier(const QByteArray &model) {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return { .error = LoadError::Unavailable };
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	const auto loaded = model.isEmpty()
		? nullptr
		: tinylid_load(Bytes(model), size_t(model.size()));
	if (!loaded) {
		LOG(("Speech Error: tinylid_load failed for %1 bytes."
			).arg(model.size()));
		return { .error = LoadError::Model };
	}
	auto result = LoadedModels{
		.languageIdentifier = std::shared_ptr<TinylidModel>(
			loaded,
			tinylid_free),
	};
	const auto count = tinylid_num_languages(loaded);
	for (auto i = uint32(); i != count; ++i) {
		if (const auto code = tinylid_language(loaded, i)) {
			result.codes.push_back(QString::fromUtf8(code));
		}
	}
	return result;
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

} // namespace Speech
