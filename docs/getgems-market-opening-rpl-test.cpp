/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "base/assertion.h"
#include "data/data_external_gift_market_preview.h"
#include <rpl/event_stream.h>
#include <rpl/range.h>
#include <rpl/take.h>
#include <rpl/variable.h>

#include <QtCore/QCoreApplication>
#include <QtCore/QTimer>

#include <cassert>
#include <iostream>
#include <memory>

namespace base::assertion {
void log(const char *message, const char *file, int line) {
	std::cerr << message << ' ' << file << ':' << line << '\n';
}
} // namespace base::assertion

namespace {
using namespace Data::ExternalGiftMarket;

struct Owner {
	rpl::lifetime lifetime;
};

struct State {
	rpl::lifetime loading;
	OpeningCompletion opening;
};

struct Harness {
	std::unique_ptr<Owner> owner = std::make_unique<Owner>();
	rpl::variable<bool> locked = false;
	rpl::variable<int> session = 1;
	rpl::event_stream<OpeningPhase> native;
	rpl::event_stream<OpeningPhase> provider;
	bool destroyOnFinish = false;
	int finished = 0;
	int shown = 0;
	int cancelled = 0;
	OpeningAction action = OpeningAction::Wait;
	std::weak_ptr<State> previous;
	~Harness() { owner.reset(); }

	void start(rpl::producer<OpeningPhase> nativeSource,
			   rpl::producer<OpeningPhase> providerSource) {
		const auto state = std::make_shared<State>();
		previous = state;
		owner->lifetime.add([this, state] {
			if (state->opening.finish())
				++cancelled;
			state->loading.destroy();
		});
		const auto weak = std::weak_ptr<State>(state);
		const auto complete = [this](const std::shared_ptr<State> &state,
									 OpeningAction result) {
			if (result == OpeningAction::Wait || !state->opening.finish())
				return;
			state->loading.destroy();
			++finished;
			action = result;
			if (destroyOnFinish)
				owner.reset();
			if (owner
				&& !locked.current()
				&& session.current() == 1
				&& (result == OpeningAction::Native
				 || result == OpeningAction::Provider))
				++shown;
		};
		session.value() |
			rpl::on_next(
				[=](int current) {
					if (current != 1) {
						if (const auto state = weak.lock())
							complete(state, OpeningAction::Nothing);
					}
				},
				state->loading);
		if (state->opening.finished())
			return;
		locked.value() |
			rpl::on_next(
				[=](bool current) {
					if (current) {
						if (const auto state = weak.lock())
							complete(state, OpeningAction::Nothing);
					}
				},
				state->loading);
		if (state->opening.finished())
			return;
		std::move(nativeSource) | rpl::take(1) |
			rpl::on_next(
				[=](OpeningPhase result) {
					if (const auto state = weak.lock();
						state && !state->opening.finished()) {
						complete(state, state->opening.updateNative(result));
					}
				},
				state->loading);
		if (state->opening.finished())
			return;
		std::move(providerSource) | rpl::take(1) |
			rpl::on_next(
				[=](OpeningPhase result) {
					if (const auto state = weak.lock();
						state && !state->opening.finished()) {
						complete(
								 state,
								 state->opening.updateProvider(result));
					}
				},
				state->loading);
	}
};
} // namespace

int main(int argc, char **argv) {
	QCoreApplication app(argc, argv);
	using Phase = OpeningPhase;
	using Action = OpeningAction;
	{
		Harness h;
		h.destroyOnFinish = true;
		h.start(rpl::single(Phase::Available), h.provider.events());
		assert(!h.owner
			&& h.finished == 1
			&& h.shown == 0
			   && h.previous.expired());
		h.provider.fire(Phase::Available);
		assert(h.finished == 1 && h.cancelled == 0);
	}
	{
		Harness h;
		h.start(rpl::single(Phase::Failed), h.provider.events());
		assert(h.finished == 0);
		h.provider.fire(Phase::Available);
		assert(h.action == Action::Provider
			&& h.finished == 1
			   && h.shown == 1);
		h.provider.fire(Phase::Failed);
		assert(h.finished == 1);
	}
	{
		Harness h;
		h.start(h.native.events(), rpl::single(Phase::Available));
		assert(h.action == Action::Provider && h.finished == 1);
		h.native.fire(Phase::Available);
		assert(h.finished == 1);
	}
	{
		Harness h;
		h.start(rpl::single(Phase::Empty), rpl::single(Phase::Failed));
		assert(h.action == Action::Nothing
			&& h.finished == 1
			   && h.shown == 0);
	}
	{
		Harness h;
		h.start(h.native.events(), h.provider.events());
		h.locked = true;
		h.provider.fire(Phase::Available);
		assert(h.action == Action::Nothing
			&& h.finished == 1
			   && h.shown == 0);
	}
	{
		Harness h;
		h.start(h.native.events(), h.provider.events());
		h.session = 2;
		h.native.fire(Phase::Available);
		assert(h.action == Action::Nothing
			&& h.finished == 1
			   && h.shown == 0);
	}
	{
		Harness h;
		h.start(h.native.events(), h.provider.events());
		h.owner.reset();
		h.provider.fire(Phase::Available);
		assert(h.finished == 0
			&& h.shown == 0
			&& h.cancelled == 1
			   && h.previous.expired());
	}
	{
		Harness h;
		h.destroyOnFinish = true;
		h.start(h.native.events(), h.provider.events());
		QTimer::singleShot(
						   0,
						   &app,
						   [&] { h.provider.fire(Phase::Available); });
		QTimer::singleShot(0, &app, [&] { h.native.fire(Phase::Available); });
		QTimer::singleShot(10, &app, &QCoreApplication::quit);
		app.exec();
		assert(!h.owner
			&& h.finished == 1
			&& h.shown == 0
			   && h.previous.expired());
	}
	{
		const auto scope = Scope{ 123, 456 };
		const auto query = PreviewQuery{ .scope = scope,
										 .session = 11,
										 .recipientSession = 11,
										 .selfRecipient = true };
		const auto replacement = PreviewQuery{ .scope = { 124, 456 },
											   .session = 12,
											   .recipientSession = 12,
											   .selfRecipient = true };
		const auto now = PreviewClock{ 1000, 0 };
		const auto preview = std::make_shared<PreviewCoordinator>();
		const auto ticket = preview->begin(query, now);
		assert(ticket
			   && preview->accept(
				   *ticket,
				   query,
				   { { scope, {} }, "opening-handle", {}, true, false },
				   now));
		assert(!preview->begin(replacement, now));
		std::optional<ClosedPreviewView> closed;
		rpl::lifetime lifetime;
		lifetime.add([&] {
			preview->cancel();
			closed = preview->takeClosedView();
		});
		lifetime.destroy();
		assert(closed
			&& closed->scope == scope
			   && closed->handle == "opening-handle");
		lifetime.destroy();
		assert(closed && !preview->takeClosedView());
		assert(preview->begin(replacement, now));
	}
	std::cout
		<< "RPL lifecycle and Qt event-loop component checks passed, Qt "
		<< qVersion() << '\n';
}
