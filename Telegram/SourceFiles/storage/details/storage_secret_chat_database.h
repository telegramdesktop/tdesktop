#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

struct tdesktop_sqlite3;

namespace Storage::details {

class SecretChatDatabase final {
public:
	enum class Collection {
		Session = 1,
		Keys,
		Head,
		Payload,
		RecordKey,
		Outbox,
		Search,
		Account,
		PeerDeletion,
	};
	struct Record {
		qint64 id = 0;
		QByteArray value;
	};
	[[nodiscard]] static std::unique_ptr<SecretChatDatabase> Open(
		const QString &path,
		const QByteArray &subkey,
		bool allowCreate);
	~SecretChatDatabase();
	SecretChatDatabase(const SecretChatDatabase &) = delete;
	SecretChatDatabase &operator=(const SecretChatDatabase &) = delete;

	[[nodiscard]] bool transaction(
		const std::function<bool()> &operation);
	[[nodiscard]] bool put(
		quint64 chat,
		Collection kind,
		qint64 id,
		const QByteArray &value);
	[[nodiscard]] bool erase(quint64 chat, Collection kind, qint64 id);
	[[nodiscard]] bool clear(quint64 chat, Collection kind);
	[[nodiscard]] bool removeChat(quint64 chat);
	[[nodiscard]] std::optional<QByteArray> get(
		quint64 chat,
		Collection kind,
		qint64 id) const;
	[[nodiscard]] std::optional<std::vector<Record>> list(
		quint64 chat,
		Collection kind) const;

	[[nodiscard]] std::optional<std::vector<quint64>> chats() const;

	[[nodiscard]] quint64 payloadRowsRead() const {
		return _payloadRowsRead;
	}

private:
	explicit SecretChatDatabase(tdesktop_sqlite3 *handle);
	tdesktop_sqlite3 *const _handle;
	mutable quint64 _payloadRowsRead = 0;
	bool _inTransaction = false;
	bool _rollback = false;
};

} // namespace Storage::details
