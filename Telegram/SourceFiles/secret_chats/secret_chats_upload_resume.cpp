#include "secret_chats/secret_chats_upload_resume.h"

#include "base/bytes.h"
#include "base/openssl_help.h"
#include "base/random.h"
#include "storage/details/storage_secret_chat_file.h"

#include <QtCore/QDataStream>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QIODevice>
#include <QtEndian>

namespace SecretChats {
namespace {

constexpr char kMagic[8] = { 'T', 'P', 'S', 'C', 'U', 'P', 'R', '1' };
constexpr auto kFrameVersion = quint32(1);
constexpr auto kPayloadVersion = quint32(1);
constexpr auto kMacSize = 32;
constexpr auto kHeaderSize = 8 + 4 + 4 + kFileIvSize;
constexpr auto kMaxCheckpointFileSize = int64(64 * 1024);
constexpr auto kCheckpointMaxAgeSeconds = int64(20 * 60 * 60);
constexpr auto kTempCheckpointMaxAgeSeconds = int64(5 * 60);
constexpr auto kClockSkewToleranceSeconds = int64(3600);
constexpr auto kCacheKeySize = 64;
constexpr auto kSha256Size = 32;

[[nodiscard]] bytes::const_span ConstSpan(const QByteArray &data) {
	return bytes::const_span(
		reinterpret_cast<const bytes::type*>(data.constData()),
		data.size());
}

[[nodiscard]] QByteArray HmacSha256(
		const QByteArray &key,
		const QByteArray &data) {
	const auto mac = openssl::HmacSha256(ConstSpan(key), ConstSpan(data));
	return QByteArray(
		reinterpret_cast<const char*>(mac.data()),
		int(mac.size()));
}

[[nodiscard]] QByteArray DeriveKey(
		const QByteArray &cacheKey,
		const char *label) {
	return HmacSha256(cacheKey, QByteArray(label));
}

[[nodiscard]] QString NormalizedSourcePath(const QString &sourcePath) {
	return QFileInfo(sourcePath).absoluteFilePath();
}

[[nodiscard]] QString ResumeDirectory(const QString &cachePath) {
	return QDir(cachePath).filePath(u"upload_resume"_q);
}

[[nodiscard]] QString SlotPath(
		const QString &cachePath,
		const QByteArray &macKey,
		const QString &sourcePath,
		int32 mediaType) {
	auto input = QByteArray("tprivate secret upload resume slot v1");
	input.append('\0');
	input.append(QByteArray::number(mediaType));
	input.append('\0');
	input.append(NormalizedSourcePath(sourcePath).toUtf8());
	const auto digest = HmacSha256(macKey, input).left(16).toHex();
	return QDir(ResumeDirectory(cachePath)).filePath(
		QString::fromLatin1(digest) + u".chk"_q);
}

[[nodiscard]] bool HasSymlinkInPath(
		const QString &cachePath,
		const QString &resumeDir) {
	return QFileInfo(QDir(cachePath).absolutePath()).isSymLink()
		|| QFileInfo(resumeDir).isSymLink();
}

void ShredAndRemove(const QString &path) {
	const auto info = QFileInfo(path);
	if (!info.exists() || info.isSymLink() || !info.isFile()) {
		return;
	}
	auto file = QFile(path);
	if (file.open(QIODevice::ReadWrite | QIODevice::ExistingOnly)) {
		const auto size = file.size();
		if (size > 0 && size <= kMaxCheckpointFileSize) {
			const auto zeros = QByteArray(int(size), '\0');
			if (file.seek(0) && file.write(zeros) == size) {
				file.flush();
				(void)Storage::details::SyncOpenFileToDisk(file);
			}
		}
		file.close();
	}
	QFile::remove(path);
}

[[nodiscard]] bool IsFreshTimestamp(int64 updatedAt, int64 now) {
	return (updatedAt > 0)
		&& (now >= updatedAt - kClockSkewToleranceSeconds)
		&& (now - updatedAt <= kCheckpointMaxAgeSeconds);
}

[[nodiscard]] QByteArray SerializeCheckpoint(
		const UploadResumeCheckpoint &checkpoint) {
	auto data = QByteArray();
	auto stream = QDataStream(&data, QIODevice::WriteOnly);
	stream.setVersion(QDataStream::Qt_5_15);
	stream.setByteOrder(QDataStream::BigEndian);
	stream
		<< kPayloadVersion
		<< quint64(checkpoint.fileId)
		<< qint64(checkpoint.plaintextSize)
		<< qint64(checkpoint.encryptedSize)
		<< qint32(checkpoint.partSize)
		<< qint32(checkpoint.sentParts)
		<< qint32(checkpoint.fingerprint)
		<< qint32(checkpoint.mediaType)
		<< qint64(checkpoint.sourceSize)
		<< qint64(checkpoint.sourceMtimeMs)
		<< qint64(checkpoint.updatedAt)
		<< NormalizedSourcePath(checkpoint.sourcePath)
		<< checkpoint.sourceSha256
		<< checkpoint.secret.key
		<< checkpoint.secret.iv
		<< qint64(checkpoint.secret.size);
	return data;
}

[[nodiscard]] std::optional<UploadResumeCheckpoint> DeserializeCheckpoint(
		const QByteArray &data) {
	auto stream = QDataStream(data);
	stream.setVersion(QDataStream::Qt_5_15);
	stream.setByteOrder(QDataStream::BigEndian);
	auto version = quint32(0);
	auto fileId = quint64(0);
	auto plaintextSize = qint64(0);
	auto encryptedSize = qint64(0);
	auto partSize = qint32(0);
	auto sentParts = qint32(0);
	auto fingerprint = qint32(0);
	auto mediaType = qint32(0);
	auto sourceSize = qint64(0);
	auto sourceMtimeMs = qint64(0);
	auto updatedAt = qint64(0);
	auto sourcePath = QString();
	auto sourceSha256 = QByteArray();
	auto key = QByteArray();
	auto iv = QByteArray();
	auto secretSize = qint64(0);
	stream
		>> version
		>> fileId
		>> plaintextSize
		>> encryptedSize
		>> partSize
		>> sentParts
		>> fingerprint
		>> mediaType
		>> sourceSize
		>> sourceMtimeMs
		>> updatedAt
		>> sourcePath
		>> sourceSha256
		>> key
		>> iv
		>> secretSize;
	if (stream.status() != QDataStream::Ok
		|| !stream.atEnd()
		|| version != kPayloadVersion) {
		WipeAndClear(key);
		WipeAndClear(iv);
		WipeAndClear(sourceSha256);
		return std::nullopt;
	}
	auto result = UploadResumeCheckpoint();
	result.fileId = fileId;
	result.plaintextSize = plaintextSize;
	result.encryptedSize = encryptedSize;
	result.partSize = partSize;
	result.sentParts = sentParts;
	result.fingerprint = fingerprint;
	result.mediaType = mediaType;
	result.sourceSize = sourceSize;
	result.sourceMtimeMs = sourceMtimeMs;
	result.updatedAt = updatedAt;
	result.sourcePath = std::move(sourcePath);
	result.sourceSha256 = std::move(sourceSha256);
	result.secret = FileSecret{
		.key = std::move(key),
		.iv = std::move(iv),
		.size = secretSize,
	};
	if (!result.valid()) {
		return std::nullopt;
	}
	return result;
}

} // namespace

UploadResumeContext::~UploadResumeContext() {
	if (cacheKey.isDetached()) {
		WipeAndClear(cacheKey);
	}
}

UploadResumeCheckpoint::~UploadResumeCheckpoint() {
	if (secret.key.isDetached()) {
		WipeAndClear(secret.key);
	}
	if (secret.iv.isDetached()) {
		WipeAndClear(secret.iv);
	}
	if (sourceSha256.isDetached()) {
		WipeAndClear(sourceSha256);
	}
}

bool UploadResumeCheckpoint::valid() const {
	const auto expectedEncrypted = (plaintextSize > 0)
		? ((plaintextSize + 15) & ~int64(15))
		: int64(0);
	return (fileId != 0)
		&& (plaintextSize > 0)
		&& (encryptedSize == expectedEncrypted)
		&& (partSize > 0)
		&& (sentParts > 0)
		&& (int64(sentParts) * partSize < encryptedSize)
		&& secret.valid()
		&& (secret.size == plaintextSize)
		&& (FileFingerprint(secret) == fingerprint)
		&& (sourceSha256.size() == kSha256Size)
		&& !sourcePath.isEmpty()
		&& (sourceSize > 0);
}

UploadPartTracker::UploadPartTracker(int initialParts)
: _prefix(std::max(0, initialParts)) {
}

bool UploadPartTracker::markAcknowledged(int partIndex) {
	if (partIndex < _prefix) {
		return false;
	} else if (partIndex > _prefix) {
		_outOfOrder.emplace(partIndex);
		return false;
	}
	++_prefix;
	while (_outOfOrder.remove(_prefix)) {
		++_prefix;
	}
	return true;
}

std::optional<UploadResumeCheckpoint> LoadUploadResumeCheckpoint(
		const UploadResumeContext &context) {
	if (!context.valid()) {
		return std::nullopt;
	}
	const auto resumeDir = ResumeDirectory(context.cachePath);
	if (HasSymlinkInPath(context.cachePath, resumeDir)) {
		return std::nullopt;
	}
	auto encKey = DeriveKey(
		context.cacheKey,
		"tprivate secret upload resume enc v1");
	auto macKey = DeriveKey(
		context.cacheKey,
		"tprivate secret upload resume mac v1");
	const auto wipeKeys = gsl::finally([&] {
		WipeAndClear(encKey);
		WipeAndClear(macKey);
	});
	const auto path = SlotPath(
		context.cachePath,
		macKey,
		context.sourcePath,
		context.mediaType);
	const auto info = QFileInfo(path);
	if (!info.exists() || info.isSymLink() || !info.isFile()) {
		return std::nullopt;
	}
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return std::nullopt;
	}
	const auto raw = file.read(kMaxCheckpointFileSize + 1);
	file.close();
	if (file.error() != QFileDevice::NoError
		|| raw.size() > kMaxCheckpointFileSize
		|| raw.size() < kHeaderSize + 16 + kMacSize) {
		ShredAndRemove(path);
		return std::nullopt;
	}
	if (memcmp(raw.constData(), kMagic, sizeof(kMagic)) != 0) {
		ShredAndRemove(path);
		return std::nullopt;
	}
	const auto version = qFromBigEndian<quint32>(
		reinterpret_cast<const uchar*>(raw.constData() + 8));
	const auto plaintextSize = qFromBigEndian<quint32>(
		reinterpret_cast<const uchar*>(raw.constData() + 12));
	const auto body = raw.left(raw.size() - kMacSize);
	const auto storedMac = raw.right(kMacSize);
	const auto expectedMac = HmacSha256(macKey, body);
	if (version != kFrameVersion
		|| plaintextSize == 0
		|| !Storage::details::EqualBytes(storedMac, expectedMac)) {
		ShredAndRemove(path);
		return std::nullopt;
	}
	const auto iv = raw.mid(16, kFileIvSize);
	const auto ciphertext = raw.mid(
		kHeaderSize,
		raw.size() - kHeaderSize - kMacSize);
	auto decrypted = DecryptFileContents(
		FileSecret{
			.key = encKey,
			.iv = iv,
			.size = int64(plaintextSize),
		},
		ConstSpan(ciphertext));
	if (!decrypted) {
		ShredAndRemove(path);
		return std::nullopt;
	}
	const auto wipePlain = gsl::finally([&] { WipeAndClear(*decrypted); });
	auto parsed = DeserializeCheckpoint(*decrypted);
	const auto now = QDateTime::currentSecsSinceEpoch();
	if (!parsed
		|| !IsFreshTimestamp(parsed->updatedAt, now)
		|| parsed->sourcePath != NormalizedSourcePath(context.sourcePath)
		|| parsed->sourceSize != context.sourceSize
		|| parsed->sourceMtimeMs != context.sourceMtimeMs
		|| parsed->mediaType != context.mediaType) {
		ShredAndRemove(path);
		return std::nullopt;
	}
	return parsed;
}

bool SaveUploadResumeCheckpoint(
		const QString &cachePath,
		const QByteArray &cacheKey,
		const UploadResumeCheckpoint &checkpoint) {
	if (cachePath.isEmpty()
		|| cacheKey.size() != kCacheKeySize
		|| !checkpoint.valid()) {
		return false;
	}
	const auto resumeDir = ResumeDirectory(cachePath);
	if (HasSymlinkInPath(cachePath, resumeDir)) {
		return false;
	}
	if (!QDir().mkpath(resumeDir) || QFileInfo(resumeDir).isSymLink()) {
		return false;
	}
	QFile::setPermissions(
		resumeDir,
		QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
	auto encKey = DeriveKey(
		cacheKey,
		"tprivate secret upload resume enc v1");
	auto macKey = DeriveKey(
		cacheKey,
		"tprivate secret upload resume mac v1");
	auto stamped = checkpoint;
	stamped.updatedAt = QDateTime::currentSecsSinceEpoch();
	auto plaintext = SerializeCheckpoint(stamped);
	const auto wipe = gsl::finally([&] {
		WipeAndClear(encKey);
		WipeAndClear(macKey);
		WipeAndClear(plaintext);
	});
	if (plaintext.isEmpty()) {
		return false;
	}
	auto iv = QByteArray(kFileIvSize, Qt::Uninitialized);
	base::RandomFill(bytes::make_detached_span(iv));
	const auto ciphertext = EncryptFileContents(
		FileSecret{
			.key = encKey,
			.iv = iv,
			.size = plaintext.size(),
		},
		ConstSpan(plaintext));
	auto frame = QByteArray();
	frame.reserve(kHeaderSize + ciphertext.size() + kMacSize);
	frame.append(kMagic, sizeof(kMagic));
	auto versionBe = quint32(0);
	qToBigEndian(kFrameVersion, reinterpret_cast<uchar*>(&versionBe));
	frame.append(
		reinterpret_cast<const char*>(&versionBe),
		sizeof(versionBe));
	auto sizeBe = quint32(0);
	qToBigEndian(
		quint32(plaintext.size()),
		reinterpret_cast<uchar*>(&sizeBe));
	frame.append(reinterpret_cast<const char*>(&sizeBe), sizeof(sizeBe));
	frame.append(iv);
	frame.append(ciphertext);
	frame.append(HmacSha256(macKey, frame));

	const auto targetPath = SlotPath(
		cachePath,
		macKey,
		checkpoint.sourcePath,
		checkpoint.mediaType);
	const auto tempPath = targetPath
		+ u".tmp."_q
		+ QString::number(base::RandomValue<uint64>());
	auto temp = QFile(tempPath);
	if (!temp.open(
			QIODevice::WriteOnly | QIODevice::NewOnly,
			QFile::ReadOwner | QFile::WriteOwner)) {
		return false;
	}
	const auto written = (temp.write(frame) == frame.size())
		&& temp.flush()
		&& Storage::details::SyncOpenFileToDisk(temp);
	temp.close();
	if (!written || temp.error() != QFileDevice::NoError) {
		QFile::remove(tempPath);
		return false;
	}
	if (!Storage::details::ReplaceFileAtomic(tempPath, targetPath)) {
		QFile::remove(tempPath);
		return false;
	}
	return true;
}

void RemoveUploadResumeCheckpoint(
		const QString &cachePath,
		const QByteArray &cacheKey,
		const QString &sourcePath,
		int32 mediaType) {
	if (cachePath.isEmpty()
		|| cacheKey.size() != kCacheKeySize
		|| sourcePath.isEmpty()) {
		return;
	}
	const auto resumeDir = ResumeDirectory(cachePath);
	if (HasSymlinkInPath(cachePath, resumeDir)) {
		return;
	}
	auto macKey = DeriveKey(
		cacheKey,
		"tprivate secret upload resume mac v1");
	const auto wipe = gsl::finally([&] { WipeAndClear(macKey); });
	ShredAndRemove(SlotPath(cachePath, macKey, sourcePath, mediaType));
}

void SweepExpiredUploadResumeCheckpoints(const QString &cachePath) {
	if (cachePath.isEmpty()) {
		return;
	}
	const auto resumeDir = ResumeDirectory(cachePath);
	if (HasSymlinkInPath(cachePath, resumeDir) || !QDir(resumeDir).exists()) {
		return;
	}
	const auto now = QDateTime::currentSecsSinceEpoch();
	const auto entries = QDir(resumeDir).entryInfoList(
		{ u"*.chk"_q, u"*.tmp.*"_q },
		QDir::Files | QDir::Hidden);
	for (const auto &entry : entries) {
		if (entry.isSymLink()) {
			continue;
		}
		const auto modified = entry.lastModified().toSecsSinceEpoch();
		const auto tempStale = entry.fileName().contains(u".tmp."_q)
			&& ((modified <= 0)
				|| (modified < (now - kTempCheckpointMaxAgeSeconds))
				|| (modified > (now + kClockSkewToleranceSeconds)));
		if (tempStale
			|| (!entry.fileName().contains(u".tmp."_q)
				&& !IsFreshTimestamp(modified, now))) {
			ShredAndRemove(entry.absoluteFilePath());
		}
	}
}

} // namespace SecretChats
