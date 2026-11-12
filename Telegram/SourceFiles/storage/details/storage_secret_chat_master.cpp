/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/details/storage_secret_chat_master.h"

#include "base/assertion.h"
#include "base/debug_log.h"
#include "base/openssl_help.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_master_file.h"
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

using namespace SecretChatMasterFile;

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

[[nodiscard]] QByteArray FileSealKey(
		const QByteArray &key,
		const QByteArray &element) {
	return Derive(key, "tprivate scmk file seal " + element, 32);
}

[[nodiscard]] bool OpensFileSeal(
		const RawMaster &parsed,
		const QByteArray &key,
		const QByteArray &element) {
	if (parsed.version != kVersion || parsed.macData.isEmpty()) {
		return false;
	}
	return EqualBytes(
		parsed.seal,
		HmacSha256(FileSealKey(key, element), parsed.macData));
}

[[nodiscard]] QByteArray LegacyWrapperMacData(
		const QByteArray &element,
		const RawWrapper &wrapper) {
	auto out = QByteArray();
	out.append(kMagic, 4);
	auto version = kLegacyVersion;
	out.append(reinterpret_cast<const char*>(&version), sizeof(version));
	auto type = wrapper.type;
	out.append(reinterpret_cast<const char*>(&type), sizeof(type));
	auto elementSize = qint32(element.size());
	out.append(
		reinterpret_cast<const char*>(&elementSize),
		sizeof(elementSize));
	out.append(element);
	out.append(wrapper.salt);
	out.append(wrapper.iv);
	out.append(wrapper.sealed);
	return out;
}

} // namespace

#ifdef Q_OS_MAC

class KeychainKeystore final : public SecretChatKeystore {
public:
	std::optional<QByteArray> loadOrCreate(
			const QByteArray &element,
			bool allowCreate) override;

	bool confirmsAbsent(const QByteArray &element) override;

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

	bool confirmsAbsent(const QByteArray &element) override;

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
		auto wrapped = file.readAll();
		file.close();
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
	auto fresh = RandomBytes(kKeySize);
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
		return std::nullopt;
	}
	auto wrapped = QByteArray(
		reinterpret_cast<const char*>(out.pbData),
		int(out.cbData));
	LocalFree(out.pbData);
	const auto written = file.open(
			QIODevice::WriteOnly | QIODevice::Truncate)
		&& file.write(wrapped) == wrapped.size()
		&& SyncOpenFileToDisk(file);
	file.close();
	if (!written) {
		LOG(("SecretChats Error: could not write the DPAPI "
			"secret."));
		return std::nullopt;
	}
	return fresh;
}

inline bool DpapiKeystore::confirmsAbsent(const QByteArray &element) {
	(void)element;
	return !QFile::exists(_path);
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

	bool confirmsAbsent(const QByteArray &element) override;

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

QByteArray SecretChatKeystoreElement(const QString &basePath) {
	return "scmk-" + Sha256(basePath.toUtf8()).left(8).toHex();
}

void RemoveSecretChatKeystoreElement(const QString &basePath) {
	const auto keystore = CreateOsKeystore(basePath);
	if (keystore) {
		keystore->remove(SecretChatKeystoreElement(basePath));
	}
}

bool RemoveSecretChatMasterFiles(const QString &basePath) {
	for (const auto mirror : { false, true }) {
		const auto path = MasterFileName(basePath, mirror);
		for (const auto &name : { path, path + u"t"_q }) {
			if (QFile::exists(name) && !QFile::remove(name)) {
				LOG(("SecretChats Error: could not remove a "
					"master key "
					"file."));
				return false;
			}
		}
	}
	return true;
}

SecretChatMasterKey::SecretChatMasterKey(
	const QString &basePath,
	std::unique_ptr<SecretChatKeystore> keystore,
	bool osKeystore)
: _basePath(basePath)
, _keystore(std::move(keystore))
, _osKeystore(osKeystore && _keystore != nullptr) {
	if (!_osKeystore) {
		LOG(
			("SecretChats Info: no OS keystore on this platform, "
				"secret "
			"chats need a local passcode."));
	}
}

SecretChatMasterKey::~SecretChatMasterKey() {
	wipeSecrets();
}

SecretChatMasterKey &SecretChatMasterKey::operator=(
		SecretChatMasterKey &&other) noexcept {
	if (this != &other) {
		wipeSecrets();
		_basePath = std::move(other._basePath);
		_keystore = std::move(other._keystore);
		_osKeystore = other._osKeystore;
		_mode = other._mode;
		_generation = other._generation;
		_key = std::move(other._key);
		_osSecret = std::move(other._osSecret);
		_passcodeSecret = std::move(other._passcodeSecret);
		_wrappers = std::move(other._wrappers);
	}
	return *this;
}

void SecretChatMasterKey::wipeSecrets() {
	SecretChats::WipeAndClear(_key);
	SecretChats::WipeAndClear(_osSecret);
	SecretChats::WipeAndClear(_passcodeSecret);
}

QByteArray SecretChatMasterKey::elementId() const {
	return SecretChatKeystoreElement(_basePath);
}

QByteArray SecretChatMasterKey::wrapKey(
		qint32 type,
		const QByteArray &secret,
		const QByteArray &salt) const {
	const auto info
		= (type == kWrapPasscode)
		? QByteArray(
			"tprivate scmk pass wrap "
				+ elementId()
				+ " "
				+ salt.toHex())
		: QByteArray(
			"tprivate scmk wrap "
				+ elementId()
				+ " "
				+ salt.toHex());
	return Derive(secret, info, 32);
}

QByteArray SecretChatMasterKey::macKey(
		qint32 type,
		const QByteArray &secret,
		const QByteArray &salt) const {
	const auto info
		= (type == kWrapPasscode)
		? QByteArray(
			"tprivate scmk pass wrap mac "
				+ elementId()
				+ " "
				+ salt.toHex())
		: QByteArray(
			"tprivate scmk wrap mac "
				+ elementId()
				+ " "
				+ salt.toHex());
	return Derive(secret, info, 32);
}

QByteArray SecretChatMasterKey::subkey(const QByteArray &identity) const {
	Expects(_mode != SecretChatMasterMode::Locked);

	return Derive(_key, "tprivate scmk subkey " + identity, 64);
}

SecretChatMasterMode SecretChatMasterKey::mode() const {
	return _mode;
}

QByteArray SecretChatMasterKey::wrapperMacData(
		const Wrapper &wrapper) const {
	auto out = QByteArray();
	out.append(kMagic, 4);
	out.append(
		reinterpret_cast<const char*>(&kVersion),
		sizeof(kVersion));
	const auto element = elementId();
	auto elementSize = qint32(element.size());
	out.append(
		reinterpret_cast<const char*>(&elementSize),
		sizeof(elementSize));
	out.append(element);
	const auto type = wrapper.type;
	out.append(reinterpret_cast<const char*>(&type), sizeof(type));
	out.append(wrapper.salt);
	out.append(wrapper.iv);
	out.append(wrapper.sealed);
	return out;
}

SecretChatMasterKey::Wrapper SecretChatMasterKey::sealWrapper(
		qint32 type,
		const QByteArray &secret) const {
	Expects(type == kWrapOsKeystore || type == kWrapPasscode);
	Expects(!_key.isEmpty());

	auto wrapper = Wrapper();
	wrapper.type = type;
	wrapper.salt = RandomBytes(kSaltSize);
	wrapper.iv = RandomBytes(kIvSize);
	const auto wrap = wrapKey(type, secret, wrapper.salt);
	const auto mac = macKey(type, secret, wrapper.salt);
	auto state = CtrState(ConstSpan(wrap), ConstSpan(wrapper.iv));
	wrapper.sealed = _key;
	state.encrypt(bytes::make_detached_span(wrapper.sealed), 0);
	wrapper.tag = HmacSha256(mac, wrapperMacData(wrapper));
	return wrapper;
}

bool SecretChatMasterKey::opensWrapper(
		const Wrapper &wrapper,
		const QByteArray &secret) const {
	const auto mac = macKey(wrapper.type, secret, wrapper.salt);
	const auto expected = HmacSha256(mac, wrapperMacData(wrapper));
	return EqualBytes(wrapper.tag, expected);
}

bool SecretChatMasterKey::writeWrappers(
		const std::vector<Wrapper> &wrappers) {
	Expects(!_key.isEmpty());

	if (wrappers.empty() || wrappers.size() > kMaxWrappers) {
		return false;
	}
	if (wrappers != _wrappers) {
		++_generation;
	}
	const auto element = elementId();
	auto out = QByteArray();
	out.append(kMagic, 4);
	out.append(
		reinterpret_cast<const char*>(
		&kVersion),
		sizeof(kVersion));
	auto elementSize = qint32(element.size());
	out.append(
		reinterpret_cast<const char*>(&elementSize),
		sizeof(elementSize));
	out.append(element);
	const auto count = qint32(wrappers.size());
	out.append(reinterpret_cast<const char*>(&count), sizeof(count));
	out.append(
		reinterpret_cast<const char*>(&_generation),
		sizeof(_generation));
	for (const auto &wrapper : wrappers) {
		out.append(
			reinterpret_cast<const char*>(&wrapper.type),
			sizeof(wrapper.type));
		out.append(wrapper.salt);
		out.append(wrapper.iv);
		out.append(wrapper.sealed);
		out.append(wrapper.tag);
	}
	out.append(HmacSha256(FileSealKey(_key, element), out));
	// Write the mirror first to preserve the newest generation.
	if (!WriteMasterFile(MasterFileName(_basePath, true), out)
		|| !WriteMasterFile(MasterFileName(_basePath, false), out)) {
		return false;
	}
	_wrappers = wrappers;
	return true;
}

bool SecretChatMasterKey::loadOrCreate(
		const QByteArray &passcodeSecret,
		bool allowUnwritten,
		bool dropPasscodeWrappers) {
	const auto element = elementId();
	const auto mainPath = MasterFileName(_basePath, false);
	const auto mirrorPath = MasterFileName(_basePath, true);
	auto missing = false;
	auto parsed = ReadMasterFile(mainPath, missing);
	auto missingMirror = false;
	auto mirror = ReadMasterFile(mirrorPath, missingMirror);
	if (!missing && !parsed && (missingMirror || !mirror)) {
		LOG(
			("SecretChats Error: master key file is damaged, "
				"secret chats "
			"are locked."));
		return false;
	} else if (missing && missingMirror) {
		auto osSecret = std::optional<QByteArray>();
		if (_osKeystore) {
			osSecret = _keystore->loadOrCreate(element, false);
			if (osSecret) {
				LOG(("SecretChats Error: the master key file "
					"is gone while "
					"its OS keystore element remains, "
					"secret chats are "
					"locked."));
				return false;
			}
			osSecret = _keystore->loadOrCreate(element, true);
			if (!osSecret || osSecret->isEmpty()) {
				LOG(
					("SecretChats Warning: OS keystore "
						"failed at creation."));
				osSecret = std::nullopt;
			}
		}
		if ((!osSecret || osSecret->isEmpty())
			&& passcodeSecret.isEmpty()) {
			LOG(
				("SecretChats Error: no OS keystore and no "
					"passcode, "
				"secret chats stay locked."));
			return false;
		}
		_key = RandomBytes(kKeySize);
		auto wrappers = std::vector<Wrapper>();
		if (osSecret && !osSecret->isEmpty()) {
			wrappers.push_back(
				sealWrapper(
				kWrapOsKeystore,
				*osSecret));
		}
		if (!passcodeSecret.isEmpty()) {
			wrappers.push_back(
				sealWrapper(
				kWrapPasscode,
				passcodeSecret));
		}
		if (!writeWrappers(wrappers)) {
			return false;
		}
		_osSecret = osSecret.value_or(QByteArray());
		_passcodeSecret = passcodeSecret;
		_wrappers = std::move(wrappers);
		_mode = (!_osSecret.isEmpty())
			? SecretChatMasterMode::OsKeystore
			: SecretChatMasterMode::Passcode;
		return true;
	}


	const auto legacy = parsed && (parsed->version == kLegacyVersion);

	auto osSecret = std::optional<QByteArray>();
	auto anyOsWrapper = false;
	auto anyPasscodeWrapper = false;
	const RawMaster *const states[] = {
		parsed ? &*parsed : nullptr,
		mirror ? &*mirror : nullptr,
	};
	for (const auto *state : states) {
		if (!state) {
			continue;
		}
		for (const auto &raw : state->wrappers) {
			if (raw.type == kWrapOsKeystore) {
				anyOsWrapper = true;
			} else if (raw.type == kWrapPasscode) {
				anyPasscodeWrapper = true;
			}
		}
	}
	if (anyOsWrapper && _osKeystore) {
		osSecret = _keystore->loadOrCreate(element, false);
		if (!osSecret || osSecret->isEmpty()) {
			LOG(
				("SecretChats Error: OS keystore failed at "
					"unlock, secret "
				"chats may be locked."));
			osSecret = std::nullopt;
		}
	}

	const auto openState
		= [&](const RawMaster &state)
			-> std::optional<QByteArray> {
		for (const auto &raw : state.wrappers) {
			auto secret = QByteArray();
			if (raw.type == kWrapOsKeystore && osSecret) {
				secret = *osSecret;
			} else if (raw.type == kWrapPasscode
				&& !passcodeSecret.isEmpty()) {
				secret = passcodeSecret;
			} else {
				continue;
			}
			auto wrapper = Wrapper{
				.type = raw.type,
				.salt = raw.salt,
				.iv = raw.iv,
				.sealed = raw.sealed,
				.tag = raw.tag,
			};
			const auto valid = (state.version == kLegacyVersion)
				? EqualBytes(
					wrapper.tag,
					HmacSha256(
						macKey(
							kWrapOsKeystore,
							secret,
							wrapper.salt),
						LegacyWrapperMacData(
							state.element,
							raw)))
				: opensWrapper(wrapper, secret);
			if (!valid) {
				continue;
			}
			const auto wrap = wrapKey(
				raw.type,
				secret,
				wrapper.salt);
			auto ctr = CtrState(
				ConstSpan(
				wrap),
				ConstSpan(
				wrapper.iv));
			auto key = wrapper.sealed;
			ctr.decrypt(bytes::make_detached_span(key), 0);
			if (key.size() != kKeySize) {
				continue;
			}
			if (state.version == kVersion
				&& !OpensFileSeal(state, key, element)) {
				LOG(
					("SecretChats Error: master key file "
						"fails its file "
					"seal, secret chats are locked."));
				return std::nullopt;
			}
			return key;
		}
		return std::nullopt;
	};
	const auto mainKey = parsed ? openState(*parsed) : std::nullopt;
	const auto mirrorKey = mirror ? openState(*mirror) : std::nullopt;

	auto fromMirror = false;
	auto healMain = false;
	auto healMirror = false;
	if (mainKey
		&& mirrorKey
		&& mirror->generation > parsed->generation) {
		LOG(
			("SecretChats Warning: the master key file was "
				"rolled back, "
			"restoring its newer sealed mirror."));
		fromMirror = healMain = true;
	} else if (mainKey) {
		if (mirror && mirror->generation > parsed->generation) {
			if (OpensFileSeal(*mirror, *mainKey, element)) {
				LOG(
					("SecretChats Error: a newer "
						"generation of the master "
					"key file needs another secret, "
					"secret chats are "
					"locked."));
			} else {
				LOG(
					("SecretChats Error: a newer "
						"generation of the master "
					"key file fails its seal, secret "
					"chats are locked."));
			}
			return false;
		} else if (!legacy && (missingMirror || !mirror)) {
			LOG(
				("SecretChats Error: the sealed mirror of "
					"the master key "
				"file is missing or damaged, secret chats "
				"are locked."));
			return false;
		}
		healMirror
			= mirror
			&& (!mirrorKey
				|| mirror->generation < parsed->generation);
	} else if (mirrorKey) {
		LOG(
			("SecretChats Warning: the master key file was %1, "
				"restoring "
			"it from its sealed mirror."
			).arg(missing ? u"lost"_q : u"damaged"_q));
		fromMirror = healMain = true;
	} else if (anyOsWrapper
		&& !anyPasscodeWrapper
		&& _osKeystore
		&& _keystore->confirmsAbsent(element)) {
		LOG(("SecretChats Warning: the OS keystore element of the "
			"master "
			"key is gone, recreating the master key."));
		if (!RemoveSecretChatMasterFiles(_basePath)) {
			LOG(("SecretChats Error: could not drop the orphaned "
				"master key "
				"file, secret chats are locked."));
			return false;
		}
		return loadOrCreate(
			passcodeSecret,
			allowUnwritten,
			dropPasscodeWrappers);
	} else {
		LOG(
			("SecretChats Error: master key file failed its seal "
				"(wrong "
			"machine or damaged), secret chats are locked."));
		return false;
	}
	if (healMain) {
		const auto bytes = ReadMasterBytes(mirrorPath);
		if (bytes.isEmpty() || !WriteMasterFile(mainPath, bytes)) {
			LOG(
				("SecretChats Error: could not restore the "
					"master key "
				"file from its mirror, secret chats are "
				"locked."));
			return false;
		}
	}
	if (healMirror) {
		const auto bytes = ReadMasterBytes(mainPath);
		if (bytes.isEmpty() || !WriteMasterFile(mirrorPath, bytes)) {
			if (mirror && !mirrorKey) {
				LOG(
					("SecretChats Error: could not "
						"restore the sealed "
					"mirror of the master key file, "
					"secret chats are "
					"locked."));
				return false;
			}
			LOG(
				("SecretChats Warning: could not refresh the "
					"sealed "
				"mirror of the master key file, it stays "
				"stale."));
		}
	}
	if (fromMirror) {
		parsed = std::move(mirror);
	}
	_key = fromMirror ? *mirrorKey : *mainKey;
	_generation = parsed->generation;

	auto target = std::vector<Wrapper>();
	auto activeOs = false;
	auto keepPasscode = false;
	for (const auto &raw : parsed->wrappers) {
		if (raw.type != kWrapOsKeystore) {
			continue;
		}
		if (parsed->version == kLegacyVersion) {
			if (osSecret && !osSecret->isEmpty()) {
				target.push_back(
					sealWrapper(
					kWrapOsKeystore,
					*osSecret));
				activeOs = true;
			}
		} else {
			auto wrapper = Wrapper{
				.type = raw.type,
				.salt = raw.salt,
				.iv = raw.iv,
				.sealed = raw.sealed,
				.tag = raw.tag,
			};
			if (osSecret
				&& !osSecret->isEmpty()
				&& opensWrapper(wrapper, *osSecret)) {
				activeOs = true;
			}
			target.push_back(std::move(wrapper));
		}
		break;
	}
	if (!passcodeSecret.isEmpty()) {
		for (const auto &raw : parsed->wrappers) {
			if (raw.type != kWrapPasscode) {
				continue;
			}
			auto wrapper = Wrapper{
				.type = raw.type,
				.salt = raw.salt,
				.iv = raw.iv,
				.sealed = raw.sealed,
				.tag = raw.tag,
			};
			if (opensWrapper(wrapper, passcodeSecret)) {
				target.push_back(std::move(wrapper));
				keepPasscode = true;
				break;
			}
		}
		if (!keepPasscode) {
			target.push_back(
				sealWrapper(
				kWrapPasscode,
				passcodeSecret));
			keepPasscode = true;
		}
	} else if (!dropPasscodeWrappers) {
		for (const auto &raw : parsed->wrappers) {
			if (raw.type != kWrapPasscode) {
				continue;
			}
			target.push_back(
				Wrapper{
					.type = raw.type,
					.salt = raw.salt,
					.iv = raw.iv,
					.sealed = raw.sealed,
					.tag = raw.tag,
				});
		}
	}
	if (!activeOs && !keepPasscode) {
		LOG(("SecretChats Error: no strong wrapper is available for "
			"the master key, secret chats are locked."));
		return false;
	}

	auto rewrite = (parsed->version != kVersion)
		|| (target.size() != parsed->wrappers.size());
	if (!rewrite) {
		for (const auto &wrapper : target) {
			const auto found
				= ranges::any_of(
				parsed->wrappers,
				[&](const RawWrapper &raw) {
					return (raw.type == wrapper.type)
						&& (raw.salt == wrapper.salt)
						&& (raw.iv == wrapper.iv)
						&& (raw.sealed
							== wrapper.sealed)
						&& (raw.tag == wrapper.tag);
				});
			if (!found) {
				rewrite = true;
				break;
			}
		}
	}
	if (rewrite && !writeWrappers(target)) {
		if (!allowUnwritten) {
			return false;
		}
		LOG(
			("SecretChats Warning: master key opened, but its "
				"wrapper "
			"cleanup could not be written; it will be retried."));
	}
	_osSecret = osSecret.value_or(QByteArray());
	_passcodeSecret = passcodeSecret;
	_wrappers = std::move(target);
	_mode = activeOs
		? SecretChatMasterMode::OsKeystore
		: SecretChatMasterMode::Passcode;
	return true;
}

bool SecretChatMasterKey::addPasscodeWrapper(
		const QByteArray &passcodeSecret) {
	if (_mode == SecretChatMasterMode::Locked
		|| _key.isEmpty()
		|| passcodeSecret.isEmpty()) {
		return false;
	}
	for (const auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapPasscode
			&& opensWrapper(wrapper, passcodeSecret)) {
			return true;
		}
	}
	auto newest = qint32(0);
	auto found = false;
	for (const auto mirror : { false, true }) {
		auto missing = false;
		const auto parsed = ReadMasterFile(
			MasterFileName(_basePath, mirror),
			missing);
		if (parsed) {
			if (parsed->generation > newest) {
				newest = parsed->generation;
			}
			found = true;
		}
	}
	if (!found) {
		return false;
	}
	const auto cacheIsCurrent = (newest == _generation);
	const auto previous = _generation;
	if (newest > _generation) {
		_generation = newest;
	}
	auto candidate = std::vector<Wrapper>();
	auto keptOs = false;
	auto keptCurrent = false;
	for (auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapOsKeystore) {
			if (!keptOs) {
				candidate.push_back(wrapper);
				keptOs = true;
			}
		} else if (wrapper.type == kWrapPasscode) {
			if (cacheIsCurrent
				&& !keptCurrent
				&& !_passcodeSecret.isEmpty()
				&& opensWrapper(wrapper, _passcodeSecret)) {
				candidate.push_back(wrapper);
				keptCurrent = true;
			}
		}
	}
	candidate.push_back(sealWrapper(kWrapPasscode, passcodeSecret));
	if (candidate.size() > kMaxWrappers
		|| !writeWrappers(candidate)) {
		_generation = previous;
		return false;
	}
	_wrappers = std::move(candidate);
	return true;
}

bool SecretChatMasterKey::addOsKeystoreWrapper() {
	if (_mode == SecretChatMasterMode::Locked || _key.isEmpty()) {
		return false;
	}
	for (const auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapOsKeystore
			&& !_osSecret.isEmpty()
			&& opensWrapper(wrapper, _osSecret)) {
			return true;
		}
	}
	if (!_osKeystore || !_keystore) {
		return false;
	}
	const auto element = elementId();
	auto secret = _keystore->loadOrCreate(element, true);
	if (!secret || secret->isEmpty()) {
		LOG(
			("SecretChats Error: could not create the OS "
				"keystore wrapper."));
		return false;
	}
	auto candidate = std::vector<Wrapper>();
	auto keptCurrent = false;
	for (auto &wrapper : _wrappers) {
		if (wrapper.type == kWrapPasscode
			&& !keptCurrent
			&& !_passcodeSecret.isEmpty()
			&& opensWrapper(wrapper, _passcodeSecret)) {
			candidate.push_back(wrapper);
			keptCurrent = true;
		}
	}
	candidate.push_back(sealWrapper(kWrapOsKeystore, *secret));
	if (candidate.size() > kMaxWrappers
		|| !writeWrappers(candidate)) {
		return false;
	}
	_osSecret = *secret;
	_wrappers = std::move(candidate);
	_mode = SecretChatMasterMode::OsKeystore;
	return true;
}

bool SecretChatMasterKey::dropOsKeystoreWrapper() {
	if (_mode == SecretChatMasterMode::Locked || _key.isEmpty()) {
		return false;
	}
	auto candidate = std::vector<Wrapper>();
	for (const auto &wrapper : _wrappers) {
		if (wrapper.type != kWrapOsKeystore) {
			candidate.push_back(wrapper);
		}
	}
	if (candidate.empty() || !writeWrappers(candidate)) {
		return false;
	}
	SecretChats::WipeAndClear(_osSecret);
	_mode = SecretChatMasterMode::Passcode;
	return true;
}

std::vector<qint32> SecretChatMasterKey::WrapperTypes(
		const QString &basePath) {
	auto missing = false;
	const auto parsed = ReadMasterFile(
		MasterFileName(basePath, false),
		missing);
	if (!parsed) {
		return {};
	}
	auto result = std::vector<qint32>();
	result.reserve(parsed->wrappers.size());
	for (const auto &wrapper : parsed->wrappers) {
		result.push_back(wrapper.type);
	}
	return result;
}

bool SecretChatMasterKey::FileHasPasscodeWrapper(const QString &basePath) {
	auto missing = false;
	const auto parsed = ReadMasterFile(
		MasterFileName(basePath, false),
		missing);
	if (!parsed) {
		// A damaged file may still hold a type-3 record; fail closed.
		return !missing;
	}
	return ranges::any_of(
		parsed->wrappers,
		[](const RawWrapper &wrapper) {
			return wrapper.type == kWrapPasscode;
		});
}

bool SecretChatMasterKey::FileRequiresPasscode(const QString &basePath) {
	auto missing = false;
	const auto parsed = ReadMasterFile(
		MasterFileName(basePath, false),
		missing);
	if (!parsed) {
		return !missing;
	}
	auto hasOs = false;
	auto hasPasscode = false;
	for (const auto &wrapper : parsed->wrappers) {
		hasOs = hasOs || (wrapper.type == kWrapOsKeystore);
		hasPasscode = hasPasscode || (wrapper.type == kWrapPasscode);
	}
	return hasPasscode && !hasOs;
}

} // namespace Storage::details
