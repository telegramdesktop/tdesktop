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
constexpr auto kSampleRate = 16000;

[[nodiscard]] const Platform::CoreCounts &Cores() {
	static const auto result = Platform::CountCores();
	return result;
}

[[nodiscard]] uint32 Threads() {
	return uint32(std::clamp(Cores().performance, 1, kMaxThreads));
}

[[nodiscard]] uint32 Beam() {
	const auto cores = Cores().physical;
	return (cores > 0 && cores < 4) ? 2 : 4;
}

[[nodiscard]] QByteArray Events(const char *json) {
	return json ? QByteArray(json) : QByteArray();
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
	return {
		.languageIdentifier = std::shared_ptr<TinylidModel>(
			loaded,
			tinylid_free),
		.codes = LanguageLabels(loaded),
	};
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

std::vector<QString> LanguageLabels(const TinylidModel *model) {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return {};
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	auto result = std::vector<QString>();
	const auto count = tinylid_num_languages(model);
	for (auto i = uint32(); i != count; ++i) {
		result.push_back(QString::fromUtf8(tinylid_language(model, i)));
	}
	return result;
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

std::vector<float> IdentifyLanguage(
		const TinylidModel *model,
		gsl::span<const float> speech,
		const QByteArray &languages) {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return {};
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	auto result = std::vector<float>(tinylid_num_languages(model));
	const auto failed = result.empty()
		|| (tinylid_predict(
			model,
			speech.data(),
			speech.size(),
			kSampleRate,
			0,
			result.data()) != 0)
		|| (tinylid_restrict(
			model,
			result.data(),
			languages.constData(),
			result.data()) != 0);
	return failed ? std::vector<float>() : result;
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

RecognitionSession::RecognitionSession(
	std::shared_ptr<const tinyasr_models> models,
	const QByteArray &codes)
: _models(std::move(models)) {
#ifndef TDESKTOP_DISABLE_SPEECH_NATIVE
	_session = tinyasr_session_new(
		_models.get(),
		codes.constData(),
		nullptr,
		nullptr,
		Beam());
#endif // !TDESKTOP_DISABLE_SPEECH_NATIVE
}

RecognitionSession::~RecognitionSession() {
#ifndef TDESKTOP_DISABLE_SPEECH_NATIVE
	tinyasr_session_free(_session);
#endif // !TDESKTOP_DISABLE_SPEECH_NATIVE
}

bool RecognitionSession::valid() const {
	return (_session != nullptr);
}

QByteArray RecognitionSession::push(gsl::span<const float> pcm) {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return QByteArray();
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	return Events(tinyasr_session_push(_session, pcm.data(), pcm.size()));
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

QByteArray RecognitionSession::finish() {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return QByteArray();
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	return Events(tinyasr_session_finish(_session));
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

RecognitionFile::RecognitionFile(
	std::shared_ptr<const tinyasr_models> models,
	gsl::span<const float> pcm,
	const QByteArray &codes)
: _models(std::move(models)) {
#ifndef TDESKTOP_DISABLE_SPEECH_NATIVE
	_file = tinyasr_file_new(
		_models.get(),
		pcm.data(),
		pcm.size(),
		codes.constData(),
		Beam());
#endif // !TDESKTOP_DISABLE_SPEECH_NATIVE
}

RecognitionFile::~RecognitionFile() {
#ifndef TDESKTOP_DISABLE_SPEECH_NATIVE
	tinyasr_file_free(_file);
#endif // !TDESKTOP_DISABLE_SPEECH_NATIVE
}

bool RecognitionFile::valid() const {
	return (_file != nullptr);
}

QString RecognitionFile::language() const {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return QString();
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	return QString::fromUtf8(tinyasr_file_lang(_file));
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

QByteArray RecognitionFile::next() {
#ifdef TDESKTOP_DISABLE_SPEECH_NATIVE
	return QByteArray();
#else // TDESKTOP_DISABLE_SPEECH_NATIVE
	return Events(tinyasr_file_next(_file));
#endif // TDESKTOP_DISABLE_SPEECH_NATIVE
}

} // namespace Speech
