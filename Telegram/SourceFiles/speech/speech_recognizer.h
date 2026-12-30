/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/invoke_queued.h"
#include "base/timer.h"
#include "base/weak_ptr.h"
#include "speech/speech_routing.h"
#include "speech/speech_store.h"

#include <thread>

class QJsonObject;
class QJsonValue;

namespace Main {
class Session;
} // namespace Main

namespace Speech {

class Recognizer final : public base::has_weak_ptr {
public:
	enum class State : uchar {
		Listening,
		Unavailable,
	};
	struct Unit {
		QString text;
		float64 start = 0.;
		float64 end = 0.;
		bool join = false;
	};

	explicit Recognizer(not_null<Main::Session*> session);
	~Recognizer();

	[[nodiscard]] static bool Allowed(not_null<Main::Session*> session);
	[[nodiscard]] static bool Ready(not_null<Main::Session*> session);

	[[nodiscard]] Fn<void(gsl::span<const int16>)> tap() const;
	void lock();
	void restoreDraft(const QByteArray &bytes, rpl::lifetime &lifetime);
	void stop();
	[[nodiscard]] float64 resume();
	void pick(const QString &base);
	void detect();

	[[nodiscard]] rpl::producer<> updates() const;
	[[nodiscard]] State state() const;
	[[nodiscard]] bool downloaded() const;
	[[nodiscard]] const QString &text() const;
	[[nodiscard]] const std::vector<Unit> &units() const;
	[[nodiscard]] QString language() const;
	[[nodiscard]] bool automatic() const;
	[[nodiscard]] QString variant() const;
	[[nodiscard]] bool finished() const;
	[[nodiscard]] bool succeeded() const;
	[[nodiscard]] bool overflowed() const;
	[[nodiscard]] crl::time stoppedAt() const;
	[[nodiscard]] crl::time finishedAt() const;

private:
	struct Job {
		std::shared_ptr<const tinyasr_models> models;
		QByteArray codes;
		uint64 generation = 0;
		int from = 0;
		bool unavailable = false;
	};
	struct Check {
		std::shared_ptr<const TinylidModel> model;
		QByteArray languages;
		uint64 generation = 0;
		int speechMs = 0;
		int answeredMs = 0;
		bool final = false;
	};
	struct Shared;

	static void Work(
		std::shared_ptr<Shared> shared,
		base::weak_ptr<Recognizer> weak);

	void startRoute(Route route, QString shown);
	void acquire();
	void ready(
		uint64 generation,
		std::shared_ptr<const tinyasr_models> models);
	void acquireIdentifier();
	void identifier(std::shared_ptr<const TinylidModel> model);
	void submit();
	void apply(const QJsonObject &event);
	void commit(const std::vector<Unit> &words);
	void changed();
	void rebuild();

	void tick();
	void check(bool final);
	void confirm(const Verdict &verdict);
	void settle(
		const Verdict &verdict,
		const std::vector<float> &probabilities);
	void follow(Route route, const QString &shown);
	void finalize();
	void decide();

	void publish(Job job);
	void startWorker();
	void joinWorker();

	void received(uint64 generation, QByteArray events);
	void committed(uint64 generation, QByteArray words, QString language);
	void identified(
		uint64 generation,
		bool final,
		int speechMs,
		std::vector<float> probabilities);
	void failed(uint64 generation);
	void completed(uint64 generation);

	const not_null<Main::Session*> _session;
	const std::shared_ptr<Shared> _shared;
	RouteContext _context;
	std::thread _worker;
	std::optional<Route> _route;
	std::vector<QString> _codes;
	std::shared_ptr<const tinyasr_models> _models;
	std::shared_ptr<const TinylidModel> _identifier;
	std::vector<QString> _labels;
	std::vector<Unit> _units;
	QString _text;
	QString _shown;
	base::Timer _checkTimer;
	rpl::event_stream<> _updates;
	SingleQueuedInvokation _notify;
	uint64 _generation = 0;
	crl::time _stoppedAt = 0;
	crl::time _finishedAt = 0;
	int _from = 0;
	int _committed = 0;
	int _checkedSize = 0;
	int _speechMs = 0;
	int _answeredMs = 0;
	State _state = State::Listening;
	bool _acquired = false;
	bool _automatic = false;
	bool _identifying = false;
	bool _checking = false;
	bool _confirmed = false;
	bool _locked = false;
	bool _stopped = false;
	bool _finished = false;

};

[[nodiscard]] QByteArray Joined(const std::vector<QString> &bases);
void Normalize(gsl::span<const int16> samples, std::vector<float> &out);
[[nodiscard]] std::vector<QString> Codes(const Route &route);
[[nodiscard]] std::vector<Recognizer::Unit> ParseUnits(
	const QJsonValue &words);

} // namespace Speech
