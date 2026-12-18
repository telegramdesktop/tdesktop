#include "storage/storage_secret_chat_cache_files.h"

#include <QtCore/QDir>
#include <QtCore/QFileInfo>

namespace Storage {
namespace {

[[nodiscard]] QString Marker(const QString &path) {
	return QDir(path).filePath(u"opening"_q);
}

[[nodiscard]] bool Linked(const QString &path) {
	return QFileInfo(QDir(path).absolutePath()).isSymLink();
}

} // namespace

bool SecretChatCacheFiles::Recover(const QString &path) {
	if (path.isEmpty() || Linked(path) || !QDir(path).exists()) {
		return false;
	}
	const auto marker = QFileInfo(Marker(path));
	if (marker.isSymLink()) {
		return false;
	} else if (!marker.exists()) {
		return true;
	}
	if (marker.isFile()) {
		QDir(path).removeRecursively();
	}
	return false;
}

auto SecretChatCacheFiles::prepare(
		const QString &path,
		bool create) -> Result {
	if (path.isEmpty() || Linked(path)) {
		return Result::Failed;
	}
	const auto dir = QDir(path);
	if (!dir.exists()) {
		return create ? Result::Missing : Result::Failed;
	}
	auto marker = QFile(Marker(path));
	if (marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
		return Result::Marked;
	}
	const auto info = QFileInfo(marker);
	return info.isFile()
		&& !info.isSymLink()
		&& remove(path)
		&& create
			? Result::Missing
			: Result::Failed;
}

bool SecretChatCacheFiles::remove(const QString &path) {
	return !path.isEmpty() && !Linked(path) && QDir(path).removeRecursively();
}

void SecretChatCacheFiles::sweep(const QString &base) {
	if (base.isEmpty() || Linked(base)) {
		return;
	}
	const auto entries = QDir(base).entryInfoList(
		QDir::Dirs | QDir::NoDotAndDotDot);
	for (const auto &entry : entries) {
		if (entry.fileName().startsWith(u"scmedia_"_q)
			&& !entry.isSymLink()) {
			QDir(entry.absoluteFilePath()).removeRecursively();
		}
	}
}

} // namespace Storage
