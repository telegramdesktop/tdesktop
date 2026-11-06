/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_master.h"

#include "base/assertion.h"
#include "base/openssl_help.h"
#include "logs.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/storage_encryption.h"

#include <QtCore/QFile>

#ifdef Q_OS_MAC
#include <Security/Security.h>
#endif // Q_OS_MAC

#ifdef Q_OS_WIN
#include <wincrypt.h>
#include <windows.h>
#endif // Q_OS_WIN

#if defined(Q_OS_LINUX) && defined(QT_DBUS_LIB)
#include <QtCore/QList>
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

constexpr auto kMagic = "TSCM";
constexpr auto kVersion = qint32(1);
constexpr auto kWrapOsKeystore = qint32(1);
constexpr auto kWrapFallback = qint32(2);
constexpr auto kKeySize = int64(32);
constexpr auto kSaltSize = int64(32);
constexpr auto kIvSize = int64(16);
constexpr auto kTagSize = int64(32);
constexpr auto kMaxMasterFileSize = int64(1024) * 1024;

[[nodiscard]] bytes::const_span ConstSpan(const QByteArray &value) {
	return bytes::const_span(
		reinterpret_cast<const bytes::type*>(value.constData()),
		value.size());
}

[[nodiscard]] QByteArray Sha256(const QByteArray &data) {
	const auto hash = openssl::Sha256(ConstSpan(data));
	return QByteArray(
		reinterpret_cast<const char*>(hash.data()),
		hash.size());
}

[[nodiscard]] QByteArray HmacSha256(
		const QByteArray &key,
		const QByteArray &data) {
	const auto mac = openssl::HmacSha256(ConstSpan(key), ConstSpan(data));
	return QByteArray(
		reinterpret_cast<const char*>(mac.data()),
		mac.size());
}

[[nodiscard]] QByteArray Derive(
		const QByteArray &secret,
		const QByteArray &info,
		int size) {
	auto result = QByteArray();
	result.reserve(size * 2);
	auto block = QByteArray();
	auto counter = char(1);
	while (result.size() < size) {
		auto data = block;
		data.append(info);
		data += counter;
		block = HmacSha256(secret, data);
		result.append(block);
		++counter;
	}
	return result.left(size);
}

[[nodiscard]] QByteArray RandomBytes(int64 size) {
	auto random = bytes::vector(size);
	bytes::set_random(random);
	return QByteArray(
		reinterpret_cast<const char*>(random.data()),
		size);
}

} // namespace

#ifdef Q_OS_MAC

class KeychainKeystore final : public SecretChatKeystore {
public:
	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element,
			bool allowCreate) override;

	void remove(const QByteArray &element) override;
};

inline std::optional<QByteArray> KeychainKeystore::loadOrCreate(
		const QByteArray &element,
		bool allowCreate) {
	const auto service = QByteArray("tprivate scmk");
	UInt32 length = 0;
	auto data = (void*)nullptr;
	const auto find = SecKeychainFindGenericPassword(
		nullptr,
		UInt32(service.size()),
		service.constData(),
		UInt32(element.size()),
		element.constData(),
		&length,
		&data,
		nullptr);
	if (find == errSecSuccess) {
		auto result = QByteArray(
			static_cast<const char*>(data),
			int(length));
		SecKeychainItemFreeContent(nullptr, data);
		return result;
	} else if (find != errSecItemNotFound) {
		LOG(("SecretChats Error: keychain find failed (%1)."
			).arg(int(find)));
		return std::nullopt;
	} else if (!allowCreate) {
		return std::nullopt;
	}
	const auto fresh = RandomBytes(kKeySize);
	const auto add = SecKeychainAddGenericPassword(
		nullptr,
		UInt32(service.size()),
		service.constData(),
		UInt32(element.size()),
		element.constData(),
		UInt32(fresh.size()),
		fresh.constData(),
		nullptr);
	if (add != errSecSuccess) {
		LOG(("SecretChats Error: keychain add failed (%1)."
			).arg(int(add)));
		return std::nullopt;
	}
	return fresh;
}

inline void KeychainKeystore::remove(const QByteArray &element) {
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
		if (status != errSecSuccess) {
			LOG(
				("SecretChats Error: keychain delete "
					"failed (%1)."
				).arg(int(status)));
		}
		CFRelease(item);
	} else if (find != errSecItemNotFound) {
		LOG(("SecretChats Error: keychain delete failed (%1)."
			).arg(int(find)));
	}
}

#endif // Q_OS_MAC

#ifdef Q_OS_WIN

class DpapiKeystore final : public SecretChatKeystore {
public:
	explicit DpapiKeystore(const QString &path);

	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element,
			bool allowCreate) override;

	void remove(const QByteArray &element) override;

private:
	QString _path;
};

inline DpapiKeystore::DpapiKeystore(const QString &path)
: _path(path + u"keysecret_scmk"_q) {
}

inline std::optional<QByteArray> DpapiKeystore::loadOrCreate(
		const QByteArray &element,
		bool allowCreate) {
	auto file = QFile(_path);
	if (file.exists()) {
		if (!file.open(QIODevice::ReadOnly)) {
			LOG(("SecretChats Error: could not read the "
				"DPAPI secret."
				).arg(_path));
			return std::nullopt;
		}
		const auto wrapped = file.readAll();
		file.close();
		const auto in = DATA_BLOB{
			DWORD(wrapped.size()),
			reinterpret_cast<BYTE*>(wrapped.data()),
		};
		auto out = DATA_BLOB{};
		if (!CryptUnprotectData(
				&in,
				nullptr,
				nullptr,
				nullptr,
				nullptr,
				CRYPTPROTECT_UI_FORBIDDEN,
				&out)) {
			LOG(("SecretChats Error: DPAPI unprotect "
				"failed."));
			return std::nullopt;
		}
		auto result = QByteArray(
			reinterpret_cast<const char*>(out.pbData),
			int(out.cbData));
		LocalFree(out.pbData);
		return result;
	} else if (!allowCreate) {
		return std::nullopt;
	}
	const auto fresh = RandomBytes(kKeySize);
	const auto in = DATA_BLOB{
		DWORD(fresh.size()),
		reinterpret_cast<BYTE*>(fresh.data()),
	};
	auto out = DATA_BLOB{};
	if (!CryptProtectData(
			&in,
			L"tprivate scmk",
			nullptr,
			nullptr,
			nullptr,
			CRYPTPROTECT_UI_FORBIDDEN,
			&out)) {
		LOG(("SecretChats Error: DPAPI protect failed."));
		return std::nullopt;
	}
	const auto wrapped = QByteArray(
		reinterpret_cast<const char*>(out.pbData),
		int(out.cbData));
	LocalFree(out.pbData);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)
		|| file.write(wrapped) != wrapped.size()) {
		LOG(("SecretChats Error: could not write the DPAPI "
			"secret."));
		return std::nullopt;
	}
	return fresh;
}

inline void DpapiKeystore::remove(const QByteArray &element) {
	(void)element;
	if (QFile::exists(_path) && !QFile::remove(_path)) {
		LOG(
			("SecretChats Error: could not remove the "
				"DPAPI secret."));
	}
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
	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element,
			bool allowCreate) override;

	void remove(const QByteArray &element) override;
};

inline std::optional<QByteArray> SecretServiceKeystore::loadOrCreate(
		const QByteArray &element,
		bool allowCreate) {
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
	const auto fresh = RandomBytes(kKeySize);
	if (!CreateSecretServiceItem(collection, attributes, fresh)) {
		LOG(
			("SecretChats Error: Secret Service could "
				"not create the "
			"element."));
		return std::nullopt;
	}
	LOG(
		("SecretChats Info: created the secret chats element "
			"in the "
		"Secret Service."));
	return fresh;
}

inline void SecretServiceKeystore::remove(const QByteArray &element) {
	RegisterSecretServiceTypes();
	if (!QDBusConnection::sessionBus().isConnected()) {
		return;
	}
	const auto found = SearchSecretServiceItems(
		SecretServiceAttributes(element));
	if (!found) {
		return;
	}
	auto items = found->unlocked;
	if (!found->locked.isEmpty()) {
		const auto unlocked = UnlockSecretServiceItems(
			found->locked);
		if (!unlocked) {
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
			continue;
		}
		const auto prompt = qdbus_cast<QDBusObjectPath>(
			reply.arguments()[0]).path();
		if (prompt != u"/"_q) {
			LOG(
				("SecretChats Warning: Secret "
					"Service removal of the "
				"element needs a prompt, it stays in "
				"the keyring."));
		}
	}
}

#endif // Q_OS_LINUX && QT_DBUS_LIB

class FallbackKeystore final : public SecretChatKeystore {
public:
	explicit FallbackKeystore(const QString &basePath);

	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element,
			bool allowCreate) override;

	void remove(const QByteArray &) override;

private:
	QByteArray _prefix;
};

inline FallbackKeystore::FallbackKeystore(const QString &basePath)
: _prefix("tprivate scmk fallback " + basePath.toUtf8()) {
}

inline std::optional<QByteArray> FallbackKeystore::loadOrCreate(
		const QByteArray &element,
		bool allowCreate) {
	return Sha256(_prefix + element);
}

inline void FallbackKeystore::remove(const QByteArray &) {
	// The fallback secret is derived, nothing is stored to remove.
}

std::unique_ptr<SecretChatKeystore> CreateOsKeystore(
		const QString &basePath) {
#ifdef Q_OS_MAC
	return std::make_unique<KeychainKeystore>();
#elif defined(Q_OS_WIN)
	return std::make_unique<DpapiKeystore>(basePath);
#elif defined(Q_OS_LINUX) && defined(QT_DBUS_LIB)
	return std::make_unique<SecretServiceKeystore>();
#else
	return nullptr;
#endif
}

std::unique_ptr<SecretChatKeystore> CreateFallbackKeystore(
		const QString &basePath) {
	return std::make_unique<FallbackKeystore>(basePath);
}

QByteArray SecretChatKeystoreElement(const QString &basePath) {
	return "scmk-" + Sha256(basePath.toUtf8()).left(8).toHex();
}

void RemoveSecretChatKeystoreElement(const QString &basePath) {
	const auto keystore = CreateOsKeystore(basePath);
	if (keystore) {
		keystore->remove(SecretChatKeystoreElement(basePath));
	}
}

SecretChatMasterKey::SecretChatMasterKey(
	const QString &basePath,
	std::unique_ptr<SecretChatKeystore> keystore,
	bool osKeystore)
: _basePath(basePath)
, _keystore(std::move(keystore))
, _osKeystore(osKeystore) {
	if (!_keystore) {
		_keystore = CreateFallbackKeystore(_basePath);
		_osKeystore = false;
		LOG(("SecretChats Warning: no OS keystore on this platform, "
			"secret chats use the file fallback (protection "
			"degraded)."));
	}
}

QByteArray SecretChatMasterKey::elementId() const {
	return SecretChatKeystoreElement(_basePath);
}

QByteArray SecretChatMasterKey::wrapKey(
		const QByteArray &secret,
		const QByteArray &salt) const {
	return Derive(
		secret,
		"tprivate scmk wrap " + elementId() + " " + salt.toHex(),
		32);
}

QByteArray SecretChatMasterKey::macKey(
		const QByteArray &secret,
		const QByteArray &salt) const {
	return Derive(
		secret,
		"tprivate scmk wrap mac " + elementId() + " " + salt.toHex(),
		32);
}

QByteArray SecretChatMasterKey::subkey(const QByteArray &identity) const {
	Expects(_mode != SecretChatMasterMode::Locked);

	return Derive(_key, "tprivate scmk subkey " + identity, 64);
}

SecretChatMasterMode SecretChatMasterKey::mode() const {
	return _mode;
}

bool SecretChatMasterKey::writeWrapped(
		const QByteArray &keystoreSecret,
		bool osKeystore) {
	const auto target = _basePath + u"scmk"_q;
	const auto temp = target + u"t"_q;
	const auto salt = RandomBytes(kSaltSize);
	const auto iv = RandomBytes(kIvSize);
	const auto wrap = wrapKey(keystoreSecret, salt);
	const auto mac = macKey(keystoreSecret, salt);
	auto state = CtrState(ConstSpan(wrap), ConstSpan(iv));
	auto sealed = _key;
	state.encrypt(bytes::make_detached_span(sealed), 0);

	auto out = QByteArray();
	out.append(kMagic, 4);
	out.append(
		reinterpret_cast<const char*>(&kVersion),
		sizeof(kVersion));
	const auto wrapType = osKeystore ? kWrapOsKeystore : kWrapFallback;
	out.append(
		reinterpret_cast<const char*>(&wrapType),
		sizeof(wrapType));
	const auto element = elementId();
	auto elementSize = qint32(element.size());
	out.append(
		reinterpret_cast<const char*>(&elementSize),
		sizeof(elementSize));
	out.append(element);
	out.append(salt);
	out.append(iv);
	out.append(sealed);
	const auto tag = HmacSha256(mac, out);
	out.append(tag);
	{
		auto file = QFile(temp);
		if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
			LOG(("SecretChats Error: could not open the master "
				"key file."));
			return false;
		}
		const auto written = (file.write(out) == out.size())
			&& SyncOpenFileToDisk(file);
		file.close();
		if (!written || file.error() != QFileDevice::NoError) {
			QFile::remove(temp);
			LOG(("SecretChats Error: could not write the master "
				"key file."));
			return false;
		}
	}
	if (!ReplaceFileAtomic(temp, target)) {
		QFile::remove(temp);
		LOG(("SecretChats Error: could not swap the master key "
			"file."));
		return false;
	}
	if (!SyncDirectoryToDisk(target)) {
		LOG(("SecretChats Error: could not sync the directory of the "
			"master key file."));
		return false;
	}
	return true;
}

bool SecretChatMasterKey::loadOrCreate() {
	const auto target = _basePath + u"scmk"_q;
	const auto element = elementId();
	auto file = QFile(target);
	auto data = QByteArray();
	const auto existed = file.exists();
	if (existed) {
		if (!file.open(QIODevice::ReadOnly)) {
			LOG(("SecretChats Error: could not read the master "
				"key file, "
				"secret chats are locked."));
			return false;
		}
		data = file.readAll();
		file.close();
		if (data.size() > kMaxMasterFileSize) {
			LOG(("SecretChats Error: master key file is too big, "
				"secret "
				"chats are locked."));
			return false;
		}
	}
	if (!existed || data.isEmpty()) {
		auto keystoreSecret = _keystore->loadOrCreate(element, true);
		auto osKeystore = _osKeystore;
		if (!keystoreSecret) {
			LOG(("SecretChats Warning: OS keystore failed at "
				"creation, "
				"secret chats use the file fallback "
				"(degraded)."));
			_keystore = CreateFallbackKeystore(_basePath);
			_osKeystore = false;
			osKeystore = false;
			keystoreSecret = _keystore->loadOrCreate(
				element,
				true);
		}
		if (!keystoreSecret || keystoreSecret->isEmpty()) {
			return false;
		}
		_key = RandomBytes(kKeySize);
		if (!writeWrapped(*keystoreSecret, osKeystore)) {
			return false;
		}
		_mode = osKeystore
			? SecretChatMasterMode::OsKeystore
			: SecretChatMasterMode::FileFallback;
		return true;
	}
	if (data.size() < 12
		|| memcmp(data.constData(), kMagic, 4) != 0) {
		LOG(("SecretChats Error: master key file is damaged, secret "
			"chats "
			"are locked."));
		return false;
	}
	auto version = qint32();
	memcpy(&version, data.constData() + 4, sizeof(version));
	auto wrapType = qint32();
	memcpy(&wrapType, data.constData() + 8, sizeof(wrapType));
	if (version != kVersion
		|| (wrapType != kWrapOsKeystore
			&& wrapType != kWrapFallback)) {
		LOG(("SecretChats Error: unknown master key file (%1/%2), "
			"secret "
			"chats are locked.").arg(version).arg(wrapType));
		return false;
	}
	auto elementSize = qint32();
	memcpy(&elementSize, data.constData() + 12, sizeof(elementSize));
	if (elementSize <= 0
		|| data.size()
			< 16
				+ elementSize
				+ kSaltSize
				+ kIvSize
				+ kKeySize
				+ kTagSize) {
		LOG(("SecretChats Error: master key file is truncated, "
			"secret "
			"chats are locked."));
		return false;
	}
	auto offset = 16 + elementSize;
	const auto salt = data.mid(offset, kSaltSize);
	offset += kSaltSize;
	const auto iv = data.mid(offset, kIvSize);
	offset += kIvSize;
	const auto sealed = data.mid(offset, kKeySize);
	offset += kKeySize;
	const auto tag = data.mid(offset, kTagSize);

	const auto fallback = (wrapType == kWrapFallback);
	auto keystoreSecret = fallback
		? CreateFallbackKeystore(_basePath)->loadOrCreate(element)
		: _keystore->loadOrCreate(element, false);
	if (!keystoreSecret || keystoreSecret->isEmpty()) {
		LOG(("SecretChats Error: keystore failed at unlock, secret "
			"chats "
			"are locked."));
		return false;
	}
	const auto mac = macKey(*keystoreSecret, salt);
	const auto expected = HmacSha256(
		mac,
		data.left(offset));
	if (!EqualBytes(tag, expected)) {
		LOG(("SecretChats Error: master key file failed its seal "
			"(wrong "
			"machine or damaged), secret chats are locked."));
		return false;
	}
	const auto wrap = wrapKey(*keystoreSecret, salt);
	auto state = CtrState(ConstSpan(wrap), ConstSpan(iv));
	auto key = sealed;
	state.decrypt(bytes::make_detached_span(key), 0);
	_key = key;
	if (!fallback) {
		_mode = SecretChatMasterMode::OsKeystore;
	} else {
		_mode = SecretChatMasterMode::FileFallback;
	}
	return true;
}

} // namespace Storage::details
