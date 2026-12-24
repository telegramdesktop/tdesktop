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
		const auto cleared = SecretChatCacheFiles().remove(path);
		if (!cleared) {
			LOG(("SecretChats Error: cache cleanup pending."));
		}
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
	if (path.isEmpty() || Linked(path)) {
		return false;
	}
	if (QDir(path).removeRecursively()) {
		return true;
	}
	if (!Linked(path)) {
		auto marker = QFile(Marker(path));
		if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)
			&& !marker.exists()) {
			LOG(("SecretChats Error: could not mark a cache for removal."));
		}
	}
	return false;
}

auto SecretChatCacheFiles::sweep(const QString &base)
-> std::optional<base::flat_set<QString>> {
	if (base.isEmpty() || Linked(base) || !QDir(base).isReadable()) {
		return std::nullopt;
	}
	auto failed = base::flat_set<QString>();
	const auto entries = QDir(base).entryInfoList(
		QDir::Dirs | QDir::NoDotAndDotDot);
	for (const auto &entry : entries) {
		const auto path = entry.absoluteFilePath() + '/';
		if (entry.fileName().startsWith(u"scmedia_"_q)
			&& !entry.isSymLink()
			&& !remove(path)) {
			failed.emplace(path);
		}
	}
	return failed;
}

} // namespace Storage
