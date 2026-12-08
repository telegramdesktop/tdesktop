/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "test/test_l10n_seams.h"

#if defined _DEBUG || defined TDESKTOP_RELEASE_TEST_HARNESS

#include "mtproto/mtp_instance.h"
#include "mtproto/mtproto_auth_key.h"
#include "test/test_log.h"

#include <QtCore/QTime>

#include <atomic>

namespace Test {
namespace {

void (*LangReadObserver)(ushort key) = nullptr;
std::optional<double> (*AppConfigDoubleOverride)(const QString &key)
	= nullptr;
std::optional<bool> (*AppConfigBoolOverride)(const QString &key) = nullptr;
std::optional<QString> (*AppConfigStringOverride)(const QString &key)
	= nullptr;
bool (*RequestHolder)(
	not_null<MTP::Instance*> instance,
	const MTP::details::SerializedRequest &request) = nullptr;

// The session-end hold: compared by address only, never dereferenced, and
// never cleared once its control was taken, so it outlives the instance.
// SendingScope counts its calls in SendingCalls before it reads
// HeldInstance, and the arm stores HeldInstance before it reads
// SendingCalls: with sequentially consistent atomics either the call sees
// the arm and returns, or the arm sees the call and refuses.
std::atomic<const MTP::Instance*> HeldInstance = nullptr;
std::atomic<int> SendingCalls = 0;
mtpRequestId LastHeldRequestId = 0;

[[nodiscard]] bool HasMainDcKey(not_null<MTP::Instance*> instance) {
	const auto mainDcId = instance->mainDcId();
	const auto keys = instance->getKeysForWrite();
	return ranges::any_of(keys, [&](const MTP::AuthKeyPtr &key) {
		return (key->dcId() == mainDcId);
	});
}

} // namespace

void NoteLangRead(ushort key) {
	if (LangReadObserver) {
		LangReadObserver(key);
	}
}

std::optional<double> OverrideAppConfigDouble(const QString &key) {
	return AppConfigDoubleOverride
		? AppConfigDoubleOverride(key)
		: std::nullopt;
}

std::optional<bool> OverrideAppConfigBool(const QString &key) {
	return AppConfigBoolOverride
		? AppConfigBoolOverride(key)
		: std::nullopt;
}

std::optional<QString> OverrideAppConfigString(const QString &key) {
	return AppConfigStringOverride
		? AppConfigStringOverride(key)
		: std::nullopt;
}

bool HoldRequest(
		not_null<MTP::Instance*> instance,
		const MTP::details::SerializedRequest &request) {
	if (instance.get() == HeldInstance.load()) {
		LastHeldRequestId = request->requestId;
		Note(u"session-end: held request=%1 time=%2"_q.arg(
			QString::number(request->requestId),
			QTime::currentTime().toString(u"hh:mm:ss.zzz"_q)));
		return true;
	}
	return RequestHolder && RequestHolder(instance, request);
}

SendingScope::SendingScope(not_null<MTP::Instance*> instance) {
	++SendingCalls;
	if (instance.get() == HeldInstance.load()) {
		--SendingCalls;
		_held = true;
	}
}

SendingScope::~SendingScope() {
	if (!_held) {
		--SendingCalls;
	}
}

bool HoldInstanceUntilExit(not_null<MTP::Instance*> instance) {
	const auto refuse = [](const QString &reason) {
		Note(u"session-end: hold refused: "_q + reason);
		return false;
	};
	if (HeldInstance.load()) {
		return refuse(u"an instance is already held"_q);
	} else if (!instance->isTestMode()) {
		return refuse(u"the instance is not in Test mode"_q);
	} else if (!HasMainDcKey(instance)) {
		return refuse(u"no persistent key for main DC %1"_q.arg(
			instance->mainDcId()));
	}
	HeldInstance = instance.get();
	if (SendingCalls.load()) {
		HeldInstance = nullptr;
		return refuse(u"a send is in progress"_q);
	}
	LOG(("Test Info: Session end cut, "
		"every request of the Test instance is held from here until exit."));
	LastHeldRequestId = 0;
	const auto controlId = instance->send(MTPhelp_GetNearestDc());
	if (!controlId || (controlId != LastHeldRequestId)) {
		HeldInstance = nullptr;
		return refuse(u"control request=%1 not taken, last held=%2"_q.arg(
			QString::number(controlId),
			QString::number(LastHeldRequestId)));
	}
	Note(u"session-end: hold armed main_dc=%1 control request=%2"_q.arg(
		QString::number(instance->mainDcId()),
		QString::number(controlId)));
	return true;
}

void SetLangReadObserver(void (*observer)(ushort key)) {
	LangReadObserver = observer;
}

void SetAppConfigDoubleOverride(
		std::optional<double> (*override)(const QString &key)) {
	AppConfigDoubleOverride = override;
}

void SetAppConfigBoolOverride(
		std::optional<bool> (*override)(const QString &key)) {
	AppConfigBoolOverride = override;
}

void SetAppConfigStringOverride(
		std::optional<QString> (*override)(const QString &key)) {
	AppConfigStringOverride = override;
}

void SetRequestHolder(bool (*holder)(
		not_null<MTP::Instance*> instance,
		const MTP::details::SerializedRequest &request)) {
	RequestHolder = holder;
}

} // namespace Test

#else // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS

namespace Test {

void NoteLangRead(ushort) {
}

std::optional<double> OverrideAppConfigDouble(const QString &) {
	return std::nullopt;
}

std::optional<bool> OverrideAppConfigBool(const QString &) {
	return std::nullopt;
}

std::optional<QString> OverrideAppConfigString(const QString &) {
	return std::nullopt;
}

bool HoldRequest(
		not_null<MTP::Instance*>,
		const MTP::details::SerializedRequest &) {
	return false;
}

SendingScope::SendingScope(not_null<MTP::Instance*>) {
}

SendingScope::~SendingScope() {
}

} // namespace Test

#endif // _DEBUG || TDESKTOP_RELEASE_TEST_HARNESS
