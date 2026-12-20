#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

struct tdesktop_sqlite3;
struct tdesktop_sqlite3_stmt;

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
		Account = 8,
		PeerDeletion,
		PendingDeletion = 12,
		Draft,
		PendingDeadline = 14,
		PendingCacheRemoval = 15,
	};
	struct Record {
		qint64 id = 0;
		QByteArray value;
	};
	enum class HeadFilter {
		All,
		Inbox,
		Inbound,
		Outbound,
		InboxTtl,
		OutboxTtl,
		UnfinishedUpload,
		StoredRead,
		RandomId,
	};
	struct SearchPage {
		int total = 0;
		std::vector<qint64> ids;
	};
	struct HeadQuery {
		HeadFilter filter = HeadFilter::All;
		qint64 first = 1;
		qint64 last = std::numeric_limits<qint64>::max();
		qint32 maxDate = std::numeric_limits<qint32>::max();
		quint64 randomId = 0;
		std::span<const quint64> randomIds;
		std::vector<qint64> messageIds;
		int limit = 1024;
		bool newestFirst = false;
		bool orderByDate = false;
	};
	[[nodiscard]] static std::unique_ptr<SecretChatDatabase> Open(
		const QString &path,
		const QByteArray &subkey,
		bool allowCreate,
		bool *unsupportedVersion = nullptr);
	[[nodiscard]] static bool DiscardOrphanWitness(const QString &path);
	~SecretChatDatabase();
	SecretChatDatabase(const SecretChatDatabase &) = delete;
	SecretChatDatabase &operator=(const SecretChatDatabase &) = delete;

	[[nodiscard]] bool retryableError() const;
	[[nodiscard]] bool beginTransaction(bool *retryable = nullptr);
	[[nodiscard]] bool finishTransaction(
		bool success,
		bool *retryable = nullptr);
	[[nodiscard]] bool transaction(
		const std::function<bool()> &operation,
		bool *retryable = nullptr);
	[[nodiscard]] bool put(
		quint64 chat,
		Collection kind,
		qint64 id,
		const QByteArray &value);
	[[nodiscard]] bool erase(quint64 chat, Collection kind, qint64 id);
	[[nodiscard]] bool clear(quint64 chat, Collection kind);
	[[nodiscard]] bool removeChat(quint64 chat);
	[[nodiscard]] std::optional<qint32> nextDeadline(
		quint64 chat,
		qint32 after) const;
	[[nodiscard]] auto expiredMessageIds(
		quint64 chat,
		qint32 now,
		int limit,
		qint32 afterDeadline,
		qint64 afterId) const
	-> std::optional<std::vector<std::pair<qint64, qint32>>>;
	[[nodiscard]] bool indexMessage(
		quint64 chat,
		qint64 id,
		const QString &folded);
	static constexpr auto kDeletionSliceLimit = size_t(256);
	[[nodiscard]] bool eraseHistoryPage(
		quint64 chat,
		std::span<const qint64> ids,
		const std::function<bool(int, const QByteArray &)> &validate);
	[[nodiscard]] bool eraseIndexedMessages(
		quint64 chat,
		std::optional<qint64> id = std::nullopt);
	[[nodiscard]] std::optional<SearchPage> searchMessages(
		quint64 chat,
		const std::shared_ptr<const QString> &query,
		qint64 below,
		int limit,
		qint32 now,
		std::span<const qint64> hidden,
		std::span<const qint64> pendingHidden,
		const void *searchOwner = nullptr);
	void releaseSearch(const void *searchOwner);
	[[nodiscard]] std::optional<QByteArray> get(
		quint64 chat,
		Collection kind,
		qint64 id) const;
	[[nodiscard]] std::optional<std::vector<Record>> list(
		quint64 chat, Collection kind, int limit = -1) const;
	[[nodiscard]] bool visitRecords(
		quint64 chat,
		Collection kind,
		int limit,
		qint64 maxValueSize,
		const std::function<bool(qint64, QByteArray)> &visit) const;
	[[nodiscard]] std::optional<std::vector<Record>> historyHeads(
		quint64 chat, const HeadQuery &query) const;
	[[nodiscard]] std::optional<int> historyHeadCount(
		quint64 chat, const HeadQuery &query) const;
	[[nodiscard]] bool readPayloadPage(
		quint64 chat,
		std::span<const qint64> ids,
		const std::function<void(int, QByteArray, QByteArray)> &consume)
		const;
	[[nodiscard]] std::optional<std::vector<Record>> deferredInbound(
		quint64 chat,
		int limit = -1,
		qint64 afterId = 0) const;
	[[nodiscard]] bool enqueueDeferredInbound(
		quint64 chat, quint64 randomId, const QByteArray &value);
	[[nodiscard]] bool removeDeferredInbound(
		quint64 chat, qint64 row, quint64 randomId);
	[[nodiscard]] bool clearDeferredInbound(quint64 chat);

	[[nodiscard]] std::optional<std::pair<QByteArray,
		QByteArray>> readSession(quint64 chat) const;
	[[nodiscard]] std::optional<std::vector<quint64>> chats() const;

	[[nodiscard]] quint64 payloadRowsRead() const {
		return _payloadRowsRead;
	}
	[[nodiscard]] quint64 headRowsRead() const {
		return _headRowsRead;
	}

	[[nodiscard]] bool visitOutbox(quint64 chat,
		const std::function<bool(qint64, QByteArray, int)> &visit) const;

private:
	explicit SecretChatDatabase(tdesktop_sqlite3 *handle);
	void rollbackTransaction();
	[[nodiscard]] bool write(tdesktop_sqlite3_stmt *statement);
	[[nodiscard]] bool eraseSearchRows(
		quint64 chat,
		std::span<const qint64> ids);
	[[nodiscard]] bool collectSearchMatches(
		quint64 chat, const QString &folded);
	const void *_searchOwner = nullptr;
	std::weak_ptr<const QString> _searchQuery;
	QByteArray _searchGeneration;
	std::vector<qint64> _searchPendingHidden;
	bool _searchHiddenReady = false;
	quint64 _searchChat = 0;
	tdesktop_sqlite3 *const _handle;
	QByteArray _contentKey;
	mutable quint64 _payloadRowsRead = 0;
	mutable quint64 _headRowsRead = 0;
	qint64 _changesBefore = 0;
	bool _inTransaction = false;
	bool _rollback = false;

};

} // namespace Storage::details
