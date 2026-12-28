/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/update_checker.h"

#include "base/platform/base_platform_file_utilities.h"
#include "base/platform/base_platform_info.h"
#include "base/bytes.h"
#include "base/timer.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/changelogs.h"
#include "core/click_handler_types.h"
#include "core/core_settings.h"
#include "core/update_channel.h"
#include "core/update_keys.h"
#include "core/update_unpack.h"
#include "core/update_verify.h"
#include "core/version.h"
#include "data/data_channel.h"
#include "data/data_session.h"
#include "info/info_controller.h"
#include "info/info_memento.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "platform/platform_specific.h"
#include "settings/sections/settings_advanced.h"
#include "settings/settings_intro.h"
#include "storage/localstorage.h"
#include "test/test_agent.h"
#include "ui/layers/box_content.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include <QtCore/QFileSystemWatcher>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

#include <ksandbox.h>

#if !defined Q_OS_WIN && !defined Q_OS_MACOS
#include "base/platform/linux/base_linux_xdp_utilities.h"
#include "platform/linux/update_install_linux.h"

#include <flatpakportal/flatpakportal.hpp>
#elif defined Q_OS_MACOS // !Q_OS_WIN && !Q_OS_MACOS
#include "platform/mac/update_install_mac.h"
#else // Q_OS_MACOS
#include "platform/win/update_install_win.h"
#endif // Q_OS_WIN

extern "C" {
#include <openssl/rsa.h>
#include <openssl/pem.h>
#include <openssl/bio.h>
} // extern "C"

#ifndef Q_OS_WIN
#include <unistd.h>
#endif // !Q_OS_WIN

namespace Core {
namespace {

constexpr auto kUpdaterTimeout = 10 * crl::time(1000);
constexpr auto kMaxResponseSize = 1024 * 1024;

// Alpha and canary builds are published far more often than the eight hours
// a stable build waits, so they ask every ten to fifteen minutes instead.
constexpr auto kFrequentUpdateDelayConstPart = 600;
constexpr auto kFrequentUpdateDelayRandPart = 300;

// tdata/version marker for installed v2 canary packages, holding the full
// 64-bit (base << 32 | counter) version. 0x7FFFFFFF is the alpha marker.
constexpr auto kVersionFileCanaryMarker = quint32(0x7FFFFFFE);

#if !defined Q_OS_WIN && !defined Q_OS_MACOS
constexpr auto kFlatpakPortalService = "org.freedesktop.portal.Flatpak";
constexpr auto kFlatpakPortalObjectPath = "/org/freedesktop/portal/Flatpak";
constexpr auto kFlatpakUpdated = "/app/.updated"_cs;
#endif // !Q_OS_WIN && !Q_OS_MACOS

#ifdef TDESKTOP_DISABLE_AUTOUPDATE
bool UpdaterIsDisabled = true;
#else // TDESKTOP_DISABLE_AUTOUPDATE
bool UpdaterIsDisabled = false;
#endif // TDESKTOP_DISABLE_AUTOUPDATE

std::weak_ptr<Updater> UpdaterInstance;

using Progress = UpdateChecker::Progress;
using State = UpdateChecker::State;
using Phase = UpdateChecker::Phase;
using Origin = UpdateChecker::Origin;
using Status = UpdateChecker::Status;

#ifdef Q_OS_WIN
using VersionInt = DWORD;
using VersionChar = WCHAR;
#else // Q_OS_WIN
using VersionInt = int;
using VersionChar = wchar_t;
#endif // Q_OS_WIN

using Loader = MTP::AbstractDedicatedLoader;

#if !defined Q_OS_WIN && !defined Q_OS_MACOS
using namespace gi::repository;
namespace GObject = gi::repository::GObject;
#endif // !Q_OS_WIN && !Q_OS_MACOS

struct BIODeleter {
	void operator()(BIO *value) {
		BIO_free(value);
	}
};

inline auto MakeBIO(const void *buf, int len) {
	return std::unique_ptr<BIO, BIODeleter>{
		BIO_new_mem_buf(buf, len),
	};
}

[[nodiscard]] bool HttpGoesAroundProxy() {
	return IsAppLaunched() && App().settings().proxy().isMtprotoOnly();
}

class Checker : public base::has_weak_ptr {
public:
	Checker(bool testing);

	virtual void start() = 0;

	virtual bool poll() const;

	rpl::producer<std::shared_ptr<Loader>> ready() const;
	rpl::producer<> failed() const;

	rpl::lifetime &lifetime();

	virtual ~Checker() = default;

protected:
	bool testing() const;
	void done(std::shared_ptr<Loader> result);
	void fail();

private:
	bool _testing = false;
	rpl::event_stream<std::shared_ptr<Loader>> _ready;
	rpl::event_stream<> _failed;

	rpl::lifetime _lifetime;

};

struct Implementation {
	std::unique_ptr<Checker> checker;
	std::shared_ptr<Loader> loader;
	bool failed = false;

};

class HttpChecker : public Checker {
public:
	HttpChecker(bool testing);

	void start() override;

	~HttpChecker();

private:
	void gotResponse();
	void gotFailure(QNetworkReply::NetworkError e);
	void clearSentRequest();
	bool handleResponse(const QByteArray &response);
	std::optional<QString> parseOldResponse(
		const QByteArray &response) const;
	std::optional<QString> parseResponse(const QByteArray &response) const;
	QString validateLatestUrl(
		uint64 availableVersion,
		bool isAvailableAlpha,
		QString url) const;

	std::unique_ptr<QNetworkAccessManager> _manager;
	QNetworkReply *_reply = nullptr;

};

class HttpLoaderActor;

class HttpLoader : public Loader {
public:
	HttpLoader(const QString &url);

	~HttpLoader();

private:
	void startLoading() override;

	friend class HttpLoaderActor;

	QString _url;
	std::unique_ptr<QThread> _thread;
	HttpLoaderActor *_actor = nullptr;

};

class HttpLoaderActor : public QObject {
public:
	HttpLoaderActor(
		not_null<HttpLoader*> parent,
		not_null<QThread*> thread,
		const QString &url);

private:
	void start();
	void sendRequest();

	void gotMetaData();
	void partFinished(qint64 got, qint64 total);
	void partFailed(QNetworkReply::NetworkError e);

	not_null<HttpLoader*> _parent;
	QString _url;
	QNetworkAccessManager _manager;
	std::unique_ptr<QNetworkReply> _reply;

};

class MtpChecker : public Checker {
public:
	MtpChecker(base::weak_ptr<Main::Session> session, bool testing);

	void start() override;

private:
	using FileLocation = MTP::DedicatedLoader::Location;

	using Checker::fail;
	Fn<void(const MTP::Error &error)> failHandler();

	void gotMessage(const MTPmessages_Messages &result);
	std::optional<FileLocation> parseMessage(
		const MTPmessages_Messages &result) const;
	std::optional<FileLocation> parseText(const QByteArray &text) const;
	FileLocation validateLatestLocation(
		uint64 availableVersion,
		const FileLocation &location) const;

	void startCanary();
	void requestCanaryMetadata(
		const MTPInputChannel &channel,
		int messageId,
		bool fallbackToPinned);
	void requestCanaryPinnedFallback(const MTPInputChannel &channel);
	void gotCanaryMessage(
		const MTPInputChannel &channel,
		const MTPmessages_Messages &result,
		int messageId,
		bool fallbackToPinned);
	void parseCanaryMetadata(
		const MTPInputChannel &channel,
		const QByteArray &text);

	MTP::WeakInstance _mtp;

};

#if !defined Q_OS_WIN && !defined Q_OS_MACOS
class FlatpakChecker : public Checker {
public:
	FlatpakChecker(bool testing);

	void start() override;

	bool poll() const override;

	~FlatpakChecker();

private:
	FlatpakPortal::Flatpak _interface;
	FlatpakPortal::FlatpakUpdateMonitor _monitor;
	QFileSystemWatcher _watcher;
	ulong _updateAvailableSignal = 0;

};

class FlatpakLoader : public Loader {
public:
	FlatpakLoader(FlatpakPortal::FlatpakUpdateMonitor monitor);

	~FlatpakLoader();

private:
	void startLoading() override;

	FlatpakPortal::FlatpakUpdateMonitor _monitor;
	ulong _progressSignal = 0;

};
#endif // !Q_OS_WIN && !Q_OS_MACOS

std::shared_ptr<Updater> GetUpdaterInstance() {
	if (const auto result = UpdaterInstance.lock()) {
		return result;
	}
	const auto result = std::make_shared<Updater>();
	UpdaterInstance = result;
	return result;
}

[[nodiscard]] base::weak_ptr<Main::Session> LookupCanaryPrivateSession(
		base::weak_ptr<Main::Session> fallback) {
	if (BuildUpdateChannel != Updates::Channel::CanaryPrivate
		|| !CanaryPrivateChannelId
		|| !IsAppLaunched()
		|| !App().domain().started()) {
		return fallback;
	}
	for (const auto &[index, account] : App().domain().accounts()) {
		if (const auto session = account->maybeSession()) {
			const auto channel = session->data().channelLoaded(
				ChannelId(BareId(CanaryPrivateChannelId)));
			if (channel && channel->amParticipant()) {
				return base::make_weak(session);
			}
		}
	}
	return fallback;
}

QString UpdatesFolder() {
	return cWorkingDir() + u"tupdates"_q;
}

void ClearAll() {
#if !defined Q_OS_WIN && !defined Q_OS_MACOS
	if (!KSandbox::isInside()) {
		auto error = QString();
		if (!Platform::ClearUpdateData(cWorkingDir(), error)) {
			LOG(("Update Error: %1").arg(error));
		}
		return;
	}
#endif // !Q_OS_WIN && !Q_OS_MACOS
	base::Platform::DeleteDirectory(UpdatesFolder());
}

QString FindUpdateFile() {
	QDir updates(UpdatesFolder());
	if (!updates.exists()) {
		return QString();
	}
	const auto list = updates.entryInfoList(QDir::Files);
	for (const auto &info : list) {
		static const auto RegExpV2 = QRegularExpression(
			"^td-update-(win|mac|linux)-(x86|x64|arm)-\\d+"
			"(-beta|-canary-\\d+(-private)?)?$",
			QRegularExpression::CaseInsensitiveOption
		);
		if (RegExpV2.match(info.fileName()).hasMatch()) {
			return info.absoluteFilePath();
		}
	}
	return QString();
}

[[nodiscard]] std::optional<Updates::Manifest> HeldManifest() {
	auto error = QString();
	auto result = Updates::ParseVerifiedManifest(
		Updates::EmbeddedManifest(),
		Updates::EmbeddedManifestSignature(),
		Updates::RootPublicKeyPem(),
		&error);
	if (!result) {
		LOG(("Update Error: Bad embedded manifest: %1").arg(error));
	}
	auto manifest = QByteArray();
	auto signature = QByteArray();
	if (Local::readUpdateManifest(&manifest, &signature)) {
		auto persisted = Updates::ParseVerifiedManifest(
			manifest,
			signature,
			Updates::RootPublicKeyPem());
		if (persisted && (!result || persisted->version > result->version)) {
			result = std::move(persisted);
		}
	}
	return result;
}

void AdoptManifest(const Updates::Manifest &manifest) {
	const auto held = HeldManifest();
	if (!held || manifest.version > held->version) {
		LOG(("Update Info: Adopting manifest version %1."
			).arg(manifest.version));
		Local::writeUpdateManifest(manifest.bytes, manifest.signature);
	}
}

QString ExtractFilename(const QString &url) {
	const auto expression = QRegularExpression(u"/([^/\\?]+)(\\?|$)"_q);
	if (const auto match = expression.match(url); match.hasMatch()) {
		return match.captured(1).replace(
			QRegularExpression(u"[^a-zA-Z0-9_\\-]"_q),
			QString());
	}
	return QString();
}

#ifndef TDESKTOP_DISABLE_AUTOUPDATE

enum class ManifestAdoption {
	Queued,
	Immediate,
};

[[nodiscard]] bool WriteUpdateReadyFile(const QString &readyFilePath) {
	QFile readyFile(readyFilePath);
	if (readyFile.open(QIODevice::WriteOnly)) {
		if (readyFile.write("1", 1)) {
			readyFile.close();
		} else {
			LOG(("Update Error: cant write ready file '%1'").arg(readyFilePath));
			return false;
		}
	} else {
		LOG(("Update Error: cant create ready file '%1'").arg(readyFilePath));
		return false;
	}
	return true;
}

[[nodiscard]] std::optional<Updates::VerifiedUpdate> VerifyUpdateV2(
		const QByteArray &content,
		ManifestAdoption adoption) {
	// The expected target follows the feed key, not the build: an x64
	// build under Rosetta asks for armac and must accept that package.
	const auto target = Updates::TargetFromPlatformKey(
		Platform::AutoUpdateKey().toLatin1());
	if (!target) {
		LOG(("Update Error: No v2 target for platform key '%1'."
			).arg(Platform::AutoUpdateKey()));
		return std::nullopt;
	}

	// The full verification happens before any decompression, so no
	// unauthenticated bytes ever reach the LZMA or QDataStream parsers.
	auto error = QString();
	auto verified = Updates::VerifyUpdate(
		content,
		BuildUpdateChannel,
		AppBetaVersion || cInstallBetaVersion(),
		*target,
		RunningUpdateVersion(),
		HeldManifest(),
		Updates::RootPublicKeyPem(),
		base::unixtime::now(),
		&error);
	if (!verified) {
		LOG(("Update Error: v2 update rejected: %1").arg(error));
		return std::nullopt;
	}
	if (verified->adoptManifest) {
		if (adoption == ManifestAdoption::Immediate) {
			AdoptManifest(verified->manifest);
		} else {
			crl::on_main([manifest = verified->manifest] {
				AdoptManifest(manifest);
			});
		}
	}
	return verified;
}

#if defined Q_OS_MACOS || defined Q_OS_WIN
[[nodiscard]] bool VerifyKeptUpdate(
		const QByteArray &content,
		Platform::UpdateInstallMode mode,
		ManifestAdoption adoption) {
	if (!VerifyUpdateV2(content, adoption)) {
		return false;
	}
#ifdef Q_OS_WIN
	if (mode == Platform::UpdateInstallMode::Protected) {
		auto error = QString();
		if (!Platform::ValidateProtectedUpdate(
				content,
				cInstallBetaVersion(),
				error)) {
			LOG(("Update Error: %1").arg(error));
			return false;
		}
	}
#endif // Q_OS_WIN
	return true;
}
#endif // Q_OS_MACOS || Q_OS_WIN

[[nodiscard]] bool UnpackUpdateV2(
		const QString &filepath,
		const QByteArray &content,
		ManifestAdoption adoption) {
	const auto verified = VerifyUpdateV2(content, adoption);
	if (!verified) {
		return false;
	}

	const auto tempDirPath = cWorkingDir() + u"tupdates/temp"_q;
	const auto readyFilePath = cWorkingDir() + u"tupdates/temp/ready"_q;
	base::Platform::DeleteDirectory(tempDirPath);

	QDir tempDir(tempDirPath);
	if (tempDir.exists() || QFile(readyFilePath).exists()) {
		LOG(("Update Error: cant clear tupdates/temp dir!"));
		return false;
	}

	auto error = QString();
	const auto uncompressed = Updates::DecompressUpdatePayload(
		*verified,
		&error);
	if (!uncompressed) {
		LOG(("Update Error: %1").arg(error));
		return false;
	}

	tempDir.mkdir(tempDir.absolutePath());

	const auto canary
		= (verified->envelope.channel == Updates::Channel::CanaryPublic)
		|| (verified->envelope.channel == Updates::Channel::CanaryPrivate);
	if (!Updates::ExtractUpdateFiles(
			*uncompressed,
			verified->envelope.version,
			tempDirPath,
			&error)) {
		LOG(("Update Error: %1").arg(error));
		return false;
	}
	if (!WriteUpdateVersionFile(
			tempDirPath,
			Updates::UpdateVersionBase(verified->envelope.version),
			canary ? verified->envelope.version : 0)) {
		return false;
	}

	if (!WriteUpdateReadyFile(readyFilePath)) {
		return false;
	}
	QFile(filepath).remove();

	return true;
}

#endif // !TDESKTOP_DISABLE_AUTOUPDATE

bool UnpackUpdate(const QString &filepath) {
#ifndef TDESKTOP_DISABLE_AUTOUPDATE
	if (filepath.isEmpty()) {
		return true;
	}

#if defined Q_OS_MACOS || defined Q_OS_WIN
	auto error = QString();
	const auto mode = Platform::GetUpdateInstallMode(
		cExeDir() + cExeName(),
		error);
	if (mode == Platform::UpdateInstallMode::Refused) {
		LOG(("Update Error: %1").arg(error));
		return false;
	}
	const auto content = Platform::ReadUpdatePackage(filepath, error);
	if (!content) {
		LOG(("Update Error: %1").arg(error));
		return false;
	} else if (!Updates::IsV2UpdateFile(*content)) {
		LOG(("Update Error: unsupported update format (missing v2 magic)."));
		return false;
	} else if (!VerifyKeptUpdate(*content, mode, ManifestAdoption::Queued)) {
		return false;
	}
	const auto ready = Platform::ReadyUpdatePackagePath(cWorkingDir());
	QFile::remove(ready);
	if (!QFile::rename(filepath, ready)) {
		LOG(("Update Error: could not keep the verified update package."));
		return false;
	}
	return true;
#else // Q_OS_MACOS || Q_OS_WIN
	auto error = QString();
	const auto mode = KSandbox::isInside()
		? Platform::UpdateInstallMode::Writable
		: Platform::GetUpdateInstallMode(cExeDir() + cExeName(), error);
	if (mode == Platform::UpdateInstallMode::Refused) {
		LOG(("Update Error: %1").arg(error));
		return false;
	}
	const auto content = Platform::ReadUpdatePackage(filepath, error);
	if (!content) {
		LOG(("Update Error: %1").arg(error));
		return false;
	} else if (mode == Platform::UpdateInstallMode::Protected) {
		if (!VerifyUpdateV2(*content, ManifestAdoption::Queued)) {
			return false;
		} else if (!Platform::PrepareProtectedUpdate(
				cWorkingDir(),
				filepath,
				*content,
				cInstallBetaVersion(),
				error)) {
			LOG(("Update Error: %1").arg(error));
			return false;
		}
		return true;
	}
	const auto &compressed = *content;
	if (!Updates::IsV2UpdateFile(compressed)) {
		LOG(("Update Error: unsupported update format (missing v2 magic)."));
		return false;
	}
	return UnpackUpdateV2(filepath, compressed, ManifestAdoption::Queued);
#endif // !Q_OS_MACOS && !Q_OS_WIN
#else // !TDESKTOP_DISABLE_AUTOUPDATE
	return false;
#endif // TDESKTOP_DISABLE_AUTOUPDATE
}

template <typename Callback>
bool ParseCommonMap(
		const QByteArray &json,
		bool testing,
		Callback &&callback) {
	auto error = QJsonParseError{ 0, QJsonParseError::NoError };
	const auto document = QJsonDocument::fromJson(json, &error);
	if (error.error != QJsonParseError::NoError) {
		LOG(("Update Error: MTP failed to parse JSON, error: %1"
			).arg(error.errorString()));
		return false;
	} else if (!document.isObject()) {
		LOG(("Update Error: MTP not an object received in JSON."));
		return false;
	}
	const auto platforms = document.object();
	const auto platform = Platform::AutoUpdateKey();
	const auto it = platforms.constFind(platform);
	if (it == platforms.constEnd()) {
		LOG(("Update Error: MTP platform '%1' not found in response."
			).arg(platform));
		return false;
	} else if (!(*it).isObject()) {
		LOG(("Update Error: MTP not an object found for platform '%1'."
			).arg(platform));
		return false;
	}
	const auto types = (*it).toObject();
	const auto list = [&]() -> std::vector<QString> {
		if (cAlphaVersion()) {
			return { "alpha", "beta", "stable" };
		} else if (cInstallBetaVersion()) {
			return { "beta", "stable" };
		}
		return { "stable" };
	}();
	auto bestIsAvailableAlpha = false;
	auto bestAvailableVersion = 0ULL;
	for (const auto &type : list) {
		const auto it = types.constFind(type);
		if (it == types.constEnd()) {
			continue;
		} else if (!(*it).isObject()) {
			LOG(("Update Error: Not an object found for '%1:%2'."
				).arg(platform).arg(type));
			return false;
		}
		const auto map = (*it).toObject();
		const auto key = testing ? "testing" : "released";
		const auto version = map.constFind(key);
		if (version == map.constEnd()) {
			continue;
		}
		const auto isAvailableAlpha = (type == "alpha");
		const auto availableVersion = [&] {
			if ((*version).isString()) {
				const auto string = (*version).toString();
				if (const auto index = string.indexOf(':'); index > 0) {
					return base::StringViewMid(string, 0, index).toULongLong();
				}
				return string.toULongLong();
			} else if ((*version).isDouble()) {
				return uint64(base::SafeRound((*version).toDouble()));
			}
			return 0ULL;
		}();
		if (!availableVersion) {
			LOG(("Update Error: Version is not valid for '%1:%2:%3'."
				).arg(platform).arg(type).arg(key));
			return false;
		}
		const auto compare = isAvailableAlpha
			? availableVersion
			: availableVersion * 1000;
		const auto bestCompare = bestIsAvailableAlpha
			? bestAvailableVersion
			: bestAvailableVersion * 1000;
		if (compare > bestCompare) {
			bestAvailableVersion = availableVersion;
			bestIsAvailableAlpha = isAvailableAlpha;
			if (!callback(availableVersion, isAvailableAlpha, map)) {
				return false;
			}
		}
	}
	if (!bestAvailableVersion) {
		LOG(("Update Error: No valid entry found for platform '%1'."
			).arg(platform));
		return false;
	}
	return true;
}

Checker::Checker(bool testing) : _testing(testing) {
}

rpl::producer<std::shared_ptr<Loader>> Checker::ready() const {
	return _ready.events();
}

rpl::producer<> Checker::failed() const {
	return _failed.events();
}

bool Checker::poll() const {
	return true;
}

bool Checker::testing() const {
	return _testing;
}

void Checker::done(std::shared_ptr<Loader> result) {
	_ready.fire(std::move(result));
}

void Checker::fail() {
	_failed.fire({});
}

rpl::lifetime &Checker::lifetime() {
	return _lifetime;
}

HttpChecker::HttpChecker(bool testing) : Checker(testing) {
}

void HttpChecker::start() {
	const auto updaterVersion = Platform::AutoUpdateVersion();
	const auto path = Local::readAutoupdatePrefix()
		+ qstr("/current")
		+ (updaterVersion > 1 ? QString::number(updaterVersion) : QString());
	auto url = QUrl(path);
	DEBUG_LOG(("Update Info: requesting update state"));
	auto request = QNetworkRequest(url);
	// Qt's HTTP/2 backend does not apply the read-buffer limit.
	request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
	_manager = std::make_unique<QNetworkAccessManager>();
	_reply = _manager->get(request);
	_reply->setReadBufferSize(kMaxResponseSize);
	_reply->connect(_reply, &QNetworkReply::readyRead, [=, queued = false]() mutable {
		if (!_reply
			|| queued
			|| _reply->bytesAvailable() < kMaxResponseSize) {
			return;
		}
		queued = true;
		crl::on_main(this, [=] {
			gotResponse();
		});
	});
	_reply->connect(_reply, &QNetworkReply::finished, [=] {
		gotResponse();
	});
	_reply->connect(_reply, &QNetworkReply::errorOccurred, [=](auto e) {
		gotFailure(e);
	});
}

void HttpChecker::gotResponse() {
	if (!_reply) {
		return;
	}

	cSetLastUpdateCheck(base::unixtime::now());
	const auto weak = base::make_weak(this);
	const auto response = _reply->read(kMaxResponseSize);
	if (!weak) {
		return;
	}
	clearSentRequest();

	if (response.size() >= kMaxResponseSize || !handleResponse(response)) {
		LOG(("Update Error: Bad update map size: %1").arg(response.size()));
		gotFailure(QNetworkReply::UnknownContentError);
	}
}

bool HttpChecker::handleResponse(const QByteArray &response) {
	const auto handle = [&](const QString &url) {
		done(url.isEmpty() ? nullptr : std::make_shared<HttpLoader>(url));
		return true;
	};
	if (const auto url = parseOldResponse(response)) {
		return handle(*url);
	} else if (const auto url = parseResponse(response)) {
		return handle(*url);
	}
	return false;
}

void HttpChecker::clearSentRequest() {
	const auto reply = base::take(_reply);
	if (!reply) {
		return;
	}
	reply->disconnect(reply, &QNetworkReply::finished, nullptr, nullptr);
	reply->disconnect(reply, &QNetworkReply::errorOccurred, nullptr, nullptr);
	reply->abort();
	reply->disconnect();
	reply->deleteLater();
	_manager.release()->deleteLater();
}

void HttpChecker::gotFailure(QNetworkReply::NetworkError e) {
	LOG(("Update Error: "
		"could not get current version %1").arg(e));
	if (const auto reply = base::take(_reply)) {
		reply->disconnect(reply, &QNetworkReply::readyRead, nullptr, nullptr);
		reply->disconnect(reply, &QNetworkReply::finished, nullptr, nullptr);
		reply->disconnect(reply, &QNetworkReply::errorOccurred, nullptr, nullptr);
		reply->deleteLater();
		_manager.release()->deleteLater();
	}

	fail();
}

std::optional<QString> HttpChecker::parseOldResponse(
		const QByteArray &response) const {
	const auto string = QString::fromLatin1(response);
	const auto old = QRegularExpression(
		u"^\\s*(\\d+)\\s*:\\s*([\\x21-\\x7f]+)\\s*$"_q
	).match(string);
	if (!old.hasMatch()) {
		return std::nullopt;
	}
	const auto availableVersion = old.captured(1).toULongLong();
	const auto url = old.captured(2);
	const auto isAvailableAlpha = url.startsWith(qstr("beta_"));
	return validateLatestUrl(
		availableVersion,
		isAvailableAlpha,
		isAvailableAlpha ? url.mid(5) + "_{signature}" : url);
}

std::optional<QString> HttpChecker::parseResponse(
		const QByteArray &response) const {
	auto bestAvailableVersion = 0ULL;
	auto bestIsAvailableAlpha = false;
	auto bestLink = QString();
	const auto accumulate = [&](
			uint64 version,
			bool isAlpha,
			const QJsonObject &map) {
		bestAvailableVersion = version;
		bestIsAvailableAlpha = isAlpha;
		const auto link = map.constFind("link");
		if (link == map.constEnd()) {
			LOG(("Update Error: Link not found for version %1."
				).arg(version));
			return false;
		} else if (!(*link).isString()) {
			LOG(("Update Error: Link is not a string for version %1."
				).arg(version));
			return false;
		}
		bestLink = (*link).toString();
		return true;
	};
	const auto result = ParseCommonMap(response, testing(), accumulate);
	if (!result) {
		return std::nullopt;
	}
	return validateLatestUrl(
		bestAvailableVersion,
		bestIsAvailableAlpha,
		Local::readAutoupdatePrefix() + bestLink);
}

QString HttpChecker::validateLatestUrl(
		uint64 availableVersion,
		bool isAvailableAlpha,
		QString url) const {
	const auto myVersion = isAvailableAlpha
		? cAlphaVersion()
		: uint64(AppVersion);
	const auto validVersion = (cAlphaVersion() || !isAvailableAlpha);
	if (!validVersion || availableVersion <= myVersion) {
		return QString();
	}
	const auto versionUrl = url.replace(
		"{version}",
		QString::number(availableVersion));
	const auto finalUrl = isAvailableAlpha
		? QString(versionUrl).replace(
			"{signature}",
			countAlphaVersionSignature(availableVersion))
		: versionUrl;
	return finalUrl;
}

HttpChecker::~HttpChecker() {
	clearSentRequest();
}

HttpLoader::HttpLoader(const QString &url)
: Loader(UpdatesFolder() + '/' + ExtractFilename(url), kChunkSize)
, _url(url) {
}

void HttpLoader::startLoading() {
	LOG(("Update Info: Loading using HTTP from '%1'.").arg(_url));

	_thread = std::make_unique<QThread>();
	_actor = new HttpLoaderActor(this, _thread.get(), _url);
	_thread->start();
}

HttpLoader::~HttpLoader() {
	if (const auto thread = base::take(_thread)) {
		if (const auto actor = base::take(_actor)) {
			QObject::connect(
				thread.get(),
				&QThread::finished,
				actor,
				&QObject::deleteLater);
		}
		thread->quit();
		thread->wait();
	}
}

HttpLoaderActor::HttpLoaderActor(
		not_null<HttpLoader*> parent,
		not_null<QThread*> thread,
		const QString &url)
: _parent(parent) {
	_url = url;
	moveToThread(thread);
	_manager.moveToThread(thread);

	connect(thread, &QThread::started, this, [=] { start(); });
}

void HttpLoaderActor::start() {
	sendRequest();
}

void HttpLoaderActor::sendRequest() {
	auto request = QNetworkRequest(_url);
	const auto rangeHeaderValue = "bytes="
		+ QByteArray::number(_parent->alreadySize())
		+ "-";
	request.setRawHeader("Range", rangeHeaderValue);
	request.setAttribute(
		QNetworkRequest::HttpPipeliningAllowedAttribute,
		true);
	_reply.reset(_manager.get(request));
	connect(
		_reply.get(),
		&QNetworkReply::downloadProgress,
		this,
		&HttpLoaderActor::partFinished);
	connect(
		_reply.get(),
		&QNetworkReply::errorOccurred,
		this,
		&HttpLoaderActor::partFailed);
	connect(
		_reply.get(),
		&QNetworkReply::metaDataChanged,
		this,
		&HttpLoaderActor::gotMetaData);
}

void HttpLoaderActor::gotMetaData() {
	const auto pairs = _reply->rawHeaderPairs();
	for (const auto &pair : pairs) {
		if (QString::fromUtf8(pair.first).toLower() == "content-range") {
			const auto m = QRegularExpression(u"/(\\d+)([^\\d]|$)"_q).match(QString::fromUtf8(pair.second));
			if (m.hasMatch()) {
				_parent->writeChunk({}, m.captured(1).toLongLong());
			}
		}
	}
}

void HttpLoaderActor::partFinished(qint64 got, qint64 total) {
	if (!_reply) return;

	const auto statusCode = _reply->attribute(
		QNetworkRequest::HttpStatusCodeAttribute);
	if (statusCode.isValid()) {
		const auto status = statusCode.toInt();
		if (status != 200 && status != 206 && status != 416) {
			LOG(("Update Error: "
				"Bad HTTP status received in partFinished(): %1"
				).arg(status));
			_parent->threadSafeFailed();
			return;
		}
	}

	DEBUG_LOG(("Update Info: part %1 of %2").arg(got).arg(total));

	const auto data = _reply->readAll();
	_parent->writeChunk(bytes::make_span(data), total);
}

void HttpLoaderActor::partFailed(QNetworkReply::NetworkError e) {
	if (!_reply) return;

	const auto statusCode = _reply->attribute(
		QNetworkRequest::HttpStatusCodeAttribute);
	_reply.release()->deleteLater();
	if (statusCode.isValid()) {
		const auto status = statusCode.toInt();
		if (status == 416) { // Requested range not satisfiable
			_parent->writeChunk({}, _parent->alreadySize());
			return;
		}
	}
	LOG(("Update Error: failed to download part after %1, error %2"
		).arg(_parent->alreadySize()
		).arg(e));
	_parent->threadSafeFailed();
}

MtpChecker::MtpChecker(
	base::weak_ptr<Main::Session> session,
	bool testing)
: Checker(testing)
, _mtp(session) {
}

void MtpChecker::start() {
	if (!_mtp.valid()) {
		LOG(("Update Info: MTP is unavailable."));
		crl::on_main(this, [=] { fail(); });
		return;
	}
	if (BuildIsCanary) {
		startCanary();
		return;
	}
	const auto updaterVersion = Platform::AutoUpdateVersion();
	const auto feed = "tdhbcfeed"
		+ (updaterVersion > 1 ? QString::number(updaterVersion) : QString());
	MTP::ResolveChannel(&_mtp, feed, [=](
			const MTPInputChannel &channel) {
		_mtp.send(
			MTPmessages_GetHistory(
				MTP_inputPeerChannel(
					channel.c_inputChannel().vchannel_id(),
					channel.c_inputChannel().vaccess_hash()),
				MTP_int(0),  // offset_id
				MTP_int(0),  // offset_date
				MTP_int(0),  // add_offset
				MTP_int(1),  // limit
				MTP_int(0),  // max_id
				MTP_int(0),  // min_id
				MTP_long(0)), // hash
			[=](const MTPmessages_Messages &result) { gotMessage(result); },
			failHandler());
	}, [=] { fail(); });
}

void MtpChecker::gotMessage(const MTPmessages_Messages &result) {
	const auto location = parseMessage(result);
	if (!location) {
		fail();
		return;
	} else if (location->username.isEmpty()) {
		done(nullptr);
		return;
	}
	const auto ready = [=](std::unique_ptr<MTP::DedicatedLoader> loader) {
		if (loader) {
			done(std::move(loader));
		} else {
			fail();
		}
	};
	MTP::StartDedicatedLoader(&_mtp, *location, UpdatesFolder(), ready);
}

auto MtpChecker::parseMessage(const MTPmessages_Messages &result) const
-> std::optional<FileLocation> {
	const auto message = MTP::GetMessagesElement(result);
	if (!message || message->type() != mtpc_message) {
		LOG(("Update Error: MTP feed message not found."));
		return std::nullopt;
	}
	return parseText(message->c_message().vmessage().v);
}

auto MtpChecker::parseText(const QByteArray &text) const
-> std::optional<FileLocation> {
	auto bestAvailableVersion = 0ULL;
	auto bestLocation = FileLocation();
	const auto accumulate = [&](
			uint64 version,
			bool isAlpha,
			const QJsonObject &map) {
		if (isAlpha) {
			LOG(("Update Error: MTP closed alpha found."));
			return false;
		}
		bestAvailableVersion = version;
		const auto key = testing() ? "testing" : "released";
		const auto entry = map.constFind(key);
		if (entry == map.constEnd()) {
			LOG(("Update Error: MTP entry not found for version %1."
				).arg(version));
			return false;
		} else if (!(*entry).isString()) {
			LOG(("Update Error: MTP entry is not a string for version %1."
				).arg(version));
			return false;
		}
		const auto full = (*entry).toString();
		const auto start = full.indexOf(':');
		const auto post = full.indexOf('#');
		if (start <= 0 || post < start) {
			LOG(("Update Error: MTP entry '%1' is bad for version %2."
				).arg(full
				).arg(version));
			return false;
		}
		bestLocation.username = full.mid(start + 1, post - start - 1);
		bestLocation.postId = base::StringViewMid(full, post + 1).toInt();
		if (bestLocation.username.isEmpty() || !bestLocation.postId) {
			LOG(("Update Error: MTP entry '%1' is bad for version %2."
				).arg(full
				).arg(version));
			return false;
		}
		return true;
	};
	const auto result = ParseCommonMap(text, testing(), accumulate);
	if (!result) {
		return std::nullopt;
	}
	return validateLatestLocation(bestAvailableVersion, bestLocation);
}

auto MtpChecker::validateLatestLocation(
		uint64 availableVersion,
		const FileLocation &location) const -> FileLocation {
	const auto myVersion = uint64(AppVersion);
	return (availableVersion <= myVersion) ? FileLocation() : location;
}

void MtpChecker::startCanary() {
	if (!CanaryMetadataMessageId) {
		LOG(("Update Error: Canary metadata message id is not set."));
		crl::on_main(this, [=] { fail(); });
		return;
	}
	// The branches are compile-time: the private one exists only in a
	// build that has a real channel id, so no other build compiles a
	// channelLoaded() whose result the optimizer can fold to nullptr and
	// then report as a null 'this' at the inputChannel() call below.
	if constexpr (BuildUpdateChannel == Updates::Channel::CanaryPublic) {
		const auto username = QString::fromLatin1(
			CanaryPublicChannelUsername);
		if (username.isEmpty()) {
			LOG(("Update Error: Canary channel username is not set."));
			crl::on_main(this, [=] { fail(); });
			return;
		}
		MTP::ResolveChannel(&_mtp, username, [=](
				const MTPInputChannel &channel) {
			requestCanaryMetadata(channel, CanaryMetadataMessageId, true);
		}, [=] { fail(); });
	} else if constexpr (CanaryPrivateChannelId != 0) {
		// Membership is enrollment for the private canary channel, so it
		// is located by numeric id and cached access hash on this
		// session, never through a username resolve.
		const auto session = _mtp.session().get();
		const auto channel = session
			? session->data().channelLoaded(
				ChannelId(BareId(CanaryPrivateChannelId)))
			: nullptr;
		if (!channel || !channel->amParticipant()) {
			LOG(("Update Error: Canary private channel is not available."));
			crl::on_main(this, [=] { fail(); });
			return;
		}
		requestCanaryMetadata(
			channel->inputChannel(),
			CanaryMetadataMessageId,
			true);
	} else {
		LOG(("Update Error: Canary private channel id is not set."));
		crl::on_main(this, [=] { fail(); });
	}
}

void MtpChecker::requestCanaryMetadata(
		const MTPInputChannel &channel,
		int messageId,
		bool fallbackToPinned) {
	_mtp.send(
		MTPchannels_GetMessages(
			channel,
			MTP_vector<MTPInputMessage>(
				1,
				MTP_inputMessageID(MTP_int(messageId)))),
		[=](const MTPmessages_Messages &result) {
			gotCanaryMessage(channel, result, messageId, fallbackToPinned);
		},
		failHandler());
}

void MtpChecker::requestCanaryPinnedFallback(const MTPInputChannel &channel) {
	_mtp.send(
		MTPchannels_GetFullChannel(channel),
		[=](const MTPmessages_ChatFull &result) {
			const auto pinnedId = result.data().vfull_chat().match([](
					const MTPDchannelFull &data) {
				return data.vpinned_msg_id().value_or_empty();
			}, [](const auto &) {
				return 0;
			});
			if (!pinnedId) {
				LOG(("Update Error: Canary pinned message not found."));
				fail();
				return;
			}
			requestCanaryMetadata(channel, pinnedId, false);
		},
		failHandler());
}

void MtpChecker::gotCanaryMessage(
		const MTPInputChannel &channel,
		const MTPmessages_Messages &result,
		int messageId,
		bool fallbackToPinned) {
	const auto message = MTP::GetMessagesElement(result, messageId);
	if (!message || message->type() != mtpc_message) {
		if (fallbackToPinned) {
			requestCanaryPinnedFallback(channel);
		} else {
			LOG(("Update Error: Canary metadata message not found."));
			fail();
		}
		return;
	}
	parseCanaryMetadata(channel, message->c_message().vmessage().v);
}

void MtpChecker::parseCanaryMetadata(
		const MTPInputChannel &channel,
		const QByteArray &text) {
	auto parseError = QJsonParseError();
	const auto document = QJsonDocument::fromJson(text, &parseError);
	if (parseError.error != QJsonParseError::NoError
		|| !document.isObject()) {
		LOG(("Update Error: Could not parse canary metadata JSON."));
		fail();
		return;
	}
	const auto object = document.object();
	if (object.value(u"format"_q).toDouble() != 1.) {
		LOG(("Update Error: Unknown canary metadata format."));
		fail();
		return;
	}

	const auto decode = [](const QJsonValue &value) {
		if (!value.isString()) {
			return QByteArray();
		}
		const auto decoded = QByteArray::fromBase64Encoding(
			value.toString().toLatin1(),
			QByteArray::AbortOnBase64DecodingErrors);
		return decoded ? decoded.decoded : QByteArray();
	};
	const auto manifest = decode(object.value(u"manifest"_q));
	const auto manifestSig = decode(object.value(u"manifest_sig"_q));
	if (!manifest.isEmpty() && !manifestSig.isEmpty()) {
		auto error = QString();
		if (auto parsed = Updates::ParseVerifiedManifest(
				manifest,
				manifestSig,
				Updates::RootPublicKeyPem(),
				&error)) {
			AdoptManifest(*parsed);
		} else {
			LOG(("Update Error: Bad canary metadata manifest: %1").arg(error));
		}
	}

	const auto channels = object.value(u"channels"_q).toObject();
	const auto platform = Platform::AutoUpdateKey();
	auto bestVersion = quint64(0);
	auto bestPostId = 0;
	const auto readU32 = [](const QJsonValue &value, quint32 *result) {
		const auto number = value.toDouble();
		if (!(number >= 0.) || !(number <= 4294967295.)) {
			return false;
		}
		*result = quint32(number);
		return (double(*result) == number);
	};
	const auto consider = [&](const QByteArray &name) {
		const auto entry = channels.value(QLatin1String(name)).toObject();
		if (entry.isEmpty()) {
			return;
		}
		auto base = quint32(0);
		auto counter = quint32(0);
		auto postId = quint32(0);
		if (!readU32(entry.value(u"base"_q), &base)
			|| !base
			|| !readU32(entry.value(u"counter"_q), &counter)
			|| !readU32(
				entry.value(u"posts"_q).toObject().value(platform),
				&postId)
			|| !postId
			|| postId > quint32(0x7FFFFFFF)) {
			return;
		}
		const auto version = Updates::MakeUpdateVersion(base, counter);
		if (version > bestVersion) {
			bestVersion = version;
			bestPostId = int(postId);
		}
	};
	consider(Updates::ChannelName(BuildUpdateChannel));
	if (BuildUpdateChannel == Updates::Channel::CanaryPublic) {
		// Dormancy rescue: a stale public canary channel may point to a
		// newer stable or beta release. Package verification still
		// enforces the strictly-greater-base channel policy on whatever
		// is downloaded.
		consider(Updates::ChannelName(Updates::Channel::Stable));
		consider(Updates::ChannelName(Updates::Channel::Beta));
	}
	if (!bestVersion || bestVersion <= RunningUpdateVersion()) {
		done(nullptr);
		return;
	}
	auto location = FileLocation();
	location.channelId = uint64(channel.c_inputChannel().vchannel_id().v);
	location.accessHash = uint64(channel.c_inputChannel().vaccess_hash().v);
	location.postId = bestPostId;
	const auto ready = [=](std::unique_ptr<MTP::DedicatedLoader> loader) {
		if (loader) {
			done(std::move(loader));
		} else {
			fail();
		}
	};
	MTP::StartDedicatedLoader(&_mtp, location, UpdatesFolder(), ready);
}

Fn<void(const MTP::Error &error)> MtpChecker::failHandler() {
	return [=](const MTP::Error &error) {
		LOG(("Update Error: MTP check failed with '%1'"
			).arg(QString::number(error.code()) + ':' + error.type()));
		fail();
	};
}

#if !defined Q_OS_WIN && !defined Q_OS_MACOS
FlatpakChecker::FlatpakChecker(bool testing)
: Checker(testing)
, _watcher({u"/app"_q}) {
	FlatpakPortal::FlatpakProxy::new_for_bus(
			Gio::BusType::SESSION_,
			Gio::DBusProxyFlags::NONE_,
			kFlatpakPortalService,
			kFlatpakPortalObjectPath,
			crl::guard(this, [=](GObject::Object, Gio::AsyncResult res) {
		auto result = FlatpakPortal::FlatpakProxy::new_for_bus_finish(res);
		if (!result) {
			Gio::DBusErrorNS_::strip_remote_error(result.error());
			LOG(("Update Error: %1").arg(result.error().message_().c_str()));
			return;
		}

		_interface = *result;
		_interface.call_create_update_monitor(
				GLib::Variant::new_array(
					GLib::VariantType::new_("{sv}"),
					{}),
				[=](GObject::Object, Gio::AsyncResult res) {
			const auto result = _interface.call_create_update_monitor_finish(
				res);

			if (!result) {
				Gio::DBusErrorNS_::strip_remote_error(result.error());
				LOG(("Update Error: %1").arg(
					result.error().message_().c_str()));
				fail();
				return;
			}

			FlatpakPortal::FlatpakUpdateMonitorProxy::new_for_bus(
					Gio::BusType::SESSION_,
					Gio::DBusProxyFlags::NONE_,
					kFlatpakPortalService,
					std::get<1>(*result),
					crl::guard(this, [=](GObject::Object, Gio::AsyncResult res) {
				using FlatpakPortal::FlatpakUpdateMonitorProxy;
				auto result = FlatpakUpdateMonitorProxy::new_for_bus_finish(
					res);

				if (!result) {
					Gio::DBusErrorNS_::strip_remote_error(result.error());
					LOG(("Update Error: %1").arg(
						result.error().message_().c_str()));
					fail();
					return;
				}

				_monitor = *result;
				_updateAvailableSignal
					= _monitor.signal_update_available().connect([=](
							FlatpakPortal::FlatpakUpdateMonitor,
							GLib::Variant updateInfo) {
						done(std::make_shared<FlatpakLoader>(_monitor));
					});
			}));
		});
	}));

	QObject::connect(
		&_watcher,
		&QFileSystemWatcher::directoryChanged,
		[=](const QString &path) {
			start();
		});
}

void FlatpakChecker::start() {
	if (QFileInfo::exists(kFlatpakUpdated.utf16())) {
		done(std::make_shared<FlatpakLoader>(_monitor));
	}
}

bool FlatpakChecker::poll() const {
	return false;
}

FlatpakChecker::~FlatpakChecker() {
	if (_monitor) {
		_monitor.disconnect(_updateAvailableSignal);
		_monitor.call_close(nullptr);
	}
}

FlatpakLoader::FlatpakLoader(FlatpakPortal::FlatpakUpdateMonitor monitor)
: Loader({}, kChunkSize)
, _monitor(monitor) {
	if (!_monitor) {
		return;
	}

	_progressSignal = _monitor.signal_progress().connect([=](
			FlatpakPortal::FlatpakUpdateMonitor,
			GLib::Variant info) {
		auto dict = GLib::VariantDict::new_(info);
		switch (dict.lookup_value("status").get_uint32()) {
		case 0: {
			const auto n_ops = dict.lookup_value("n_ops").get_uint32();
			const auto op = dict.lookup_value("op").get_uint32();
			const auto progress = dict.lookup_value("progress").get_uint32();
			threadSafeProgress({
				int64(
					std::round((op + (progress / 100.)) / n_ops * 104857600)),
				104857600,
				true,
			});
		} break;
		case 1:
		case 2: threadSafeReady(); break;
		case 3: {
			LOG(("Update Error: %1").arg(
				dict.lookup_value("error_message").get_string(
					nullptr).c_str()));
			threadSafeFailed();
		} break;
		}
	});
}

void FlatpakLoader::startLoading() {
	if (QFileInfo::exists(kFlatpakUpdated.utf16())) {
		threadSafeReady();
	}

	if (!_monitor) {
		return;
	}

	base::Platform::XDP::ParentWindowID(crl::guard(this, [=](
			std::string parentWindowId) {
		_monitor.call_update(
			parentWindowId,
			GLib::Variant::new_array(
				GLib::VariantType::new_("{sv}"),
				{}),
			crl::guard(this, [=](GObject::Object, Gio::AsyncResult res) {
				const auto result = _monitor.call_update_finish(res);
				if (!result) {
					Gio::DBusErrorNS_::strip_remote_error(result.error());
					LOG(("Update Error: %1").arg(
						result.error().message_().c_str()));
					threadSafeFailed();
				}
			}));
	}));
}

FlatpakLoader::~FlatpakLoader() {
	if (_monitor) {
		_monitor.disconnect(_progressSignal);
	}
}
#endif // !Q_OS_WIN && !Q_OS_MACOS

} // namespace

bool UpdaterDisabled() {
	return UpdaterIsDisabled;
}

void SetUpdaterDisabledAtStartup() {
	Expects(UpdaterInstance.lock() == nullptr);

	UpdaterIsDisabled = true;
}

bool WriteUpdateVersionFile(
		const QString &directory,
		quint32 version,
		quint64 canaryVersion) {
	// create tdata/version file
	QDir().mkpath(directory + u"/tdata"_q);
	std::wstring versionString = FormatVersionDisplay(version).toStdWString();

	const auto versionNum = canaryVersion
		? VersionInt(kVersionFileCanaryMarker)
		: VersionInt(version);
	const auto versionLen = VersionInt(versionString.size() * sizeof(VersionChar));
	VersionChar versionStr[32];
	memcpy(versionStr, versionString.c_str(), versionLen);

	QFile fVersion(directory + u"/tdata/version"_q);
	if (!fVersion.open(QIODevice::WriteOnly)) {
		LOG(("Update Error: cant write version file '%1'").arg(directory + u"/version"_q));
		return false;
	}
	fVersion.write((const char*)&versionNum, sizeof(VersionInt));
	if (canaryVersion) {
		fVersion.write((const char*)&canaryVersion, sizeof(quint64));
	} else {
		fVersion.write((const char*)&versionLen, sizeof(VersionInt));
		fVersion.write((const char*)&versionStr[0], versionLen);
	}
	fVersion.close();
	return true;
}


class Updater : public base::has_weak_ptr {
public:
	Updater();

	rpl::producer<> checking() const;
	rpl::producer<> isLatest() const;
	rpl::producer<Progress> progress() const;
	rpl::producer<> failed() const;
	rpl::producer<> ready() const;

	Status status() const;
	rpl::producer<Status> statusValue() const;
	bool checkNow(Origin origin);
	void start(bool forceWait, Origin origin = Origin::Automatic);
	void stop();
	void test();

	State state() const;
	int already() const;
	int size() const;
	bool percent() const;

	void setMtproto(base::weak_ptr<Main::Session> session);

	~Updater();

private:
	void clear();
	void reset(Phase phase);
	void check();
	void startImplementation(
		not_null<Implementation*> which,
		std::unique_ptr<Checker> checker);
	bool tryLoaders();
	void handleTimeout();
	void checkerDone(
		not_null<Implementation*> which,
		std::shared_ptr<Loader> loader);
	void checkerFail(not_null<Implementation*> which);

	void finalize(QString filepath);
	void unpackDone(bool ready);
	void handleChecking();
	void handleProgress(Progress progress);
	void notifyStatus();
	void handleLatest();
	void handleFailed();
	void handleReady();
	void scheduleNext(Phase phase);
	void proxyChanged();

	bool _testing = false;
	Phase _phase = Phase::Waiting;
	Origin _origin = Origin::Automatic;
	rpl::event_stream<Status> _statusChanges;
	base::Timer _timer;
	base::Timer _retryTimer;
	rpl::event_stream<> _checking;
	rpl::event_stream<> _isLatest;
	rpl::event_stream<Progress> _progress;
	rpl::event_stream<> _failed;
	rpl::event_stream<> _ready;
	Implementation _httpImplementation;
	Implementation _mtpImplementation;
	Implementation _flatpakImplementation;
	std::shared_ptr<Loader> _activeLoader;
	bool _usingMtprotoLoader = (cAlphaVersion() != 0);
	base::weak_ptr<Main::Session> _session;

	rpl::lifetime _proxyLifetime;
	rpl::lifetime _lifetime;

};

Updater::Updater()
: _timer([=] { check(); })
, _retryTimer([=] { handleTimeout(); }) {
	checking() | rpl::on_next([=] {
		handleChecking();
	}, _lifetime);
	progress() | rpl::on_next([=](Progress progress) {
		handleProgress(progress);
	}, _lifetime);
	failed() | rpl::on_next([=] {
		handleFailed();
	}, _lifetime);
	ready() | rpl::on_next([=] {
		handleReady();
	}, _lifetime);
	isLatest() | rpl::on_next([=] {
		handleLatest();
	}, _lifetime);
}

rpl::producer<> Updater::checking() const {
	return _checking.events();
}

rpl::producer<> Updater::isLatest() const {
	return _isLatest.events();
}

auto Updater::progress() const
-> rpl::producer<Progress> {
	return _progress.events();
}

rpl::producer<> Updater::failed() const {
	return _failed.events();
}

rpl::producer<> Updater::ready() const {
	return _ready.events();
}

void Updater::check() {
	start(false);
}

void Updater::handleReady() {
	reset(Phase::Ready);
	if (!Quitting()) {
		cSetLastUpdateCheck(base::unixtime::now());
		Local::writeSettings();
	}
}

void Updater::handleFailed() {
	scheduleNext(Phase::Failed);
}

void Updater::handleLatest() {
	if (const auto update = FindUpdateFile(); !update.isEmpty()) {
		QFile(update).remove();
	}
	scheduleNext(Phase::Latest);
}

void Updater::handleChecking() {
	_phase = Phase::Checking;
	_retryTimer.callOnce(kUpdaterTimeout);
	notifyStatus();
}

void Updater::handleProgress(Progress progress) {
	_retryTimer.callOnce(kUpdaterTimeout);
	if (_statusChanges.has_consumers()) {
		_statusChanges.fire({ _phase, _origin, progress });
	}
}

void Updater::scheduleNext(Phase phase) {
	reset(phase);
	if (!Quitting()) {
		cSetLastUpdateCheck(base::unixtime::now());
		Local::writeSettings();
		start(true);
	}
}

void Updater::proxyChanged() {
	if (_httpImplementation.failed
		|| !HttpGoesAroundProxy()
		|| (_phase != Phase::Checking && _phase != Phase::Loading)) {
		return;
	}
	const auto origin = _origin;
	clear();
	cSetLastUpdateCheck(0);
	start(false, origin);
	if (_phase == Phase::Waiting) {
		notifyStatus();
	}
}

Status Updater::status() const {
	return { _phase, _origin, { already(), size(), percent() } };
}

rpl::producer<Status> Updater::statusValue() const {
	return _statusChanges.events_starting_with(status());
}

void Updater::notifyStatus() {
	if (_statusChanges.has_consumers()) {
		_statusChanges.fire(status());
	}
}

auto Updater::state() const -> State {
	if (_phase == Phase::Ready) {
		return State::Ready;
	} else if (_phase == Phase::Loading) {
		return State::Download;
	}
	return State::None;
}

int Updater::size() const {
	return _activeLoader ? _activeLoader->totalSize() : 0;
}

int Updater::already() const {
	return _activeLoader ? _activeLoader->alreadySize() : 0;
}

bool Updater::percent() const {
	return _activeLoader ? _activeLoader->preferPercent() : 0;
}

void Updater::stop() {
	reset(Phase::Waiting);
}

void Updater::clear() {
	_retryTimer.cancel();
	_httpImplementation = Implementation();
	_mtpImplementation = Implementation();
	_flatpakImplementation = Implementation{
		std::move(_flatpakImplementation.checker)
	};
	_activeLoader = nullptr;
	_phase = Phase::Waiting;
	_origin = Origin::Automatic;
}

void Updater::reset(Phase phase) {
	clear();
	_phase = phase;
	notifyStatus();
}

bool Updater::checkNow(Origin origin) {
	Expects(origin != Origin::Automatic);

	if (UpdaterDisabled() || (!cAutoUpdate() && origin != Origin::Manual)) {
		return false;
	} else if (_phase == Phase::Checking) {
		if (origin == Origin::Manual && _origin != origin) {
			_origin = origin;
			notifyStatus();
		}
		return true;
	} else if (_phase == Phase::Loading
		|| _phase == Phase::Unpacking
		|| _phase == Phase::Ready) {
		return true;
	} else if (origin == Origin::External && KSandbox::isFlatpak()) {
		return false;
	}
	start(false, origin);
	return _phase == Phase::Checking;
}

void Updater::start(bool forceWait, Origin origin) {
	if (cExeName().isEmpty()) {
		return;
	}

	_timer.cancel();
	if ((!cAutoUpdate() && origin != Origin::Manual)
		|| (_phase != Phase::Waiting
			&& _phase != Phase::Latest
			&& _phase != Phase::Failed)
		|| Test::SuppressUpdateChecks()) {
		return;
	}

	_retryTimer.cancel();
	const auto frequent = cAlphaVersion() || BuildIsCanary;
	const auto constDelay = frequent
		? kFrequentUpdateDelayConstPart
		: UpdateDelayConstPart;
	const auto randDelay = frequent
		? kFrequentUpdateDelayRandPart
		: UpdateDelayRandPart;
	const auto updateInSecs = cLastUpdateCheck()
		+ constDelay
		+ int(rand() % randDelay)
		- base::unixtime::now();
	auto sendRequest = (origin != Origin::Automatic)
		|| (updateInSecs <= 0)
		|| (updateInSecs > constDelay + randDelay);
	if (!sendRequest && !forceWait) {
		if (!FindUpdateFile().isEmpty()) {
			sendRequest = true;
		}
	}
	if (cManyInstance() && !Logs::DebugEnabled()) {
		// Only main instance is updating.
		return;
	}

	if (KSandbox::isFlatpak()) {
#if !defined Q_OS_WIN && !defined Q_OS_MACOS
		if (!_flatpakImplementation.checker) {
			startImplementation(
				&_flatpakImplementation,
				std::make_unique<FlatpakChecker>(_testing));
		}
#endif // !Q_OS_WIN && !Q_OS_MACOS
	} else if (sendRequest) {
		_origin = origin;
		if (!_proxyLifetime && IsAppLaunched()) {
			App().proxyChanges(
			) | rpl::on_next([=](const Application::ProxyChange &) {
				proxyChanged();
			}, _proxyLifetime);
		}
		if (BuildIsCanary || HttpGoesAroundProxy()) {
			// Canary builds discover updates only through their own MTP
			// channels, the v1 HTTP feed serves other channels.
			startImplementation(&_httpImplementation, nullptr);
		} else {
			startImplementation(
				&_httpImplementation,
				std::make_unique<HttpChecker>(_testing));
		}
		startImplementation(
			&_mtpImplementation,
			std::make_unique<MtpChecker>(
				LookupCanaryPrivateSession(_session),
				_testing));

		_checking.fire({});
	} else {
		_timer.callOnce((updateInSecs + 5) * crl::time(1000));
	}
}

void Updater::startImplementation(
		not_null<Implementation*> which,
		std::unique_ptr<Checker> checker) {
	if (!checker) {
		class EmptyChecker : public Checker {
		public:
			EmptyChecker() : Checker(false) {
			}

			void start() override {
				crl::on_main(this, [=] { fail(); });
			}

		};
		checker = std::make_unique<EmptyChecker>();
	}

	checker->ready(
	) | rpl::on_next([=](std::shared_ptr<Loader> &&loader) {
		checkerDone(which, std::move(loader));
	}, checker->lifetime());
	checker->failed(
	) | rpl::on_next([=] {
		checkerFail(which);
	}, checker->lifetime());

	*which = Implementation{ std::move(checker) };

	crl::on_main(which->checker.get(), [=] {
		which->checker->start();
	});
}

void Updater::checkerDone(
		not_null<Implementation*> which,
		std::shared_ptr<Loader> loader) {
	if (which->checker->poll()) which->checker = nullptr;
	which->loader = std::move(loader);

	tryLoaders();
}

void Updater::checkerFail(not_null<Implementation*> which) {
	which->checker = nullptr;
	which->failed = true;

	tryLoaders();
}

void Updater::test() {
	_testing = true;
	cSetLastUpdateCheck(0);
	start(false);
}

void Updater::setMtproto(base::weak_ptr<Main::Session> session) {
	_session = session;
}

void Updater::handleTimeout() {
	if (_phase == Phase::Checking) {
		const auto reset = [&](Implementation &which) {
			if (base::take(which.checker)) {
				which.failed = true;
			}
		};
		reset(_httpImplementation);
		reset(_mtpImplementation);
		if (!tryLoaders()) {
			cSetLastUpdateCheck(0);
			_timer.callOnce(kUpdaterTimeout);
		}
	} else if (_phase == Phase::Loading) {
		_failed.fire({});
	}
}

bool Updater::tryLoaders() {
	if (_httpImplementation.checker || _mtpImplementation.checker) {
		// Some checkers didn't finish yet.
		return true;
	}
	_retryTimer.cancel();

	const auto tryOne = [&](Implementation &which) {
		_activeLoader = std::move(which.loader);
		if (const auto loader = _activeLoader.get()) {
			_phase = Phase::Loading;

			loader->progress(
			) | rpl::start_to_stream(_progress, loader->lifetime());
			loader->ready(
			) | rpl::on_next([=](QString &&filepath) {
				finalize(std::move(filepath));
			}, loader->lifetime());
			loader->failed(
			) | rpl::on_next([=] {
				_failed.fire({});
			}, loader->lifetime());

			_retryTimer.callOnce(kUpdaterTimeout);
			loader->wipeFolder();
			loader->start();
			notifyStatus();
		} else {
			_isLatest.fire({});
		}
	};
	if (KSandbox::isFlatpak()) {
		if (_flatpakImplementation.failed) {
			_failed.fire({});
			return false;
		} else {
			tryOne(_flatpakImplementation);
		}
	} else if (_mtpImplementation.failed && _httpImplementation.failed) {
		_failed.fire({});
		return false;
	} else if (!_mtpImplementation.loader) {
		tryOne(_httpImplementation);
	} else if (!_httpImplementation.loader) {
		tryOne(_mtpImplementation);
	} else {
		tryOne(_usingMtprotoLoader
			? _mtpImplementation
			: _httpImplementation);
		_usingMtprotoLoader = !_usingMtprotoLoader;
	}
	return true;
}

void Updater::finalize(QString filepath) {
	if (_phase != Phase::Loading) {
		return;
	}
	_retryTimer.cancel();
	_activeLoader = nullptr;
	_phase = Phase::Unpacking;
	notifyStatus();
	crl::async([=] {
		const auto ready = UnpackUpdate(filepath);
		crl::on_main([=] {
			GetUpdaterInstance()->unpackDone(ready);
		});
	});
}

void Updater::unpackDone(bool ready) {
	if (ready) {
		_ready.fire({});
	} else {
		ClearAll();
		_failed.fire({});
	}
}

Updater::~Updater() {
	clear();
}

UpdateChecker::UpdateChecker()
: _updater(GetUpdaterInstance()) {
	if (IsAppLaunched() && Core::App().domain().started()) {
		if (const auto session = Core::App().activeAccount().maybeSession()) {
			_updater->setMtproto(session);
		}
	}
}

UpdateChecker::Status UpdateChecker::status() const {
	return _updater->status();
}

rpl::producer<UpdateChecker::Status> UpdateChecker::statusValue() const {
	return rpl::deferred([updater = _updater] {
		return updater->statusValue();
	});
}

bool UpdateChecker::checkNow(Origin origin) {
	return _updater->checkNow(origin);
}

rpl::producer<> UpdateChecker::checking() const {
	return _updater->checking();
}

rpl::producer<> UpdateChecker::isLatest() const {
	return _updater->isLatest();
}

auto UpdateChecker::progress() const
-> rpl::producer<Progress> {
	return _updater->progress();
}

rpl::producer<> UpdateChecker::failed() const {
	return _updater->failed();
}

rpl::producer<> UpdateChecker::ready() const {
	return _updater->ready();
}

void UpdateChecker::start(bool forceWait) {
	_updater->start(forceWait);
}

void UpdateChecker::test() {
	_updater->test();
}

void UpdateChecker::setMtproto(base::weak_ptr<Main::Session> session) {
	_updater->setMtproto(session);
}

void UpdateChecker::stop() {
	_updater->stop();
}

auto UpdateChecker::state() const
-> State {
	return _updater->state();
}

int UpdateChecker::already() const {
	return _updater->already();
}

int UpdateChecker::size() const {
	return _updater->size();
}

bool UpdateChecker::percent() const {
	return _updater->percent();
}

//QString winapiErrorWrap() {
//	WCHAR errMsg[2048];
//	DWORD errorCode = GetLastError();
//	LPTSTR errorText = NULL, errorTextDefault = L"(Unknown error)";
//	FormatMessage(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, errorCode, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPTSTR)&errorText, 0, 0);
//	if (!errorText) {
//		errorText = errorTextDefault;
//	}
//	StringCbPrintf(errMsg, sizeof(errMsg), L"Error code: %d, error message: %s", errorCode, errorText);
//	if (errorText != errorTextDefault) {
//		LocalFree(errorText);
//	}
//	return QString::fromWCharArray(errMsg);
//}

namespace {

#if !defined TDESKTOP_DISABLE_AUTOUPDATE || (!defined Q_OS_WIN && !defined Q_OS_MACOS)
[[nodiscard]] bool PromoteReadyUpdater() {
	QString readyFilePath = cWorkingDir() + u"tupdates/temp/ready"_q, readyPath = cWorkingDir() + u"tupdates/temp"_q;
	if (!QFile(readyFilePath).exists() || cExeName().isEmpty()) {
		if (QDir(cWorkingDir() + u"tupdates/ready"_q).exists() || QDir(cWorkingDir() + u"tupdates/temp"_q).exists()) {
			ClearAll();
		}
		return false;
	}

	// check ready version
	QString versionPath = readyPath + u"/tdata/version"_q;
	{
		QFile fVersion(versionPath);
		if (!fVersion.open(QIODevice::ReadOnly)) {
			LOG(("Update Error: cant read version file '%1'").arg(versionPath));
			ClearAll();
			return false;
		}
		auto versionNum = VersionInt();
		if (fVersion.read((char*)&versionNum, sizeof(VersionInt)) != sizeof(VersionInt)) {
			LOG(("Update Error: cant read version from file '%1'").arg(versionPath));
			ClearAll();
			return false;
		}
		if (versionNum == 0x7FFFFFFF) { // alpha version
			LOG(("Update Error: legacy alpha update is not supported."));
			ClearAll();
			return false;
		} else if (versionNum == kVersionFileCanaryMarker) {
			quint64 canaryVersion = 0;
			if (fVersion.read((char*)&canaryVersion, sizeof(quint64)) != sizeof(quint64)) {
				LOG(("Update Error: cant read canary version from file '%1'").arg(versionPath));
				ClearAll();
				return false;
			}
			if (!BuildIsCanary || canaryVersion <= RunningUpdateVersion()) {
				LOG(("Update Error: cant install canary version %1 having version %2").arg(canaryVersion).arg(RunningUpdateVersion()));
				ClearAll();
				return false;
			}
		} else if (BuildUpdateChannel == Updates::Channel::CanaryPrivate) {
			LOG(("Update Error: cant install a non-canary version %1 on a private canary").arg(versionNum));
			ClearAll();
			return false;
		} else if (versionNum <= AppVersion) {
			LOG(("Update Error: cant install version %1 having version %2").arg(versionNum).arg(AppVersion));
			ClearAll();
			return false;
		}
		fVersion.close();
	}

#ifdef Q_OS_WIN
	QString curUpdater = (cExeDir() + u"Updater.exe"_q);
	QFileInfo updater(cWorkingDir() + u"tupdates/temp/Updater.exe"_q);
#elif defined Q_OS_MACOS // Q_OS_WIN
	QString curUpdater = (cExeDir() + cExeName() + u"/Contents/Frameworks/Updater"_q);
	QFileInfo updater(cWorkingDir() + u"tupdates/temp/Telegram.app/Contents/Frameworks/Updater"_q);
#else // Q_OS_MACOS
	QString curUpdater = (cExeDir() + u"Updater"_q);
	QFileInfo updater(cWorkingDir() + u"tupdates/temp/Updater"_q);
#endif // else for Q_OS_WIN || Q_OS_MACOS
	if (!updater.exists()) {
		QFileInfo current(curUpdater);
		if (!current.exists()) {
			ClearAll();
			return false;
		}
#if !defined Q_OS_WIN && !defined Q_OS_MACOS
		if (!KSandbox::isInside()) {
			if (!current.isFile() || !current.isExecutable()) {
				ClearAll();
				return false;
			}
			return true;
		}
#endif // !Q_OS_WIN && !Q_OS_MACOS
		if (!QFile(current.absoluteFilePath()).copy(updater.absoluteFilePath())) {
			ClearAll();
			return false;
		}
	}
#ifdef Q_OS_WIN
	if (CopyFile(updater.absoluteFilePath().toStdWString().c_str(), curUpdater.toStdWString().c_str(), FALSE) == FALSE) {
		const auto errorCode = GetLastError();
		LOG(("Update Error: could not copy '%1' to '%2', error code: %3"
			).arg(updater.absoluteFilePath()).arg(curUpdater).arg(errorCode));
		ClearAll();
		return false;
	}
	if (DeleteFile(updater.absoluteFilePath().toStdWString().c_str()) == FALSE) {
		ClearAll();
		return false;
	}
#elif defined Q_OS_MACOS // Q_OS_WIN
	QDir().mkpath(QFileInfo(curUpdater).absolutePath());
	DEBUG_LOG(("Update Info: moving %1 to %2...").arg(updater.absoluteFilePath()).arg(curUpdater));
	if (!objc_moveFile(updater.absoluteFilePath(), curUpdater)) {
		ClearAll();
		return false;
	}
#else // Q_OS_MACOS
	if (QFile::exists(curUpdater)
		&& unlink(QFile::encodeName(curUpdater).constData())) {
		DEBUG_LOG(("Update Error: could not unlink current Updater."));
		ClearAll();
		return false;
	}
	if (!linuxMoveFile(QFile::encodeName(updater.absoluteFilePath()).constData(), QFile::encodeName(curUpdater).constData())) {
		DEBUG_LOG(("Update Error: could not copy new Updater."));
		ClearAll();
		return false;
	}
#endif // else for Q_OS_WIN || Q_OS_MACOS

#ifdef Q_OS_MACOS
	base::Platform::RemoveQuarantine(QFileInfo(curUpdater).absolutePath());
	base::Platform::RemoveQuarantine(updater.absolutePath());
#endif // Q_OS_MACOS

	return true;
}
#endif // !TDESKTOP_DISABLE_AUTOUPDATE || (!Q_OS_WIN && !Q_OS_MACOS)

#if (defined Q_OS_MACOS || defined Q_OS_WIN) && !defined TDESKTOP_DISABLE_AUTOUPDATE
[[nodiscard]] bool CheckKeptUpdatePackage() {
	const auto working = cWorkingDir();
	if (!Platform::ReadyUpdatePackagePresent(working)) {
		const auto temp = QFileInfo(working + u"tupdates/temp"_q);
		const auto legacy = QFileInfo(working + u"tupdates/ready"_q);
		if (temp.exists()
			|| temp.isSymLink()
			|| legacy.exists()
			|| legacy.isSymLink()) {
			ClearAll(); // an unpacked tree never installs without its package
		}
		return false;
	}
	auto error = QString();
	const auto mode = Platform::GetUpdateInstallMode(
		cExeDir() + cExeName(),
		error);
	const auto content = (mode != Platform::UpdateInstallMode::Refused)
		? Platform::ReadUpdatePackage(
			Platform::ReadyUpdatePackagePath(working),
			error)
		: std::nullopt;
	if (!content) {
		LOG(("Update Error: %1").arg(error));
		ClearAll();
		return false;
	} else if (!VerifyKeptUpdate(*content, mode, ManifestAdoption::Immediate)) {
		ClearAll();
		return false;
	}
	return true;
}
#endif // (Q_OS_MACOS || Q_OS_WIN) && !TDESKTOP_DISABLE_AUTOUPDATE

} // namespace

bool checkReadyUpdate() {
#if defined Q_OS_MACOS || defined Q_OS_WIN
#ifndef TDESKTOP_DISABLE_AUTOUPDATE
	return CheckKeptUpdatePackage();
#else // !TDESKTOP_DISABLE_AUTOUPDATE
	return false;
#endif // TDESKTOP_DISABLE_AUTOUPDATE
#else // Q_OS_MACOS || Q_OS_WIN
	if (!KSandbox::isInside()) {
		const auto packagePresent = Platform::ReadyUpdatePackagePresent(
			cWorkingDir());
		const auto temp = QFileInfo(cWorkingDir() + u"tupdates/temp"_q);
		const auto legacy = QFileInfo(cWorkingDir() + u"tupdates/ready"_q);
		if (!packagePresent
			&& !temp.exists() && !temp.isSymLink()
			&& !legacy.exists() && !legacy.isSymLink()) {
			return false;
		}
		auto error = QString();
		const auto reject = [&] {
			LOG(("Update Error: %1").arg(error));
			ClearAll();
			return false;
		};
		const auto mode = Platform::GetUpdateInstallMode(
			cExeDir() + cExeName(),
			error);
		if (mode == Platform::UpdateInstallMode::Refused) {
			return reject();
		} else if (packagePresent) {
			if (!Platform::ClearUpdateData(cWorkingDir(), error, true)) {
				return reject();
			}
			const auto package = Platform::ReadyUpdatePackagePath(cWorkingDir());
			const auto content = Platform::ReadUpdatePackage(package, error);
			if (!content) {
				return reject();
			} else if (mode == Platform::UpdateInstallMode::Protected) {
#ifndef TDESKTOP_DISABLE_AUTOUPDATE
				if (!VerifyUpdateV2(*content, ManifestAdoption::Immediate)) {
					error = u"The ready update package is not valid."_q;
					return reject();
				}
#endif // !TDESKTOP_DISABLE_AUTOUPDATE
				if (!Platform::ValidateProtectedUpdate(
						*content,
						cInstallBetaVersion(),
						error)) {
					return reject();
				}
				return true;
			}
#ifndef TDESKTOP_DISABLE_AUTOUPDATE
			if (!UnpackUpdateV2(
					package,
					*content,
					ManifestAdoption::Immediate)
				|| (Platform::ReadyUpdatePackagePresent(cWorkingDir())
					&& !QFile::remove(package))) {
				error = u"Could not unpack and retire the ready update package."_q;
				return reject();
			}
#endif // !TDESKTOP_DISABLE_AUTOUPDATE
		} else if (mode == Platform::UpdateInstallMode::Protected) {
			error = u"An unpacked update cannot be installed with privilege."_q;
			return reject();
		}
	}
	return PromoteReadyUpdater();
#endif // !Q_OS_MACOS && !Q_OS_WIN
}

#if defined Q_OS_MACOS || defined Q_OS_WIN
ReadyUpdateInstall prepareReadyUpdate() {
#ifndef TDESKTOP_DISABLE_AUTOUPDATE
	const auto working = cWorkingDir();
	const auto package = Platform::ReadyUpdatePackagePath(working);
	auto error = QString();
	const auto mode = Platform::GetUpdateInstallMode(
		cExeDir() + cExeName(),
		error);
	const auto content = (mode != Platform::UpdateInstallMode::Refused
		&& Platform::ReadyUpdatePackagePresent(working))
		? Platform::ReadUpdatePackage(package, error)
		: std::nullopt;
	if (!content) {
		LOG(("Update Error: %1").arg(error.isEmpty()
			? u"No update package is kept for installation."_q
			: error));
		ClearAll();
		return ReadyUpdateInstall::Failed;
	}
#ifdef Q_OS_WIN
	if (mode == Platform::UpdateInstallMode::Protected) {
		if (!VerifyKeptUpdate(*content, mode, ManifestAdoption::Immediate)) {
			ClearAll();
			return ReadyUpdateInstall::Failed;
		}
		return ReadyUpdateInstall::Protected;
	}
#endif // Q_OS_WIN
	if (!UnpackUpdateV2(package, *content, ManifestAdoption::Immediate)
		|| Platform::ReadyUpdatePackagePresent(working)) {
		LOG(("Update Error: could not unpack and retire the kept update package."));
		ClearAll();
		return ReadyUpdateInstall::Failed;
	}
	return PromoteReadyUpdater()
		? ReadyUpdateInstall::Unpacked
		: ReadyUpdateInstall::Failed;
#else // !TDESKTOP_DISABLE_AUTOUPDATE
	return ReadyUpdateInstall::Failed;
#endif // TDESKTOP_DISABLE_AUTOUPDATE
}
#endif // Q_OS_MACOS || Q_OS_WIN

void UpdateApplication() {
	if (UpdaterDisabled()) {
		const auto url = [&] {
#ifdef OS_WIN_STORE
			return "https://www.microsoft.com/en-us/store/p/telegram-desktop/9nztwsqntd0s";
#elif defined OS_MAC_STORE // OS_WIN_STORE
			return "https://itunes.apple.com/ae/app/telegram-desktop/id946399090";
#else // OS_WIN_STORE || OS_MAC_STORE
			if (KSandbox::isFlatpak()) {
				return "https://flathub.org/apps/details/org.telegram.desktop";
			} else if (KSandbox::isSnap()) {
				return "https://snapcraft.io/telegram-desktop";
			}
			return "https://desktop.telegram.org";
#endif // OS_WIN_STORE || OS_MAC_STORE
		}();
		UrlClickHandler::Open(url);
	} else {
		cSetAutoUpdate(true);
		const auto window = Core::IsAppLaunched()
			? Core::App().activePrimaryWindow()
			: nullptr;
		if (window) {
			if (const auto controller = window->sessionController()) {
				controller->showSection(
					std::make_shared<Info::Memento>(
						Info::Settings::Tag{ controller->session().user() },
						::Settings::AdvancedId()),
					Window::SectionShow());
			} else {
				window->widget()->showSpecialLayer(
					Box<::Settings::LayerWidget>(window),
					anim::type::normal);
			}
			window->widget()->showFromTray();
		}
		Core::UpdateChecker().checkNow(Origin::Manual);
	}
}

QString countAlphaVersionSignature(uint64 version) { // duplicated in packer.cpp
	if (cAlphaPrivateKey().isEmpty()) {
		LOG(("Error: Trying to count alpha version signature without alpha private key!"));
		return QString();
	}

	QByteArray signedData = (qstr("TelegramBeta_") + QString::number(version, 16).toLower()).toUtf8();

	static const int32 shaSize = 20, keySize = 128;

	uchar sha1Buffer[shaSize];
	hashSha1(signedData.constData(), signedData.size(), sha1Buffer); // count sha1

	uint32 siglen = 0;

	RSA *prKey = [] {
		const auto bio = MakeBIO(
			const_cast<char*>(cAlphaPrivateKey().constData()),
			-1);
		return PEM_read_bio_RSAPrivateKey(bio.get(), 0, 0, 0);
	}();
	if (!prKey) {
		LOG(("Error: Could not read alpha private key!"));
		return QString();
	}
	if (RSA_size(prKey) != keySize) {
		LOG(("Error: Bad alpha private key size: %1").arg(RSA_size(prKey)));
		RSA_free(prKey);
		return QString();
	}
	QByteArray signature;
	signature.resize(keySize);
	if (RSA_sign(NID_sha1, (const uchar*)(sha1Buffer), shaSize, (uchar*)(signature.data()), &siglen, prKey) != 1) { // count signature
		LOG(("Error: Counting alpha version signature failed!"));
		RSA_free(prKey);
		return QString();
	}
	RSA_free(prKey);

	if (siglen != keySize) {
		LOG(("Error: Bad alpha version signature length: %1").arg(siglen));
		return QString();
	}

	signature = signature.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
	signature = signature.replace('-', '8').replace('_', 'B');
	return QString::fromUtf8(signature.mid(19, 32));
}

} // namespace Core
