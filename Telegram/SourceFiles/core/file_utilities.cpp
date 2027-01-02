/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/file_utilities.h"

#include "base/platform/base_platform_file_utilities.h"
#include "base/platform/base_platform_info.h"
#include "base/qthelp_regex.h"
#include "base/unixtime.h"
#include "core/application.h"
#include "core/click_handler_types.h"
#include "core/mime_type.h"
#include "core/version.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_app_config.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mainwindow.h"
#include "platform/platform_file_utilities.h"
#include "storage/localstorage.h"
#include "storage/storage_account.h"
#include "test/test_agent.h"
#include "ui/chat/attach/attach_extensions.h"
#include "ui/toast/toast.h"
#include "ui/delayed_activation.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QStandardPaths>
#include <QtGui/QDesktopServices>
#include <QtGui/QWindow>
#include <QtWidgets/QApplication>
#include <QtWidgets/QFileDialog>

#include <array>

bool filedialogGetSaveFile(
		QPointer<QWidget> parent,
		QString &file,
		const QString &caption,
		const QString &filter,
		const QString &initialPath) {
	QStringList files;
	QByteArray remoteContent;
	Ui::PreventDelayedActivation();
	bool result = Platform::FileDialog::Get(
		parent,
		files,
		remoteContent,
		caption,
		filter,
		FileDialog::internal::Type::WriteFile,
		initialPath);
	file = files.isEmpty() ? QString() : files.at(0);
	return result;
}

bool filedialogGetSaveFile(
		QString &file,
		const QString &caption,
		const QString &filter,
		const QString &initialPath) {
	return filedialogGetSaveFile(
		Core::App().getFileDialogParent(),
		file,
		caption,
		filter,
		initialPath);
}

QString filedialogDefaultName(
		const QString &prefix,
		const QString &extension,
		const QString &path,
		bool skipExistance,
		TimeId fileTime) {
	auto directoryPath = path;
	if (directoryPath.isEmpty()) {
		if (cDialogLastPath().isEmpty()) {
			Platform::FileDialog::InitLastPath();
		}
		directoryPath = cDialogLastPath();
	}

	QString base;
	if (fileTime) {
		const auto date = base::unixtime::parse(fileTime);
		base = prefix + date.toString("_yyyy-MM-dd_HH-mm-ss");
	} else {
		struct tm tm;
		time_t t = time(NULL);
		mylocaltime(&tm, &t);

		const auto zero = QChar('0');
		base = prefix + u"_%1-%2-%3_%4-%5-%6"_q.arg(tm.tm_year + 1900).arg(tm.tm_mon + 1, 2, 10, zero).arg(tm.tm_mday, 2, 10, zero).arg(tm.tm_hour, 2, 10, zero).arg(tm.tm_min, 2, 10, zero).arg(tm.tm_sec, 2, 10, zero);
	}

	QString name;
	if (skipExistance) {
		name = base + extension;
	} else {
		QDir directory(directoryPath);
		const auto dir = directory.absolutePath();
		const auto nameBase = (dir.endsWith('/') ? dir : (dir + '/'))
			+ base;
		name = nameBase + extension;
		for (int i = 0; QFileInfo::exists(name); ++i) {
			name = nameBase + u" (%1)"_q.arg(i + 2) + extension;
		}
	}
	return name;
}

QString filedialogNextFilename(
		const QString &name,
		const QString &cur,
		const QString &path) {
	QDir directory(path.isEmpty() ? cDialogLastPath() : path);
	int32 extIndex = name.lastIndexOf('.');
	QString prefix = name, extension;
	if (extIndex >= 0) {
		extension = name.mid(extIndex);
		prefix = name.mid(0, extIndex);
	}
	const auto dir = directory.absolutePath();
	const auto nameBase = (dir.endsWith('/') ? dir : (dir + '/')) + prefix;
	auto result = nameBase + extension;
	for (int i = 0; result.toLower() != cur.toLower() && QFileInfo::exists(result); ++i) {
		result = nameBase + u" (%1)"_q.arg(i + 2) + extension;
	}
	return result;
}

namespace File {

bool IsUrlSchemeAllowed(const QString &scheme) {
	static const auto kSchemes = std::array{
		u"http"_q,
		u"https"_q,
		u"ftp"_q,
		u"itmss"_q,
		u"mailto"_q,
		u"tel"_q,
		u"tg"_q,
		u"ton"_q,
		u"tonsite"_q,
	};
	if (ranges::contains(kSchemes, scheme)) {
		return true;
	}
	if (scheme.size() <= 1
		|| scheme.compare(u"file"_q, Qt::CaseInsensitive) == 0
		|| scheme.compare(u"webdavs"_q, Qt::CaseInsensitive) == 0
		|| !Core::IsAppLaunched()) {
		return false;
	}
	for (const auto &[index, account] : Core::App().domain().accounts()) {
		const auto protocols = account->appConfig().get<std::vector<QString>>(
			"web_app_allowed_protocols",
			{});
		if (ranges::any_of(protocols, [&](const QString &protocol) {
			return scheme.compare(protocol, Qt::CaseInsensitive) == 0;
		})) {
			return true;
		}
	}
	return false;
}

bool IsExternalAppUrlAllowed(const QUrl &url) {
	if (!url.isValid() || url.isLocalFile()) {
		return false;
	}
	const auto encoded = url.toString(QUrl::FullyEncoded);
	const auto happ = u"happ://add/"_q;
	if (encoded.startsWith(happ)) {
		const auto subscription = QUrl(
			encoded.mid(happ.size()),
			QUrl::StrictMode);
		return subscription.isValid()
			&& (subscription.scheme() == u"https"_q)
			&& !subscription.host().isEmpty();
	}
	return qthelp::regex_match(
		u"^(spotify:track:[A-Za-z0-9]+|steam://run/[0-9]+)$"_q,
		encoded).valid();
}

void ShowUnsupportedUrl() {
	const auto text = tr::lng_open_link_unsupported(tr::now);
	if (const auto parent = QApplication::activeWindow()) {
		Ui::Toast::Show(parent, text);
	} else {
		Ui::Toast::Show(text);
	}
}

void OpenUrl(const QString &url) {
	OpenUrlWithOwnAutoLogin(UrlWithoutWebAuthTokens(url));
}

void OpenUrlWithOwnAutoLogin(const QString &url) {
	crl::on_main([=] {
		Ui::PreventDelayedActivation();
		Platform::File::UnsafeOpenUrl(url);
	});
}

void OpenExternalAppUrl(const QUrl &url) {
	crl::on_main([=] {
		Ui::PreventDelayedActivation();
		Platform::File::UnsafeOpenExternalAppUrl(url);
	});
}

void OpenEmailLink(const QString &email) {
	crl::on_main([=] {
		Ui::PreventDelayedActivation();
		Platform::File::UnsafeOpenEmailLink(email);
	});
}

void OpenWith(const QString &filepath, Fn<void()> fallback) {
	Expects(fallback != nullptr);

	InvokeQueued(QCoreApplication::instance(), [=] {
		if (!Platform::File::UnsafeShowOpenWithDropdown(filepath)) {
			Ui::PreventDelayedActivation();
			if (!Platform::File::UnsafeShowOpenWith(filepath)) {
				fallback();
			}
		}
	});
}

void Launch(const QString &filepath, LaunchMode mode) {
	const auto blocked = [=] {
		return (mode == LaunchMode::OnlyIfUnlocked)
			&& Core::App().passcodeLocked();
	};
	if (blocked()) {
		return;
	}
	crl::on_main([=] {
		if (blocked()) {
			return;
		}
		Ui::PreventDelayedActivation();
		if (Core::FileExtension(filepath).isEmpty()) {
			Platform::File::UnsafeShowOpenWith(filepath);
		} else {
			Platform::File::UnsafeLaunch(filepath);
		}
	});
}

void ShowInFolder(const QString &filepath) {
	crl::on_main([=] {
		Ui::PreventDelayedActivation();
		base::Platform::ShowInFolder(filepath);
	});
}

QString DefaultDownloadPathFolder(not_null<Main::Session*> session) {
#if OS_MAC_STORE
	return u"Telegram Lite"_q;
#else // OS_MAC_STORE
	return session->supportMode() ? u"Tsupport Desktop"_q : AppName.utf16();
#endif // OS_MAC_STORE
}

QString DefaultDownloadPath(not_null<Main::Session*> session) {
	const auto test = Test::DefaultDownloadFolder();
	if (!test.isEmpty()) {
		return test;
	}
	if (!Core::App().canReadDefaultDownloadPath()) {
		return session->local().tempDirectory();
	}
	return QStandardPaths::writableLocation(
		QStandardPaths::DownloadLocation)
		+ '/'
		+ DefaultDownloadPathFolder(session)
		+ '/';
}

bool CopyReplacing(const QString &from, const QString &to) {
	if (!QFileInfo::exists(to)) {
		return QFile::copy(from, to);
	}
	const auto part = filedialogNextFilename(
		u"tg.part"_q,
		QString(),
		QFileInfo(to).absolutePath());
	if (Platform::IsMacStoreBuild()) {
		auto probe = QFile(part);
		if (!probe.open(QIODevice::WriteOnly)) {
			// The sandbox may allow only the chosen file itself.
			QFile::remove(to);
			return QFile::copy(from, to);
		}
		probe.remove();
	}
	if (QFile::copy(from, part)
		&& base::Platform::RenameWithOverwrite(part, to)) {
		return true;
	}
	QFile::remove(part);
	return false;
}

namespace internal {

void UnsafeOpenUrlDefault(const QString &url) {
	const auto parsed = QUrl(url);
	if (!parsed.isValid()
		|| parsed.isLocalFile()
		|| !IsUrlSchemeAllowed(parsed.scheme())) {
		ShowUnsupportedUrl();
		return;
	}
	QDesktopServices::openUrl(parsed);
}

void UnsafeOpenEmailLinkDefault(const QString &email) {
	auto url = QUrl(u"mailto:"_q + email);
	QDesktopServices::openUrl(url);
}

void UnsafeLaunchDefault(const QString &filepath) {
	QDesktopServices::openUrl(QUrl::fromLocalFile(filepath));
}

} // namespace internal
} // namespace File

namespace FileDialog {

void GetOpenPath(
		QPointer<QWidget> parent,
		const QString &caption,
		const QString &filter,
		Fn<void(OpenResult &&result)> callback,
		Fn<void()> failed) {
	InvokeQueued(QCoreApplication::instance(), [=] {
		auto files = QStringList();
		auto remoteContent = QByteArray();
		Ui::PreventDelayedActivation();
		const auto success = Platform::FileDialog::Get(
			parent,
			files,
			remoteContent,
			caption,
			filter,
			FileDialog::internal::Type::ReadFile);
		if (success
			&& ((!files.isEmpty() && !files[0].isEmpty())
				|| !remoteContent.isEmpty())) {
			if (callback) {
				auto result = OpenResult();
				if (!files.isEmpty() && !files[0].isEmpty()) {
					result.paths.push_back(files[0]);
				}
				result.remoteContent = remoteContent;
				callback(std::move(result));
			}
		} else if (failed && Core::IsAppLaunched()) {
			failed();
		}
	});
}

void GetOpenPaths(
		QPointer<QWidget> parent,
		const QString &caption,
		const QString &filter,
		Fn<void(OpenResult &&result)> callback,
		Fn<void()> failed) {
	InvokeQueued(QCoreApplication::instance(), [=] {
		auto files = QStringList();
		auto remoteContent = QByteArray();
		Ui::PreventDelayedActivation();
		const auto success = Platform::FileDialog::Get(
			parent,
			files,
			remoteContent,
			caption,
			filter,
			FileDialog::internal::Type::ReadFiles);
		if (success && (!files.isEmpty() || !remoteContent.isEmpty())) {
			if (callback) {
				auto result = OpenResult();
				result.paths = files;
				result.remoteContent = remoteContent;
				callback(std::move(result));
			}
		} else if (failed && Core::IsAppLaunched()) {
			failed();
		}
	});
}

void GetWritePath(
		QPointer<QWidget> parent,
		const QString &caption,
		const QString &filter,
		const QString &initialPath,
		Fn<void(QString &&result)> callback,
		Fn<void()> failed) {
	InvokeQueued(QCoreApplication::instance(), [=] {
		auto file = QString();
		if (filedialogGetSaveFile(parent, file, caption, filter, initialPath)) {
			if (callback) {
				callback(std::move(file));
			}
		} else if (failed && Core::IsAppLaunched()) {
			failed();
		}
	});
}

void GetFolder(
		QPointer<QWidget> parent,
		const QString &caption,
		const QString &initialPath,
		Fn<void(QString &&result)> callback,
		Fn<void()> failed) {
	InvokeQueued(QCoreApplication::instance(), [=] {
		auto files = QStringList();
		auto remoteContent = QByteArray();
		Ui::PreventDelayedActivation();
		const auto success = Platform::FileDialog::Get(
			parent,
			files,
			remoteContent,
			caption,
			QString(),
			FileDialog::internal::Type::ReadFolder,
			initialPath);
		if (success && !files.isEmpty() && !files[0].isEmpty()) {
			if (callback) {
				callback(std::move(files[0]));
			}
		} else if (failed && Core::IsAppLaunched()) {
			failed();
		}
	});
}

QString AllFilesFilter() {
#ifdef Q_OS_WIN
	return u"All files (*.*)"_q;
#else // Q_OS_WIN
	return u"All files (*)"_q;
#endif // Q_OS_WIN
}

QString ImagesFilter() {
	return u"Image files (*"_q + Ui::ImageExtensions().join(u" *"_q) + u")"_q;
}

QString AllOrImagesFilter() {
	return AllFilesFilter() + u";;"_q + ImagesFilter();
}

QString ImagesOrAllFilter() {
	return ImagesFilter() + u";;"_q + AllFilesFilter();
}

QString PhotoVideoFilesFilter() {
	return u"Image and Video Files (*"_q
		+ Ui::ImageExtensions().join(u" *"_q)
		+ u" *.mp4 *.mov *.m4v *.webm);;"_q
		+ AllFilesFilter();
}

QString PhotoVideoAudioFilesFilter() {
	return u"Image, Video and Audio Files (*"_q
		+ Ui::ImageExtensions().join(u" *"_q)
		+ u" *.mp4 *.mov *.m4v *.webm"_q
		+ u" *.mp3 *.m4a *.aac *.ogg *.flac *.opus *.oga)"_q;
}

QString AudioFilesFilter() {
	return u"Audio Files (*.mp3 *.m4a *.aac *.ogg *.flac *.opus *.oga);;"_q
		+ AllFilesFilter();
}

QString MusicFilesFilter() {
	return u"Audio files (*.mp3 *.m4a *.flac *.ogg *.wav *.aac *.opus);;"_q
		+ AllFilesFilter();
}

const QString &Tmp() {
	static const auto tmp = u"tmp"_q;
	return tmp;
}

namespace internal {

void InitLastPathDefault() {
	cSetDialogLastPath(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
}

bool GetDefault(
		QPointer<QWidget> parent,
		QStringList &files,
		QByteArray &remoteContent,
		const QString &caption,
		const QString &filter,
		FileDialog::internal::Type type,
		QString startFile = QString()) {
	if (cDialogLastPath().isEmpty()) {
		Platform::FileDialog::InitLastPath();
	}

	remoteContent = QByteArray();
	if (startFile.isEmpty() || startFile.at(0) != '/') {
		startFile = cDialogLastPath() + '/' + startFile;
	}

	const auto resolvedParent = (parent && parent->window()->isVisible())
		? parent->window()
		: Core::App().getFileDialogParent();
	const auto weak = QPointer<QWidget>(resolvedParent);
	Core::App().notifyFileDialogShown(true);
	const auto guard = gsl::finally([] {
		if (Core::IsAppLaunched()) {
			Core::App().notifyFileDialogShown(false);
		}
	});

	// A child of parent would be deleted if that window closes in exec().
	QFileDialog dialog(nullptr, caption, startFile, filter);
	if (resolvedParent) {
		dialog.createWinId();
		dialog.windowHandle()->setTransientParent(
			resolvedParent->window()->windowHandle());
	}
	QObject::connect(
		qApp,
		&QCoreApplication::aboutToQuit,
		&dialog,
		&QDialog::reject);

	if (type == Type::ReadFile) {
		dialog.setFileMode(QFileDialog::ExistingFile);
	} else if (type == Type::ReadFiles) {
		dialog.setFileMode(QFileDialog::ExistingFiles);
	} else if (type == Type::ReadFolder) {
		dialog.setFileMode(QFileDialog::Directory);
		dialog.setOption(QFileDialog::ShowDirsOnly);
	} else {
		dialog.setFileMode(QFileDialog::AnyFile);
	}
	const auto startInfo = QFileInfo(startFile);
	if (!startInfo.isDir()) {
		dialog.selectFile(startInfo.fileName());
	}
	dialog.setSupportedSchemes({ u"file"_q });
	if (type == Type::WriteFile) {
		dialog.setAcceptMode(QFileDialog::AcceptSave);
	}

	const auto result = dialog.exec();
	const auto closed = resolvedParent && !weak;
	files = (Core::IsAppLaunched() && !closed && result == QDialog::Accepted)
		? dialog.selectedFiles()
		: QStringList();
	if (files.isEmpty()) {
		return false;
	}
	if (type != Type::ReadFiles) {
		files = files.mid(0, 1);
	}
	if (type != Type::ReadFolder) {
		// Save last used directory for all queries except directory choosing.
		const auto path = QFileInfo(files.back()).absoluteDir().absolutePath();
		if (!path.isEmpty() && path != cDialogLastPath()) {
			cSetDialogLastPath(path);
			Local::writeSettings();
		}
	}
	return true;
}

} // namespace internal
} // namespace FileDialog
