/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "test/test_runner.h"

#include "test/test_agent.h"
#include "test/test_capture.h"
#include "test/test_log.h"
#include "test/test_session_gate.h"
#include "base/call_delayed.h"
#include "base/invoke_queued.h"
#include "core/application.h"
#include "data/data_session.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "settings.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QEventLoop>
#include <QtCore/QPointer>
#include <QtCore/QThread>
#include <QtCore/QTimer>

#include <limits>
#include <mutex>

namespace Test {
namespace {

constexpr auto kTickInterval = crl::time(50);
constexpr auto kDefaultWatchdogSeconds = 120;
constexpr auto kMaxWatchdogSeconds = 3600;
constexpr auto kAbortAfterQuit = 10 * crl::time(1000);

// The fuse records a blocked launch inside the fused
// Platform::File::Unsafe* wrapper, which a click reaches only across at
// least two queued main-thread hops: Ui::ActivateClickHandler's
// crl::on_main, then Core::File::Launch's crl::on_main or
// Core::File::OpenWith's InvokeQueued. So finish() must not read
// FailureCount() in the turn that completes the last stage, or a run that
// did reach the launcher reports PASS. The window bounds the hand-offs
// already queued by then; it stands in for no observable condition,
// main-queue quiescence having none.
constexpr auto kFinishDrainDelay = crl::time(500);

constexpr auto kTimingMeterInterval = crl::time(10);
constexpr auto kTimingMeterWarmup = 2;
constexpr auto kTimingBusySpin = crl::time(300);
constexpr auto kTimingMaxGap = crl::time(100);

static_assert(kMaxWatchdogSeconds
	<= std::numeric_limits<int>::max() / 1000);

[[nodiscard]] crl::time WatchdogTimeout() {
	const auto value = qEnvironmentVariable("TDESKTOP_TEST_WATCHDOG");
	auto selected = kDefaultWatchdogSeconds;
	auto source = u"default"_q;
	if (!value.isEmpty()) {
		auto ok = false;
		const auto seconds = value.toInt(&ok);
		if (ok && seconds > 0 && seconds <= kMaxWatchdogSeconds) {
			selected = seconds;
			source = u"environment"_q;
		} else {
			Note(u"TDESKTOP_TEST_WATCHDOG rejected: %1"_q.arg(value));
		}
	}
	Note(u"TDESKTOP_TEST_WATCHDOG=[%1] applied: %2s source=%3"_q.arg(
		value,
		QString::number(selected),
		source));
	return crl::time(1000) * selected;
}

[[nodiscard]] bool SessionReady() {
	const auto &domain = Core::App().domain();
	return domain.started() && domain.active().sessionExists();
}

[[nodiscard]] bool ChatsLoaded() {
	return SessionReady()
		&& Core::App().domain().active().session().data().chatsListLoaded();
}

enum class ChatsLoadedWaitOutcome {
	Pending,
	Loaded,
	TimedOut,
};

struct ChatsLoadedWaitState {
	ChatsLoadedWaitOutcome outcome = ChatsLoadedWaitOutcome::Pending;
	crl::time deadline = 0;
	base::Timer deadlineTimer;
	rpl::lifetime loadedLifetime;
};

void ResolveChatsLoadedWait(
		const std::shared_ptr<ChatsLoadedWaitState> &state,
		ChatsLoadedWaitOutcome outcome) {
	if (state->outcome != ChatsLoadedWaitOutcome::Pending) {
		return;
	}
	state->outcome = outcome;
	state->deadlineTimer.cancel();
	state->loadedLifetime.destroy();
}

void ResolveChatsLoadedWaitAt(
		const std::shared_ptr<ChatsLoadedWaitState> &state,
		crl::time observedAt) {
	ResolveChatsLoadedWait(
		state,
		(observedAt < state->deadline)
			? ChatsLoadedWaitOutcome::Loaded
			: ChatsLoadedWaitOutcome::TimedOut);
}

void ArmChatsLoadedDeadline(
		const std::shared_ptr<ChatsLoadedWaitState> &state) {
	const auto now = crl::now();
	if (now >= state->deadline) {
		ResolveChatsLoadedWait(
			state,
			ChatsLoadedWaitOutcome::TimedOut);
	} else {
		state->deadlineTimer.callOnce(state->deadline - now);
	}
}

void StartChatsLoadedWait(
		const std::shared_ptr<ChatsLoadedWaitState> &state,
		crl::time stageStarted,
		crl::time timeout) {
	state->deadline = stageStarted + timeout;
	const auto weak = std::weak_ptr<ChatsLoadedWaitState>(state);
	state->deadlineTimer.setCallback([weak] {
		if (const auto state = weak.lock()) {
			ArmChatsLoadedDeadline(state);
		}
	});
	if (ChatsLoaded()) {
		ResolveChatsLoadedWaitAt(state, crl::now());
		return;
	}
	Core::App().domain().activeSessionValue(
	) | rpl::map([](Main::Session *session) -> rpl::producer<Data::Folder*> {
		if (!session) {
			return rpl::never<Data::Folder*>();
		}
		return session->data().chatsListLoaded()
			? rpl::single<Data::Folder*>(nullptr)
			: session->data().chatsListLoadedEvents();
	}) | rpl::flatten_latest(
	) | rpl::filter([](Data::Folder *folder) {
		return !folder;
	}) | rpl::on_next([weak] {
		if (const auto state = weak.lock()) {
			ResolveChatsLoadedWaitAt(state, crl::now());
		}
	}, state->loadedLifetime);
	ArmChatsLoadedDeadline(state);
}

void ObserveChatsLoadedDeadline(
		const std::shared_ptr<ChatsLoadedWaitState> &state) {
	if (state->outcome == ChatsLoadedWaitOutcome::Pending
		&& crl::now() >= state->deadline) {
		ResolveChatsLoadedWait(
			state,
			ChatsLoadedWaitOutcome::TimedOut);
	}
}

[[nodiscard]] bool ChatsLoadedWaitFinished(
		const std::shared_ptr<ChatsLoadedWaitState> &state) {
	ObserveChatsLoadedDeadline(state);
	return state->outcome != ChatsLoadedWaitOutcome::Pending;
}

[[nodiscard]] bool ChatsLoadedWaitSucceeded(
		const std::shared_ptr<ChatsLoadedWaitState> &state) {
	ObserveChatsLoadedDeadline(state);
	return state->outcome == ChatsLoadedWaitOutcome::Loaded;
}

// A main-thread timer that came due while the thread was blocked is
// delivered on the first event-loop pass after it is free again, so this
// fuse can arrive arbitrarily late and cannot tell a slow teardown from a
// run that wedged after recording its result. Once the completion marker
// exists it therefore reports the overrun instead of aborting, and leaves
// a post-marker wedge to the parent's grace kill and to
// Core::DeadlockDetector. A run with no marker still aborts.
void ResolveQuitFuse(crl::time deadline, crl::time fuse) {
	const auto completedAt = CompletedAt();
	if (!completedAt) {
		std::abort();
	}
	const auto now = crl::now();
	LogRaw(u"TEARDOWN_SLOW: the completion marker is already written, not "
		"aborting; fuseMs=%1 overdueMs=%2 sinceCompleteMs=%3"_q
			.arg(qint64(fuse))
			.arg(qint64(std::max(crl::time(0), now - deadline)))
			.arg(qint64(now - completedAt)));
}

void ScheduleCompletion(Fn<void()> release) {
	base::call_delayed(kFinishDrainDelay, [=] {
		// Stage captures live through the drains, so work already queued
		// can still report through them. They die here, while the sessions
		// exist and before the verdict counts what their destruction
		// reports, not in the CRT destruction of Test::Start()'s Runner.
		release();
		const auto failures = FailureCount();
		const auto skipped = SkippedCount();
		LogRaw(u"SCENARIO_RESULT: %1 (failures: %2%3)"_q.arg(
			failures ? u"FAIL"_q : u"PASS"_q,
			QString::number(failures),
			skipped
				? u", skipped: %1"_q.arg(skipped)
				: QString()));
		Complete();
		Core::Quit();
	});
}

// Waits |left| of the Test-session helper's post-switch drain, then asks
// FinishSessionGateAfterDrain again: a timer that arrives before the
// drain's recorded end only waits what it answers is still left, so
// neither the drain's fresh check nor the completion comes early. The
// re-armed wait ends at the same recorded deadline that Runner::finish()
// already added to its quit fuse. |release| is handed on to
// ScheduleCompletion(). Capturing |runner|, like the Runner that |release|
// captures, relies on the function-static Runner of Test::Start(), which
// outlives every timer.
void CompleteAfterSessionDrain(
		not_null<Runner*> runner,
		crl::time left,
		Fn<void()> release) {
	if (!left) {
		ScheduleCompletion(std::move(release));
		return;
	}
	QTimer::singleShot(int(left), Qt::PreciseTimer, [=] {
		CompleteAfterSessionDrain(
			runner,
			FinishSessionGateAfterDrain(runner),
			release);
	});
}

// The first non-empty answer of |gates|, outermost first, else |own|: once
// a gate refuses, later gates and |own| are not called.
[[nodiscard]] Fn<QString()> InheritedSkipReason(
		std::vector<Fn<QString()>> gates,
		Fn<QString()> own) {
	return [gates = std::move(gates), own = std::move(own)] {
		for (const auto &gate : gates) {
			auto reason = gate();
			if (!reason.isEmpty()) {
				return reason;
			}
		}
		return own ? own() : QString();
	};
}

[[nodiscard]] std::vector<Fn<bool(not_null<Runner*>)>> &ScenarioProviders() {
	static auto result = std::vector<Fn<bool(not_null<Runner*>)>>();
	return result;
}

// Appended on the timing meter's thread, read on the main thread.
struct TimingTicks {
	std::mutex mutex;
	std::vector<crl::time> list;
};

struct TimingGap {
	crl::time largest = 0;
	bool before = false;
	bool after = false;
};

// The meter thread's function. The timer is created here, so it starts,
// fires and is destroyed on this thread.
void RunTimingMeter(not_null<TimingTicks*> ticks) {
	auto loop = QEventLoop();
	auto timer = base::Timer([=] {
		const auto now = crl::now();
		const auto lock = std::lock_guard(ticks->mutex);
		ticks->list.push_back(now);
	});
	timer.callEach(kTimingMeterInterval, Qt::PreciseTimer);
	loop.exec();
}

[[nodiscard]] std::vector<crl::time> TimingTicksCopy(
		not_null<TimingTicks*> ticks) {
	const auto lock = std::lock_guard(ticks->mutex);
	return ticks->list;
}

// The largest gap between two adjacent ticks whose span overlaps
// [from, till], including the pairs that cross |from| or |till|, and
// whether a tick came at or before |from| and at or after |till|.
[[nodiscard]] TimingGap ReadTimingGap(
		const std::vector<crl::time> &ticks,
		crl::time from,
		crl::time till) {
	auto result = TimingGap{
		.before = !ticks.empty() && (ticks.front() <= from),
		.after = !ticks.empty() && (ticks.back() >= till),
	};
	for (auto i = 1; i < int(ticks.size()); ++i) {
		if (ticks[i] > from && ticks[i - 1] < till) {
			result.largest = std::max(result.largest, ticks[i] - ticks[i - 1]);
		}
	}
	return result;
}

} // namespace

void RegisterScenarioProvider(Fn<bool(not_null<Runner*>)> provider) {
	ScenarioProviders().push_back(std::move(provider));
}

void Runner::add(Stage stage) {
	Expects(!_started);

	if (!_inheritedGates.empty()) {
		stage.skipReason = InheritedSkipReason(
			_inheritedGates,
			std::move(stage.skipReason));
	}
	_stages.push_back(std::move(stage));
}

void Runner::addGated(Fn<QString()> gate, Fn<void()> compose) {
	Expects(!_started && gate && compose);

	const auto first = std::make_shared<QString>();
	_inheritedGates.push_back([=] {
		if (first->isEmpty()) {
			*first = gate();
		}
		return *first;
	});
	compose();
	_inheritedGates.pop_back();
}

void Runner::addRecovery(Stage stage) {
	Expects(!_started);

	_stages.push_back(std::move(stage));
}

void Runner::waitEvent(const QString &event, crl::time timeout) {
	add({
		.name = u"wait for event: %1"_q.arg(event),
		.until = [=] { return HasFired(event); },
		.timeout = timeout,
	});
}

void Runner::waitForSessionReady(crl::time timeout) {
	add({
		.name = u"wait for session ready"_q,
		.until = SessionReady,
		.timeout = timeout,
	});
}

void Runner::waitForChatsLoaded(crl::time timeout) {
	const auto state = std::make_shared<ChatsLoadedWaitState>();
	add({
		.name = u"wait for chats loaded"_q,
		.run = [=] {
			StartChatsLoadedWait(state, _stageStarted, timeout);
		},
		.until = [=] { return ChatsLoadedWaitFinished(state); },
		.then = [=] {
			Note(u"chats loaded wait: loaded=%1 elapsedMs=%2"_q.arg(
				(state->outcome == ChatsLoadedWaitOutcome::Loaded)
					? u"true"_q
					: u"false"_q,
				QString::number(crl::now() - _stageStarted)));
		},
		.timeout = timeout,
	});
}

void Runner::waitForChatsLoadedStrict(crl::time timeout) {
	const auto state = std::make_shared<ChatsLoadedWaitState>();
	add({
		.name = u"wait for chats loaded (strict)"_q,
		.run = [=] {
			StartChatsLoadedWait(state, _stageStarted, timeout);
		},
		.until = [=] { return ChatsLoadedWaitSucceeded(state); },
		.timeout = timeout,
	});
}

void Runner::actOnWidget(
		const QString &name,
		Fn<QWidget*()> resolve,
		Fn<void(QWidget*)> action,
		Fn<bool(QWidget*)> ready,
		crl::time timeout,
		Fn<QString(QWidget*)> readinessDetails) {
	struct State {
		QPointer<QWidget> widget;
		QString pendingReason;
	};
	const auto state = std::make_shared<State>();
	add({
		.name = u"act on widget: %1"_q.arg(name),
		.until = [=] {
			const auto widget = resolve();
			if (!widget) {
				state->widget = nullptr;
				state->pendingReason = u"target does not exist"_q;
				return false;
			} else if (ready && !ready(widget)) {
				state->widget = nullptr;
				state->pendingReason = readinessDetails
					? readinessDetails(widget)
					: u"task readiness predicate did not pass"_q;
				return false;
			}
			state->widget = widget;
			state->pendingReason = QString();
			return true;
		},
		.then = [=] {
			if (const auto widget = state->widget.data()) {
				action(widget);
			} else {
				Fail(
					u"act on widget: %1"_q.arg(name),
					u"accepted target was destroyed before the action"_q);
			}
		},
		.timeout = timeout,
		.timeoutDetails = [=] { return state->pendingReason; },
	});
}

void Runner::captureWidget(
		const QString &name,
		Fn<QWidget*()> resolve,
		Fn<bool(QWidget*)> ready,
		crl::time timeout,
		Fn<QString(QWidget*)> readinessDetails) {
	captureAndInspect(
		name,
		std::move(resolve),
		std::move(ready),
		{},
		timeout,
		std::move(readinessDetails));
}

void Runner::captureAndInspect(
		const QString &name,
		Fn<QWidget*()> resolve,
		Fn<bool(QWidget*)> ready,
		Fn<void(QWidget*, const QImage &)> inspect,
		crl::time timeout,
		Fn<QString(QWidget*)> readinessDetails,
		Fn<QString()> skipReason) {
	const auto capture = std::make_shared<PreparedWidgetCapture>();
	add({
		.name = u"capture painted widget: %1"_q.arg(name),
		.skipReason = std::move(skipReason),
		.until = [=] {
			const auto widget = resolve();
			if (!capture->prepare(widget)) {
				return false;
			} else if (ready && !ready(widget)) {
				capture->invalidate(
					readinessDetails
						? readinessDetails(widget)
						: u"task readiness predicate did not pass"_q);
				return false;
			}
			return true;
		},
		.then = [=] {
			if (!capture->save(name) || !inspect) {
				return;
			}
			if (const auto widget = capture->widget()) {
				inspect(widget, capture->image());
			} else {
				Fail(
					u"inspect capture %1"_q.arg(name),
					u"accepted target was destroyed before inspection"_q);
			}
		},
		.timeout = timeout,
		.timeoutDetails = [=] { return capture->pendingReason(); },
	});
}

bool Runner::empty() const {
	return _stages.empty();
}

void Runner::onFinish(Fn<void()> callback) {
	if (!callback) {
		return;
	}
	if (_finished) {
		callback();
		return;
	}
	_onFinish.push_back(std::move(callback));
}

void Runner::start() {
	Expects(!_started && !_stages.empty());

	_started = true;
	LogRaw(u"SCENARIO_START: %1 stage(s)"_q.arg(_stages.size()));
	_watchdog.setCallback([=] {
		Fail(u"scenario watchdog"_q, u"hard wall-clock cap reached"_q);
		finish();
	});
	_watchdog.callOnce(WatchdogTimeout());
	const auto refusal = ApplySessionGate(this, ReadSessionGate());
	if (!refusal.isEmpty()) {
		for (auto &stage : _stages) {
			stage = RefusedStage(std::move(stage), refusal);
		}
	}
	beginStage();
	if (_finished) {
		return;
	}
	// On Windows every precise timer of the process stops while a precise
	// timer's handler runs, so the check runs from a call posted to Qt's
	// queue (crl::on_main() can run inside another handler's repaint). The
	// flag stays set until tick() returns, so a nested event loop inside a
	// stage callback starts no second check.
	_ticker.setCallback([this] {
		if (_tickQueued) {
			return;
		}
		_tickQueued = true;
		InvokeQueued(QCoreApplication::instance(), [this] {
			tick();
			_tickQueued = false;
		});
	});
	_ticker.callEach(kTickInterval);
}

void Runner::tick() {
	if (_finished) {
		return;
	}
	const auto &stage = _stages[_index];
	if (!stage.until || stage.until()) {
		completeStage();
	} else if (crl::now() - _stageStarted > stage.timeout) {
		const auto details = stage.timeoutDetails
			? stage.timeoutDetails()
			: QString();
		Fail(
			u"stage timed out: %1"_q.arg(stage.name),
			details.isEmpty()
				? u"waited %1 ms"_q.arg(stage.timeout)
				: u"waited %1 ms; last state: %2"_q.arg(
					stage.timeout).arg(details));
		finish();
	}
}

void Runner::beginStage() {
	while (true) {
		const auto &stage = _stages[_index];
		Step(stage.name);
		_stageStarted = crl::now();
		const auto reason = stage.skipReason
			? stage.skipReason()
			: QString();
		if (reason.isEmpty()) {
			if (stage.run) {
				stage.run();
			}
			return;
		}
		Skipped(stage.name, reason);
		if (++_index == int(_stages.size())) {
			finish();
			return;
		}
	}
}

void Runner::completeStage() {
	const auto &stage = _stages[_index];
	if (stage.then) {
		stage.then();
	}
	if (++_index == int(_stages.size())) {
		finish();
	} else {
		beginStage();
	}
}

void Runner::finish() {
	if (_finished) {
		return;
	}
	_finished = true;
	_ticker.cancel();
	_watchdog.cancel();
	const auto releases = std::move(_onFinish);
	for (const auto &callback : releases) {
		callback();
	}
	const auto settle = FinishSessionGate(this);
	const auto fuse = settle + kAbortAfterQuit;
	const auto fuseDeadline = crl::now() + fuse;
	QTimer::singleShot(int(fuse), [=] {
		ResolveQuitFuse(fuseDeadline, fuse);
	});
	CompleteAfterSessionDrain(this, settle, [this] {
		base::take(_stages);
	});
}

void Start() {
	if (!Active()) {
		return;
	}
	static auto Started = false;
	if (Started) {
		return;
	}
	Started = true;
	static auto runner = Runner();
	const auto provided = ranges::any_of(ScenarioProviders(), [](
			const Fn<bool(not_null<Runner*>)> &provider) {
		return provider(&runner);
	});
	if (!provided) {
		SetupScenario(&runner);
	}
	if (runner.empty()) {
		Note(u"no scenario registered"_q);
		return;
	}
	const auto marker = cWorkingDir() + u"testing"_q;
	if (!QFile::exists(marker)) {
		LogRaw(u"SCENARIO_REFUSED: missing disposable-copy marker %1"_q.arg(
			marker));
		return;
	}
	runner.start();
}

void AppendFinishReleaseSelfTest(
		not_null<Runner*> runner,
		FinishReleasePath path,
		bool registerRelease) {
	struct State {
		base::Timer timer;
		int releaseCount = 0;
	};
	const auto state = std::make_shared<State>();
	state->timer.setCallback([] {});
	state->timer.callEach(crl::time(5));

	if (registerRelease) {
		runner->onFinish([=] {
			state->timer.cancel();
			++state->releaseCount;
			Note(u"finish-release: ran count=%1"_q.arg(state->releaseCount));
			if (path == FinishReleasePath::LateRegister) {
				runner->onFinish([=] {
					Note(u"finish-release: late-ran"_q);
				});
			}
		});
	}

	const auto skipReason = [=] {
		return u"applies=0: finish-release skip-to-end armed=%1"_q.arg(
			state->timer.isActive() ? 1 : 0);
	};
	const auto neverReady = [=] {
		return !state->timer.isActive();
	};
	const auto requireArmed = [=] {
		Check(
			state->timer.isActive(),
			u"finish-release self-test: the 5 ms timer is still armed"_q,
			u"armed=%1"_q.arg(state->timer.isActive() ? 1 : 0));
	};

	switch (path) {
	case FinishReleasePath::Timeout:
		runner->add({
			.name = u"finish-release self-test: timeout"_q,
			.until = neverReady,
			.timeout = crl::time(500),
		});
		return;
	case FinishReleasePath::Watchdog:
		runner->add({
			.name = u"finish-release self-test: watchdog"_q,
			.until = neverReady,
			.timeout = kDefaultStageTimeout,
		});
		return;
	case FinishReleasePath::Complete:
		runner->add({
			.name = u"finish-release self-test: complete"_q,
			.then = requireArmed,
		});
		return;
	case FinishReleasePath::CompleteWithTeardown:
		runner->add({
			.name = u"finish-release self-test: work"_q,
			.then = requireArmed,
		});
		runner->add({
			.name = u"finish-release self-test: teardown"_q,
			.then = [=] {
				requireArmed();
				Note(u"finish-release: teardown-ran"_q);
			},
		});
		return;
	case FinishReleasePath::SkipAll:
		runner->add({
			.name = u"finish-release self-test: skipped first"_q,
			.skipReason = skipReason,
		});
		runner->add({
			.name = u"finish-release self-test: skipped last"_q,
			.skipReason = skipReason,
		});
		return;
	case FinishReleasePath::LateRegister:
		runner->add({
			.name = u"finish-release self-test: late register"_q,
			.then = requireArmed,
		});
		return;
	}
	Unexpected("Unknown FinishReleasePath");
}

void AppendStageTimingSelfTest(not_null<Runner*> runner) {
	struct State {
		TimingTicks ticks;
		crl::time spinStart = 0;
		crl::time spinEnd = 0;
		// Declared last, so it is destroyed first: it stops the meter's
		// thread and waits for it before |ticks|, which that thread uses,
		// is destroyed.
		std::unique_ptr<QThread> meter;
	};
	const auto state = std::make_shared<State>();
	runner->add({
		.name = u"stage timing self-test: start the meter"_q,
		.run = [=] {
			state->meter.reset(QThread::create([ticks = &state->ticks] {
				RunTimingMeter(ticks);
			}));
			state->meter->start();
		},
		.until = [=] {
			const auto ticks = TimingTicksCopy(&state->ticks);
			return int(ticks.size()) >= kTimingMeterWarmup;
		},
	});
	runner->add({
		.name = u"stage timing self-test: busy stage action"_q,
		// Begins from the first stage's completion, which used to run
		// inside the runner's precise timer handler.
		.run = [=] {
			state->spinStart = crl::now();
			while (crl::now() < state->spinStart + kTimingBusySpin) {
			}
			state->spinEnd = crl::now();
		},
		.until = [=] {
			const auto ticks = TimingTicksCopy(&state->ticks);
			return !ticks.empty() && (ticks.back() >= state->spinEnd);
		},
		.then = [=] {
			const auto ticks = TimingTicksCopy(&state->ticks);
			// Joins the meter now, so it does not tick through later stages.
			state->meter = nullptr;
			const auto gap = ReadTimingGap(
				ticks,
				state->spinStart,
				state->spinEnd);
			Check(
				gap.before && gap.after && (gap.largest < kTimingMaxGap),
				u"stage timing self-test: another thread's 10 ms precise "
				"timer kept ticking through the busy stage action"_q,
				u"largestGapMs=%1 busyMs=%2 ticks=%3 tickBefore=%4 "
				"tickAfter=%5"_q.arg(
					QString::number(gap.largest),
					QString::number(state->spinEnd - state->spinStart),
					QString::number(ticks.size()),
					gap.before ? u"1"_q : u"0"_q,
					gap.after ? u"1"_q : u"0"_q));
		},
	});
}

} // namespace Test

#else // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS

#include "test/test_agent.h"

namespace Test {

void Start() {
}

} // namespace Test

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
