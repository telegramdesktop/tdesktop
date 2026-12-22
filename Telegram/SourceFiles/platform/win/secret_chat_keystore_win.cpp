/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "base/bytes.h"
#include "base/debug_log.h"
#include "secret_chats/secret_chats_encryption.h"
#include "settings.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_keystore.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <wincrypt.h>
#include <windows.h>

namespace Storage::details {

constexpr auto kMaxWrappedSecretSize = int64(64) * 1024;

[[nodiscard]] bool HasBadFileAttributes(HANDLE handle) {
	auto tag = FILE_ATTRIBUTE_TAG_INFO();
	return !GetFileInformationByHandleEx(
			handle,
			FileAttributeTagInfo,
			&tag,
			DWORD(sizeof(tag)))
		|| (tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT
			| FILE_ATTRIBUTE_DIRECTORY));
}

[[nodiscard]] QString NativePath(const QString &path) {
	return QDir::toNativeSeparators(path);
}

[[nodiscard]] bool PathIsReparse(const QString &path) {
	const auto native = NativePath(path);
	const auto handle = CreateFileW(
		reinterpret_cast<const wchar_t*>(native.utf16()),
		GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		return GetLastError() != ERROR_FILE_NOT_FOUND
			&& GetLastError() != ERROR_PATH_NOT_FOUND;
	}
	const auto bad = HasBadFileAttributes(handle);
	CloseHandle(handle);
	return bad;
}

[[nodiscard]] bool WriteTempWithoutFollowing(
		const QString &temp,
		const QByteArray &wrapped) {
	QFile::remove(temp);
	const auto native = NativePath(temp);
	auto handle = CreateFileW(
		reinterpret_cast<const wchar_t*>(native.utf16()),
		GENERIC_WRITE,
		0,
		nullptr,
		CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		return false;
	}
	auto written = !HasBadFileAttributes(handle);
	auto offset = DWORD(0);
	const auto total = DWORD(wrapped.size());
	while (written && offset < total) {
		auto chunk = DWORD(0);
		written = WriteFile(
			handle,
			wrapped.constData() + offset,
			total - offset,
			&chunk,
			nullptr) != 0
			&& chunk > 0;
		offset += chunk;
	}
	written = written && FlushFileBuffers(handle) != 0;
	CloseHandle(handle);
	return written;
}

class DpapiKeystore final : public SecretChatKeystore {
public:
	explicit DpapiKeystore(const QString &path);

	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element,
			bool allowCreate,
			BeforeCreate beforeCreate) override;

	bool confirmsAbsent(const QByteArray &element) override;
	bool permanentlyUnavailable(const QByteArray &element) override;
	bool allowsReset(const QByteArray &element) override;

	bool remove(const QByteArray &element) override;

private:
	struct UnprotectOutcome {
		std::optional<QByteArray> secret;
		DWORD error = ERROR_SUCCESS;
	};

	[[nodiscard]] UnprotectOutcome unprotect(
			const QByteArray &element) const;

	QString _path;

};

inline DpapiKeystore::DpapiKeystore(const QString &path)
: _path(path + u"keysecret_scmk"_q) {
}

inline std::optional<QByteArray> DpapiKeystore::loadOrCreate(
		const QByteArray &element,
		bool allowCreate,
		BeforeCreate beforeCreate) {
	auto file = QFile(_path);
	if (file.exists()) {
		auto outcome = unprotect(element);
		if (outcome.secret) {
			return outcome.secret;
		} else if (!allowCreate || outcome.error != ERROR_INVALID_DATA) {
			return std::nullopt;
		}
	} else if (!allowCreate) {
		return std::nullopt;
	}
	auto fresh = GenerateKeystoreSecret();
	if (beforeCreate && !beforeCreate(fresh)) {
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	auto in = DATA_BLOB{
		DWORD(fresh.size()),
		reinterpret_cast<BYTE*>(fresh.data()),
	};
	auto entropyBytes = element;
	auto entropy = DATA_BLOB{
		DWORD(entropyBytes.size()),
		reinterpret_cast<BYTE*>(entropyBytes.data()),
	};
	auto out = DATA_BLOB{};
	if (!CryptProtectData(
			&in,
			L"tprivate scmk",
			&entropy,
			nullptr,
			nullptr,
			CRYPTPROTECT_UI_FORBIDDEN,
			&out)) {
		LOG(("SecretChats Error: DPAPI protect failed."));
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	auto wrapped = QByteArray(
		reinterpret_cast<const char*>(out.pbData),
		int(out.cbData));
	LocalFree(out.pbData);
	const auto temp = _path + 't';
	if (!WriteTempWithoutFollowing(temp, wrapped)) {
		LOG(
			("SecretChats Error: could not write the "
				"DPAPI secret."));
		QFile::remove(temp);
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	if (PathIsReparse(_path)) {
		QFile::remove(temp);
		LOG(
			("SecretChats Error: could not swap the "
				"DPAPI secret."));
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	if (!ReplaceFileAtomic(temp, _path)) {
		QFile::remove(temp);
		LOG(
			("SecretChats Error: could not swap the "
				"DPAPI secret."));
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	if (!SyncDirectoryToDisk(_path)) {
		LOG(
			("SecretChats Error: could not sync the directory "
				"of the DPAPI secret."));
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	return fresh;
}

inline bool DpapiKeystore::confirmsAbsent(const QByteArray &element) {
	(void)element;
	return !PathIsReparse(_path) && !QFile::exists(_path);
}

inline bool DpapiKeystore::permanentlyUnavailable(const QByteArray &element) {
	if (confirmsAbsent(element)) {
		return true;
	}
	auto check = unprotect(element);
	if (check.secret) {
		SecretChats::WipeAndClear(*check.secret);
	}
	return (check.error == ERROR_INVALID_DATA)
		|| (check.error == ERROR_INVALID_PARAMETER)
		|| (check.error == DWORD(NTE_BAD_DATA))
		|| (check.error == DWORD(NTE_BAD_KEYSET));
}

inline bool DpapiKeystore::allowsReset(const QByteArray &element) {
	if (confirmsAbsent(element)) {
		return true;
	}
	auto check = unprotect(element);
	if (check.secret) {
		SecretChats::WipeAndClear(*check.secret);
	}
	return (check.error == ERROR_INVALID_DATA)
		|| (check.error == ERROR_INVALID_PARAMETER)
		|| (check.error == DWORD(NTE_BAD_DATA))
		|| (check.error == DWORD(NTE_BAD_KEY_STATE))
		|| (check.error == DWORD(NTE_BAD_KEYSET));
}

inline bool DpapiKeystore::remove(const QByteArray &element) {
	(void)element;
	if (PathIsReparse(_path)) {
		return false;
	} else if (!QFile::exists(_path)) {
		return true;
	} else if (!QFile::remove(_path)) {
		LOG(
			("SecretChats Error: could not remove the "
				"DPAPI secret."));
		return false;
	}
	return true;
}

inline DpapiKeystore::UnprotectOutcome DpapiKeystore::unprotect(
		const QByteArray &element) const {
	const auto native = NativePath(_path);
	const auto handle = CreateFileW(
		reinterpret_cast<const wchar_t*>(native.utf16()),
		GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
		nullptr);
	if (handle == INVALID_HANDLE_VALUE) {
		LOG(("SecretChats Error: could not read the DPAPI "
			"secret."));
		return {};
	}
	if (HasBadFileAttributes(handle)) {
		CloseHandle(handle);
		LOG(("SecretChats Error: could not read the DPAPI "
			"secret."));
		return {};
	}
	auto large = LARGE_INTEGER();
	if (!GetFileSizeEx(handle, &large)) {
		CloseHandle(handle);
		LOG(("SecretChats Error: could not read the DPAPI "
			"secret."));
		return {};
	}
	const auto size = large.QuadPart;
	if (size <= 0 || size > kMaxWrappedSecretSize) {
		CloseHandle(handle);
		LOG(("SecretChats Error: DPAPI secret has a bad "
			"size."));
		return { std::nullopt, ERROR_INVALID_DATA };
	}
	auto wrapped = QByteArray(int(size), Qt::Uninitialized);
	auto offset = DWORD(0);
	auto complete = true;
	while (offset < DWORD(size)) {
		auto chunk = DWORD(0);
		complete = ReadFile(
			handle,
			wrapped.data() + offset,
			DWORD(size) - offset,
			&chunk,
			nullptr) != 0
			&& chunk > 0;
		if (!complete) {
			break;
		}
		offset += chunk;
	}
	CloseHandle(handle);
	if (!complete || wrapped.size() != size) {
		LOG(("SecretChats Error: could not read the DPAPI "
			"secret."));
		return {};
	}
	auto in = DATA_BLOB{
		DWORD(wrapped.size()),
		reinterpret_cast<BYTE*>(wrapped.data()),
	};
	auto entropyBytes = element;
	auto entropy = DATA_BLOB{
		DWORD(entropyBytes.size()),
		reinterpret_cast<BYTE*>(entropyBytes.data()),
	};
	auto out = DATA_BLOB{};
	if (!CryptUnprotectData(
			&in,
			nullptr,
			&entropy,
			nullptr,
			nullptr,
			CRYPTPROTECT_UI_FORBIDDEN,
			&out)) {
		const auto error = GetLastError();
		LOG(("SecretChats Error: DPAPI unprotect failed."));
		return { std::nullopt, error };
	}
	if (out.cbData != DWORD(kKeystoreSecretSize)) {
		SecureZeroMemory(out.pbData, out.cbData);
		LocalFree(out.pbData);
		LOG(("SecretChats Error: DPAPI secret has a bad "
			"size."));
		return { std::nullopt, ERROR_INVALID_DATA };
	}
	auto result = QByteArray(
		reinterpret_cast<const char*>(out.pbData),
		int(out.cbData));
	SecureZeroMemory(out.pbData, out.cbData);
	LocalFree(out.pbData);
	return { result };
}

std::unique_ptr<SecretChatKeystore> CreateOsKeystore(
		const QString &basePath) {
	return std::make_unique<DpapiKeystore>(basePath);
}

std::unique_ptr<SecretChatKeystore> CreateAccountKeystore(
		const QString &basePath) {
	if (cPortable()) {
		return nullptr;
	}
	return CreateOsKeystore(basePath);
}

} // namespace Storage::details
