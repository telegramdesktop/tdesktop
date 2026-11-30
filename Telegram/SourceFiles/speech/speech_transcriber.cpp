/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_transcriber.h"

#include "core/application.h"
#include "core/file_location.h"
#include "data/data_document.h"
#include "data/data_document_media.h"
#include "data/data_session.h"
#include "media/media_audio_waveform.h"
#include "speech/speech_catalog.h"
#include "speech/speech_native.h"
#include "storage/file_download.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>

namespace Speech {
namespace {

constexpr auto kFrequency = 16000;
constexpr auto kSamplesPerMs = kFrequency / 1000;
constexpr auto kMaxSamples = int64(300) * 1024 * 1024 / int64(sizeof(float));
constexpr auto kMaxDuration = crl::time(kMaxSamples / kSamplesPerMs);
constexpr auto kIdentifierSamples = 90 * kFrequency;
constexpr auto kLeadSamples = 160 * kSamplesPerMs;

// Speech at about -38 dBFS within the first 20 ms needs the lead.
constexpr auto kOnsetSamples = 20 * kSamplesPerMs;
constexpr auto kOnsetLevel = 400;

[[nodiscard]] crl::queue &Queue() {
	static const auto result = new crl::queue();
	return *result;
}

[[nodiscard]] Media::Audio::MonoSamples Decode(
		const Core::FileLocation &location,
		const QByteArray &bytes,
		const std::shared_ptr<std::atomic<bool>> &stopped) {
	const auto load = [&](const QString &path) {
		return Media::Audio::LoadMonoSamples(
			path,
			bytes,
			kFrequency,
			kMaxSamples,
			stopped);
	};
	if (!bytes.isEmpty()) {
		return load(QString());
	} else if (!location.accessEnable()) {
		return {};
	}
	const auto guard = gsl::finally([&] {
		location.accessDisable();
	});
	return load(location.name());
}

[[nodiscard]] std::vector<float> Identify(
		const TinylidModel *identifier,
		const std::vector<int16> &samples,
		const std::atomic<bool> &stopped) {
	const auto count = std::min(int(samples.size()), kIdentifierSamples);
	const auto speech = SpeechOnly(gsl::make_span(samples.data(), count));
	return (FinalCheckDue(int(speech.size()) / kSamplesPerMs) && !stopped)
		? IdentifyLanguage(identifier, speech, QByteArray())
		: std::vector<float>();
}

} // namespace

struct Transcriber::Heard {
	std::vector<int16> samples;
	std::vector<QString> labels;
	std::vector<float> probabilities;
	bool tooLong = false;
};

Transcriber::Transcriber(
	not_null<DocumentData*> document,
	Data::FileOrigin origin,
	Fn<void(std::vector<Unit>)> piece,
	Fn<void(TranscriptionResult)> done)
: _document(document)
, _origin(std::move(origin))
, _piece(std::move(piece))
, _done(std::move(done))
, _stopped(std::make_shared<std::atomic<bool>>(false)) {
}

Transcriber::~Transcriber() {
	_stopped->store(true);
}

void Transcriber::start() {
	if (_document->duration() >= kMaxDuration) {
		finish(TranscriptionResult::TooLong);
		return;
	}
	_media = _document->createMediaView();
	const auto loaded = _media->loaded(true);
	if (!loaded && _document->size > Storage::kMaxFileInMemory) {
		finish(TranscriptionResult::TooLong);
		return;
	} else if (!Core::App().speechCatalog().store().usable(
			&_document->session())) {
		finish(TranscriptionResult::Unavailable);
		return;
	} else if (!loaded && !_document->loading()) {
		_document->save(_origin, QString());
	}
	checkLoaded();
}

void Transcriber::checkLoaded() {
	if (_media->loaded(true)) {
		_load.destroy();
		acquireIdentifier();
	} else if (!_document->loading()) {
		finish(TranscriptionResult::Failed);
	} else if (!_load) {
		_document->owner().documentLoadProgress(
		) | rpl::filter([=](not_null<DocumentData*> document) {
			return (document == _document);
		}) | rpl::on_next([=] {
			checkLoaded();
		}, _load);
	}
}

void Transcriber::acquireIdentifier() {
	Core::App().speechCatalog().store().acquireLanguageIdentifier(
		&_document->session(),
		crl::guard(this, [=](std::shared_ptr<const TinylidModel> model) {
			listen(std::move(model));
		}));
}

void Transcriber::listen(std::shared_ptr<const TinylidModel> identifier) {
	const auto bytes = _media->bytes();
	const auto location = bytes.isEmpty()
		? _document->location(true)
		: Core::FileLocation();
	Queue().async([=, stopped = _stopped, weak = base::make_weak(this)] {
		Listen(location, bytes, identifier, stopped, weak);
	});
}

void Transcriber::Listen(
		const Core::FileLocation &location,
		const QByteArray &bytes,
		const std::shared_ptr<const TinylidModel> &identifier,
		const std::shared_ptr<std::atomic<bool>> &stopped,
		const base::weak_ptr<Transcriber> &weak) {
	if (stopped->load()) {
		return;
	}
	auto decoded = Decode(location, bytes, stopped);
	auto result = Heard{
		.samples = std::move(decoded.data),
		.tooLong = decoded.tooLong,
	};
	if (identifier && !result.samples.empty()) {
		result.labels = LanguageLabels(identifier.get());
		result.probabilities = Identify(
			identifier.get(),
			result.samples,
			*stopped);
	}
	crl::on_main(weak, [=, result = std::move(result)]() mutable {
		weak->heard(std::move(result));
	});
}

void Transcriber::heard(Heard result) {
	if (result.tooLong) {
		finish(TranscriptionResult::TooLong);
		return;
	} else if (result.samples.empty()) {
		finish(TranscriptionResult::Failed);
		return;
	}
	const auto session = &_document->session();
	const auto &catalog = Core::App().speechCatalog();
	auto &store = catalog.store();
	const auto downloaded = [&](const QString &key) {
		return store.downloaded(key);
	};
	const auto route = RecordedRoute(
		catalog.list(),
		downloaded,
		result.labels,
		result.probabilities);
	if (!route) {
		finish(TranscriptionResult::Done);
		return;
	} else if (!store.downloaded(route->key) && !AutoDownload(session)) {
		finish(TranscriptionResult::Unavailable);
		return;
	}
	const auto codes = Joined(Codes(*route));
	_samples = std::move(result.samples);
	store.acquireRecognizer(session, route->key, crl::guard(this, [=](
			std::shared_ptr<const tinyasr_models> models) {
		recognize(std::move(models), codes);
	}));
}

void Transcriber::recognize(
		std::shared_ptr<const tinyasr_models> models,
		QByteArray codes) {
	if (!models) {
		finish(TranscriptionResult::Failed);
		return;
	}
	Queue().async([
		=,
		samples = base::take(_samples),
		stopped = _stopped,
		weak = base::make_weak(this)
	]() mutable {
		Recognize(models, codes, std::move(samples), stopped, weak);
	});
}

void Transcriber::Recognize(
		std::shared_ptr<const tinyasr_models> models,
		const QByteArray &codes,
		std::vector<int16> samples,
		const std::shared_ptr<std::atomic<bool>> &stopped,
		const base::weak_ptr<Transcriber> &weak) {
	if (stopped->load()) {
		return;
	}
	const auto speaking = ranges::any_of(
		samples | ranges::views::take(kOnsetSamples),
		[](int16 sample) { return std::abs(sample) >= kOnsetLevel; });
	const auto lead = speaking ? kLeadSamples : 0;
	auto pcm = std::vector<float>(samples.size() + lead);
	for (auto i = 0; i != int(samples.size()); ++i) {
		pcm[lead + i] = samples[i] / 32768.f;
	}
	samples = std::vector<int16>();
	if (stopped->load()) {
		return;
	}
	auto pass = RecognitionFile(std::move(models), pcm, codes);
	pcm = std::vector<float>();
	const auto complete = [&](TranscriptionResult result) {
		crl::on_main(weak, [=] {
			weak->finish(result);
		});
	};
	if (!pass.valid()) {
		complete(TranscriptionResult::Failed);
		return;
	}
	const auto shift = lead / float64(kFrequency);
	while (!stopped->load()) {
		const auto words = pass.next();
		if (words.isNull()) {
			complete(TranscriptionResult::Done);
			return;
		}
		auto units = ParseUnits(QJsonDocument::fromJson(words).array());
		for (auto &unit : units) {
			unit.start = std::max(unit.start - shift, 0.);
			unit.end = std::max(unit.end - shift, 0.);
		}
		if (!units.empty()) {
			crl::on_main(weak, [=, units = std::move(units)]() mutable {
				weak->_piece(std::move(units));
			});
		}
	}
}

void Transcriber::finish(TranscriptionResult result) {
	base::take(_done)(result);
}

} // namespace Speech
