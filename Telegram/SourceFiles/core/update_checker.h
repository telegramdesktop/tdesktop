/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "mtproto/dedicated_file_loader.h"

namespace Main {
class Session;
} // namespace Main

namespace Core {

bool UpdaterDisabled();
void SetUpdaterDisabledAtStartup();

class Updater;

class UpdateChecker {
public:
	enum class State {
		None,
		Download,
		Ready,
	};
	using Progress = MTP::AbstractDedicatedLoader::Progress;

	enum class Origin {
		Automatic,
		Manual,
		External,
	};
	enum class Phase {
		Waiting,
		Checking,
		Loading,
		Unpacking,
		Ready,
		Latest,
		Failed,
	};
	struct Status {
		Phase phase = Phase::Waiting;
		Origin origin = Origin::Automatic;
		Progress progress;
	};

	UpdateChecker();

	[[nodiscard]] Status status() const;
	[[nodiscard]] rpl::producer<Status> statusValue() const;
	bool checkNow(Origin origin);

	rpl::producer<> checking() const;
	rpl::producer<> isLatest() const;
	rpl::producer<Progress> progress() const;
	rpl::producer<> failed() const;
	rpl::producer<> ready() const;

	void start(bool forceWait = false);
	void stop();
	void test();

	void setMtproto(base::weak_ptr<Main::Session> session);

	State state() const;
	int already() const;
	int size() const;
	bool percent() const;

private:
	const std::shared_ptr<Updater> _updater;

};

[[nodiscard]] bool WriteUpdateVersionFile(
	const QString &directory,
	quint32 version,
	quint64 canaryVersion);

bool checkReadyUpdate();
#if defined Q_OS_MACOS || defined Q_OS_WIN
enum class ReadyUpdateInstall {
	Failed,
	Unpacked,
	Protected,
};
[[nodiscard]] ReadyUpdateInstall prepareReadyUpdate();
#endif // Q_OS_MACOS || Q_OS_WIN
void UpdateApplication();
QString countAlphaVersionSignature(uint64 version);

} // namespace Core
