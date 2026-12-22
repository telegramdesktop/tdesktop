/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "base/bytes.h"
#include "base/debug_log.h"
#include "platform/linux/secret_chat_unlock_linux.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_keystore.h"

#include <QtCore/QList>
#include <ksandbox.h>
#include <QtCore/QMap>
#include <QtDBus/QDBusArgument>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusMetaType>
#include <QtDBus/QDBusObjectPath>
#include <QtDBus/QDBusVariant>

namespace Storage::details {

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
		LOG(("SecretChats Error: Secret Service %1 failed: %2 (%3).")
			.arg(method)
			.arg(reply.errorName())
			.arg(reply.errorMessage()));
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
			QVariant::fromValue(QDBusVariant(QVariant(QString()))),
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
		|| reply.signature() != u"aoao"_q) {
		return std::nullopt;
	}
	auto result = SecretServiceItems();
	result.unlocked = qdbus_cast<QList<QDBusObjectPath>>(
		reply.arguments()[0]);
	result.locked = qdbus_cast<QList<QDBusObjectPath>>(reply.arguments()[1]);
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

[[nodiscard]] QDBusMessage ReadDefaultCollection() {
	return SecretServiceCall(
		QString::fromLatin1(kSecretServicePath),
		QString::fromLatin1(kServiceInterface),
		u"ReadAlias"_q,
		{ u"default"_q });
}

[[nodiscard]] QString CollectionPath(const QDBusMessage &reply) {
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.signature() != u"o"_q
		|| reply.arguments().size() != 1) {
		return {};
	}
	return qdbus_cast<QDBusObjectPath>(reply.arguments().front()).path();
}

[[nodiscard]] std::optional<bool> CollectionLocked(const QString &path) {
	const auto reply = SecretServiceCall(
		path,
		u"org.freedesktop.DBus.Properties"_q,
		u"Get"_q,
		{ QString::fromLatin1(kCollectionInterface), u"Locked"_q });
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.signature() != u"v"_q) {
		return std::nullopt;
	}
	const auto value = qdbus_cast<QDBusVariant>(
		reply.arguments().front()).variant();
	if (value.typeId() != QMetaType::Bool) {
		return std::nullopt;
	}
	return value.toBool();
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
			QVariant::fromValue(
				SecretServiceSecret{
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
	bool allowsReset(const QByteArray &element) override;

	bool remove(const QByteArray &element) override;

private:
	struct DefaultCollectionState {
		QString path;
		bool allowsLocalKey = false;
	};

	const DefaultCollectionState &defaultCollection() const;

	mutable std::optional<DefaultCollectionState> _defaultCollection;
	QByteArray _probedElement;
	std::optional<bool> _probedAbsent;

};

inline const SecretServiceKeystore::DefaultCollectionState &
SecretServiceKeystore::defaultCollection() const {
	if (_defaultCollection) {
		return *_defaultCollection;
	}
	RegisterSecretServiceTypes();
	if (!QDBusConnection::sessionBus().isConnected()) {
		_defaultCollection = DefaultCollectionState{
			.allowsLocalKey = true,
		};
		return *_defaultCollection;
	}
	const auto reply = ReadDefaultCollection();
	if (reply.type() == QDBusMessage::ReplyMessage) {
		const auto path = CollectionPath(reply);
		_defaultCollection = DefaultCollectionState{
			.path = path,
			.allowsLocalKey = (path == u"/"_q),
		};
		return *_defaultCollection;
	}
	const auto error = reply.errorName();
	_defaultCollection = DefaultCollectionState{
		.allowsLocalKey =
			(error == u"org.freedesktop.DBus.Error.ServiceUnknown"_q)
			|| (KSandbox::isSnap()
				&& error == u"org.freedesktop.DBus.Error.AccessDenied"_q),
	};
	return *_defaultCollection;
}

inline bool SecretServiceKeystore::allowsLocalKey() const {
	return defaultCollection().allowsLocalKey;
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
		if (silent()) {
			return std::nullopt;
		}
		const auto unlocked = UnlockSecretServiceItems(found->locked);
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
		const auto value = ReadSecretServiceItem(items.front().path());
		if (!value) {
			LOG(
				("SecretChats Error: Secret Service "
					"could not read "
				"the element, secret chats are "
				"locked."));
			return std::nullopt;
		} else if (value->size() != kKeystoreSecretSize) {
			LOG(
				("SecretChats Error: Secret Service "
					"element is %1 bytes "
				"instead of %2, secret chats are "
				"locked."
				).arg(value->size())
					.arg(kKeystoreSecretSize));
			return std::nullopt;
		}
		return value;
	}
	if (!allowCreate) {
		return std::nullopt;
	}
	const auto &collection = defaultCollection().path;
	if (collection.isEmpty() || collection == u"/"_q) {
		LOG(
			("SecretChats Error: Secret Service has no "
				"default "
			"collection, cannot create the element."));
		return std::nullopt;
	}
	if (silent() && CollectionLocked(collection) != false) {
		return std::nullopt;
	}
	auto fresh = GenerateKeystoreSecret();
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
	_probedAbsent.reset();
	LOG(
		("SecretChats Info: created the secret chats element "
			"in the "
		"Secret Service."));
	return fresh;
}

inline bool SecretServiceKeystore::confirmsAbsent(const QByteArray &element) {
	if (_probedAbsent && _probedElement == element) {
		return *_probedAbsent;
	}
	const auto cache = [&](bool value) {
		_probedElement = element;
		_probedAbsent = value;
		return value;
	};
	const auto &state = defaultCollection();
	if (state.allowsLocalKey
		|| state.path.isEmpty()
		|| state.path == u"/"_q) {
		return cache(false);
	}
	const auto found = SearchSecretServiceItems(
		SecretServiceAttributes(element));
	if (!found || !found->unlocked.isEmpty() || !found->locked.isEmpty()) {
		return cache(false);
	}
	return cache(CollectionLocked(state.path) == false);
}

inline bool SecretServiceKeystore::allowsReset(const QByteArray &element) {
	return allowsLocalKey() || confirmsAbsent(element);
}

inline bool SecretServiceKeystore::remove(const QByteArray &element) {
	_probedAbsent.reset();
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
		const auto unlocked = UnlockSecretServiceItems(found->locked);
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

QString SecretChatUnlockPrompt(
		const QString &basePath,
		bool creating) {
	RegisterSecretServiceTypes();
	auto targets = QList<QDBusObjectPath>();
	auto checkCollection = creating;
	for (const auto &element : ReadSecretChatKeystoreElements(basePath)) {
		const auto found = SearchSecretServiceItems(
			SecretServiceAttributes(element));
		if (!found) {
			checkCollection = true;
		} else if (found->unlocked.isEmpty()) {
			targets += found->locked;
			checkCollection |= found->locked.isEmpty();
		}
	}
	if (targets.isEmpty() && checkCollection) {
		const auto collection = CollectionPath(ReadDefaultCollection());
		if (!collection.isEmpty()
			&& collection != u"/"_q
			&& (creating || CollectionLocked(collection) != false)) {
			targets.push_back(QDBusObjectPath(collection));
		}
	}
	if (targets.isEmpty()) {
		return {};
	}
	const auto reply = SecretServiceCall(
		QString::fromLatin1(kSecretServicePath),
		QString::fromLatin1(kServiceInterface),
		u"Unlock"_q,
		{ QVariant::fromValue(targets) });
	if (reply.type() != QDBusMessage::ReplyMessage
		|| reply.signature() != u"aoo"_q) {
		return {};
	}
	const auto path = qdbus_cast<QDBusObjectPath>(
		reply.arguments()[1]).path();
	if (path.isEmpty() || path == u"/"_q) {
		return {};
	}
	return path;
}

std::unique_ptr<SecretChatKeystore> CreateOsKeystore(
		const QString &) {
	return std::make_unique<SecretServiceKeystore>();
}

std::unique_ptr<SecretChatKeystore> CreateAccountKeystore(
		const QString &basePath) {
	return CreateOsKeystore(basePath);
}

} // namespace Storage::details
