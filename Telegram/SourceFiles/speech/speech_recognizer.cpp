/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "speech/speech_recognizer.h"

#include "core/application.h"
#include "ffmpeg/ffmpeg_utility.h"
#include "media/audio/media_audio.h"
#include "media/media_audio_waveform.h"
#include "platform/platform_specific.h"
#include "speech/speech_catalog.h"
#include "speech/speech_native.h"
#include "speech/speech_settings.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include <condition_variable>
#include <mutex>

namespace Speech {
namespace {

constexpr auto kFrequency = 16000;
constexpr auto kSamplesPerMs = kFrequency / 1000;
constexpr auto kMaxSamples = 600 * kFrequency;
constexpr auto kMaxPush = kFrequency * 320 / 1000;
constexpr auto kIdleWait = std::chrono::milliseconds(40);
constexpr auto kCheckPeriod = crl::time(700);
constexpr auto kCheckSamples = kFrequency / 2;
constexpr auto kIdentifierWindowMs = 30 * 1000;

[[nodiscard]] RouteContext Context(not_null<Main::Session*> session) {
	return {
		.candidates = KeyboardCandidates(Platform::KeyboardLanguages()),
		.enabled = EnabledLanguages(),
		.downloaded = [](const QString &key) {
			return Core::App().speechCatalog().store().downloaded(key);
		},
		.autoDownload = AutoDownload(session),
	};
}

[[nodiscard]] std::optional<Route> InitialRoute(
		const ModelList &list,
		const RouteContext &context) {
	auto route = StartingRoute(list, context);
	if (route && context.enabled.empty()) {
		const auto remembered = RememberedLanguage();
		if (auto saved = RouteFor(list, context, *route, remembered)) {
			route = std::move(saved);
		}
	}
	return route;
}

[[nodiscard]] FFmpeg::SwresamplePointer MakeResampler() {
	auto mono = AVChannelLayout AV_CHANNEL_LAYOUT_MONO;
	return FFmpeg::MakeSwresamplePointer(
		&mono,
		AV_SAMPLE_FMT_S16,
		Media::Player::kDefaultFrequency,
		&mono,
		AV_SAMPLE_FMT_S16,
		kFrequency);
}

} // namespace

QByteArray Joined(const std::vector<QString> &bases) {
	return QStringList(begin(bases), end(bases)).join(',').toUtf8();
}

void Normalize(gsl::span<const int16> samples, std::vector<float> &out) {
	out.resize(samples.size());
	for (auto i = 0; i != int(samples.size()); ++i) {
		out[i] = samples[i] / 32768.f;
	}
}

std::vector<QString> Codes(const Route &route) {
	const auto &models = Core::App().speechCatalog().list().models;
	const auto i = ranges::find(models, route.key, &Model::key);
	auto result = std::vector<QString>();
	for (const auto &base : route.bases) {
		result.push_back((i != end(models))
			? ChooseVariant(*i, base, PickedVariant(base))
			: base);
	}
	return result;
}

std::vector<Recognizer::Unit> ParseUnits(const QJsonValue &words) {
	auto result = std::vector<Recognizer::Unit>();
	for (const auto &value : words.toArray()) {
		const auto word = value.toObject();
		auto text = word.value(u"text"_q).toString();
		if (!text.isEmpty()) {
			result.push_back({
				.text = std::move(text),
				.start = word.value(u"start"_q).toDouble(),
				.end = word.value(u"end"_q).toDouble(),
				.join = word.value(u"join"_q).toBool(),
			});
		}
	}
	return result;
}

struct Recognizer::Shared {
	void append(gsl::span<const int16> data);
	void seal();
	void convert(const int16 *data, int count);

	std::mutex mutex;
	std::condition_variable wake;
	FFmpeg::SwresamplePointer swr;
	std::vector<int16> samples;
	std::optional<Job> job;
	std::optional<Check> check;
	bool ended = false;
	bool broken = false;
	bool decided = false;
	bool closed = false;
	bool overflowed = false;
};

void Recognizer::Shared::append(gsl::span<const int16> data) {
	const auto lock = std::lock_guard(mutex);
	if (closed || ended || !swr) {
		return;
	} else if (int(samples.size()) < kMaxSamples) {
		convert(data.data(), int(data.size()));
	} else if (!data.empty()) {
		overflowed = true;
	}
}

void Recognizer::Shared::seal() {
	if (swr) {
		convert(nullptr, 0);
		swr = nullptr;
	}
}

void Recognizer::Shared::convert(const int16 *data, int count) {
	const auto size = int(samples.size());
	const auto upper = swr_get_out_samples(swr.get(), count);
	if (upper <= 0) {
		return;
	}
	samples.resize(size + upper);
	auto out = reinterpret_cast<uint8_t*>(samples.data() + size);
	auto in = reinterpret_cast<const uint8_t*>(data);
	const auto converted = swr_convert(
		swr.get(),
		&out,
		upper,
		data ? &in : nullptr,
		count);
	const auto room = kMaxSamples - size;
	if (converted > room) {
		overflowed = true;
	}
	samples.resize(size + std::clamp(converted, 0, room));
	if (converted < 0) {
		swr = nullptr;
		broken = true;
	}
}

Recognizer::Recognizer(not_null<Main::Session*> session)
: _session(session)
, _shared(std::make_shared<Shared>())
, _context(Context(session))
, _checkTimer([=] { tick(); })
, _notify([=] { _updates.fire({}); }) {
	_shared->swr = MakeResampler();
	_shared->broken = !_shared->swr;

	auto route = InitialRoute(Core::App().speechCatalog().list(), _context);
	if (!route) {
		_acquired = true;
		_state = State::Unavailable;
		return;
	}
	_automatic = _context.enabled.empty();
	const auto shown = _automatic ? QString() : route->bases.front();
	startRoute(std::move(*route), shown);
	acquire();
	if (_automatic) {
		acquireIdentifier();
	}
}

Recognizer::~Recognizer() {
	{
		const auto lock = std::lock_guard(_shared->mutex);
		_shared->closed = true;
	}
	_shared->wake.notify_one();
	joinWorker();
}

bool Recognizer::Allowed(not_null<Main::Session*> session) {
	return LiveTextEnabled()
		&& Core::App().speechCatalog().store().usable(session);
}

bool Recognizer::Ready(not_null<Main::Session*> session) {
	if (!Allowed(session)) {
		return false;
	}
	const auto context = Context(session);
	const auto route = InitialRoute(
		Core::App().speechCatalog().list(),
		context);
	return route && context.downloaded(route->key);
}

Fn<void(gsl::span<const int16>)> Recognizer::tap() const {
	return [weak = std::weak_ptr(_shared)](gsl::span<const int16> data) {
		if (const auto shared = weak.lock()) {
			shared->append(data);
		}
	};
}

void Recognizer::lock() {
	if (_locked || _stopped) {
		return;
	}
	_locked = true;
	startWorker();
	if (_acquired) {
		submit();
	}
	if (_automatic) {
		_checkTimer.callEach(kCheckPeriod);
	}
}

void Recognizer::restoreDraft(
		const QByteArray &bytes,
		rpl::lifetime &lifetime) {
	const auto weak = base::make_weak(this);
	const auto consume = tap();
	const auto cancel = std::make_shared<std::atomic<bool>>(false);
	lifetime.add([=] { *cancel = true; });
	crl::async([=] {
		constexpr auto rate = Media::Player::kDefaultFrequency;
		constexpr auto limit = int64(kMaxSamples) * rate / kFrequency;
		const auto samples = Media::Audio::LoadMonoSamples(
			QString(),
			bytes,
			rate,
			limit + 1,
			cancel);
		if (*cancel) {
			return;
		}
		const auto failed = samples.data.empty();
		if (!failed) {
			consume(samples.data);
		}
		crl::on_main(weak, [=] {
			if (*cancel) {
				return;
			}
			if (failed) {
				const auto lock = std::lock_guard(_shared->mutex);
				_shared->overflowed = true;
			}
			stop();
		});
	});
}

void Recognizer::stop() {
	if (_stopped) {
		return;
	}
	_stopped = true;
	_stoppedAt = crl::now();
	_checkTimer.cancel();
	{
		const auto lock = std::lock_guard(_shared->mutex);
		_shared->ended = true;
		_shared->check = std::nullopt;
	}
	_shared->wake.notify_one();
	if (_locked) {
		finalize();
	} else {
		_finished = true;
		_finishedAt = _stoppedAt;
		_notify.call();
	}
}

float64 Recognizer::resume() {
	if (_locked && _stopped && _route) {
		{
			const auto lock = std::lock_guard(_shared->mutex);
			_shared->seal();
			_shared->swr = MakeResampler();
			_shared->broken = !_shared->swr;
			_shared->ended = _shared->decided = false;
			_shared->check = std::nullopt;
			_from = int(_shared->samples.size());
		}
		_stopped = _finished = _checking = false;
		_stoppedAt = _finishedAt = 0;
		startRoute(*_route, _shown);
		acquire();
		if (_automatic) {
			_checkTimer.callEach(kCheckPeriod);
		}
	}
	return _from / float64(kFrequency);
}

void Recognizer::pick(const QString &base) {
	const auto &catalog = Core::App().speechCatalog();
	const auto model = catalog.model(base);
	if (!_locked || _stopped || !model) {
		return;
	}
	_automatic = false;
	_checkTimer.cancel();
	startRoute({ .key = model->key, .bases = { base } }, base);
	auto &store = catalog.store();
	if (store.downloaded(model->key)) {
		acquire();
		return;
	}
	const auto generation = _generation;
	store.download(_session, model->key, crl::guard(this, [=](bool ok) {
		if (!ok) {
			ready(generation, nullptr);
		} else if (generation == _generation) {
			acquire();
		}
	}));
}

void Recognizer::detect() {
	if (!_locked || _stopped || _automatic) {
		return;
	}
	_automatic = true;
	_confirmed = _checking = false;
	_checkedSize = _speechMs = _answeredMs = 0;
	_context.enabled.clear();
	_checkTimer.callEach(kCheckPeriod);
	acquireIdentifier();
}

rpl::producer<> Recognizer::updates() const {
	return _updates.events();
}

Recognizer::State Recognizer::state() const {
	return _state;
}

bool Recognizer::downloaded() const {
	return _route && _context.downloaded(_route->key);
}

const QString &Recognizer::text() const {
	return _text;
}

const std::vector<Recognizer::Unit> &Recognizer::units() const {
	return _units;
}

QString Recognizer::language() const {
	return _shown;
}

bool Recognizer::automatic() const {
	return _automatic;
}

QString Recognizer::variant() const {
	if (_route) {
		const auto &bases = _route->bases;
		const auto i = ranges::find(bases, _shown);
		if (i != end(bases)) {
			return _codes[i - begin(bases)];
		}
	}
	return QString();
}

bool Recognizer::finished() const {
	return _finished;
}

bool Recognizer::succeeded() const {
	return _finished && (_state == State::Listening);
}

bool Recognizer::overflowed() const {
	const auto lock = std::lock_guard(_shared->mutex);
	return _shared->overflowed;
}

crl::time Recognizer::stoppedAt() const {
	return _stoppedAt;
}

crl::time Recognizer::finishedAt() const {
	return _finishedAt;
}

void Recognizer::startRoute(Route route, QString shown) {
	++_generation;
	_route = std::move(route);
	_codes = Codes(*_route);
	_models = nullptr;
	_acquired = false;
	_state = State::Listening;
	_units.clear();
	_committed = 0;
	_shown = std::move(shown);
	rebuild();
	if (_locked) {
		publish({});
	}
	_notify.call();
}

void Recognizer::acquire() {
	const auto generation = _generation;
	Core::App().speechCatalog().store().acquireRecognizer(
		_session,
		_route->key,
		crl::guard(this, [=](std::shared_ptr<const tinyasr_models> models) {
			ready(generation, std::move(models));
		}));
}

void Recognizer::ready(
		uint64 generation,
		std::shared_ptr<const tinyasr_models> models) {
	if (generation != _generation) {
		return;
	}
	_acquired = true;
	_models = std::move(models);
	_state = _models ? State::Listening : State::Unavailable;
	if (_locked) {
		submit();
	}
	_notify.call();
}

void Recognizer::acquireIdentifier() {
	if (_identifier || _identifying) {
		return;
	}
	_identifying = true;
	Core::App().speechCatalog().store().acquireLanguageIdentifier(
		_session,
		crl::guard(this, [=](std::shared_ptr<const TinylidModel> model) {
			identifier(std::move(model));
		}));
}

void Recognizer::identifier(std::shared_ptr<const TinylidModel> model) {
	_identifying = false;
	_identifier = std::move(model);
	if (_identifier) {
		_labels = LanguageLabels(_identifier.get());
	}
	if (_stopped) {
		finalize();
	}
}

void Recognizer::submit() {
	publish({
		.models = _models,
		.codes = _models ? Joined(_codes) : QByteArray(),
		.unavailable = !_models,
	});
}

void Recognizer::apply(const QJsonObject &event) {
	const auto type = event.value(u"type"_q).toString();
	if (type == u"commit"_q) {
		commit(ParseUnits(event.value(u"words"_q)));
	} else if (type == u"partial"_q) {
		const auto open = ParseUnits(event.value(u"open"_q));
		const auto tail = ParseUnits(event.value(u"tail"_q));
		_units.resize(_committed);
		_units.insert(end(_units), begin(open), end(open));
		_units.insert(end(_units), begin(tail), end(tail));
	} else if (type == u"language"_q) {
		const auto base = BaseLanguage(event.value(u"lang"_q).toString());
		if (!base.isEmpty()) {
			_shown = base;
		}
	}
}

void Recognizer::commit(const std::vector<Unit> &words) {
	_units.insert(begin(_units) + _committed, begin(words), end(words));
	_committed += int(words.size());
}

void Recognizer::changed() {
	rebuild();
	if (_shown.isEmpty() && !_text.isEmpty()) {
		_shown = _route->bases.front();
	}
	_notify.call();
}

void Recognizer::rebuild() {
	_text = QString();
	for (const auto &unit : _units) {
		if (!_text.isEmpty() && !unit.join) {
			_text.append(QChar(' '));
		}
		_text.append(unit.text);
	}
}

void Recognizer::tick() {
	if (_checking
		|| !_identifier
		|| _state == State::Unavailable
		|| _answeredMs >= kIdentifierWindowMs) {
		return;
	}
	auto size = 0;
	{
		const auto lock = std::lock_guard(_shared->mutex);
		size = int(_shared->samples.size());
	}
	if (size - _checkedSize < kCheckSamples) {
		return;
	}
	_checkedSize = size;
	_checking = true;
	check(false);
}

void Recognizer::check(bool final) {
	const auto &list = Core::App().speechCatalog().list();
	auto request = Check{
		.model = _identifier,
		.languages = Joined(
			RestrictLanguages(list, _context, *_route, _labels)),
		.generation = _generation,
		.speechMs = _speechMs,
		.answeredMs = _answeredMs,
		.final = final,
	};
	{
		const auto lock = std::lock_guard(_shared->mutex);
		_shared->check = std::move(request);
	}
	_shared->wake.notify_one();
}

void Recognizer::confirm(const Verdict &verdict) {
	if (!verdict.sure || _state == State::Unavailable) {
		return;
	}
	const auto &list = Core::App().speechCatalog().list();
	auto route = RouteFor(list, _context, *_route, verdict.language);
	if (!route
		|| (*route != *_route && !SwitchAllowed(verdict, _confirmed))) {
		return;
	}
	_confirmed = true;
	SetRememberedLanguage(verdict.language);
	follow(std::move(*route), verdict.language);
}

void Recognizer::settle(
		const Verdict &verdict,
		const std::vector<float> &probabilities) {
	if (_state == State::Unavailable) {
		decide();
		return;
	}
	const auto &list = Core::App().speechCatalog().list();
	auto route = std::optional<Route>();
	if (verdict.sure) {
		route = RouteFor(list, _context, *_route, verdict.language);
		if (route) {
			SetRememberedLanguage(verdict.language);
		}
	} else if (!probabilities.empty()) {
		route = RouteAmong(list, _context, *_route, _labels, probabilities);
	}
	if (route) {
		const auto shown = verdict.sure ? verdict.language : QString();
		follow(std::move(*route), shown);
	}
	decide();
}

void Recognizer::follow(Route route, const QString &shown) {
	if (route != *_route) {
		startRoute(std::move(route), shown);
		acquire();
	} else if (!shown.isEmpty()) {
		_shown = shown;
		_notify.call();
	}
}

void Recognizer::finalize() {
	if (!_locked
		|| !_automatic
		|| _confirmed
		|| _state == State::Unavailable) {
		decide();
	} else if (_identifier) {
		check(true);
	} else if (!_identifying) {
		decide();
	}
}

void Recognizer::decide() {
	{
		const auto lock = std::lock_guard(_shared->mutex);
		_shared->decided = true;
	}
	_shared->wake.notify_one();
}

void Recognizer::publish(Job job) {
	job.generation = _generation;
	job.from = _from;
	{
		const auto lock = std::lock_guard(_shared->mutex);
		_shared->job = std::move(job);
	}
	_shared->wake.notify_one();
}

void Recognizer::startWorker() {
	if (!_worker.joinable()) {
		_worker = std::thread(
			&Recognizer::Work,
			_shared,
			base::make_weak(this));
	}
}

void Recognizer::joinWorker() {
	if (_worker.joinable()) {
		crl::async([worker = std::move(_worker)]() mutable {
			worker.join();
		});
	}
}

void Recognizer::Work(
		std::shared_ptr<Shared> shared,
		base::weak_ptr<Recognizer> weak) {
	auto session = std::optional<RecognitionSession>();
	auto current = Job();
	auto cursor = 0;
	auto pcm = std::vector<float>();
	auto snapshot = std::vector<int16>();
	const auto deliver = [&](QByteArray events) {
		if (events.size() > 2) {
			crl::on_main(weak, [=, generation = current.generation] {
				weak->received(generation, events);
			});
		}
	};
	const auto fail = [&] {
		crl::on_main(weak, [=, generation = current.generation] {
			weak->failed(generation);
		});
	};
	const auto complete = [&] {
		crl::on_main(weak, [=, generation = current.generation] {
			weak->completed(generation);
		});
	};
	while (true) {
		auto job = std::optional<Job>();
		auto check = std::optional<Check>();
		auto stopped = false;
		auto broken = false;
		auto file = false;
		auto finish = false;
		{
			auto lock = std::unique_lock(shared->mutex);
			if (shared->closed) {
				return;
			}
			stopped = shared->ended;
			if (stopped) {
				shared->seal();
			}
			const auto available = int(shared->samples.size());
			if (shared->job) {
				job = base::take(shared->job);
			} else if (shared->broken && current.models) {
				broken = true;
			} else if (shared->check) {
				check = base::take(shared->check);
				snapshot = shared->samples;
			} else if (session && cursor < available) {
				Normalize(
					gsl::make_span(
						shared->samples.data() + cursor,
						std::min(available - cursor, kMaxPush)),
					pcm);
			} else if (!shared->decided
				|| (!current.models && !current.unavailable)) {
				if (session && !stopped) {
					shared->wake.wait_for(lock, kIdleWait);
				} else {
					shared->wake.wait(lock);
				}
				continue;
			} else if (!session && !current.unavailable) {
				snapshot.assign(
					begin(shared->samples) + current.from,
					end(shared->samples));
				file = true;
			} else {
				finish = true;
			}
		}
		if (job) {
			if (job->generation != current.generation) {
				session.reset();
				cursor = job->from;
			}
			current = std::move(*job);
			if (!session && current.models && !stopped) {
				session.emplace(current.models, current.codes);
				if (!session->valid()) {
					session.reset();
					current.unavailable = true;
					fail();
				}
			}
		} else if (broken) {
			session.reset();
			current.models = nullptr;
			current.unavailable = true;
			fail();
		} else if (check) {
			const auto speech = SpeechOnly(snapshot);
			const auto speechMs = int(speech.size()) / kSamplesPerMs;
			const auto due = check->final
				? FinalCheckDue(speechMs)
				: LiveCheckDue(speechMs, check->speechMs, check->answeredMs);
			const auto probabilities = due
				? IdentifyLanguage(check->model.get(), speech, check->languages)
				: std::vector<float>();
			const auto generation = check->generation;
			const auto final = check->final;
			crl::on_main(weak, [=] {
				weak->identified(generation, final, speechMs, probabilities);
			});
		} else if (file) {
			Normalize(snapshot, pcm);
			auto pass = RecognitionFile(current.models, pcm, current.codes);
			if (!pass.valid()) {
				fail();
			}
			auto words = pass.next();
			while (!words.isNull()) {
				const auto language = pass.language();
				crl::on_main(weak, [=, generation = current.generation] {
					weak->committed(generation, words, language);
				});
				{
					const auto lock = std::lock_guard(shared->mutex);
					if (shared->closed) {
						return;
					}
				}
				words = pass.next();
			}
			complete();
			current = Job();
		} else if (finish) {
			if (session) {
				deliver(session->finish());
				session.reset();
			}
			complete();
			current = Job();
		} else {
			deliver(session->push(pcm));
			cursor += int(pcm.size());
		}
	}
}

void Recognizer::received(uint64 generation, QByteArray events) {
	if (generation != _generation) {
		return;
	}
	for (const auto &value : QJsonDocument::fromJson(events).array()) {
		apply(value.toObject());
	}
	changed();
}

void Recognizer::committed(
		uint64 generation,
		QByteArray words,
		QString language) {
	if (generation != _generation) {
		return;
	}
	const auto units = ParseUnits(QJsonDocument::fromJson(words).array());
	if (!units.empty() && !language.isEmpty()) {
		_shown = BaseLanguage(language);
	}
	commit(units);
	changed();
}

void Recognizer::identified(
		uint64 generation,
		bool final,
		int speechMs,
		std::vector<float> probabilities) {
	if (generation != _generation || final != _stopped) {
		return;
	} else if (final) {
		settle(FinalVerdict(_labels, probabilities, speechMs), probabilities);
		return;
	}
	_checking = false;
	_speechMs = speechMs;
	if (!probabilities.empty()) {
		_answeredMs = speechMs;
		confirm(LiveVerdict(_labels, probabilities, speechMs));
	}
}

void Recognizer::failed(uint64 generation) {
	if (generation != _generation) {
		return;
	}
	_state = State::Unavailable;
	_notify.call();
}

void Recognizer::completed(uint64 generation) {
	if (generation != _generation) {
		return;
	}
	_finished = true;
	_finishedAt = crl::now();
	_notify.call();
}

} // namespace Speech
