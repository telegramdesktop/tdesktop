/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_keystore.h"

#include "base/bytes.h"
#include "base/debug_log.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_file.h"

#include <QtCore/QFile>

#ifdef Q_OS_MAC
#include <Security/Security.h>
#include <openssl/crypto.h>
#endif // Q_OS_MAC

#ifdef Q_OS_WIN
#include <QtCore/QDir>
#include <wincrypt.h>
#include <windows.h>
#endif // Q_OS_WIN

#if defined(Q_OS_LINUX) && defined(QT_DBUS_LIB)
#include <QtCore/QList>
#include <ksandbox.h>
#include <QtCore/QMap>
#include <QtDBus/QDBusArgument>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusMetaType>
#include <QtDBus/QDBusObjectPath>
#include <QtDBus/QDBusVariant>
#endif // Q_OS_LINUX && QT_DBUS_LIB

namespace Storage::details {
namespace {

constexpr auto kKeySize = int64(32);

[[nodiscard]] QByteArray RandomBytes(int64 size) {
	auto random = QByteArray(int(size), Qt::Uninitialized);
	bytes::set_random(bytes::make_detached_span(random));
	return random;
}

} // namespace

#ifdef Q_OS_MAC

class KeychainKeystore final : public SecretChatKeystore {
public:
	explicit KeychainKeystore(const QString &basePath);

	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element,
			bool allowCreate,
			BeforeCreate beforeCreate) override;

	bool confirmsAbsent(const QByteArray &element) override;

	bool remove(const QByteArray &element) override;

private:
	void updateMetadata(SecKeychainItemRef item, const QByteArray &element);
	QByteArray _profilePath;

};

inline KeychainKeystore::KeychainKeystore(const QString &basePath)
: _profilePath(basePath.toUtf8()) {
}

void SetKeychainText(
		SecKeychainItemRef item,
		SecKeychainAttrType tag,
		QByteArray value) {
	auto attribute = SecKeychainAttribute{ tag, 0, nullptr };
	auto attributes = SecKeychainAttributeList{ 1, &attribute };
	const auto status = SecKeychainItemCopyContent(
		item,
		nullptr,
		&attributes,
		nullptr,
		nullptr);
	if (status == errSecSuccess) {
		const auto matches = (QByteArrayView(
			static_cast<const char*>(attribute.data),
			attribute.length) == value);
		SecKeychainItemFreeContent(&attributes, nullptr);
		if (matches) {
			return;
		}
	} else if (status != errSecNoSuchAttr) {
		return;
	}
	auto replacement = SecKeychainAttribute{
		tag,
		UInt32(value.size()),
		value.data(),
	};
	auto changes = SecKeychainAttributeList{ 1, &replacement };
	SecKeychainItemModifyAttributesAndData(item, &changes, 0, nullptr);
}

void KeychainKeystore::updateMetadata(
		SecKeychainItemRef item,
		const QByteArray &element) {
#ifdef OS_MAC_STORE
	const auto prefix = QByteArrayLiteral("Telegram Lite Secret Chats");
#else
	const auto prefix = QByteArrayLiteral("Telegram Desktop Secret Chats");
#endif
	SetKeychainText(
		item,
		kSecLabelItemAttr,
		prefix + " - Profile " + element.mid(5).toUpper());
	SetKeychainText(
		item,
		kSecCommentItemAttr,
		"Profile folder: " + _profilePath);
}

inline std::optional<QByteArray> KeychainKeystore::loadOrCreate(
		const QByteArray &element,
		bool allowCreate,
		BeforeCreate beforeCreate) {
	const auto service = QByteArray("tprivate scmk");
	auto retriedDuplicate = false;
	for (;;) {
		auto length = UInt32(0);
		auto data = (void*)nullptr;
		auto item = SecKeychainItemRef(nullptr);
		const auto find = SecKeychainFindGenericPassword(
			nullptr,
			UInt32(service.size()),
			service.constData(),
			UInt32(element.size()),
			element.constData(),
			&length,
			&data,
			&item);
		if (find == errSecSuccess) {
			updateMetadata(item, element);
			CFRelease(item);
			const auto badSize = int64(length) != kKeySize;
			auto result = QByteArray(
				static_cast<const char*>(data),
				int(length));
			if (data && length) {
				OPENSSL_cleanse(data, length);
			}
			SecKeychainItemFreeContent(nullptr, data);
			if (badSize) {
				LOG(
					("SecretChats Error: keychain element is %1 bytes "
						"instead of %2, secret chats are "
						"locked."
					).arg(int(length))
						.arg(kKeySize));
				SecretChats::WipeAndClear(result);
				return std::nullopt;
			}
			return result;
		} else if (find != errSecItemNotFound) {
			LOG(("SecretChats Error: keychain find failed (%1)."
				).arg(int(find)));
			return std::nullopt;
		} else if (!allowCreate || retriedDuplicate) {
			return std::nullopt;
		}
		auto fresh = RandomBytes(kKeySize);
		if (beforeCreate && !beforeCreate(fresh)) {
			SecretChats::WipeAndClear(fresh);
			return std::nullopt;
		}
		const auto add = SecKeychainAddGenericPassword(
			nullptr,
			UInt32(service.size()),
			service.constData(),
			UInt32(element.size()),
			element.constData(),
			UInt32(fresh.size()),
			fresh.constData(),
			&item);
		if (add != errSecSuccess) {
			SecretChats::WipeAndClear(fresh);
			if (item) {
				CFRelease(item);
			}
			if (add == errSecDuplicateItem) {
				retriedDuplicate = true;
				continue;
			}
			LOG(("SecretChats Error: keychain add failed (%1)."
				).arg(int(add)));
			return std::nullopt;
		}
		updateMetadata(item, element);
		CFRelease(item);
		return fresh;
	}
}

inline bool KeychainKeystore::confirmsAbsent(const QByteArray &element) {
	const auto service = QByteArray("tprivate scmk");
	const auto find = SecKeychainFindGenericPassword(
		nullptr,
		UInt32(service.size()),
		service.constData(),
		UInt32(element.size()),
		element.constData(),
		nullptr,
		nullptr,
		nullptr);
	return (find == errSecItemNotFound);
}

inline bool KeychainKeystore::remove(const QByteArray &element) {
	const auto service = QByteArray("tprivate scmk");
	SecKeychainItemRef item = nullptr;
	const auto find = SecKeychainFindGenericPassword(
		nullptr,
		UInt32(service.size()),
		service.constData(),
		UInt32(element.size()),
		element.constData(),
		nullptr,
		nullptr,
		&item);
	if (find == errSecSuccess) {
		const auto status = SecKeychainItemDelete(item);
		CFRelease(item);
		if (status != errSecSuccess) {
			LOG(
				("SecretChats Error: keychain delete "
					"failed (%1)."
				).arg(int(status)));
			return false;
		}
		return true;
	} else if (find == errSecItemNotFound) {
		return true;
	}
	LOG(("SecretChats Error: keychain delete failed (%1)."
		).arg(int(find)));
	return false;
}

#endif // Q_OS_MAC

#ifdef Q_OS_WIN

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

	bool remove(const QByteArray &element) override;

private:
	struct UnprotectOutcome {
		std::optional<QByteArray> secret;
		bool corrupt = false;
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
		} else if (!allowCreate || !outcome.corrupt) {
			return std::nullopt;
		}
	} else if (!allowCreate) {
		return std::nullopt;
	}
	auto fresh = RandomBytes(kKeySize);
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
		return { std::nullopt, true };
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
		return { std::nullopt, error == ERROR_INVALID_DATA };
	}
	if (out.cbData != DWORD(kKeySize)) {
		SecureZeroMemory(out.pbData, out.cbData);
		LocalFree(out.pbData);
		LOG(("SecretChats Error: DPAPI secret has a bad "
			"size."));
		return { std::nullopt, true };
	}
	auto result = QByteArray(
		reinterpret_cast<const char*>(out.pbData),
		int(out.cbData));
	SecureZeroMemory(out.pbData, out.cbData);
	LocalFree(out.pbData);
	return { result, false };
}

#endif // Q_OS_WIN

#if defined(Q_OS_LINUX) && defined(QT_DBUS_LIB)

namespace {

constexpr auto kSecretService = "org.freedesktop.secrets";
constexpr auto kSecretServicePath = "/org/freedesktop/secrets";
constexpr auto kServiceInterface = "org.freedesktop.Secret.Service";
constexpr auto kCollectionInterface = "org.freedesktop.Secret.Collection";
constexpr auto kItemInterface = "org.freedesktop.Secret.Item";
constexpr auto kSessionInterface = "org.freedesktop.Secret.Session";
constexpr auto kSecretServiceTimeout = 3000;

struct SecretServiceSecret final {
	QDBusObjectPath session;
	QByteArray parameters;
	QByteArray value;
	QString contentType;
};

QDBusArgument &operator<<(
		QDBusArgument &argument,
		const SecretServiceSecret &secret) {
	argument.beginStructure();
	argument << secret.session
		<< secret.parameters
		<< secret.value
		<< secret.contentType;
	argument.endStructure();
	return argument;
}

const QDBusArgument &operator>>(
		const QDBusArgument &argument,
		SecretServiceSecret &secret) {
	argument.beginStructure();
	argument >> secret.session
		>> secret.parameters
		>> secret.value
		>> secret.contentType;
	argument.endStructure();
	return argument;
}

[[nodiscard]] QDBusMessage SecretServiceCall(
		const QString &path,
		const QString &interface,
		const QString &method,
		const QVariantList &arguments = {}) {
	auto message = QDBusMessage::createMethodCall(
		QString::fromLatin1(kSecretService),
		path,
		interface,
		method);
	message.setArguments(arguments);
	const auto reply = QDBusConnection::sessionBus().call(
		message,
		QDBus::Block,
		kSecretServiceTimeout);
	if (reply.type() != QDBusMessage::ReplyMessage) {
		LOG(("SecretChats Error: Secret Service %1 failed: %2 (%3)."
			).arg(
				method
			).arg(
				reply.errorName()
			).arg(reply.errorMessage()));
	}
	return reply;
}

void RegisterSecretServiceTypes() {
	static const auto done = [] {
		qDBusRegisterMetaType<QMap<QString, QString>>();
		qDBusRegisterMetaType<QList<QDBusObjectPath>>();
		qDBusRegisterMetaType<SecretServiceSecret>();
		return true;
	}();
	(void)done;
}

[[nodiscard]] QString OpenSecretServiceSession() {
	const auto reply = SecretServiceCall(
		QString::fromLatin1(kSecretServicePath),
		QString::fromLatin1(kServiceInterface),
		u"OpenSession"_q,
		{
			u"plain"_q,
			QVariant::fromValue(
				QDBusVariant(
				QVariant(
				QString()))),
		});
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.arguments().size() < 2) {
		return {};
	}
	return qdbus_cast<QDBusObjectPath>(reply.arguments()[1]).path();
}

void CloseSecretServiceSession(const QString &path) {
	if (path.isEmpty()) {
		return;
	}
	(void)SecretServiceCall(
		path,
		QString::fromLatin1(kSessionInterface),
		u"Close"_q);
}

[[nodiscard]] QMap<QString, QString> SecretServiceAttributes(
		const QByteArray &element) {
	auto result = QMap<QString, QString>();
	result.insert(u"application"_q, u"tprivate"_q);
	result.insert(u"id"_q, QString::fromUtf8(element));
	return result;
}

struct SecretServiceItems final {
	QList<QDBusObjectPath> unlocked;
	QList<QDBusObjectPath> locked;
};

[[nodiscard]] std::optional<SecretServiceItems> SearchSecretServiceItems(
		const QMap<QString, QString> &attributes) {
	const auto reply = SecretServiceCall(
		QString::fromLatin1(kSecretServicePath),
		QString::fromLatin1(kServiceInterface),
		u"SearchItems"_q,
		{ QVariant::fromValue(attributes) });
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.arguments().size() < 2) {
		return std::nullopt;
	}
	auto result = SecretServiceItems();
	result.unlocked = qdbus_cast<QList<QDBusObjectPath>>(
		reply.arguments()[0]);
	result.locked = qdbus_cast<QList<QDBusObjectPath>>(
		reply.arguments()[1]);
	return result;
}

[[nodiscard]] std::optional<QList<QDBusObjectPath>> UnlockSecretServiceItems(
		const QList<QDBusObjectPath> &items) {
	const auto reply = SecretServiceCall(
		QString::fromLatin1(kSecretServicePath),
		QString::fromLatin1(kServiceInterface),
		u"Unlock"_q,
		{ QVariant::fromValue(items) });
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.arguments().size() < 2) {
		return std::nullopt;
	}
	const auto prompt = qdbus_cast<QDBusObjectPath>(
		reply.arguments()[1]).path();
	if (prompt != u"/"_q) {
		return std::nullopt;
	}
	return qdbus_cast<QList<QDBusObjectPath>>(reply.arguments()[0]);
}

[[nodiscard]] std::optional<QByteArray> ReadSecretServiceItem(
		const QString &item) {
	const auto session = OpenSecretServiceSession();
	if (session.isEmpty()) {
		return std::nullopt;
	}
	const auto reply = SecretServiceCall(
		item,
		QString::fromLatin1(kItemInterface),
		u"GetSecret"_q,
		{ QVariant::fromValue(QDBusObjectPath(session)) });
	CloseSecretServiceSession(session);
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.arguments().empty()) {
		return std::nullopt;
	}
	return qdbus_cast<SecretServiceSecret>(
		reply.arguments()[0]).value;
}

[[nodiscard]] QString DefaultSecretServiceCollection() {
	const auto reply = SecretServiceCall(
		QString::fromLatin1(kSecretServicePath),
		QString::fromLatin1(kServiceInterface),
		u"ReadAlias"_q,
		{ u"default"_q });
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.arguments().empty()) {
		return {};
	}
	const auto path = qdbus_cast<QDBusObjectPath>(
		reply.arguments()[0]).path();
	return (path == u"/"_q) ? QString() : path;
}

[[nodiscard]] bool CreateSecretServiceItem(
		const QString &collection,
		const QMap<QString, QString> &attributes,
		const QByteArray &value) {
	auto properties = QVariantMap();
	properties.insert(
		u"org.freedesktop.Secret.Item.Label"_q,
		u"tprivate secret chats"_q);
	properties.insert(
		u"org.freedesktop.Secret.Item.Attributes"_q,
		QVariant::fromValue(attributes));
	const auto session = OpenSecretServiceSession();
	if (session.isEmpty()) {
		return false;
	}
	const auto reply = SecretServiceCall(
		collection,
		QString::fromLatin1(kCollectionInterface),
		u"CreateItem"_q,
		{
			QVariant::fromValue(properties),
			QVariant::fromValue(SecretServiceSecret{
				QDBusObjectPath(session),
				QByteArray(),
				value,
				u"application/octet-stream"_q,
			}),
			false,
		});
	CloseSecretServiceSession(session);
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.arguments().size() < 2) {
		return false;
	}
	const auto item = qdbus_cast<QDBusObjectPath>(
		reply.arguments()[0]).path();
	const auto prompt = qdbus_cast<QDBusObjectPath>(
		reply.arguments()[1]).path();
	return (prompt == u"/"_q)
		&& !item.isEmpty()
		&& (item != u"/"_q);
}

} // namespace

class SecretServiceKeystore final : public SecretChatKeystore {
public:
	bool allowsLocalKey() const override;

	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element,
			bool allowCreate,
			BeforeCreate beforeCreate) override;

	bool confirmsAbsent(const QByteArray &element) override;

	bool remove(const QByteArray &element) override;

};

inline bool SecretServiceKeystore::allowsLocalKey() const {
	const auto reply = SecretServiceCall(
		QString::fromLatin1(kSecretServicePath),
		QString::fromLatin1(kServiceInterface),
		u"ReadAlias"_q,
		{ u"default"_q });
	const auto error = reply.errorName();
	return (error == u"org.freedesktop.DBus.Error.ServiceUnknown"_q)
		|| (KSandbox::isSnap()
			&& error == u"org.freedesktop.DBus.Error.AccessDenied"_q);
}

inline std::optional<QByteArray> SecretServiceKeystore::loadOrCreate(
		const QByteArray &element,
		bool allowCreate,
		BeforeCreate beforeCreate) {
	RegisterSecretServiceTypes();
	if (!QDBusConnection::sessionBus().isConnected()) {
		LOG(
			("SecretChats Error: no D-Bus session bus, "
				"the Secret "
			"Service is unreachable."));
		return std::nullopt;
	}
	const auto attributes = SecretServiceAttributes(element);
	const auto found = SearchSecretServiceItems(attributes);
	if (!found) {
		LOG(
			("SecretChats Error: Secret Service search "
				"failed."));
		return std::nullopt;
	}
	auto items = found->unlocked;
	if (!found->locked.isEmpty()) {
		if (!items.isEmpty()) {
			LOG(
				("SecretChats Error: Secret Service "
					"returned the same "
				"element both unlocked and locked, "
				"secret chats are "
				"locked."));
			return std::nullopt;
		}
		const auto unlocked = UnlockSecretServiceItems(
			found->locked);
		if (!unlocked) {
			LOG(
				("SecretChats Error: Secret Service "
					"cannot unlock the "
				"element without a prompt, secret "
				"chats are locked."));
			return std::nullopt;
		}
		items = *unlocked;
	}
	if (items.size() > 1) {
		LOG(
			("SecretChats Error: Secret Service returned "
				"%1 items for "
			"one element, secret chats are locked."
			).arg(items.size()));
		return std::nullopt;
	} else if (items.size() == 1) {
		const auto value = ReadSecretServiceItem(
			items.front().path());
		if (!value) {
			LOG(
				("SecretChats Error: Secret Service "
					"could not read "
				"the element, secret chats are "
				"locked."));
			return std::nullopt;
		} else if (value->size() != kKeySize) {
			LOG(
				("SecretChats Error: Secret Service "
					"element is %1 bytes "
				"instead of %2, secret chats are "
				"locked."
				).arg(value->size()).arg(kKeySize));
			return std::nullopt;
		}
		return value;
	}
	if (!allowCreate) {
		return std::nullopt;
	}
	const auto collection = DefaultSecretServiceCollection();
	if (collection.isEmpty()) {
		LOG(
			("SecretChats Error: Secret Service has no "
				"default "
			"collection, cannot create the element."));
		return std::nullopt;
	}
	auto fresh = RandomBytes(kKeySize);
	if (beforeCreate && !beforeCreate(fresh)) {
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	if (!CreateSecretServiceItem(collection, attributes, fresh)) {
		LOG(
			("SecretChats Error: Secret Service could "
				"not create the "
			"element."));
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	LOG(
		("SecretChats Info: created the secret chats element "
			"in the "
		"Secret Service."));
	return fresh;
}

inline bool SecretServiceKeystore::confirmsAbsent(const QByteArray &element) {
	RegisterSecretServiceTypes();
	if (!QDBusConnection::sessionBus().isConnected()) {
		return false;
	}
	const auto found = SearchSecretServiceItems(
		SecretServiceAttributes(element));
	return found
		&& found->unlocked.isEmpty()
		&& found->locked.isEmpty();
}

inline bool SecretServiceKeystore::remove(const QByteArray &element) {
	RegisterSecretServiceTypes();
	if (!QDBusConnection::sessionBus().isConnected()) {
		return false;
	}
	const auto found = SearchSecretServiceItems(
		SecretServiceAttributes(element));
	if (!found) {
		return false;
	}
	auto items = found->unlocked;
	auto removed = true;
	if (!found->locked.isEmpty()) {
		const auto unlocked = UnlockSecretServiceItems(
			found->locked);
		if (!unlocked) {
			removed = false;
			LOG(
				("SecretChats Warning: Secret "
					"Service cannot unlock "
					"the element for removal, it stays "
					"in the keyring."));
		} else {
			items += *unlocked;
		}
	}
	for (const auto &item : items) {
		const auto reply = SecretServiceCall(
			item.path(),
			QString::fromLatin1(kItemInterface),
			u"Delete"_q);
		if (reply.type() != QDBusMessage::ReplyMessage
			|| reply.arguments().empty()) {
			removed = false;
			continue;
		}
		const auto prompt = qdbus_cast<QDBusObjectPath>(
			reply.arguments()[0]).path();
		if (prompt != u"/"_q) {
			removed = false;
			LOG(
				("SecretChats Warning: Secret "
					"Service removal of the "
					"element needs a prompt, it stays in "
					"the keyring."));
		}
	}
	return removed;
}

#endif // Q_OS_LINUX && QT_DBUS_LIB

std::unique_ptr<SecretChatKeystore> CreateOsKeystore(
		const QString &basePath) {
#ifdef Q_OS_MAC
	return std::make_unique<KeychainKeystore>(basePath);
#elif defined(Q_OS_WIN)
	return std::make_unique<DpapiKeystore>(basePath);
#elif defined(Q_OS_LINUX) && defined(QT_DBUS_LIB)
	return std::make_unique<SecretServiceKeystore>();
#else
	return nullptr;
#endif
}

[[nodiscard]] bool RemoveSecretChatKeystoreElement(const QString &basePath) {
	const auto keystore = CreateOsKeystore(basePath);
	if (!keystore) {
		return true;
	}
	const auto element = SecretChatKeystoreElement(basePath);
	return keystore->remove(element)
		&& keystore->confirmsAbsent(element);
}

} // namespace Storage::details
