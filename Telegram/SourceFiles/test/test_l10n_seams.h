/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

// Usage and limits: docs/helpers/test_l10n_seams.md.

#include "base/basic_types.h"

#include <optional>

namespace MTP {
class Instance;
namespace details {
class SerializedRequest;
} // namespace details
} // namespace MTP

namespace Test {

// The entry points below are what production code calls. Each is a no-op
// until its handler is installed, so the call site needs no condition
// around it, and the Release branch of this module defines them alone.

// Lang::details::Current() reports every phrase read here.
void NoteLangRead(ushort key);

// Main::AppConfig::getDouble(), getBool() and getString() ask here before
// reading the server value. Each returns nullopt until its override is
// installed.
[[nodiscard]] std::optional<double> OverrideAppConfigDouble(
	const QString &key);
[[nodiscard]] std::optional<bool> OverrideAppConfigBool(const QString &key);
[[nodiscard]] std::optional<QString> OverrideAppConfigString(
	const QString &key);

// MTP::details::Session::sendPrepared() asks here first. True means the
// request was taken: it never enters the send map, and its callbacks stay
// registered in |instance| for the holder to answer later. Every request
// of an instance HoldInstanceUntilExit() armed is taken here, before the
// installed holder is asked; any other request is the holder's to take.
[[nodiscard]] bool HoldRequest(
	not_null<MTP::Instance*> instance,
	const MTP::details::SerializedRequest &request);

// MTP::details::SessionPrivate::tryToSend() keeps one for its whole call,
// on its session's thread, and returns at once when it is held(): true for
// every session of an instance HoldInstanceUntilExit() armed, so no
// request queued before the arm, resend, ping, ack or key bind goes out
// on it. While a call that is not held runs, in any instance, arming
// refuses.
class SendingScope final {
public:
	explicit SendingScope(not_null<MTP::Instance*> instance);
	SendingScope(const SendingScope &) = delete;
	SendingScope &operator=(const SendingScope &) = delete;
	~SendingScope();

	[[nodiscard]] bool held() const {
		return _held;
	}

private:
	bool _held = false;

};

// Debug-only installers, deliberately left undefined in a Release build
// like RpcRetryProbe() in test_rpc_retry.h. Pass nullptr to remove. The
// observer runs on every phrase read on the main thread, so it must be
// cheap and must not read phrases itself. The holder runs inside
// sendPrepared(), in the middle of MTP's request bookkeeping: it must be
// cheap and must post any answer, never deliver it inside the call.
void SetLangReadObserver(void (*observer)(ushort key));
void SetAppConfigDoubleOverride(
	std::optional<double> (*override)(const QString &key));
void SetAppConfigBoolOverride(
	std::optional<bool> (*override)(const QString &key));
void SetAppConfigStringOverride(
	std::optional<QString> (*override)(const QString &key));
void SetRequestHolder(bool (*holder)(
	not_null<MTP::Instance*> instance,
	const MTP::details::SerializedRequest &request));

// The session-end hold, called only by Test::EndSessionKeepingKeys()
// (test_session_end.h) and left undefined in a Release build like the
// installers. Main thread only. Refuses, arming nothing, when an instance
// is already armed, |instance| is not in Test mode or it has no persistent
// key for its main DC. Otherwise it arms |instance|, then disarms it and
// refuses when a SendingScope that is not held still lives in any
// session: a send is in progress, the session stays live and the caller
// may try again later. Otherwise it writes one "Test Info: Session end
// cut" line to the app log and sends one read-only help.getNearestDc on
// the main DC: true when the arm took exactly that request. From the cut
// every request of |instance| is taken, never sent and never answered,
// and no session of it writes anything, what it had queued included,
// until the process exits: nothing disarms it, and SetRequestHolder()
// changes only the holder asked for other instances. A control the arm
// did not take disarms it and returns false. Each taken request writes
// "NOTE: session-end: held request=<id> time=<hh:mm:ss.zzz>"; a refusal
// writes "NOTE: session-end: hold refused: <reason>".
[[nodiscard]] bool HoldInstanceUntilExit(not_null<MTP::Instance*> instance);

} // namespace Test
