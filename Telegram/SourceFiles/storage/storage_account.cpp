/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_account.h"

#include "base/bytes.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_location.h"
#include "core/version.h"
#include "data/components/recent_inline_bots.h"
#include "data/components/recent_money_recipients.h"
#include "data/components/recent_peers.h"
#include "data/components/top_peers.h"
#include "data/stickers/data_stickers.h"
#include "data/data_document.h"
#include "data/data_drafts.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "export/export_settings.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mtproto/mtp_instance.h"
#include "mtproto/mtproto_config.h"
#include "secret_chats/secret_chats_encryption.h"
#include "secret_chats/secret_chats_search.h"
#include "secret_chats/secret_chats_store.h"
#include "settings/settings_recent_searches.h"
#include "settings.h"
#include "storage/cache/storage_cache_types.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/details/storage_secret_chat_keys.h"
#include "storage/details/storage_secret_chat_keystore.h"
#include "storage/details/storage_secret_chat_log.h"
#include "storage/details/storage_secret_chat_master.h"
#include "storage/details/storage_secret_chat_shred.h"
#include "storage/details/storage_settings_scheme.h"
#include "storage/localstorage.h"
#include "storage/serialize_common.h"
#include "storage/serialize_document.h"
#include "storage/serialize_draft_replies.h"
#include "storage/serialize_peer.h"
#include "storage/storage_account_voice_drafts.h"
#include "storage/storage_clear_legacy.h"
#include "storage/storage_domain.h"
#include "storage/storage_encryption.h"
#include "test/test_session_end.h"
#include "webview/webview_interface.h"
#include "window/themes/window_theme.h"

#include <QtCore/QTemporaryDir>

namespace Storage {
namespace {

using namespace details;
using Database = Cache::Database;

constexpr auto kDelayedWriteTimeout = crl::time(1000);
constexpr auto kWriteSearchSuggestionsDelay = 5 * crl::time(1000);
constexpr auto kMaxSavedPlaybackPositions = 256;


[[nodiscard]] std::unique_ptr<SecretChatKeystore> CreateAccountKeystore(
		const QString &basePath) {
#ifdef Q_OS_WIN
	if (cPortable()) {
		return nullptr;
	}
#endif // Q_OS_WIN
	return CreateOsKeystore(basePath);
}
constexpr auto kStickersSerializeVersion = 4;

constexpr auto kSinglePeerTypeUserOld = qint32(1);
constexpr auto kSinglePeerTypeChatOld = qint32(2);
constexpr auto kSinglePeerTypeChannelOld = qint32(3);
constexpr auto kSinglePeerTypeUser = qint32(8 + 1);
constexpr auto kSinglePeerTypeChat = qint32(8 + 2);
constexpr auto kSinglePeerTypeChannel = qint32(8 + 3);
constexpr auto kSinglePeerTypeSelf = qint32(4);
constexpr auto kSinglePeerTypeEmpty = qint32(0);
constexpr auto kMultiDraftTagOld = quint64(0xFFFF'FFFF'FFFF'FF01ULL);
constexpr auto kMultiDraftCursorsTagOld = quint64(0xFFFF'FFFF'FFFF'FF02ULL);
constexpr auto kMultiDraftTag = quint64(0xFFFF'FFFF'FFFF'FF03ULL);
constexpr auto kMultiDraftCursorsTag = quint64(0xFFFF'FFFF'FFFF'FF04ULL);
constexpr auto kRichDraftsTag = quint64(0xFFFF'FFFF'FFFF'FF05ULL);
constexpr auto kDraftsTag2 = quint64(0xFFFF'FFFF'FFFF'FF06ULL);
constexpr auto kWalletEngineFormatVersion = quint32(1);

enum { // Local Storage Keys
	lskUserMap = 0x00,
	lskDraft = 0x01, // data: PeerId peer
	lskDraftPosition = 0x02, // data: PeerId peer
	lskLegacyImages = 0x03, // legacy
	lskLocations = 0x04, // no data
	lskLegacyStickerImages = 0x05, // legacy
	lskLegacyAudios = 0x06, // legacy
	lskRecentStickersOld = 0x07, // no data
	lskBackgroundOldOld = 0x08, // no data
	lskUserSettings = 0x09, // no data
	lskRecentHashtagsAndBots = 0x0a, // no data
	lskStickersOld = 0x0b, // no data
	lskSavedPeersOld = 0x0c, // no data
	lskReportSpamStatusesOld = 0x0d, // no data
	lskSavedGifsOld = 0x0e, // no data
	lskSavedGifs = 0x0f, // no data
	lskStickersKeys = 0x10, // no data
	lskTrustedPeers = 0x11, // no data
	lskFavedStickers = 0x12, // no data
	lskExportSettings = 0x13, // no data
	lskBackgroundOld = 0x14, // no data
	lskSelfSerialized = 0x15, // serialized self
	lskMasksKeys = 0x16, // no data
	lskCustomEmojiKeys = 0x17, // no data
	lskSearchSuggestions = 0x18, // no data
	lskWebviewTokens = 0x19, // data: QByteArray bots, QByteArray other
	lskRoundPlaceholder = 0x1a, // no data
	lskInlineBotsDownloads = 0x1b, // no data
	lskMediaLastPlaybackPositions = 0x1c, // no data
	lskBotStorages = 0x1d, // data: PeerId botId
	lskPrefs = 0x1e, // no data
	lskSecretChats = 0x1f, // data: quint64 index key
	lskWalletEngineKey = 0x20, // no data, legacy single-file storage
	lskWalletEngineStorages = 0x21, // data: QString key
};

constexpr auto kSecretChatsIndexVersion = qint32(8);
constexpr auto kSecretChatsIndexVersionWithMediaCache = qint32(7);

[[nodiscard]] QString SecretChatMediaCacheFolder() {
	return u"media_"_q;
}

auto EmptyMessageDraftSources()
-> const base::flat_map<Data::DraftKey, MessageDraftSource> & {
	static const auto result = base::flat_map<
		Data::DraftKey,
		MessageDraftSource>();
	return result;
}

void SweepSecretMediaCaches(
		const QString &base,
		const base::flat_set<FileKey> &alive) {
	auto good = base::flat_set<QString>();
	good.reserve(alive.size());
	for (const auto key : alive) {
		good.emplace(SecretChatMediaCacheFolder() + ToFilePart(key));
	}
	const auto entries = QDir(base).entryInfoList(
		QDir::Dirs | QDir::NoDotAndDotDot);
	for (const auto &entry : entries) {
		const auto name = entry.fileName();
		if (name.startsWith(SecretChatMediaCacheFolder())
			&& !good.contains(name)) {
			QDir(entry.absoluteFilePath()).removeRecursively();
		}
	}
}

void RemoveSecretChatLogFiles(const QString &base) {
	for (const auto suffix : {
		"",
		"c",
		"a",
		"at",
		"j",
		"jt",
		"i",
		"it"
	}) {
		QFile::remove(base + suffix);
	}
	QFile::remove(base + u".corrupt"_q);
}

[[nodiscard]] FileKey ComputeDataNameKey(const QString &dataName) {
	// We dropped old test authorizations when migrated to multi auth.
	//const auto testAddition = (cTestMode() ? u":/test/"_q : QString());
	const auto testAddition = QString();
	const auto dataNameUtf8 = (dataName + testAddition).toUtf8();
	FileKey dataNameHash[2] = { 0 };
	hashMd5(dataNameUtf8.constData(), dataNameUtf8.size(), dataNameHash);
	return dataNameHash[0];
}

[[nodiscard]] QString BaseGlobalPath() {
	return cWorkingDir() + u"tdata/"_q;
}

[[nodiscard]] QString ComputeDatabasePath(const QString &dataName) {
	return BaseGlobalPath()
		+ "user_" + dataName
		// We dropped old test authorizations when migrated to multi auth.
		//+ (cTestMode() ? "[test]" : "")
		+ '/';
}

[[nodiscard]] QString LegacyTempDirectory() {
	return cWorkingDir() + u"tdata/tdld/"_q;
}

[[nodiscard]] std::pair<quint64, quint64> SerializeSuggest(
		SuggestOptions options) {
	return {
		((quint64(options.exists) << 63)
			| (quint64(quint32(options.date)))),
		((quint64(options.ton) << 63)
			| (quint64(options.priceWhole) << 32)
			| (quint64(options.priceNano))),
	};
}

[[nodiscard]] SuggestOptions DeserializeSuggest(
		std::pair<quint64, quint64> suggest) {
	const auto exists = (suggest.first >> 63) ? 1 : 0;
	const auto date = TimeId(uint32(suggest.first & 0xFFFF'FFFFULL));
	const auto ton = (suggest.second >> 63) ? 1 : 0;
	const auto priceWhole = uint32((suggest.second >> 32) & 0x7FFF'FFFFULL);
	const auto priceNano = uint32(suggest.second & 0xFFFF'FFFFULL);
	return {
		.exists = uint32(exists),
		.priceWhole = priceWhole,
		.priceNano = priceNano,
		.ton = uint32(ton),
		.date = date,
	};
}

} // namespace

Account::Account(not_null<Main::Account*> owner, const QString &dataName)
: _owner(owner)
, _dataName(dataName)
, _dataNameKey(ComputeDataNameKey(dataName))
, _basePath(BaseGlobalPath() + ToFilePart(_dataNameKey) + QChar('/'))
, _tempPath(BaseGlobalPath() + "temp_" + _dataName + QChar('/'))
, _databasePath(ComputeDatabasePath(dataName))
, _cacheTotalSizeLimit(Database::Settings().totalSizeLimit)
, _cacheBigFileTotalSizeLimit(Database::Settings().totalSizeLimit)
, _cacheTotalTimeLimit(Database::Settings().totalTimeLimit)
, _cacheBigFileTotalTimeLimit(Database::Settings().totalTimeLimit)
, _writeMapTimer([=] { writeMap(); })
, _writePrefsTimer([=] { writePrefs(); })
, _writeLocationsTimer([=] { writeLocations(); })
, _writeSearchSuggestionsTimer([=] { writeSearchSuggestions(); }) {
}

Account::~Account() {
	Expects(!_writeSearchSuggestionsTimer.isActive());

	if (_localKey) {
		if (_prefsChanged) {
			writePrefs();
		}
		if (_mapChanged) {
			writeMap();
		}
	}
}

QString Account::tempDirectory() const {
	return _tempPath;
}

QString Account::supportModePath() const {
	return _databasePath + u"support"_q;
}

StartResult Account::legacyStart(const QByteArray &passcode) {
	const auto result = readMapWith(MTP::AuthKeyPtr(), passcode);
	if (result == ReadMapResult::Failed) {
		Assert(_localKey == nullptr);
	} else if (result == ReadMapResult::IncorrectPasscode) {
		return StartResult::IncorrectPasscodeLegacy;
	}
	clearLegacyFiles();
	return StartResult::Success;
}

std::unique_ptr<MTP::Config> Account::start(MTP::AuthKeyPtr localKey) {
	Expects(localKey != nullptr);

	_localKey = std::move(localKey);
	readMapWith(_localKey);
	clearLegacyFiles();
	return readMtpConfig();
}

void Account::startAdded(MTP::AuthKeyPtr localKey) {
	Expects(localKey != nullptr);

	_localKey = std::move(localKey);
	clearLegacyFiles();
}

void Account::clearLegacyFiles() {
	if (_secretChatsIndexUnreadable) {
		LOG(("SecretChats Error: skipping the legacy files cleanup: "
			"the "
			"index of secret chats could not be read."));
		return;
	}
	const auto weak = base::make_weak(_owner);
	ClearLegacyFiles(_basePath, [weak, this](
			FnMut<void(base::flat_set<QString>&&)> then) {
		crl::on_main(weak, [this, then = std::move(then)]() mutable {
			then(collectGoodNames());
		});
	});
}

base::flat_set<QString> Account::collectGoodNames() const {
	const auto keys = {
		_prefsKey,
		_locationsKey,
		_settingsKey,
		_installedStickersKey,
		_featuredStickersKey,
		_recentStickersKey,
		_favedStickersKey,
		_archivedStickersKey,
		_recentStickersKeyOld,
		_savedGifsKey,
		_legacyBackgroundKeyNight,
		_legacyBackgroundKeyDay,
		_recentHashtagsAndBotsKey,
		_exportSettingsKey,
		_trustedPeersKey,
		_installedMasksKey,
		_recentMasksKey,
		_archivedMasksKey,
		_installedCustomEmojiKey,
		_featuredCustomEmojiKey,
		_archivedCustomEmojiKey,
		_searchSuggestionsKey,
		_roundPlaceholderKey,
		_inlineBotsDownloadsKey,
		_mediaLastPlaybackPositionsKey,
		_giftMarketAttributesKey,
	};
	auto result = base::flat_set<QString>{
		"map0",
		"map1",
		"maps",
		"configs",
		"scdel",
		"scdelt",
		"scmk",
		"scmkt",
		"scmkb",
		"scmkbt",
		"keysecret_scmk",
	};
	const auto push = [&](FileKey key) {
		if (!key) {
			return;
		}
		auto name = ToFilePart(key) + '0';
		result.emplace(name);
		name[name.size() - 1] = '1';
		result.emplace(name);
		name[name.size() - 1] = 's';
		result.emplace(name);
	};
	for (const auto &[key, value] : _draftsMap) {
		push(value);
	}
	for (const auto &[key, value] : _draftCursorsMap) {
		push(value);
	}
	for (const auto &[key, value] : _botStoragesMap) {
		push(value);
	}
	for (const auto &[key, value] : _walletEngineStoragesMap) {
		push(value);
	}
	for (const auto &[key, value] : _secretChatsMap) {
		push(value.state);
		const auto pushLog = [&](FileKey key) {
			if (key) {
				const auto base = ToFilePart(key);
				const auto keep = [&](const QString &prefix) {
					result.emplace(prefix);
					result.emplace(
						prefix + u".corrupt"_q);
					result.emplace(prefix + 'c');
					result.emplace(prefix + 'a');
					result.emplace(prefix + "at");
					result.emplace(prefix + 'j');
					result.emplace(prefix + "jt");
					result.emplace(prefix + 'i');
					result.emplace(prefix + "it");
				};
				keep(base);
				keep(base + 'h');
				keep(base + 'k');
				keep(base + 's');
			}
		};
		pushLog(value.historyLog);
		pushLog(value.outboxLog);
		if (value.keysFile) {
			result.emplace(ToFilePart(value.keysFile));
		}
		if (value.mediaCache) {
			result.emplace(
				SecretChatMediaCacheFolder()
					+ ToFilePart(
					value.mediaCache));
		}
	}
	push(_secretChatsIndexKey);
	for (const auto &value : keys) {
		push(value);
	}
	return result;
}

Account::ReadMapResult Account::readMapWith(
		MTP::AuthKeyPtr localKey,
		const QByteArray &legacyPasscode) {
	auto ms = crl::now();

	FileReadDescriptor mapData;
	if (!ReadFile(mapData, u"map"_q, _basePath)) {
		return ReadMapResult::Failed;
	}
	LOG(("App Info: reading map..."));

	QByteArray legacySalt, legacyKeyEncrypted, mapEncrypted;
	mapData.stream >> legacySalt >> legacyKeyEncrypted >> mapEncrypted;
	if (!CheckStreamStatus(mapData.stream)) {
		return ReadMapResult::Failed;
	}
	if (!localKey) {
		if (legacySalt.size() != LocalEncryptSaltSize) {
			LOG(("App Error: bad salt in map file, size: %1").arg(legacySalt.size()));
			return ReadMapResult::Failed;
		}
		auto legacyPasscodeKey = CreateLegacyLocalKey(legacyPasscode, legacySalt);

		EncryptedDescriptor keyData;
		if (!DecryptLocal(keyData, legacyKeyEncrypted, legacyPasscodeKey)) {
			LOG(("App Info: could not decrypt pass-protected key from map file, maybe bad password..."));
			return ReadMapResult::IncorrectPasscode;
		}
		auto key = Serialize::read<MTP::AuthKey::Data>(keyData.stream);
		if (keyData.stream.status() != QDataStream::Ok || !keyData.stream.atEnd()) {
			LOG(("App Error: could not read pass-protected key from map file"));
			return ReadMapResult::Failed;
		}
		localKey = std::make_shared<MTP::AuthKey>(key);
	}

	EncryptedDescriptor map;
	if (!DecryptLocal(map, mapEncrypted, localKey)) {
		LOG(("App Error: could not decrypt map."));
		return ReadMapResult::Failed;
	}
	LOG(("App Info: reading encrypted map..."));

	QByteArray selfSerialized;
	base::flat_map<PeerId, FileKey> draftsMap;
	base::flat_map<PeerId, FileKey> draftCursorsMap;
	base::flat_map<PeerId, bool> draftsNotReadMap;
	base::flat_map<PeerId, FileKey> botStoragesMap;
	base::flat_map<PeerId, bool> botStoragesNotReadMap;
	quint64 prefsKey = 0, locationsKey = 0, reportSpamStatusesKey = 0, trustedPeersKey = 0;
	quint64 recentStickersKeyOld = 0;
	quint64 installedStickersKey = 0, featuredStickersKey = 0, recentStickersKey = 0, favedStickersKey = 0, archivedStickersKey = 0;
	quint64 installedMasksKey = 0, recentMasksKey = 0, archivedMasksKey = 0;
	quint64 installedCustomEmojiKey = 0, featuredCustomEmojiKey = 0, archivedCustomEmojiKey = 0;
	quint64 savedGifsKey = 0;
	quint64 legacyBackgroundKeyDay = 0, legacyBackgroundKeyNight = 0;
	quint64 userSettingsKey = 0, recentHashtagsAndBotsKey = 0, exportSettingsKey = 0;
	quint64 searchSuggestionsKey = 0;
	quint64 roundPlaceholderKey = 0;
	quint64 inlineBotsDownloadsKey = 0;
	auto mediaLastPlaybackPositionsKey = quint64(0);
	auto walletEngineLegacyKey = quint64(0);
	base::flat_map<QString, FileKey> walletEngineStoragesMap;
	auto secretChatsIndexKey = quint64(0);
	QByteArray webviewStorageTokenBots, webviewStorageTokenOther;
	while (!map.stream.atEnd()) {
		quint32 keyType;
		map.stream >> keyType;
		switch (keyType) {
		case lskDraft: {
			quint32 count = 0;
			map.stream >> count;
			for (quint32 i = 0; i < count; ++i) {
				FileKey key;
				quint64 peerIdSerialized;
				map.stream >> key >> peerIdSerialized;
				const auto peerId = DeserializePeerId(peerIdSerialized);
				draftsMap.emplace(peerId, key);
				draftsNotReadMap.emplace(peerId, true);
			}
		} break;
		case lskSelfSerialized: {
			map.stream >> selfSerialized;
		} break;
		case lskDraftPosition: {
			quint32 count = 0;
			map.stream >> count;
			for (quint32 i = 0; i < count; ++i) {
				FileKey key;
				quint64 peerIdSerialized;
				map.stream >> key >> peerIdSerialized;
				const auto peerId = DeserializePeerId(peerIdSerialized);
				draftCursorsMap.emplace(peerId, key);
			}
		} break;
		case lskLegacyImages:
		case lskLegacyStickerImages:
		case lskLegacyAudios: {
			quint32 count = 0;
			map.stream >> count;
			for (quint32 i = 0; i < count; ++i) {
				FileKey key;
				quint64 first, second;
				qint32 size;
				map.stream >> key >> first >> second >> size;
				// Just ignore the key, it will be removed as a leaked one.
			}
		} break;
		case lskPrefs: {
			map.stream >> prefsKey;
		} break;
		case lskLocations: {
			map.stream >> locationsKey;
		} break;
		case lskReportSpamStatusesOld: {
			map.stream >> reportSpamStatusesKey;
			ClearKey(reportSpamStatusesKey, _basePath);
		} break;
		case lskTrustedPeers: {
			map.stream >> trustedPeersKey;
		} break;
		case lskRecentStickersOld: {
			map.stream >> recentStickersKeyOld;
		} break;
		case lskBackgroundOldOld: {
			map.stream >> (Window::Theme::IsNightMode()
				? legacyBackgroundKeyNight
				: legacyBackgroundKeyDay);
		} break;
		case lskBackgroundOld: {
			map.stream >> legacyBackgroundKeyDay >> legacyBackgroundKeyNight;
		} break;
		case lskUserSettings: {
			map.stream >> userSettingsKey;
		} break;
		case lskRecentHashtagsAndBots: {
			map.stream >> recentHashtagsAndBotsKey;
		} break;
		case lskStickersOld: {
			map.stream >> installedStickersKey;
		} break;
		case lskStickersKeys: {
			map.stream >> installedStickersKey >> featuredStickersKey >> recentStickersKey >> archivedStickersKey;
		} break;
		case lskFavedStickers: {
			map.stream >> favedStickersKey;
		} break;
		case lskSavedGifsOld: {
			quint64 key;
			map.stream >> key;
		} break;
		case lskSavedGifs: {
			map.stream >> savedGifsKey;
		} break;
		case lskSavedPeersOld: {
			quint64 key;
			map.stream >> key;
		} break;
		case lskExportSettings: {
			map.stream >> exportSettingsKey;
		} break;
		case lskMasksKeys: {
			map.stream
				>> installedMasksKey
				>> recentMasksKey
				>> archivedMasksKey;
		} break;
		case lskCustomEmojiKeys: {
			map.stream
				>> installedCustomEmojiKey
				>> featuredCustomEmojiKey
				>> archivedCustomEmojiKey;
		} break;
		case lskSearchSuggestions: {
			map.stream >> searchSuggestionsKey;
		} break;
		case lskRoundPlaceholder: {
			map.stream >> roundPlaceholderKey;
		} break;
		case lskInlineBotsDownloads: {
			map.stream >> inlineBotsDownloadsKey;
		} break;
		case lskMediaLastPlaybackPositions: {
			map.stream >> mediaLastPlaybackPositionsKey;
		} break;
		case lskWalletEngineKey: {
			map.stream >> walletEngineLegacyKey;
		} break;
		case lskWalletEngineStorages: {
			quint32 count = 0;
			map.stream >> count;
			for (auto i = quint32(0); i != count; ++i) {
				FileKey key = 0;
				QString entryKey;
				map.stream >> key >> entryKey;
				if (!CheckStreamStatus(map.stream)) {
					return ReadMapResult::Failed;
				}
				walletEngineStoragesMap.emplace(entryKey, key);
			}
		} break;
		case lskWebviewTokens: {
			map.stream
				>> webviewStorageTokenBots
				>> webviewStorageTokenOther;
		} break;
		case lskBotStorages: {
			quint32 count = 0;
			map.stream >> count;
			for (quint32 i = 0; i < count; ++i) {
				FileKey key;
				quint64 peerIdSerialized;
				map.stream >> key >> peerIdSerialized;
				const auto peerId = DeserializePeerId(peerIdSerialized);
				botStoragesMap.emplace(peerId, key);
				botStoragesNotReadMap.emplace(peerId, true);
			}
		} break;
		case lskSecretChats: {
			map.stream >> secretChatsIndexKey;
		} break;
		default:
			LOG(("App Error: unknown key type in encrypted map: %1").arg(keyType));
			return ReadMapResult::Failed;
		}
		if (!CheckStreamStatus(map.stream)) {
			return ReadMapResult::Failed;
		}
	}

	_localKey = std::move(localKey);

	_draftsMap = draftsMap;
	_draftCursorsMap = draftCursorsMap;
	_draftsNotReadMap = draftsNotReadMap;
	_botStoragesMap = botStoragesMap;
	_botStoragesNotReadMap = botStoragesNotReadMap;

	_prefsKey = prefsKey;
	_locationsKey = locationsKey;
	_trustedPeersKey = trustedPeersKey;
	_recentStickersKeyOld = recentStickersKeyOld;
	_installedStickersKey = installedStickersKey;
	_featuredStickersKey = featuredStickersKey;
	_recentStickersKey = recentStickersKey;
	_favedStickersKey = favedStickersKey;
	_archivedStickersKey = archivedStickersKey;
	_savedGifsKey = savedGifsKey;
	_installedMasksKey = installedMasksKey;
	_recentMasksKey = recentMasksKey;
	_archivedMasksKey = archivedMasksKey;
	_installedCustomEmojiKey = installedCustomEmojiKey;
	_featuredCustomEmojiKey = featuredCustomEmojiKey;
	_archivedCustomEmojiKey = archivedCustomEmojiKey;
	_legacyBackgroundKeyDay = legacyBackgroundKeyDay;
	_legacyBackgroundKeyNight = legacyBackgroundKeyNight;
	_settingsKey = userSettingsKey;
	_recentHashtagsAndBotsKey = recentHashtagsAndBotsKey;
	_exportSettingsKey = exportSettingsKey;
	_searchSuggestionsKey = searchSuggestionsKey;
	_roundPlaceholderKey = roundPlaceholderKey;
	_inlineBotsDownloadsKey = inlineBotsDownloadsKey;
	_mediaLastPlaybackPositionsKey = mediaLastPlaybackPositionsKey;
	_walletEngineStoragesMap = walletEngineStoragesMap;
	_secretChatsIndexKey = secretChatsIndexKey;
	_oldMapVersion = mapData.version;
	_webviewStorageIdBots.token = webviewStorageTokenBots;
	_webviewStorageIdOther.token = webviewStorageTokenOther;

	if (_oldMapVersion < AppVersion) {
		writeMapDelayed();
	} else {
		_mapChanged = false;
	}
	if (walletEngineLegacyKey) {
		ClearKey(walletEngineLegacyKey, _basePath);
		writeMapDelayed();
	}

	if (_prefsKey) {
		readPrefs();
		_giftMarketAttributesKey = readPref<QByteArray>(
			kGiftMarketAttributesKeyPref).toULongLong();
	}
	if (_locationsKey) {
		readLocations();
	}
	auto indexReadable = true;
	if (_secretChatsIndexKey) {
		indexReadable = readSecretChats();
	}
	_secretChatsIndexUnreadable = !indexReadable;
	auto sweepSkipped = !indexReadable;
	if (indexReadable) {
		auto alive = base::flat_set<FileKey>();
		alive.reserve(_secretChatsMap.size());
		if (_secretChatsMap.empty()) {
			SweepSecretMediaCaches(_basePath, alive);
		} else if (!ensureSecretChatMaster()) {
			sweepSkipped = true;
		} else {
			for (const auto &[id, keys] : _secretChatsMap) {
				const auto read = readSecretChatKeys(id);
				if (read.status
					!= details::FileReadStatus::Ok) {
					sweepSkipped = true;
					break;
				}
				if (read.mediaCache) {
					alive.emplace(read.mediaCache);
				}
			}
			if (!sweepSkipped) {
				SweepSecretMediaCaches(_basePath, alive);
			}
		}
	}
	if (sweepSkipped) {
		LOG(("SecretChats Error: skipping the media cache sweep: the "
			"index or the key files of secret chats could not be "
			"read."));
	}
	if (_legacyBackgroundKeyDay || _legacyBackgroundKeyNight) {
		Local::moveLegacyBackground(
			_basePath,
			_localKey,
			_legacyBackgroundKeyDay,
			_legacyBackgroundKeyNight);
	}

	auto stored = readSessionSettings();
	readMtpData();

	DEBUG_LOG(("selfSerialized set: %1").arg(selfSerialized.size()));
	_owner->setSessionFromStorage(
		std::move(stored),
		std::move(selfSerialized),
		_oldMapVersion);

	LOG(("Map read time: %1").arg(crl::now() - ms));

	return ReadMapResult::Success;
}

void Account::writeMapDelayed() {
	_mapChanged = true;
	_writeMapTimer.callOnce(kDelayedWriteTimeout);
}

void Account::writeMapQueued() {
	_mapChanged = true;
	crl::on_main(_owner, [=] {
		writeMap();
	});
}

void Account::writeMap() {
	Expects(_localKey != nullptr);

	_writeMapTimer.cancel();
	if (!_mapChanged) {
		return;
	}
	_mapChanged = false;

	if (!QDir().exists(_basePath)) {
		QDir().mkpath(_basePath);
	}

	FileWriteDescriptor map(u"map"_q, _basePath);
	map.writeData(QByteArray());
	map.writeData(QByteArray());

	uint32 mapSize = 0;
	const auto self = [&] {
		if (!_owner->sessionExists()) {
			DEBUG_LOG(("AuthSelf Warning: Session does not exist."));
			return QByteArray();
		}
		const auto self = _owner->session().user();
		if (self->phone().isEmpty()) {
			DEBUG_LOG(("AuthSelf Error: Phone is empty."));
			return QByteArray();
		}
		auto result = QByteArray();
		result.reserve(Serialize::peerSize(self)
			+ Serialize::stringSize(self->about()));
		{
			QBuffer buffer(&result);
			buffer.open(QIODevice::WriteOnly);
			QDataStream stream(&buffer);
			Serialize::writePeer(stream, self);
			stream << self->about();
		}
		return result;
	}();
	if (!self.isEmpty()) mapSize += sizeof(quint32) + Serialize::bytearraySize(self);
	if (!_draftsMap.empty()) mapSize += sizeof(quint32) * 2 + _draftsMap.size() * sizeof(quint64) * 2;
	if (!_draftCursorsMap.empty()) mapSize += sizeof(quint32) * 2 + _draftCursorsMap.size() * sizeof(quint64) * 2;
	if (_prefsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_locationsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_trustedPeersKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_recentStickersKeyOld) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_installedStickersKey || _featuredStickersKey || _recentStickersKey || _archivedStickersKey) {
		mapSize += sizeof(quint32) + 4 * sizeof(quint64);
	}
	if (_favedStickersKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_savedGifsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_settingsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_recentHashtagsAndBotsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_exportSettingsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_installedMasksKey || _recentMasksKey || _archivedMasksKey) {
		mapSize += sizeof(quint32) + 3 * sizeof(quint64);
	}
	if (_installedCustomEmojiKey || _featuredCustomEmojiKey || _archivedCustomEmojiKey) {
		mapSize += sizeof(quint32) + 3 * sizeof(quint64);
	}
	if (_searchSuggestionsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (!_webviewStorageIdBots.token.isEmpty()
		|| !_webviewStorageIdOther.token.isEmpty()) {
		mapSize += sizeof(quint32)
			+ Serialize::bytearraySize(_webviewStorageIdBots.token)
			+ Serialize::bytearraySize(_webviewStorageIdOther.token);
	}
	if (_roundPlaceholderKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_inlineBotsDownloadsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (_mediaLastPlaybackPositionsKey) mapSize += sizeof(quint32) + sizeof(quint64);
	if (!_botStoragesMap.empty()) mapSize += sizeof(quint32) * 2 + _botStoragesMap.size() * sizeof(quint64) * 2;
	if (!_walletEngineStoragesMap.empty()) {
		mapSize += sizeof(quint32) * 2;
		for (const auto &[key, value] : _walletEngineStoragesMap) {
			mapSize += sizeof(quint64) + Serialize::stringSize(key);
		}
	}
	if (_secretChatsIndexKey) mapSize += sizeof(quint32)
		+ sizeof(quint64);

	EncryptedDescriptor mapData(mapSize);
	if (!self.isEmpty()) {
		mapData.stream << quint32(lskSelfSerialized) << self;
	}
	if (!_draftsMap.empty()) {
		mapData.stream << quint32(lskDraft) << quint32(_draftsMap.size());
		for (const auto &[key, value] : _draftsMap) {
			mapData.stream << quint64(value) << SerializePeerId(key);
		}
	}
	if (!_draftCursorsMap.empty()) {
		mapData.stream << quint32(lskDraftPosition) << quint32(_draftCursorsMap.size());
		for (const auto &[key, value] : _draftCursorsMap) {
			mapData.stream << quint64(value) << SerializePeerId(key);
		}
	}
	if (_prefsKey) {
		mapData.stream << quint32(lskPrefs) << quint64(_prefsKey);
	}
	if (_locationsKey) {
		mapData.stream << quint32(lskLocations) << quint64(_locationsKey);
	}
	if (_trustedPeersKey) {
		mapData.stream << quint32(lskTrustedPeers) << quint64(_trustedPeersKey);
	}
	if (_recentStickersKeyOld) {
		mapData.stream << quint32(lskRecentStickersOld) << quint64(_recentStickersKeyOld);
	}
	if (_installedStickersKey || _featuredStickersKey || _recentStickersKey || _archivedStickersKey) {
		mapData.stream << quint32(lskStickersKeys);
		mapData.stream << quint64(_installedStickersKey) << quint64(_featuredStickersKey) << quint64(_recentStickersKey) << quint64(_archivedStickersKey);
	}
	if (_favedStickersKey) {
		mapData.stream << quint32(lskFavedStickers) << quint64(_favedStickersKey);
	}
	if (_savedGifsKey) {
		mapData.stream << quint32(lskSavedGifs) << quint64(_savedGifsKey);
	}
	if (_settingsKey) {
		mapData.stream << quint32(lskUserSettings) << quint64(_settingsKey);
	}
	if (_recentHashtagsAndBotsKey) {
		mapData.stream << quint32(lskRecentHashtagsAndBots) << quint64(_recentHashtagsAndBotsKey);
	}
	if (_exportSettingsKey) {
		mapData.stream << quint32(lskExportSettings) << quint64(_exportSettingsKey);
	}
	if (_installedMasksKey || _recentMasksKey || _archivedMasksKey) {
		mapData.stream << quint32(lskMasksKeys);
		mapData.stream
			<< quint64(_installedMasksKey)
			<< quint64(_recentMasksKey)
			<< quint64(_archivedMasksKey);
	}
	if (_installedCustomEmojiKey || _featuredCustomEmojiKey || _archivedCustomEmojiKey) {
		mapData.stream << quint32(lskCustomEmojiKeys);
		mapData.stream
			<< quint64(_installedCustomEmojiKey)
			<< quint64(_featuredCustomEmojiKey)
			<< quint64(_archivedCustomEmojiKey);
	}
	if (_searchSuggestionsKey) {
		mapData.stream << quint32(lskSearchSuggestions);
		mapData.stream << quint64(_searchSuggestionsKey);
	}
	if (!_webviewStorageIdBots.token.isEmpty()
		|| !_webviewStorageIdOther.token.isEmpty()) {
		mapData.stream << quint32(lskWebviewTokens);
		mapData.stream
			<< _webviewStorageIdBots.token
			<< _webviewStorageIdOther.token;
	}
	if (_roundPlaceholderKey) {
		mapData.stream << quint32(lskRoundPlaceholder);
		mapData.stream << quint64(_roundPlaceholderKey);
	}
	if (_inlineBotsDownloadsKey) {
		mapData.stream << quint32(lskInlineBotsDownloads);
		mapData.stream << quint64(_inlineBotsDownloadsKey);
	}
	if (_mediaLastPlaybackPositionsKey) {
		mapData.stream << quint32(lskMediaLastPlaybackPositions);
		mapData.stream << quint64(_mediaLastPlaybackPositionsKey);
	}
	if (!_walletEngineStoragesMap.empty()) {
		mapData.stream
			<< quint32(lskWalletEngineStorages)
			<< quint32(_walletEngineStoragesMap.size());
		for (const auto &[key, value] : _walletEngineStoragesMap) {
			mapData.stream << quint64(value) << key;
		}
	}
	if (!_botStoragesMap.empty()) {
		mapData.stream << quint32(lskBotStorages) << quint32(_botStoragesMap.size());
		for (const auto &[key, value] : _botStoragesMap) {
			mapData.stream << quint64(value) << SerializePeerId(key);
		}
	}
	if (_secretChatsIndexKey) {
		mapData.stream << quint32(lskSecretChats);
		mapData.stream << quint64(_secretChatsIndexKey);
	}
	map.writeEncrypted(mapData, _localKey);

	_mapChanged = false;
}

void Account::reset() {
	_readingFeatured = 0;
	_preloadedStickerSets.clear();
	_writeSearchSuggestionsTimer.cancel();

	_voiceDrafts = nullptr;
	ScheduleRemoveFolder(VoiceDrafts::Path(_basePath));
	if (RemoveSecretChatMasterFiles(_basePath)) {
		RemoveSecretChatKeystoreElement(_basePath);
	} else {
		LOG(("SecretChats Error: master key files stay with their OS "
			"keystore element until the next reset."));
	}

	_secretChatLogs.clear();
	_secretChatOutboxLogs.clear();
	_secretChatHeadsLogs.clear();
	_secretChatRecordKeysLogs.clear();
	_secretChatSearchLogs.clear();
	auto names = collectGoodNames();
	_draftsMap.clear();
	_draftCursorsMap.clear();
	_draftsNotReadMap.clear();
	_botStoragesMap.clear();
	_botStoragesNotReadMap.clear();
	_secretChatsMap.clear();
	for (auto &[id, keys] : _secretChatRecordKeys) {
		for (auto &[msgId, key] : keys) {
			SecretChats::WipeAndClear(key);
		}
	}
	_secretChatRecordKeys.clear();
	_secretChatRecordKeysLoaded.clear();
	_secretChatsTombstones.clear();
	_secretChatsDhVerified = QByteArray();
	_secretChatMaster.reset();
	_secretChatMasterTried = false;
	for (auto &[id, keys] : _secretChatKeysWritten) {
		SecretChats::WipeAndClear(keys);
	}
	_secretChatKeysWritten.clear();
	for (auto &[id, snapshot] : _secretChatKeysSnapshot) {
		SecretChats::WipeAndClear(snapshot);
	}
	_secretChatKeysSnapshot.clear();
	_secretChatKeysGeneration.clear();
	_secretChatsIndexKey = 0;
	_secretChatsIndexUnreadable = false;
	_secretChatsQts = -1;
	_prefsKey = _locationsKey = _trustedPeersKey = 0;
	_trustedPeers.clear();
	_trustedPayPerMessage.clear();
	_prefs.clear();
	_prefsChanged = false;
	_writePrefsTimer.cancel();
	_recentStickersKeyOld = 0;
	_installedStickersKey = 0;
	_featuredStickersKey = 0;
	_recentStickersKey = 0;
	_favedStickersKey = 0;
	_archivedStickersKey = 0;
	_savedGifsKey = 0;
	_installedMasksKey = 0;
	_recentMasksKey = 0;
	_archivedMasksKey = 0;
	_installedCustomEmojiKey = 0;
	_featuredCustomEmojiKey = 0;
	_archivedCustomEmojiKey = 0;
	_legacyBackgroundKeyDay = _legacyBackgroundKeyNight = 0;
	_settingsKey = _recentHashtagsAndBotsKey = _exportSettingsKey = 0;
	_searchSuggestionsKey = 0;
	_roundPlaceholderKey = 0;
	_roundPlaceholder = QImage();
	_inlineBotsDownloadsKey = 0;
	_mediaLastPlaybackPositionsKey = 0;
	_giftMarketAttributesKey = 0;
	_walletEngineStoragesMap.clear();
	_oldMapVersion = 0;
	_fileLocations.clear();
	_fileLocationPairs.clear();
	_fileLocationAliases.clear();
	_downloadsSerialize = nullptr;
	_downloadsSerialized = QByteArray();
	_cacheTotalSizeLimit = Database::Settings().totalSizeLimit;
	_cacheTotalTimeLimit = Database::Settings().totalTimeLimit;
	_cacheBigFileTotalSizeLimit = Database::Settings().totalSizeLimit;
	_cacheBigFileTotalTimeLimit = Database::Settings().totalTimeLimit;
	_mediaLastPlaybackPosition.clear();
	_recentSentHashtags.clear();
	_recentSearchHashtags.clear();

	const auto wvbots = _webviewStorageIdBots.path;
	const auto wvother = _webviewStorageIdOther.path;
	const auto wvclear = [](Webview::StorageId &storageId) {
		Webview::ClearStorageDataByToken(
			base::take(storageId).token.toStdString());
	};
	wvclear(_webviewStorageIdBots);
	wvclear(_webviewStorageIdOther);

	_mapChanged = true;
	writeMap();
	writeMtpData();

	crl::async([
		base = _basePath,
		temp = _tempPath,
		names = std::move(names),
		wvbots,
		wvother
	] {
		for (const auto &name : names) {
			if (!name.endsWith(u"map0"_q)
				&& !name.endsWith(u"map1"_q)
				&& !name.endsWith(u"maps"_q)
				&& !name.endsWith(u"configs"_q)) {
				QFile::remove(base + name);
			}
		}
		// Include media cache folders orphaned by an earlier crash.
		SweepSecretMediaCaches(base, base::flat_set<FileKey>());
		QDir(LegacyTempDirectory()).removeRecursively();
		if (!wvbots.isEmpty()) {
			QDir(wvbots).removeRecursively();
		}
		if (!wvother.isEmpty()) {
			QDir(wvother).removeRecursively();
		}
		QDir(temp).removeRecursively();
	});

	Local::sync();
}

void Account::writeLocations() {
	_writeLocationsTimer.cancel();
	if (!_locationsChanged) {
		return;
	}
	_locationsChanged = false;

	if (_downloadsSerialize) {
		if (auto serialized = _downloadsSerialize()) {
			_downloadsSerialized = std::move(*serialized);
		}
	}
	if (_fileLocations.isEmpty() && _downloadsSerialized.isEmpty()) {
		if (_locationsKey) {
			ClearKey(_locationsKey, _basePath);
			_locationsKey = 0;
			writeMapDelayed();
		}
	} else {
		if (!_locationsKey) {
			_locationsKey = GenerateKey(_basePath);
			writeMapQueued();
		}
		quint32 size = 0;
		for (auto i = _fileLocations.cbegin(), e = _fileLocations.cend(); i != e; ++i) {
			// location + type + namelen + name
			size += sizeof(quint64) * 2 + sizeof(quint32) + Serialize::stringSize(i.value().name());
			if (AppVersion > 9013) {
				// bookmark
				size += Serialize::bytearraySize(i.value().bookmark());
			}
			// date + size
			size += Serialize::dateTimeSize() + sizeof(quint32);
		}

		//end mark
		size += sizeof(quint64) * 2 + sizeof(quint32) + Serialize::stringSize(QString());
		if (AppVersion > 9013) {
			size += Serialize::bytearraySize(QByteArray());
		}
		size += Serialize::dateTimeSize() + sizeof(quint32);

		size += sizeof(quint32); // aliases count
		for (auto i = _fileLocationAliases.cbegin(), e = _fileLocationAliases.cend(); i != e; ++i) {
			// alias + location
			size += sizeof(quint64) * 2 + sizeof(quint64) * 2;
		}

		size += sizeof(quint32); // legacy webLocationsCount
		size += Serialize::bytearraySize(_downloadsSerialized);

		EncryptedDescriptor data(size);
		auto legacyTypeField = 0;
		for (auto i = _fileLocations.cbegin(); i != _fileLocations.cend(); ++i) {
			data.stream << quint64(i.key().first) << quint64(i.key().second) << quint32(legacyTypeField) << i.value().name();
			if (AppVersion > 9013) {
				data.stream << i.value().bookmark();
			}
			data.stream << i.value().modified << quint32(i.value().size);
		}

		data.stream << quint64(0) << quint64(0) << quint32(0) << QString();
		if (AppVersion > 9013) {
			data.stream << QByteArray();
		}
		data.stream << QDateTime::currentDateTime() << quint32(0);

		data.stream << quint32(_fileLocationAliases.size());
		for (auto i = _fileLocationAliases.cbegin(), e = _fileLocationAliases.cend(); i != e; ++i) {
			data.stream << quint64(i.key().first) << quint64(i.key().second) << quint64(i.value().first) << quint64(i.value().second);
		}

		data.stream << quint32(0) << _downloadsSerialized;

		FileWriteDescriptor file(_locationsKey, _basePath);
		file.writeEncrypted(data, _localKey);
	}
}

void Account::writeLocationsQueued() {
	_locationsChanged = true;
	crl::on_main(_owner, [=] {
		writeLocations();
	});
}

void Account::writeLocationsDelayed() {
	_locationsChanged = true;
	_writeLocationsTimer.callOnce(kDelayedWriteTimeout);
}

void Account::readLocations() {
	FileReadDescriptor locations;
	if (!ReadEncryptedFile(locations, _locationsKey, _basePath, _localKey)) {
		ClearKey(_locationsKey, _basePath);
		_locationsKey = 0;
		writeMapDelayed();
		return;
	}

	bool endMarkFound = false;
	while (!locations.stream.atEnd()) {
		quint64 first, second;
		QByteArray bookmark;
		Core::FileLocation loc;
		quint32 legacyTypeField = 0;
		quint32 size = 0;
		locations.stream >> first >> second >> legacyTypeField >> loc.fname;
		if (locations.version > 9013) {
			locations.stream >> bookmark;
		}
		locations.stream >> loc.modified >> size;
		loc.setBookmark(bookmark);
		loc.size = int64(size);

		if (!first && !second && !legacyTypeField && loc.fname.isEmpty() && !loc.size) { // end mark
			endMarkFound = true;
			break;
		}

		MediaKey key(first, second);

		_fileLocations.insert(key, loc);
		if (!loc.inMediaCache()) {
			_fileLocationPairs.insert(loc.fname, { key, loc });
		}
	}

	if (endMarkFound) {
		quint32 cnt;
		locations.stream >> cnt;
		for (quint32 i = 0; i < cnt; ++i) {
			quint64 kfirst, ksecond, vfirst, vsecond;
			locations.stream >> kfirst >> ksecond >> vfirst >> vsecond;
			_fileLocationAliases.insert(MediaKey(kfirst, ksecond), MediaKey(vfirst, vsecond));
		}

		if (!locations.stream.atEnd()) {
			quint32 webLocationsCount;
			locations.stream >> webLocationsCount;
			for (quint32 i = 0; i < webLocationsCount; ++i) {
				QString url;
				quint64 key;
				qint32 size;
				locations.stream >> url >> key >> size;
				ClearKey(key, _basePath);
			}

			if (!locations.stream.atEnd()) {
				locations.stream >> _downloadsSerialized;
			}
		}
	}
}

void Account::updateDownloads(
		Fn<std::optional<QByteArray>()> downloadsSerialize) {
	_downloadsSerialize = std::move(downloadsSerialize);
	writeLocationsDelayed();
}

QByteArray Account::downloadsSerialized() const {
	return _downloadsSerialized;
}

void Account::writeSessionSettings() {
	writeSessionSettings(nullptr);
}

void Account::writeSessionSettings(Main::SessionSettings *stored) {
	if (_readingUserSettings) {
		LOG(("App Error: attempt to write settings while reading them!"));
		return;
	}
	LOG(("App Info: writing encrypted user settings..."));

	if (!_settingsKey) {
		_settingsKey = GenerateKey(_basePath);
		writeMapQueued();
	}

	auto userDataInstance = stored
		? stored
		: _owner->getSessionSettings();
	auto userData = userDataInstance
		? userDataInstance->serialize()
		: QByteArray();

	auto recentStickers = cRecentStickersPreload();
	if (recentStickers.isEmpty() && _owner->sessionExists()) {
		const auto &stickers = _owner->session().data().stickers();
		recentStickers.reserve(stickers.getRecentPack().size());
		for (const auto &pair : std::as_const(stickers.getRecentPack())) {
			recentStickers.push_back({ pair.first->id, pair.second });
		}
	}

	uint32 size = 24 * (sizeof(quint32) + sizeof(qint32));
	size += sizeof(quint32);
	size += sizeof(quint32) + sizeof(qint32) + recentStickers.size() * (sizeof(uint64) + sizeof(ushort));
	size += sizeof(quint32) + 3 * sizeof(qint32);
	size += sizeof(quint32) + 2 * sizeof(qint32);
	size += sizeof(quint32) + sizeof(qint64) + sizeof(qint32);
	if (!userData.isEmpty()) {
		size += sizeof(quint32) + Serialize::bytearraySize(userData);
	}

	EncryptedDescriptor data(size);
	data.stream << quint32(dbiCacheSettings) << qint64(_cacheTotalSizeLimit) << qint32(_cacheTotalTimeLimit) << qint64(_cacheBigFileTotalSizeLimit) << qint32(_cacheBigFileTotalTimeLimit);
	if (!userData.isEmpty()) {
		data.stream << quint32(dbiSessionSettings) << userData;
	}
	data.stream << quint32(dbiRecentStickers) << recentStickers;

	FileWriteDescriptor file(_settingsKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

ReadSettingsContext Account::prepareReadSettingsContext() const {
	return ReadSettingsContext{
		.legacyHasCustomDayBackground = (_legacyBackgroundKeyDay != 0)
	};
}

std::unique_ptr<Main::SessionSettings> Account::readSessionSettings() {
	ReadSettingsContext context;
	FileReadDescriptor userSettings;
	if (!ReadEncryptedFile(userSettings, _settingsKey, _basePath, _localKey)) {
		LOG(("App Info: could not read encrypted user settings..."));

		Local::readOldUserSettings(true, context);
		auto result = applyReadContext(std::move(context));

		writeSessionSettings(result.get());

		return result;
	}

	LOG(("App Info: reading encrypted user settings..."));
	_readingUserSettings = true;
	while (!userSettings.stream.atEnd()) {
		quint32 blockId;
		userSettings.stream >> blockId;
		if (!CheckStreamStatus(userSettings.stream)) {
			_readingUserSettings = false;
			writeSessionSettings();
			return nullptr;
		}

		if (!ReadSetting(blockId, userSettings.stream, userSettings.version, context)) {
			_readingUserSettings = false;
			writeSessionSettings();
			return nullptr;
		}
	}
	_readingUserSettings = false;
	LOG(("App Info: encrypted user settings read."));

	auto result = applyReadContext(std::move(context));
	if (context.legacyRead) {
		writeSessionSettings(result.get());
	}
	return result;
}

std::unique_ptr<Main::SessionSettings> Account::applyReadContext(
		ReadSettingsContext &&context) {
	ApplyReadFallbackConfig(context);

	if (context.cacheTotalSizeLimit) {
		_cacheTotalSizeLimit = context.cacheTotalSizeLimit;
		_cacheTotalTimeLimit = context.cacheTotalTimeLimit;
		_cacheBigFileTotalSizeLimit = context.cacheBigFileTotalSizeLimit;
		_cacheBigFileTotalTimeLimit = context.cacheBigFileTotalTimeLimit;

		const auto &normal = Database::Settings();
		Assert(_cacheTotalSizeLimit > normal.maxDataSize);
		Assert(_cacheBigFileTotalSizeLimit > normal.maxDataSize);
	}

	if (!context.mtpAuthorization.isEmpty()) {
		_owner->setMtpAuthorization(context.mtpAuthorization);
	} else {
		for (auto &key : context.mtpLegacyKeys) {
			_owner->setLegacyMtpKey(std::move(key));
		}
		if (context.mtpLegacyMainDcId) {
			_owner->setMtpMainDcId(context.mtpLegacyMainDcId);
			_owner->setSessionUserId(context.mtpLegacyUserId);
		}
	}

	if (context.tileRead) {
		Window::Theme::Background()->setTileDayValue(context.tileDay);
		Window::Theme::Background()->setTileNightValue(context.tileNight);
	}

	return std::move(context.sessionSettingsStorage);
}

void Account::writeMtpData() {
	Expects(_localKey != nullptr);

	if (Test::KeepAuthorizationAfterSessionEnd(_owner)) {
		return;
	}
	const auto serialized = _owner->serializeMtpAuthorization();
	const auto size = sizeof(quint32) + Serialize::bytearraySize(serialized);

	FileWriteDescriptor mtp(ToFilePart(_dataNameKey), BaseGlobalPath());
	EncryptedDescriptor data(size);
	data.stream << quint32(dbiMtpAuthorization) << serialized;
	mtp.writeEncrypted(data, _localKey);
}

void Account::readMtpData() {
	auto context = prepareReadSettingsContext();

	FileReadDescriptor mtp;
	if (!ReadEncryptedFile(mtp, ToFilePart(_dataNameKey), BaseGlobalPath(), _localKey)) {
		if (_localKey) {
			Local::readOldMtpData(true, context);
			applyReadContext(std::move(context));
			writeMtpData();
		}
		return;
	}

	LOG(("App Info: reading encrypted mtp data..."));
	while (!mtp.stream.atEnd()) {
		quint32 blockId;
		mtp.stream >> blockId;
		if (!CheckStreamStatus(mtp.stream)) {
			return writeMtpData();
		}

		if (!ReadSetting(blockId, mtp.stream, mtp.version, context)) {
			return writeMtpData();
		}
	}
	applyReadContext(std::move(context));
}

void Account::writeMtpConfig() {
	Expects(_localKey != nullptr);

	const auto serialized = _owner->mtp().config().serialize();
	const auto size = Serialize::bytearraySize(serialized);

	FileWriteDescriptor file(u"config"_q, _basePath);
	EncryptedDescriptor data(size);
	data.stream << serialized;
	file.writeEncrypted(data, _localKey);
}

std::unique_ptr<MTP::Config> Account::readMtpConfig() {
	Expects(_localKey != nullptr);

	FileReadDescriptor file;
	if (!ReadEncryptedFile(file, "config", _basePath, _localKey)) {
		return nullptr;
	}

	LOG(("App Info: reading encrypted mtp config..."));
	auto serialized = QByteArray();
	file.stream >> serialized;
	if (!CheckStreamStatus(file.stream)) {
		return nullptr;
	}
	return MTP::Config::FromSerialized(serialized);
}

template <typename Callback>
void EnumerateDrafts(
		const Data::HistoryDrafts &map,
		bool supportMode,
		const base::flat_map<Data::DraftKey, MessageDraftSource> &sources,
		Callback &&callback) {
	for (const auto &[key, draft] : map) {
		if (draft->hasRichMessage()) {
			continue;
		} else if (key.isCloud() || sources.contains(key)) {
			continue;
		} else if (key.isLocal()
			&& (!supportMode || key.topicRootId())) {
			const auto i = map.find(
				Data::DraftKey::Cloud(
					key.topicRootId(),
					key.monoforumPeerId()));
			const auto cloud = (i != end(map)) ? i->second.get() : nullptr;
			if ((!cloud || !cloud->saveRequestId)
				&& Data::DraftsAreEqual(draft.get(), cloud)) {
				continue;
			}
		}
		callback(
			key,
			draft->reply,
			draft->suggest,
			draft->textWithTags,
			draft->webpage,
			draft->cursor);
	}
	for (const auto &[key, source] : sources) {
		const auto draft = source.draft();
		const auto cursor = source.cursor();
		if (draft.reply.messageId
			|| draft.suggest.exists
			|| !draft.textWithTags.text.isEmpty()
			|| cursor != MessageCursor()) {
			callback(
				key,
				draft.reply,
				draft.suggest,
				draft.textWithTags,
				draft.webpage,
				cursor);
		}
	}
}

void Account::registerDraftSource(
		not_null<History*> history,
		Data::DraftKey key,
		MessageDraftSource source) {
	Expects(source.draft != nullptr);
	Expects(source.cursor != nullptr);

	_draftSources[history][key] = std::move(source);
}

void Account::unregisterDraftSource(
		not_null<History*> history,
		Data::DraftKey key) {
	const auto i = _draftSources.find(history);
	if (i != _draftSources.end()) {
		i->second.remove(key);
		if (i->second.empty()) {
			_draftSources.erase(i);
		}
	}
}

const void *Account::draftSourceOwner(
		not_null<History*> history,
		Data::DraftKey key) const {
	const auto i = _draftSources.find(history);
	if (i == _draftSources.end()) {
		return nullptr;
	}
	const auto j = i->second.find(key);
	return (j != i->second.end()) ? j->second.owner : nullptr;
}

void Account::writeDrafts(not_null<History*> history) {
	const auto peerId = history->peer->id;
	const auto &map = history->draftsMap();
	const auto supportMode = history->session().supportMode();
	const auto sourcesIt = _draftSources.find(history);
	const auto &sources = (sourcesIt != _draftSources.end())
		? sourcesIt->second
		: EmptyMessageDraftSources();
	auto count = 0;
	EnumerateDrafts(
		map,
		supportMode,
		sources,
		[&](auto&&...) { ++count; });
	if (!count) {
		auto i = _draftsMap.find(peerId);
		if (i != _draftsMap.cend()) {
			ClearKey(i->second, _basePath);
			_draftsMap.erase(i);
			writeMapDelayed();
		}

		_draftsNotReadMap.remove(peerId);
		return;
	}

	auto i = _draftsMap.find(peerId);
	if (i == _draftsMap.cend()) {
		i = _draftsMap.emplace(peerId, GenerateKey(_basePath)).first;
		writeMapQueued();
	}

	auto size = int(sizeof(quint64) * 2 + sizeof(quint32));
	const auto sizeCallback = [&](
			auto&&, // key
			const FullReplyTo &reply,
			SuggestOptions suggest,
			const TextWithTags &text,
			const Data::WebPageDraft &webpage,
			auto&&) { // cursor
		size += sizeof(qint64) // key
			+ Serialize::stringSize(text.text)
			+ TextUtilities::SerializeTagsSize(text.tags)
			+ sizeof(qint64) + sizeof(qint64) // messageId
			+ (sizeof(quint64) * 2) // suggest
			+ Serialize::stringSize(webpage.url)
			+ sizeof(qint32) // webpage.forceLargeMedia
			+ sizeof(qint32) // webpage.forceSmallMedia
			+ sizeof(qint32) // webpage.invert
			+ sizeof(qint32) // webpage.manual
			+ sizeof(qint32); // webpage.removed
	};
	EnumerateDrafts(
		map,
		supportMode,
		sources,
		sizeCallback);

	EncryptedDescriptor data(size);
	data.stream
		<< quint64(kDraftsTag2)
		<< SerializePeerId(peerId)
		<< quint32(count);

	auto replies = std::vector<std::pair<Data::DraftKey, FullReplyTo>>();
	const auto writeCallback = [&](
			const Data::DraftKey &key,
			const FullReplyTo &reply,
			SuggestOptions suggest,
			const TextWithTags &text,
			const Data::WebPageDraft &webpage,
			auto&&) { // cursor
		const auto serialized = SerializeSuggest(suggest);
		data.stream
			<< key.serialize()
			<< text.text
			<< TextUtilities::SerializeTags(text.tags)
			<< qint64(reply.messageId.peer.value)
			<< qint64(reply.messageId.msg.bare)
			<< serialized.first
			<< serialized.second
			<< webpage.url
			<< qint32(webpage.forceLargeMedia ? 1 : 0)
			<< qint32(webpage.forceSmallMedia ? 1 : 0)
			<< qint32(webpage.invert ? 1 : 0)
			<< qint32(webpage.manual ? 1 : 0)
			<< qint32(webpage.removed ? 1 : 0);
		if (!IsClientMsgId(reply.messageId.msg)
			&& (!reply.quote.empty()
				|| reply.todoItemId
				|| !reply.pollOption.isEmpty())) {
			replies.emplace_back(key, reply);
		}
	};
	EnumerateDrafts(
		map,
		supportMode,
		sources,
		writeCallback);

	Serialize::writeDraftReplies(data.stream, &history->session(), replies);

	FileWriteDescriptor file(i->second, _basePath);
	file.writeEncrypted(data, _localKey);

	_draftsNotReadMap.remove(peerId);
}

void Account::writeDraftCursors(not_null<History*> history) {
	const auto peerId = history->peer->id;
	const auto &map = history->draftsMap();
	const auto supportMode = history->session().supportMode();
	const auto sourcesIt = _draftSources.find(history);
	const auto &sources = (sourcesIt != _draftSources.end())
		? sourcesIt->second
		: EmptyMessageDraftSources();
	auto count = 0;
	EnumerateDrafts(
		map,
		supportMode,
		sources,
		[&](auto&&...) { ++count; });
	if (!count) {
		clearDraftCursors(peerId);
		return;
	}
	auto i = _draftCursorsMap.find(peerId);
	if (i == _draftCursorsMap.cend()) {
		i = _draftCursorsMap.emplace(peerId, GenerateKey(_basePath)).first;
		writeMapQueued();
	}

	auto size = int(sizeof(quint64) * 2
		+ sizeof(quint32)
		+ (sizeof(qint64) + sizeof(qint32) * 3) * count);

	EncryptedDescriptor data(size);
	data.stream
		<< quint64(kMultiDraftCursorsTag)
		<< SerializePeerId(peerId)
		<< quint32(count);

	const auto writeCallback = [&](
			const Data::DraftKey &key,
			auto&&, // reply
			auto&&, // suggest
			auto&&, // text
			auto&&, // webpage
			const MessageCursor &cursor) { // cursor
		data.stream
			<< key.serialize()
			<< qint32(cursor.position)
			<< qint32(cursor.anchor)
			<< qint32(cursor.scroll);
	};
	EnumerateDrafts(
		map,
		supportMode,
		sources,
		writeCallback);

	FileWriteDescriptor file(i->second, _basePath);
	file.writeEncrypted(data, _localKey);
}

void Account::clearDraftCursors(PeerId peerId) {
	const auto i = _draftCursorsMap.find(peerId);
	if (i != _draftCursorsMap.cend()) {
		ClearKey(i->second, _basePath);
		_draftCursorsMap.erase(i);
		writeMapDelayed();
	}
}

void Account::readDraftCursors(PeerId peerId, Data::HistoryDrafts &map) {
	const auto j = _draftCursorsMap.find(peerId);
	if (j == _draftCursorsMap.cend()) {
		return;
	}

	FileReadDescriptor draft;
	if (!ReadEncryptedFile(draft, j->second, _basePath, _localKey)) {
		clearDraftCursors(peerId);
		return;
	}
	quint64 tag = 0;
	draft.stream >> tag;
	if (tag != kMultiDraftCursorsTag
		&& tag != kMultiDraftCursorsTagOld
		&& tag != kMultiDraftTagOld) {
		readDraftCursorsLegacy(peerId, draft, tag, map);
		return;
	}
	quint64 draftPeerSerialized = 0;
	quint32 count = 0;
	draft.stream >> draftPeerSerialized >> count;
	const auto draftPeer = DeserializePeerId(draftPeerSerialized);
	if (!count || count > 1000 || draftPeer != peerId) {
		clearDraftCursors(peerId);
		return;
	}
	const auto keysWritten = (tag == kMultiDraftCursorsTag);
	const auto keysOld = (tag == kMultiDraftCursorsTagOld);
	for (auto i = 0; i != count; ++i) {
		qint64 keyValue = 0;
		qint32 keyValueOld = 0;
		if (keysWritten) {
			draft.stream >> keyValue;
		} else if (keysOld) {
			draft.stream >> keyValueOld;
		}
		const auto key = keysWritten
			? Data::DraftKey::FromSerialized(keyValue)
			: keysOld
			? Data::DraftKey::FromSerializedOld(keyValueOld)
			: Data::DraftKey::Local(MsgId(), PeerId());
		qint32 position = 0, anchor = 0, scroll = Ui::kQFixedMax;
		draft.stream >> position >> anchor >> scroll;
		if (const auto i = map.find(key); i != end(map)) {
			i->second->cursor = MessageCursor(position, anchor, scroll);
		}
	}
}

void Account::readDraftCursorsLegacy(
		PeerId peerId,
		details::FileReadDescriptor &draft,
		quint64 draftPeerSerialized,
		Data::HistoryDrafts &map) {
	qint32 localPosition = 0, localAnchor = 0, localScroll = Ui::kQFixedMax;
	qint32 editPosition = 0, editAnchor = 0, editScroll = Ui::kQFixedMax;
	draft.stream >> localPosition >> localAnchor >> localScroll;
	if (!draft.stream.atEnd()) {
		draft.stream >> editPosition >> editAnchor >> editScroll;
	}

	const auto draftPeer = DeserializePeerId(draftPeerSerialized);
	if (draftPeer != peerId) {
		clearDraftCursors(peerId);
		return;
	}

	if (const auto i = map.find(Data::DraftKey::Local(MsgId(), PeerId()))
		; i != end(map)) {
		i->second->cursor = MessageCursor(
			localPosition,
			localAnchor,
			localScroll);
	}
	if (const auto i = map.find(Data::DraftKey::LocalEdit(MsgId(), PeerId()))
		; i != end(map)) {
		i->second->cursor = MessageCursor(
			editPosition,
			editAnchor,
			editScroll);
	}
}

void Account::readDraftsWithCursors(not_null<History*> history) {
	const auto guard = gsl::finally([&] {
		if (const auto migrated = history->migrateFrom()) {
			readDraftsWithCursors(migrated);
			migrated->clearLocalEditDraft(MsgId(), PeerId());
			history->takeLocalDraft(migrated);
		}
	});

	PeerId peerId = history->peer->id;
	if (!_draftsNotReadMap.remove(peerId)) {
		clearDraftCursors(peerId);
		return;
	}

	const auto j = _draftsMap.find(peerId);
	if (j == _draftsMap.cend()) {
		clearDraftCursors(peerId);
		return;
	}
	FileReadDescriptor draft;
	if (!ReadEncryptedFile(draft, j->second, _basePath, _localKey)) {
		ClearKey(j->second, _basePath);
		_draftsMap.erase(j);
		clearDraftCursors(peerId);
		return;
	}

	quint64 tag = 0;
	draft.stream >> tag;
	if (tag != kRichDraftsTag
		&& tag != kDraftsTag2
		&& tag != kMultiDraftTag
		&& tag != kMultiDraftTagOld) {
		readDraftsWithCursorsLegacy(history, draft, tag);
		return;
	}
	quint32 count = 0;
	quint64 draftPeerSerialized = 0;
	draft.stream >> draftPeerSerialized >> count;
	const auto draftPeer = DeserializePeerId(draftPeerSerialized);
	if (!count || count > 1000 || draftPeer != peerId) {
		ClearKey(j->second, _basePath);
		_draftsMap.erase(j);
		clearDraftCursors(peerId);
		return;
	}
	auto map = Data::HistoryDrafts();
	const auto keysOld = (tag == kMultiDraftTagOld);
	const auto withSuggest = (tag == kDraftsTag2);
	const auto rich = (tag == kRichDraftsTag) || withSuggest;
	for (auto i = 0; i != count; ++i) {
		TextWithTags text;
		QByteArray textTagsSerialized;
		qint64 keyValue = 0;
		qint64 messageIdPeer = 0, messageIdMsg = 0;
		std::pair<quint64, quint64> suggestSerialized;
		qint32 keyValueOld = 0;
		QString webpageUrl;
		qint32 webpageForceLargeMedia = 0;
		qint32 webpageForceSmallMedia = 0;
		qint32 webpageInvert = 0;
		qint32 webpageManual = 0;
		qint32 webpageRemoved = 0;
		if (keysOld) {
			draft.stream >> keyValueOld;
		} else {
			draft.stream >> keyValue;
		}
		if (!rich) {
			qint32 uncheckedPreviewState = 0;
			draft.stream
				>> text.text
				>> textTagsSerialized
				>> messageIdMsg
				>> uncheckedPreviewState;
			enum class PreviewState : char {
				Allowed,
				Cancelled,
				EmptyOnEdit,
			};
			if (uncheckedPreviewState == int(PreviewState::Cancelled)) {
				webpageRemoved = 1;
			}
			messageIdPeer = peerId.value;
		} else {
			draft.stream
				>> text.text
				>> textTagsSerialized
				>> messageIdPeer
				>> messageIdMsg;
			if (withSuggest) {
				draft.stream
					>> suggestSerialized.first
					>> suggestSerialized.second;
			}
			draft.stream
				>> webpageUrl
				>> webpageForceLargeMedia
				>> webpageForceSmallMedia
				>> webpageInvert
				>> webpageManual
				>> webpageRemoved;
		}
		text.tags = TextUtilities::DeserializeTags(
			textTagsSerialized,
			text.text.size());
		const auto key = keysOld
			? Data::DraftKey::FromSerializedOld(keyValueOld)
			: Data::DraftKey::FromSerialized(keyValue);
		if (key && !key.isCloud()) {
			map.emplace(key, std::make_unique<Data::Draft>(
				text,
				FullReplyTo{
					.messageId = FullMsgId(
						PeerId(messageIdPeer),
						MsgId(messageIdMsg)),
					.topicRootId = key.topicRootId(),
				},
				DeserializeSuggest(suggestSerialized),
				MessageCursor(),
				Data::WebPageDraft{
					.url = webpageUrl,
					.forceLargeMedia = (webpageForceLargeMedia == 1),
					.forceSmallMedia = (webpageForceSmallMedia == 1),
					.invert = (webpageInvert == 1),
					.manual = (webpageManual == 1),
					.removed = (webpageRemoved == 1),
				}));
		}
	}
	if (draft.stream.status() != QDataStream::Ok) {
		ClearKey(j->second, _basePath);
		_draftsMap.erase(j);
		clearDraftCursors(peerId);
		return;
	}
	Serialize::readDraftReplies(draft.stream, &history->session(), map);
	readDraftCursors(peerId, map);
	history->setDraftsMap(std::move(map));
}

void Account::readDraftsWithCursorsLegacy(
		not_null<History*> history,
		details::FileReadDescriptor &draft,
		quint64 draftPeerSerialized) {
	TextWithTags msgData, editData;
	QByteArray msgTagsSerialized, editTagsSerialized;
	qint32 msgReplyTo = 0, msgPreviewCancelled = 0, editMsgId = 0, editPreviewCancelled = 0;
	draft.stream >> msgData.text;
	if (draft.version >= 9048) {
		draft.stream >> msgTagsSerialized;
	}
	if (draft.version >= 7021) {
		draft.stream >> msgReplyTo;
		if (draft.version >= 8001) {
			draft.stream >> msgPreviewCancelled;
			if (!draft.stream.atEnd()) {
				draft.stream >> editData.text;
				if (draft.version >= 9048) {
					draft.stream >> editTagsSerialized;
				}
				draft.stream >> editMsgId >> editPreviewCancelled;
			}
		}
	}
	const auto peerId = history->peer->id;
	const auto draftPeer = DeserializePeerId(draftPeerSerialized);
	if (draftPeer != peerId) {
		const auto j = _draftsMap.find(peerId);
		if (j != _draftsMap.cend()) {
			ClearKey(j->second, _basePath);
			_draftsMap.erase(j);
		}
		clearDraftCursors(peerId);
		return;
	}

	msgData.tags = TextUtilities::DeserializeTags(
		msgTagsSerialized,
		msgData.text.size());
	editData.tags = TextUtilities::DeserializeTags(
		editTagsSerialized,
		editData.text.size());

	const auto topicRootId = MsgId();
	const auto monoforumPeerId = PeerId();
	auto map = base::flat_map<Data::DraftKey, std::unique_ptr<Data::Draft>>();
	if (!msgData.text.isEmpty() || msgReplyTo) {
		map.emplace(
			Data::DraftKey::Local(topicRootId, monoforumPeerId),
			std::make_unique<Data::Draft>(
				msgData,
				FullReplyTo{ FullMsgId(peerId, MsgId(msgReplyTo)) },
				SuggestOptions(),
				MessageCursor(),
				Data::WebPageDraft{
					.removed = (msgPreviewCancelled == 1),
				}));
	}
	if (editMsgId) {
		map.emplace(
			Data::DraftKey::LocalEdit(topicRootId, monoforumPeerId),
			std::make_unique<Data::Draft>(
				editData,
				FullReplyTo{ FullMsgId(peerId, editMsgId) },
				SuggestOptions(),
				MessageCursor(),
				Data::WebPageDraft{
					.removed = (editPreviewCancelled == 1),
				}));
	}
	readDraftCursors(peerId, map);
	history->setDraftsMap(std::move(map));
}

bool Account::hasDraftCursors(PeerId peer) {
	return _draftCursorsMap.contains(peer);
}

void Account::writeFileLocation(MediaKey location, const Core::FileLocation &local) {
	if (local.fname.isEmpty()) {
		return;
	}
	if (!local.inMediaCache()) {
		const auto aliasIt = _fileLocationAliases.constFind(location);
		if (aliasIt != _fileLocationAliases.cend()) {
			location = aliasIt.value();
		}

		const auto i = _fileLocationPairs.find(local.fname);
		if (i != _fileLocationPairs.cend()) {
			if (i.value().second == local) {
				if (i.value().first != location) {
					_fileLocationAliases.insert(location, i.value().first);
					writeLocationsQueued();
				}
				return;
			}
			if (i.value().first != location) {
				for (auto j = _fileLocations.find(i.value().first), e = _fileLocations.end(); (j != e) && (j.key() == i.value().first); ++j) {
					if (j.value() == i.value().second) {
						_fileLocations.erase(j);
						break;
					}
				}
				_fileLocationPairs.erase(i);
			}
		}
		_fileLocationPairs.insert(local.fname, { location, local });
	} else {
		for (auto i = _fileLocations.find(location); (i != _fileLocations.end()) && (i.key() == location);) {
			if (i.value().inMediaCache() || i.value().check()) {
				return;
			}
			i = _fileLocations.erase(i);
		}
	}
	_fileLocations.insert(location, local);
	writeLocationsQueued();
}

void Account::removeFileLocation(MediaKey location) {
	auto i = _fileLocations.find(location);
	if (i == _fileLocations.end()) {
		return;
	}
	while (i != _fileLocations.end() && (i.key() == location)) {
		i = _fileLocations.erase(i);
	}
	writeLocationsQueued();
}

Core::FileLocation Account::readFileLocation(MediaKey location) {
	const auto aliasIt = _fileLocationAliases.constFind(location);
	if (aliasIt != _fileLocationAliases.cend()) {
		location = aliasIt.value();
	}

	for (auto i = _fileLocations.find(location); (i != _fileLocations.end()) && (i.key() == location);) {
		if (!i.value().inMediaCache() && !i.value().check()) {
			_fileLocationPairs.remove(i.value().fname);
			i = _fileLocations.erase(i);
			writeLocationsDelayed();
			continue;
		}
		return i.value();
	}
	return Core::FileLocation();
}

EncryptionKey Account::cacheKey() const {
	Expects(_localKey != nullptr);

	return EncryptionKey(bytes::make_vector(_localKey->data()));
}

EncryptionKey Account::cacheBigFileKey() const {
	return cacheKey();
}

QString Account::cachePath() const {
	Expects(!_databasePath.isEmpty());

	return _databasePath + "cache";
}

Cache::Database::Settings Account::cacheSettings() const {
	auto result = Cache::Database::Settings();
	result.clearOnWrongKey = true;
	result.totalSizeLimit = _cacheTotalSizeLimit;
	result.totalTimeLimit = _cacheTotalTimeLimit;
	result.maxDataSize = kMaxFileInMemory;
	return result;
}

void Account::updateCacheSettings(
		Cache::Database::SettingsUpdate &update,
		Cache::Database::SettingsUpdate &updateBig) {
	Expects(update.totalSizeLimit > Database::Settings().maxDataSize);
	Expects(update.totalTimeLimit >= 0);
	Expects(updateBig.totalSizeLimit > Database::Settings().maxDataSize);
	Expects(updateBig.totalTimeLimit >= 0);

	if (_cacheTotalSizeLimit == update.totalSizeLimit
		&& _cacheTotalTimeLimit == update.totalTimeLimit
		&& _cacheBigFileTotalSizeLimit == updateBig.totalSizeLimit
		&& _cacheBigFileTotalTimeLimit == updateBig.totalTimeLimit) {
		return;
	}
	_cacheTotalSizeLimit = update.totalSizeLimit;
	_cacheTotalTimeLimit = update.totalTimeLimit;
	_cacheBigFileTotalSizeLimit = updateBig.totalSizeLimit;
	_cacheBigFileTotalTimeLimit = updateBig.totalTimeLimit;
	writeSessionSettings();
}

QString Account::cacheBigFilePath() const {
	Expects(!_databasePath.isEmpty());

	return _databasePath + "media_cache";
}

Cache::Database::Settings Account::cacheBigFileSettings() const {
	auto result = Cache::Database::Settings();
	result.clearOnWrongKey = true;
	result.totalSizeLimit = _cacheBigFileTotalSizeLimit;
	result.totalTimeLimit = _cacheBigFileTotalTimeLimit;
	result.maxDataSize = kMaxFileInMemory;
	return result;
}

void Account::writeStickerSet(
		QDataStream &stream,
		const Data::StickersSet &set) {
	using SetFlag = Data::StickersSetFlag;
	const auto writeInfo = [&](int count) {
		stream
			<< quint64(set.id)
			<< quint64(set.accessHash)
			<< quint64(set.hash)
			<< set.title
			<< set.shortName
			<< qint32(count)
			<< qint32(set.flags)
			<< qint32(set.installDate)
			<< quint64(set.thumbnailDocumentId)
			<< qint32(set.thumbnailType());
		Serialize::writeImageLocation(stream, set.thumbnailLocation());
	};
	if (set.flags & SetFlag::NotLoaded) {
		writeInfo(-set.count);
		return;
	} else if (set.stickers.isEmpty()) {
		return;
	}

	writeInfo(set.stickers.size());
	for (const auto &sticker : set.stickers) {
		Serialize::Document::writeToStream(stream, sticker);
	}
	stream << qint32(set.dates.size());
	if (!set.dates.empty()) {
		Assert(set.dates.size() == set.stickers.size());
		for (const auto date : set.dates) {
			stream << qint32(date);
		}
	}
	stream << qint32(set.emoji.size());
	for (auto j = set.emoji.cbegin(), e = set.emoji.cend(); j != e; ++j) {
		stream << j->first->id() << qint32(j->second.size());
		for (const auto sticker : j->second) {
			stream << quint64(sticker->id);
		}
	}
}

// In generic method _writeStickerSets() we look through all the sets and call a
// callback on each set to see, if we write it, skip it or abort the whole write.
enum class StickerSetCheckResult {
	Write,
	Skip,
	Abort,
};

// CheckSet is a functor on Data::StickersSet, which returns a StickerSetCheckResult.
template <typename CheckSet>
void Account::writeStickerSets(
		FileKey &stickersKey,
		CheckSet checkSet,
		const Data::StickersSetsOrder &order) {
	using SetFlag = Data::StickersSetFlag;

	if (_readingFeatured == stickersKey) {
		_readingFeatured = 0;
	}
	_preloadedStickerSets.remove(stickersKey);
	const auto &sets = _owner->session().data().stickers().sets();
	if (sets.empty()) {
		if (stickersKey) {
			ClearKey(stickersKey, _basePath);
			stickersKey = 0;
			writeMapDelayed();
		}
		return;
	}

	// versionTag + version + count
	quint32 size = sizeof(quint32) + sizeof(qint32) + sizeof(qint32);

	int32 setsCount = 0;
	for (const auto &[id, set] : sets) {
		const auto raw = set.get();
		auto result = checkSet(*raw);
		if (result == StickerSetCheckResult::Abort) {
			return;
		} else if (result == StickerSetCheckResult::Skip) {
			continue;
		}

		// id
		// + accessHash
		// + hash
		// + title
		// + shortName
		// + stickersCount
		// + flags
		// + installDate
		// + thumbnailDocumentId
		// + thumbnailType
		// + thumbnailLocation
		size += sizeof(quint64) * 3
			+ Serialize::stringSize(raw->title)
			+ Serialize::stringSize(raw->shortName)
			+ sizeof(qint32) * 3
			+ sizeof(quint64)
			+ sizeof(qint32)
			+ Serialize::imageLocationSize(raw->thumbnailLocation());
		if (raw->flags & SetFlag::NotLoaded) {
			continue;
		}

		for (const auto sticker : std::as_const(raw->stickers)) {
			size += Serialize::Document::sizeInStream(sticker);
		}

		size += sizeof(qint32); // datesCount
		if (!raw->dates.empty()) {
			Assert(raw->stickers.size() == raw->dates.size());
			size += raw->dates.size() * sizeof(qint32);
		}

		size += sizeof(qint32); // emojiCount
		for (auto j = raw->emoji.cbegin(), e = raw->emoji.cend(); j != e; ++j) {
			size += Serialize::stringSize(j->first->id()) + sizeof(qint32) + (j->second.size() * sizeof(quint64));
		}

		++setsCount;
	}
	if (!setsCount && order.isEmpty()) {
		if (stickersKey) {
			ClearKey(stickersKey, _basePath);
			stickersKey = 0;
			writeMapDelayed();
		}
		return;
	}
	size += sizeof(qint32) + (order.size() * sizeof(quint64));

	if (!stickersKey) {
		stickersKey = GenerateKey(_basePath);
		writeMapQueued();
	}
	EncryptedDescriptor data(size);
	data.stream
		<< quint32(kStickersVersionTag)
		<< qint32(kStickersSerializeVersion)
		<< qint32(setsCount);
	for (const auto &[id, set] : sets) {
		auto result = checkSet(*set);
		if (result == StickerSetCheckResult::Abort) {
			return;
		} else if (result == StickerSetCheckResult::Skip) {
			continue;
		}
		writeStickerSet(data.stream, *set);
	}
	data.stream << order;

	FileWriteDescriptor file(stickersKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

void Account::writeInstalledStickers() {
	using SetFlag = Data::StickersSetFlag;

	writeStickerSets(_installedStickersKey, [](const Data::StickersSet &set) {
		if (set.id == Data::Stickers::CloudRecentSetId
			|| set.id == Data::Stickers::FavedSetId
			|| set.id == Data::Stickers::CloudRecentAttachedSetId
			|| set.id == Data::Stickers::CollectibleSetId) {
			// separate files for them
			return StickerSetCheckResult::Skip;
		} else if (set.flags & SetFlag::Special) {
			if (set.stickers.isEmpty()) { // all other special are "installed"
				return StickerSetCheckResult::Skip;
			}
		} else if (!(set.flags & SetFlag::Installed)
			|| (set.flags & SetFlag::Archived)
			|| (set.type() != Data::StickersType::Stickers)) {
			return StickerSetCheckResult::Skip;
		} else if (set.flags & SetFlag::NotLoaded) {
			// waiting to receive
			return StickerSetCheckResult::Abort;
		} else if (set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, _owner->session().data().stickers().setsOrder());
}

void Account::writeFeaturedStickers() {
	using SetFlag = Data::StickersSetFlag;

	writeStickerSets(_featuredStickersKey, [](const Data::StickersSet &set) {
		if (set.id == Data::Stickers::CloudRecentSetId
			|| set.id == Data::Stickers::FavedSetId
			|| set.id == Data::Stickers::CloudRecentAttachedSetId
			|| set.id == Data::Stickers::CollectibleSetId) {
			// separate files for them
			return StickerSetCheckResult::Skip;
		} else if ((set.flags & SetFlag::Special)
			|| !(set.flags & SetFlag::Featured)
			|| (set.type() != Data::StickersType::Stickers)) {
			return StickerSetCheckResult::Skip;
		} else if (set.flags & SetFlag::NotLoaded) { // waiting to receive
			return StickerSetCheckResult::Abort;
		} else if (set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, _owner->session().data().stickers().featuredSetsOrder());
}

void Account::writeFeaturedCustomEmoji() {
	using SetFlag = Data::StickersSetFlag;

	writeStickerSets(_featuredCustomEmojiKey, [](const Data::StickersSet &set) {
		if (!(set.flags & SetFlag::Featured)
			|| (set.type() != Data::StickersType::Emoji)) {
			return StickerSetCheckResult::Skip;
		} else if (set.flags & SetFlag::NotLoaded) { // waiting to receive
			return StickerSetCheckResult::Abort;
		} else if (set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, _owner->session().data().stickers().featuredEmojiSetsOrder());
}

void Account::writeRecentStickers() {
	writeStickerSets(_recentStickersKey, [](const Data::StickersSet &set) {
		if (set.id != Data::Stickers::CloudRecentSetId
			|| set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, Data::StickersSetsOrder());
}

void Account::writeFavedStickers() {
	writeStickerSets(_favedStickersKey, [](const Data::StickersSet &set) {
		if (set.id != Data::Stickers::FavedSetId || set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, Data::StickersSetsOrder());
}

void Account::writeArchivedStickers() {
	using SetFlag = Data::StickersSetFlag;

	writeStickerSets(_archivedStickersKey, [](const Data::StickersSet &set) {
		if (!(set.flags & SetFlag::Archived)
			|| (set.type() != Data::StickersType::Stickers)
			|| set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, _owner->session().data().stickers().archivedSetsOrder());
}

void Account::writeArchivedMasks() {
	using SetFlag = Data::StickersSetFlag;

	writeStickerSets(_archivedStickersKey, [](const Data::StickersSet &set) {
		if (!(set.flags & SetFlag::Archived)
			|| (set.type() != Data::StickersType::Masks)
			|| set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, _owner->session().data().stickers().archivedMaskSetsOrder());
}

void Account::writeInstalledMasks() {
	using SetFlag = Data::StickersSetFlag;

	writeStickerSets(_installedMasksKey, [](const Data::StickersSet &set) {
		if (!(set.flags & SetFlag::Installed)
			|| (set.flags & SetFlag::Archived)
			|| (set.type() != Data::StickersType::Masks)
			|| set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, _owner->session().data().stickers().maskSetsOrder());
}

void Account::writeRecentMasks() {
	writeStickerSets(_recentMasksKey, [](const Data::StickersSet &set) {
		if (set.id != Data::Stickers::CloudRecentAttachedSetId
			|| set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, Data::StickersSetsOrder());
}

void Account::writeInstalledCustomEmoji() {
	using SetFlag = Data::StickersSetFlag;

	writeStickerSets(_installedCustomEmojiKey, [](const Data::StickersSet &set) {
		if (!(set.flags & SetFlag::Installed)
			|| (set.flags & SetFlag::Archived)
			|| (set.type() != Data::StickersType::Emoji)) {
			return StickerSetCheckResult::Skip;
		} else if (set.flags & SetFlag::NotLoaded) {
			// waiting to receive
			return StickerSetCheckResult::Abort;
		} else if (set.stickers.isEmpty()) {
			return StickerSetCheckResult::Skip;
		}
		return StickerSetCheckResult::Write;
	}, _owner->session().data().stickers().emojiSetsOrder());
}

void Account::importOldRecentStickers() {
	using SetFlag = Data::StickersSetFlag;

	if (!_recentStickersKeyOld) {
		return;
	}

	FileReadDescriptor stickers;
	if (!ReadEncryptedFile(stickers, _recentStickersKeyOld, _basePath, _localKey)) {
		ClearKey(_recentStickersKeyOld, _basePath);
		_recentStickersKeyOld = 0;
		writeMapDelayed();
		return;
	}

	auto &sets = _owner->session().data().stickers().setsRef();
	sets.clear();

	auto &order = _owner->session().data().stickers().setsOrderRef();
	order.clear();

	auto &recent = cRefRecentStickers();
	recent.clear();

	const auto def = sets.emplace(
		Data::Stickers::DefaultSetId,
		std::make_unique<Data::StickersSet>(
			&_owner->session().data(),
			Data::Stickers::DefaultSetId,
			uint64(0), // accessHash
			uint64(0), // hash
			tr::lng_stickers_default_set(tr::now),
			QString(),
			0, // count
			(SetFlag::Official | SetFlag::Installed | SetFlag::Special),
			kDefaultStickerInstallDate)).first->second.get();
	const auto custom = sets.emplace(
		Data::Stickers::CustomSetId,
		std::make_unique<Data::StickersSet>(
			&_owner->session().data(),
			Data::Stickers::CustomSetId,
			uint64(0), // accessHash
			uint64(0), // hash
			u"Custom stickers"_q,
			QString(),
			0, // count
			(SetFlag::Installed | SetFlag::Special),
			kDefaultStickerInstallDate)).first->second.get();

	QMap<uint64, bool> read;
	while (!stickers.stream.atEnd()) {
		quint64 id, access;
		QString name, mime, alt;
		qint32 date, dc, size, width, height, type;
		qint16 value;
		stickers.stream >> id >> value >> access >> date >> name >> mime >> dc >> size >> width >> height >> type;
		if (stickers.version >= 7021) {
			stickers.stream >> alt;
		}
		if (!value || read.contains(id)) continue;
		read.insert(id, true);

		QVector<MTPDocumentAttribute> attributes;
		if (!name.isEmpty()) attributes.push_back(MTP_documentAttributeFilename(MTP_string(name)));
		if (type == AnimatedDocument) {
			attributes.push_back(MTP_documentAttributeAnimated());
		} else if (type == StickerDocument) {
			attributes.push_back(MTP_documentAttributeSticker(MTP_flags(0), MTP_string(alt), MTP_inputStickerSetEmpty(), MTPMaskCoords()));
		}
		if (width > 0 && height > 0) {
			attributes.push_back(MTP_documentAttributeImageSize(MTP_int(width), MTP_int(height)));
		}

		const auto doc = _owner->session().data().document(
			id,
			access,
			QByteArray(),
			date,
			attributes,
			mime,
			InlineImageLocation(),
			ImageWithLocation(), // thumbnail
			ImageWithLocation(), // videoThumbnail
			false, // isPremiumSticker
			dc,
			size);
		if (!doc->sticker()) {
			continue;
		}

		if (value > 0) {
			def->stickers.push_back(doc);
			++def->count;
		} else {
			custom->stickers.push_back(doc);
			++custom->count;
		}
		if (std::abs(value) > 1
			&& (recent.size()
				< _owner->session().serverConfig().stickersRecentLimit)) {
			recent.push_back({ doc, ushort(std::abs(value)) });
		}
	}
	if (def->stickers.isEmpty()) {
		sets.remove(Data::Stickers::DefaultSetId);
	} else {
		order.push_front(Data::Stickers::DefaultSetId);
	}
	if (custom->stickers.isEmpty()) {
		sets.remove(Data::Stickers::CustomSetId);
	}

	writeInstalledStickers();
	writeSessionSettings();

	ClearKey(_recentStickersKeyOld, _basePath);
	_recentStickersKeyOld = 0;
	writeMapDelayed();
}

void Account::readInstalledStickers() {
	DEBUG_LOG(("Init: Read installed sticker sets."));

	if (!_installedStickersKey) {
		return importOldRecentStickers();
	}

	readStickerSets(
		_installedStickersKey,
		&_owner->session().data().stickers().setsOrderRef(),
		Data::StickersSetFlag::Installed);
}

void Account::readRecentStickers() {
	DEBUG_LOG(("Init: Read recent stickers."));

	readStickerSets(_recentStickersKey);
}

void Account::readRecentMasks() {
	DEBUG_LOG(("Init: Read recent masks."));

	readStickerSets(_recentMasksKey);
}

void Account::readFavedStickers() {
	DEBUG_LOG(("Init: Read faved masks."));

	readStickerSets(_favedStickersKey);
}

void Account::readArchivedStickers() {
	DEBUG_LOG(("Init: Read archived stickers."));

	// TODO: refactor to support for multiple accounts.
	static bool archivedStickersRead = false;
	if (!archivedStickersRead) {
		readStickerSets(
			_archivedStickersKey,
			&_owner->session().data().stickers().archivedSetsOrderRef());
		archivedStickersRead = true;
	}
}

void Account::readArchivedMasks() {
	DEBUG_LOG(("Init: Read archived masks."));

	// TODO: refactor to support for multiple accounts.
	static bool archivedMasksRead = false;
	if (!archivedMasksRead) {
		readStickerSets(
			_archivedMasksKey,
			&_owner->session().data().stickers().archivedMaskSetsOrderRef());
		archivedMasksRead = true;
	}
}

void Account::readInstalledMasks() {
	DEBUG_LOG(("Init: Read installed masks."));

	readStickerSets(
		_installedMasksKey,
		&_owner->session().data().stickers().maskSetsOrderRef(),
		Data::StickersSetFlag::Installed);
}

void Account::readInstalledCustomEmoji() {
	DEBUG_LOG(("Init: Read installed emoji sets."));

	readStickerSets(
		_installedCustomEmojiKey,
		&_owner->session().data().stickers().emojiSetsOrderRef(),
		Data::StickersSetFlag::Installed);
}

void Account::writeSavedGifs() {
	_preloadedStickerSets.remove(_savedGifsKey);
	const auto &saved = _owner->session().data().stickers().savedGifs();
	if (saved.isEmpty()) {
		if (_savedGifsKey) {
			ClearKey(_savedGifsKey, _basePath);
			_savedGifsKey = 0;
			writeMapDelayed();
		}
	} else {
		quint32 size = sizeof(quint32); // count
		for (const auto gif : saved) {
			size += Serialize::Document::sizeInStream(gif);
		}

		if (!_savedGifsKey) {
			_savedGifsKey = GenerateKey(_basePath);
			writeMapQueued();
		}
		EncryptedDescriptor data(size);
		data.stream << quint32(saved.size());
		for (const auto gif : saved) {
			Serialize::Document::writeToStream(data.stream, gif);
		}
		FileWriteDescriptor file(_savedGifsKey, _basePath);
		file.writeEncrypted(data, _localKey);
	}
}

void Account::readSavedGifs() {
	DEBUG_LOG(("Init: Read saved GIFs."));

	const auto file = _preloadedStickerSets.take(
		_savedGifsKey).value_or(nullptr);
	if (!file) {
		return;
	}
	auto &gifs = *file;
	auto &saved = _owner->session().data().stickers().savedGifsRef();
	const auto failed = [&] {
		ClearKey(_savedGifsKey, _basePath);
		_savedGifsKey = 0;
		writeMapDelayed();
		saved.clear();
	};
	saved.clear();

	auto cnt = quint32();
	gifs.stream >> cnt;
	if (!CheckStreamStatus(gifs.stream)
		|| cnt > gifs.buffer.bytesAvailable() / qint64(sizeof(quint64))) {
		return failed();
	}
	saved.reserve(cnt);
	OrderedSet<DocumentId> read;
	for (uint32 i = 0; i < cnt; ++i) {
		auto document = Serialize::Document::readFromStream(
			&_owner->session(),
			gifs.version,
			gifs.stream);
		if (!CheckStreamStatus(gifs.stream)) {
			return failed();
		} else if (!document || !document->isGifv()) {
			continue;
		}

		if (read.contains(document->id)) continue;
		read.insert(document->id);

		saved.push_back(document);
	}
}

void Account::writeRecentHashtagsAndBots() {
	const auto &bots = _owner->session().recentInlineBots().list();
	const auto &write = _recentSentHashtags;
	const auto &search = _recentSearchHashtags;

	if (write.isEmpty() && search.isEmpty() && bots.empty()) {
		if (_recentHashtagsAndBotsKey) {
			ClearKey(_recentHashtagsAndBotsKey, _basePath);
			_recentHashtagsAndBotsKey = 0;
			writeMapDelayed();
		}
		return;
	}
	if (!_recentHashtagsAndBotsKey) {
		_recentHashtagsAndBotsKey = GenerateKey(_basePath);
		writeMapQueued();
	}
	quint32 size = sizeof(quint32) * 3, writeCnt = 0, searchCnt = 0, botsCnt = bots.size();
	for (auto i = write.cbegin(), e = write.cend(); i != e; ++i) {
		if (!i->first.isEmpty()) {
			size += Serialize::stringSize(i->first) + sizeof(quint16);
			++writeCnt;
		}
	}
	for (auto i = search.cbegin(), e = search.cend(); i != e; ++i) {
		if (!i->first.isEmpty()) {
			size += Serialize::stringSize(i->first) + sizeof(quint16);
			++searchCnt;
		}
	}
	for (auto i = bots.cbegin(), e = bots.cend(); i != e; ++i) {
		size += Serialize::peerSize(*i);
	}

	EncryptedDescriptor data(size);
	data.stream << quint32(writeCnt) << quint32(searchCnt);
	for (auto i = write.cbegin(), e = write.cend(); i != e; ++i) {
		if (!i->first.isEmpty()) data.stream << i->first << quint16(i->second);
	}
	for (auto i = search.cbegin(), e = search.cend(); i != e; ++i) {
		if (!i->first.isEmpty()) data.stream << i->first << quint16(i->second);
	}
	data.stream << quint32(botsCnt);
	for (auto i = bots.cbegin(), e = bots.cend(); i != e; ++i) {
		Serialize::writePeer(data.stream, *i);
	}
	FileWriteDescriptor file(_recentHashtagsAndBotsKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

void Account::readRecentHashtagsAndBots() {
	if (_recentHashtagsAndBotsWereRead) return;
	_recentHashtagsAndBotsWereRead = true;

	if (!_recentHashtagsAndBotsKey) return;

	FileReadDescriptor hashtags;
	if (!ReadEncryptedFile(hashtags, _recentHashtagsAndBotsKey, _basePath, _localKey)) {
		ClearKey(_recentHashtagsAndBotsKey, _basePath);
		_recentHashtagsAndBotsKey = 0;
		writeMapDelayed();
		return;
	}

	quint32 writeCount = 0, searchCount = 0, botsCount = 0;
	hashtags.stream >> writeCount >> searchCount;

	QString tag;
	quint16 count;

	RecentHashtagPack write, search;
	std::vector<not_null<UserData*>> bots;
	if (writeCount) {
		write.reserve(writeCount);
		for (uint32 i = 0; i < writeCount; ++i) {
			hashtags.stream >> tag >> count;
			write.push_back({ tag.trimmed(), count });
		}
	}
	if (searchCount) {
		search.reserve(searchCount);
		for (uint32 i = 0; i < searchCount; ++i) {
			hashtags.stream >> tag >> count;
			search.push_back({ tag.trimmed(), count });
		}
	}
	_recentSentHashtags = std::move(write);
	_recentSearchHashtags = std::move(search);

	if (!hashtags.stream.atEnd()) {
		hashtags.stream >> botsCount;
		if (botsCount) {
			bots.reserve(botsCount);
			for (auto i = 0; i < botsCount; ++i) {
				const auto peer = Serialize::readPeer(
					&_owner->session(),
					hashtags.version,
					hashtags.stream);
				if (!peer) {
					return; // Broken data.
				} else if (peer->isUser()
					&& peer->asUser()->isBot()
					&& !peer->asUser()->botInfo->inlinePlaceholder.isEmpty()
					&& !peer->asUser()->username().isEmpty()) {
					const auto user = peer->asUser();
					if (ranges::find(bots, not_null{ user }) == end(bots)) {
						bots.push_back(user);
					}
				}
			}
		}
		_owner->session().recentInlineBots().applyLocal(std::move(bots));
	}
}

void Account::saveRecentHashtags(
		RecentHashtagPack &recent,
		const QString &text) {
	auto found = false;
	auto m = QRegularExpressionMatch();
	for (auto i = 0, next = 0
		; (m = TextUtilities::RegExpHashtag(false).match(text, i)).hasMatch()
		; i = next) {
		i = m.capturedStart();
		next = m.capturedEnd();
		if (m.hasMatch()) {
			if (!m.capturedView(1).isEmpty()) {
				++i;
			}
			if (!m.capturedView(2).isEmpty()) {
				--next;
			}
		}
		const auto tag = text.mid(i + 1, next - i - 1);
		if (TextUtilities::RegExpHashtagExclude().match(tag).hasMatch()) {
			continue;
		}
		if (!found) {
			readRecentHashtagsAndBots();
			found = true;
		}
		Local::incrementRecentHashtag(recent, tag);
	}
	if (found) {
		writeRecentHashtagsAndBots();
	}
}

void Account::removeRecentHashtag(
		RecentHashtagPack &recent,
		const QString &tag) {
	readRecentHashtagsAndBots();
	const auto removed = recent.removeIf([&](const auto &entry) {
		return entry.first == tag;
	});
	if (removed) {
		writeRecentHashtagsAndBots();
	}
}

void Account::saveRecentSentHashtags(const QString &text) {
	saveRecentHashtags(_recentSentHashtags, text);
}

void Account::saveRecentSearchHashtags(const QString &text) {
	saveRecentHashtags(_recentSearchHashtags, text);
}

const RecentHashtagPack &Account::recentSentHashtags() {
	readRecentHashtagsAndBots();
	return _recentSentHashtags;
}

const RecentHashtagPack &Account::recentSearchHashtags() {
	readRecentHashtagsAndBots();
	return _recentSearchHashtags;
}

void Account::removeRecentSentHashtag(const QString &tag) {
	removeRecentHashtag(_recentSentHashtags, tag);
}

void Account::removeRecentSearchHashtag(const QString &tag) {
	removeRecentHashtag(_recentSearchHashtags, tag);
}

void Account::writeExportSettings(const Export::Settings &settings) {
	const auto check = Export::Settings();
	if (settings.types == check.types
		&& settings.fullChats == check.fullChats
		&& settings.media.types == check.media.types
		&& settings.media.sizeLimit == check.media.sizeLimit
		&& settings.path == check.path
		&& settings.format == check.format
		&& settings.availableAt == check.availableAt
		&& !settings.hasDateLimits()
		&& !settings.onlySinglePeer()) {
		if (_exportSettingsKey) {
			ClearKey(_exportSettingsKey, _basePath);
			_exportSettingsKey = 0;
			writeMapDelayed();
		}
		return;
	}
	if (!_exportSettingsKey) {
		_exportSettingsKey = GenerateKey(_basePath);
		writeMapQueued();
	}
	quint32 size = sizeof(quint32) * 6
		+ Serialize::stringSize(settings.path)
		+ sizeof(qint32) * 2 + sizeof(quint64);
	EncryptedDescriptor data(size);
	data.stream
		<< quint32(settings.types)
		<< quint32(settings.fullChats)
		<< quint32(settings.media.types)
		<< quint32(settings.media.sizeLimit)
		<< quint32(settings.format)
		<< settings.path
		<< quint32(settings.availableAt);
	settings.singlePeer.match([&](const MTPDinputPeerUser &user) {
		data.stream
			<< kSinglePeerTypeUser
			<< quint64(user.vuser_id().v)
			<< quint64(user.vaccess_hash().v);
	}, [&](const MTPDinputPeerChat & chat) {
		data.stream << kSinglePeerTypeChat << quint64(chat.vchat_id().v);
	}, [&](const MTPDinputPeerChannel & channel) {
		data.stream
			<< kSinglePeerTypeChannel
			<< quint64(channel.vchannel_id().v)
			<< quint64(channel.vaccess_hash().v);
	}, [&](const MTPDinputPeerSelf &) {
		data.stream << kSinglePeerTypeSelf;
	}, [&](const MTPDinputPeerEmpty &) {
		data.stream << kSinglePeerTypeEmpty;
	}, [&](const MTPDinputPeerUserFromMessage &) {
		Unexpected("From message peer in single peer export settings.");
	}, [&](const MTPDinputPeerChannelFromMessage &) {
		Unexpected("From message peer in single peer export settings.");
	});
	data.stream << qint32(settings.singlePeerFrom);
	data.stream << qint32(settings.singlePeerTill);
	if (settings.onlySingleTopic()) {
		data.stream << qint32(settings.singleTopicRootId);
		data.stream << settings.singleTopicTitle;
	}

	FileWriteDescriptor file(_exportSettingsKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

Export::Settings Account::readExportSettings() {
	if (!_exportSettingsKey) {
		return {};
	}

	FileReadDescriptor file;
	if (!ReadEncryptedFile(file, _exportSettingsKey, _basePath, _localKey)) {
		ClearKey(_exportSettingsKey, _basePath);
		_exportSettingsKey = 0;
		writeMapDelayed();
		return {};
	}

	quint32 types = 0, fullChats = 0;
	quint32 mediaTypes = 0, mediaSizeLimit = 0;
	quint32 format = 0, availableAt = 0;
	QString path;
	qint32 singlePeerType = 0, singlePeerBareIdOld = 0;
	quint64 singlePeerBareId = 0;
	quint64 singlePeerAccessHash = 0;
	qint32 singlePeerFrom = 0, singlePeerTill = 0;
	file.stream
		>> types
		>> fullChats
		>> mediaTypes
		>> mediaSizeLimit
		>> format
		>> path
		>> availableAt;
	if (!file.stream.atEnd()) {
		file.stream >> singlePeerType;
		switch (singlePeerType) {
		case kSinglePeerTypeUserOld:
		case kSinglePeerTypeChannelOld: {
			file.stream >> singlePeerBareIdOld >> singlePeerAccessHash;
		} break;
		case kSinglePeerTypeChatOld: file.stream >> singlePeerBareIdOld; break;

		case kSinglePeerTypeUser:
		case kSinglePeerTypeChannel: {
			file.stream >> singlePeerBareId >> singlePeerAccessHash;
		} break;
		case kSinglePeerTypeChat: file.stream >> singlePeerBareId; break;
		case kSinglePeerTypeSelf:
		case kSinglePeerTypeEmpty: break;
		default: return Export::Settings();
		}
	}
	if (!file.stream.atEnd()) {
		file.stream >> singlePeerFrom >> singlePeerTill;
	}
	auto result = Export::Settings();
	result.types = Export::Settings::Types::from_raw(types);
	result.fullChats = Export::Settings::Types::from_raw(fullChats);
	result.media.types = Export::MediaSettings::Types::from_raw(mediaTypes);
	result.media.sizeLimit = mediaSizeLimit;
	result.format = Export::Output::Format(format);
	result.path = path;
	result.availableAt = availableAt;
	result.singlePeer = [&] {
		switch (singlePeerType) {
		case kSinglePeerTypeUserOld:
			return MTP_inputPeerUser(
				MTP_long(singlePeerBareIdOld),
				MTP_long(singlePeerAccessHash));
		case kSinglePeerTypeChatOld:
			return MTP_inputPeerChat(MTP_long(singlePeerBareIdOld));
		case kSinglePeerTypeChannelOld:
			return MTP_inputPeerChannel(
				MTP_long(singlePeerBareIdOld),
				MTP_long(singlePeerAccessHash));

		case kSinglePeerTypeUser:
			return MTP_inputPeerUser(
				MTP_long(singlePeerBareId),
				MTP_long(singlePeerAccessHash));
		case kSinglePeerTypeChat:
			return MTP_inputPeerChat(MTP_long(singlePeerBareId));
		case kSinglePeerTypeChannel:
			return MTP_inputPeerChannel(
				MTP_long(singlePeerBareId),
				MTP_long(singlePeerAccessHash));
		case kSinglePeerTypeSelf:
			return MTP_inputPeerSelf();
		case kSinglePeerTypeEmpty:
			return MTP_inputPeerEmpty();
		}
		Unexpected("Type in export data single peer.");
	}();
	result.singlePeerFrom = singlePeerFrom;
	result.singlePeerTill = singlePeerTill;
	if (!file.stream.atEnd()) {
		file.stream >> result.singleTopicRootId;
	}
	if (!file.stream.atEnd()) {
		file.stream >> result.singleTopicTitle;
	}
	return (file.stream.status() == QDataStream::Ok && result.validate())
		? result
		: Export::Settings();
}

void Account::setMediaLastPlaybackPosition(DocumentId id, crl::time time) {
	auto &map = _mediaLastPlaybackPosition;
	const auto i = ranges::find(
		map,
		id,
		&std::pair<DocumentId, crl::time>::first);
	if (i != map.end()) {
		if (time > 0) {
			if (i->second == time) {
				return;
			}
			i->second = time;
			std::rotate(i, i + 1, map.end());
		} else {
			map.erase(i);
		}
	} else if (time > 0) {
		if (map.size() >= kMaxSavedPlaybackPositions) {
			map.erase(map.begin());
		}
		map.emplace_back(id, time);
	}
	writeMediaLastPlaybackPositions();
}

crl::time Account::mediaLastPlaybackPosition(DocumentId id) const {
	const_cast<Account*>(this)->readMediaLastPlaybackPositions();
	const auto i = ranges::find(
		_mediaLastPlaybackPosition,
		id,
		&std::pair<DocumentId, crl::time>::first);
	return (i != _mediaLastPlaybackPosition.end()) ? i->second : 0;
}

void Account::writeMediaLastPlaybackPositions() {
	if (_mediaLastPlaybackPosition.empty()) {
		if (_mediaLastPlaybackPositionsKey) {
			ClearKey(_mediaLastPlaybackPositionsKey, _basePath);
			_mediaLastPlaybackPositionsKey = 0;
			writeMapDelayed();
		}
		return;
	}
	if (!_mediaLastPlaybackPositionsKey) {
		_mediaLastPlaybackPositionsKey = GenerateKey(_basePath);
		writeMapQueued();
	}
	quint32 size = sizeof(quint32)
		+ _mediaLastPlaybackPosition.size() * sizeof(quint64) * 2;
	EncryptedDescriptor data(size);
	data.stream << quint32(_mediaLastPlaybackPosition.size());
	for (const auto &[id, time] : _mediaLastPlaybackPosition) {
		data.stream << quint64(id) << qint64(time);
	}

	FileWriteDescriptor file(_mediaLastPlaybackPositionsKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

void Account::readMediaLastPlaybackPositions() {
	if (_mediaLastPlaybackPositionsRead) {
		return;
	}
	_mediaLastPlaybackPositionsRead = true;
	if (!_mediaLastPlaybackPositionsKey) {
		return;
	}

	FileReadDescriptor file;
	if (!ReadEncryptedFile(
			file,
			_mediaLastPlaybackPositionsKey,
			_basePath,
			_localKey)) {
		ClearKey(_mediaLastPlaybackPositionsKey, _basePath);
		_mediaLastPlaybackPositionsKey = 0;
		writeMapDelayed();
		return;
	}

	quint32 size = 0;
	file.stream >> size;
	for (auto i = 0; i < size; ++i) {
		quint64 id = 0;
		qint64 time = 0;
		file.stream >> id >> time;
		_mediaLastPlaybackPosition.emplace_back(DocumentId(id), time);
	}
}

void Account::writeSearchSuggestionsDelayed() {
	Expects(_owner->sessionExists());

	if (!_writeSearchSuggestionsTimer.isActive()) {
		_writeSearchSuggestionsTimer.callOnce(kWriteSearchSuggestionsDelay);
	}
}

void Account::writeSearchSuggestionsIfNeeded() {
	if (_writeSearchSuggestionsTimer.isActive()) {
		_writeSearchSuggestionsTimer.cancel();
		writeSearchSuggestions();
	}
}

void Account::writeSearchSuggestions() {
	Expects(_owner->sessionExists());

	const auto top = _owner->session().topPeers().serialize();
	const auto recent = _owner->session().recentPeers().serialize();
	const auto settingsSearches
		= _owner->session().recentSettingsSearches().serialize();
	const auto guestChatBots
		= _owner->session().topGuestChatBots().serialize();
	const auto moneyRecipients
		= _owner->session().recentMoneyRecipients().serialize();
	if (top.isEmpty()
		&& recent.isEmpty()
		&& settingsSearches.isEmpty()
		&& guestChatBots.isEmpty()
		&& moneyRecipients.isEmpty()) {
		if (_searchSuggestionsKey) {
			ClearKey(_searchSuggestionsKey, _basePath);
			_searchSuggestionsKey = 0;
			writeMapDelayed();
		}
		return;
	}
	if (!_searchSuggestionsKey) {
		_searchSuggestionsKey = GenerateKey(_basePath);
		writeMapQueued();
	}
	quint32 size = Serialize::bytearraySize(top)
		+ Serialize::bytearraySize(recent)
		+ Serialize::bytearraySize(settingsSearches)
		+ Serialize::bytearraySize(guestChatBots)
		+ Serialize::bytearraySize(moneyRecipients);
	EncryptedDescriptor data(size);
	data.stream
		<< top
		<< recent
		<< settingsSearches
		<< guestChatBots
		<< moneyRecipients;

	FileWriteDescriptor file(_searchSuggestionsKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

void Account::readSearchSuggestions() {
	if (_searchSuggestionsRead) {
		return;
	}
	_searchSuggestionsRead = true;
	if (!_searchSuggestionsKey) {
		DEBUG_LOG(("Suggestions: No key."));
		return;
	}

	FileReadDescriptor suggestions;
	if (!ReadEncryptedFile(suggestions, _searchSuggestionsKey, _basePath, _localKey)) {
		DEBUG_LOG(("Suggestions: Could not read file."));
		ClearKey(_searchSuggestionsKey, _basePath);
		_searchSuggestionsKey = 0;
		writeMapDelayed();
		return;
	}

	auto top = QByteArray();
	auto recent = QByteArray();
	auto settingsSearches = QByteArray();
	auto guestChatBots = QByteArray();
	auto moneyRecipients = QByteArray();
	suggestions.stream >> top >> recent;
	if (!suggestions.stream.atEnd()) {
		suggestions.stream >> settingsSearches;
	}
	if (!suggestions.stream.atEnd()) {
		suggestions.stream >> guestChatBots;
	}
	if (!suggestions.stream.atEnd()) {
		suggestions.stream >> moneyRecipients;
	}
	if (CheckStreamStatus(suggestions.stream)) {
		_owner->session().topPeers().applyLocal(top);
		_owner->session().recentPeers().applyLocal(recent);
		_owner->session().recentSettingsSearches().applyLocal(
			settingsSearches);
		_owner->session().topGuestChatBots().applyLocal(guestChatBots);
		_owner->session().recentMoneyRecipients().applyLocal(moneyRecipients);
	} else {
		DEBUG_LOG(("Suggestions: Could not read content."));
	}
}

void Account::writeSelf() {
	writeMapDelayed();
}

void Account::readSelf(
		not_null<Main::Session*> session,
		const QByteArray &serialized,
		int32 streamVersion) {
	QDataStream stream(serialized);
	const auto user = session->user();
	const auto wasLoadedStatus = user->loadedStatus();
	user->setLoadedStatus(PeerData::LoadedStatus::Not);
	const auto self = Serialize::readPeer(
		session,
		streamVersion,
		stream);
	if (!self || !self->isSelf() || self != user) {
		user->setLoadedStatus(wasLoadedStatus);
		return;
	}

	QString about;
	stream >> about;
	if (CheckStreamStatus(stream)) {
		self->asUser()->setAbout(about);
	}
}

void Account::writeTrustedPeers() {
	if (_trustedPeers.empty() && _trustedPayPerMessage.empty()) {
		if (_trustedPeersKey) {
			ClearKey(_trustedPeersKey, _basePath);
			_trustedPeersKey = 0;
			writeMapDelayed();
		}
		return;
	}
	if (!_trustedPeersKey) {
		_trustedPeersKey = GenerateKey(_basePath);
		writeMapQueued();
	}
	quint32 size = sizeof(qint32)
		+ _trustedPeers.size() * sizeof(quint64)
		+ sizeof(qint32)
		+ _trustedPayPerMessage.size() * (sizeof(quint64) + sizeof(qint32));
	EncryptedDescriptor data(size);
	data.stream << qint32(_trustedPeers.size());
	for (const auto &[peerId, mask] : _trustedPeers) {
		// value: 8 bit mask, 56 bit peer_id.
		auto value = SerializePeerId(peerId);
		Assert((value >> 56) == 0);
		value |= (quint64(mask) << 56);
		data.stream << value;
	}
	data.stream << qint32(_trustedPayPerMessage.size());
	for (const auto &[peerId, stars] : _trustedPayPerMessage) {
		data.stream << SerializePeerId(peerId) << qint32(stars);
	}

	FileWriteDescriptor file(_trustedPeersKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

void Account::readTrustedPeers() {
	if (_trustedPeersRead) {
		return;
	}
	_trustedPeersRead = true;
	if (!_trustedPeersKey) {
		return;
	}

	FileReadDescriptor trusted;
	if (!ReadEncryptedFile(trusted, _trustedPeersKey, _basePath, _localKey)) {
		ClearKey(_trustedPeersKey, _basePath);
		_trustedPeersKey = 0;
		writeMapDelayed();
		return;
	}

	qint32 trustedCount = 0;
	trusted.stream >> trustedCount;
	for (int i = 0; i < trustedCount; ++i) {
		auto value = quint64();
		trusted.stream >> value;
		const auto mask = base::flags<PeerTrustFlag>::from_raw(
			uchar(value >> 56));
		const auto peerIdSerialized = value & ~(0xFFULL << 56);
		const auto peerId = DeserializePeerId(peerIdSerialized);
		_trustedPeers.emplace(peerId, mask);
	}
	if (trusted.stream.atEnd()) {
		return;
	}
	qint32 payPerMessageCount = 0;
	trusted.stream >> payPerMessageCount;
	for (int i = 0; i < payPerMessageCount; ++i) {
		auto value = quint64();
		auto stars = qint32();
		trusted.stream >> value >> stars;
		_trustedPayPerMessage.emplace(DeserializePeerId(value), stars);
	}
}

void Account::markPeerTrustedOpenGame(PeerId peerId) {
	if (isPeerTrustedOpenGame(peerId)) {
		return;
	}
	const auto i = _trustedPeers.find(peerId);
	if (i == end(_trustedPeers)) {
		_trustedPeers.emplace(peerId, PeerTrustFlag());
	} else {
		i->second &= ~PeerTrustFlag::NoOpenGame;
	}
	writeTrustedPeers();
}

bool Account::isPeerTrustedOpenGame(PeerId peerId) {
	readTrustedPeers();
	const auto i = _trustedPeers.find(peerId);
	return (i != end(_trustedPeers))
		&& ((i->second & PeerTrustFlag::NoOpenGame) == 0);
}

void Account::markPeerTrustedPayment(PeerId peerId) {
	if (isPeerTrustedPayment(peerId)) {
		return;
	}
	const auto i = _trustedPeers.find(peerId);
	if (i == end(_trustedPeers)) {
		_trustedPeers.emplace(
			peerId,
			PeerTrustFlag::NoOpenGame | PeerTrustFlag::Payment);
	} else {
		i->second |= PeerTrustFlag::Payment;
	}
	writeTrustedPeers();
}

bool Account::isPeerTrustedPayment(PeerId peerId) {
	readTrustedPeers();
	const auto i = _trustedPeers.find(peerId);
	return (i != end(_trustedPeers))
		&& ((i->second & PeerTrustFlag::Payment) != 0);
}

void Account::markPeerTrustedOpenWebView(PeerId peerId) {
	if (isPeerTrustedOpenWebView(peerId)) {
		return;
	}
	const auto i = _trustedPeers.find(peerId);
	if (i == end(_trustedPeers)) {
		_trustedPeers.emplace(
			peerId,
			PeerTrustFlag::NoOpenGame | PeerTrustFlag::OpenWebView);
	} else {
		i->second |= PeerTrustFlag::OpenWebView;
	}
	writeTrustedPeers();
}

bool Account::isPeerTrustedOpenWebView(PeerId peerId) {
	readTrustedPeers();
	const auto i = _trustedPeers.find(peerId);
	return (i != end(_trustedPeers))
		&& ((i->second & PeerTrustFlag::OpenWebView) != 0);
}

void Account::markPeerTrustedPayForMessage(
		PeerId peerId,
		int starsPerMessage) {
	if (isPeerTrustedPayForMessage(peerId, starsPerMessage)) {
		return;
	}
	const auto i = _trustedPayPerMessage.find(peerId);
	if (i == end(_trustedPayPerMessage)) {
		_trustedPayPerMessage.emplace(peerId, starsPerMessage);
	} else {
		i->second = starsPerMessage;
	}
	writeTrustedPeers();
}

bool Account::isPeerTrustedPayForMessage(
		PeerId peerId,
		int starsPerMessage) {
	if (starsPerMessage <= 0) {
		return true;
	}
	readTrustedPeers();
	const auto i = _trustedPayPerMessage.find(peerId);
	return (i != end(_trustedPayPerMessage))
		&& (i->second >= starsPerMessage);
}

void Account::clearPeerTrustedPayForMessage(PeerId peerId) {
	readTrustedPeers();
	if (_trustedPayPerMessage.remove(peerId)) {
		writeTrustedPeers();
	}
}

void Account::enforceModernStorageIdBots() {
	if (_webviewStorageIdBots.token.isEmpty()) {
		_webviewStorageIdBots.token = QByteArray::fromStdString(
			Webview::GenerateStorageToken());
		writeMapDelayed();
	}
}

Webview::StorageId Account::resolveStorageIdBots() {
	if (!_webviewStorageIdBots) {
		auto &token = _webviewStorageIdBots.token;
		const auto legacy = Webview::LegacyStorageIdToken();
		if (token.isEmpty()) {
			auto legacyTaken = false;
			const auto &list = _owner->domain().accounts();
			for (const auto &[index, account] : list) {
				if (account.get() != _owner.get()) {
					const auto &id = account->local()._webviewStorageIdBots;
					if (id.token == legacy) {
						legacyTaken = true;
						break;
					}
				}
			}
			token = legacyTaken
				? QByteArray::fromStdString(Webview::GenerateStorageToken())
				: legacy;
			writeMapDelayed();
		}
		_webviewStorageIdBots.path = (token == legacy)
			? (BaseGlobalPath() + u"webview"_q)
			: (_databasePath + u"wvbots"_q);
	}
	return _webviewStorageIdBots;
}

Webview::StorageId Account::resolveStorageIdOther() {
	if (!_webviewStorageIdOther) {
		if (_webviewStorageIdOther.token.isEmpty()) {
			_webviewStorageIdOther.token = QByteArray::fromStdString(
				Webview::GenerateStorageToken());
			writeMapDelayed();
		}
		_webviewStorageIdOther.path = _databasePath + u"wvother"_q;
	}
	return _webviewStorageIdOther;
}

QImage Account::readRoundPlaceholder() {
	if (!_roundPlaceholder.isNull()) {
		return _roundPlaceholder;
	} else if (!_roundPlaceholderKey) {
		return QImage();
	}

	FileReadDescriptor placeholder;
	if (!ReadEncryptedFile(
			placeholder,
			_roundPlaceholderKey,
			_basePath,
			_localKey)) {
		ClearKey(_roundPlaceholderKey, _basePath);
		_roundPlaceholderKey = 0;
		writeMapDelayed();
		return QImage();
	}

	auto bytes = QByteArray();
	placeholder.stream >> bytes;
	_roundPlaceholder = Images::Read({ .content = bytes }).image;
	return _roundPlaceholder;
}

void Account::writeRoundPlaceholder(const QImage &placeholder) {
	if (placeholder.isNull()) {
		return;
	}
	_roundPlaceholder = placeholder;

	auto bytes = QByteArray();
	auto buffer = QBuffer(&bytes);
	placeholder.save(&buffer, "JPG", 87);

	quint32 size = Serialize::bytearraySize(bytes);
	if (!_roundPlaceholderKey) {
		_roundPlaceholderKey = GenerateKey(_basePath);
		writeMapQueued();
	}
	EncryptedDescriptor data(size);
	data.stream << bytes;
	FileWriteDescriptor file(_roundPlaceholderKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

QByteArray Account::readInlineBotsDownloads() {
	if (_inlineBotsDownloadsRead) {
		return QByteArray();
	}
	_inlineBotsDownloadsRead = true;
	if (!_inlineBotsDownloadsKey) {
		return QByteArray();
	}

	FileReadDescriptor inlineBotsDownloads;
	if (!ReadEncryptedFile(
			inlineBotsDownloads,
			_inlineBotsDownloadsKey,
			_basePath,
			_localKey)) {
		ClearKey(_inlineBotsDownloadsKey, _basePath);
		_inlineBotsDownloadsKey = 0;
		writeMapDelayed();
		return QByteArray();
	}

	auto bytes = QByteArray();
	inlineBotsDownloads.stream >> bytes;
	return bytes;
}

void Account::writeInlineBotsDownloads(const QByteArray &bytes) {
	if (!_inlineBotsDownloadsKey) {
		_inlineBotsDownloadsKey = GenerateKey(_basePath);
		writeMapQueued();
	}
	quint32 size = Serialize::bytearraySize(bytes);
	EncryptedDescriptor data(size);
	data.stream << bytes;
	FileWriteDescriptor file(_inlineBotsDownloadsKey, _basePath);
	file.writeEncrypted(data, _localKey);
}

void Account::writeBotStorage(PeerId botId, const QByteArray &serialized) {
	if (serialized.isEmpty()) {
		auto i = _botStoragesMap.find(botId);
		if (i != _botStoragesMap.cend()) {
			ClearKey(i->second, _basePath);
			_botStoragesMap.erase(i);
			writeMapDelayed();
		}
		_botStoragesNotReadMap.remove(botId);
		return;
	}

	auto i = _botStoragesMap.find(botId);
	if (i == _botStoragesMap.cend()) {
		i = _botStoragesMap.emplace(botId, GenerateKey(_basePath)).first;
		writeMapQueued();
	}

	auto size = Serialize::bytearraySize(serialized);

	EncryptedDescriptor data(size);
	data.stream << serialized;

	FileWriteDescriptor file(i->second, _basePath);
	file.writeEncrypted(data, _localKey);

	_botStoragesNotReadMap.remove(botId);
}

std::vector<SecretChatId> Account::secretChatsIds() const {
	auto result = std::vector<SecretChatId>();
	result.reserve(_secretChatsMap.size());
	for (const auto &[id, keys] : _secretChatsMap) {
		result.push_back(id);
	}
	return result;
}

void Account::writeSecretChatsQts(int32 qts) {
	if (_secretChatsQts == qts) {
		return;
	}
	_secretChatsQts = qts;
	writeSecretChatsIndex();
}

Account::SecretChatKeys &Account::ensureSecretChatEntry(SecretChatId id) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()) {
		i = _secretChatsMap.emplace(
			id,
			SecretChatKeys{ .state = GenerateKey(
				_basePath) }).first;
		writeSecretChatsIndex();
	}
	return i->second;
}

std::optional<quint64> Account::writeSecretChatKeys(
		SecretChatId id,
		const QByteArray &keys,
		const QByteArray &stateSnapshot) {
	if (!ensureSecretChatMaster()) {
		LOG(
			("SecretChats Error: could not write the keys of "
				"chat %1: "
			"the master key is locked.").arg(
			rawIdFromSecretChatId(
				id)));
		return std::nullopt;
	}
	const auto newEntry = (
		_secretChatsMap.find(id) == _secretChatsMap.cend());
	auto &entry = ensureSecretChatEntry(id);
	const auto newKeysFile = !entry.keysFile;
	if (newKeysFile) {
		entry.keysFile = GenerateKey(_basePath);
	}
	const auto i = _secretChatKeysWritten.find(id);
	const auto keysUnchanged = (i != _secretChatKeysWritten.cend())
		&& (i->second == keys);
	const auto cached = _secretChatKeysGeneration.find(id);
	const auto cachedGeneration
		= (cached != _secretChatKeysGeneration.cend())
		? cached->second
		: quint64(0);
	const auto snapshot = _secretChatKeysSnapshot.find(id);
	if (keysUnchanged
		&& snapshot != _secretChatKeysSnapshot.cend()
		&& snapshot->second == stateSnapshot) {
		return cachedGeneration;
	}
	const auto generation = keysUnchanged
		? cachedGeneration
		: (cachedGeneration + 1);
	const auto payload = details::FrameSecretChatKeysPayload(
		generation,
		stateSnapshot,
		quint64(entry.mediaCache),
		keys);
	auto file = details::SecretChatKeysFile(
		_basePath + ToFilePart(entry.keysFile),
		*_secretChatMaster,
		id.bare);
	if (!file.write(payload)) {
		if (newEntry) {
			_secretChatsMap.erase(id);
			writeSecretChatsIndex();
		} else if (newKeysFile) {
			entry.keysFile = 0;
		}
		return std::nullopt;
	}
	if (newKeysFile) {
		writeSecretChatsIndex();
	}
	SecretChats::WipeAndClear(_secretChatKeysWritten[id]);
	SecretChats::WipeAndClear(_secretChatKeysSnapshot[id]);
	_secretChatKeysWritten[id] = keys;
	_secretChatKeysSnapshot[id] = stateSnapshot;
	_secretChatKeysGeneration[id] = generation;
	return generation;
}

bool Account::writeSecretChatMediaCacheKey(SecretChatId id) {
	if (!ensureSecretChatMaster()) {
		return false;
	}
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.keysFile) {
		return false;
	}
	const auto keys = _secretChatKeysWritten.find(id);
	if (keys == _secretChatKeysWritten.cend() || keys->second.isEmpty()) {
		return false;
	}
	const auto snapshot = _secretChatKeysSnapshot.find(id);
	const auto generation = _secretChatKeysGeneration.find(id);
	const auto payload = details::FrameSecretChatKeysPayload(
		(generation != _secretChatKeysGeneration.cend())
			? generation->second
			: quint64(0),
		(snapshot != _secretChatKeysSnapshot.cend())
			? snapshot->second
			: QByteArray(),
		quint64(i->second.mediaCache),
		keys->second);
	auto file = details::SecretChatKeysFile(
		_basePath + ToFilePart(i->second.keysFile),
		*_secretChatMaster,
		id.bare);
	return file.write(payload);
}

Account::SecretChatKeysRead Account::readSecretChatKeys(SecretChatId id) {
	using Status = details::FileReadStatus;

	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.keysFile) {
		return { .status = Status::Missing };
	}
	if (!ensureSecretChatMaster()) {
		return { .status = Status::Unreadable };
	}
	auto file = details::SecretChatKeysFile(
		_basePath + ToFilePart(i->second.keysFile),
		*_secretChatMaster,
		id.bare);
	const auto result = file.read();
	if (result.status != Status::Ok) {
		return { .status = result.status };
	}
	auto payload = details::SecretChatKeysPayload();
	if (!details::ParseSecretChatKeysPayload(result.data, payload)) {
		LOG(("SecretChats Error: key file of chat %1 has a bad "
			"payload."
			).arg(rawIdFromSecretChatId(id)));
		return { .status = Status::Damaged };
	}
	SecretChats::WipeAndClear(_secretChatKeysWritten[id]);
	SecretChats::WipeAndClear(_secretChatKeysSnapshot[id]);
	_secretChatKeysWritten[id] = payload.keys;
	_secretChatKeysSnapshot[id] = payload.snapshot;
	_secretChatKeysGeneration[id] = payload.generation;
	if (payload.mediaCache) {
		i->second.mediaCache = FileKey(payload.mediaCache);
	} else if (i->second.mediaCache) {
		(void)writeSecretChatMediaCacheKey(id);
	}
	return {
		.status = Status::Ok,
		.keys = std::move(payload.keys),
		.snapshot = std::move(payload.snapshot),
		.generation = payload.generation,
		.mediaCache = payload.mediaCache
			? FileKey(payload.mediaCache)
			: i->second.mediaCache,
	};
}

bool Account::ensureSecretChatMaster() {
	if (!_secretChatMasterTried) {
		_secretChatMasterTried = true;
		auto master = std::make_unique<details::SecretChatMasterKey>(
			_basePath,
			CreateAccountKeystore(_basePath),
			true);
		const auto passcodeSecret = _owner->domainLocal()
			.secretChatsPasscodeSecret();
		if (master->loadOrCreate(passcodeSecret)) {
			_secretChatMaster = std::move(master);
		} else {
			LOG(("SecretChats Error: master key locked, secret "
				"chats are "
				"locked until the keystore or the passcode "
				"returns."));
		}
	}
	return _secretChatMaster != nullptr;
}

Account::SecretChatsProtection Account::secretChatsProtection() {
	if (_secretChatsIndexUnreadable || !ensureSecretChatMaster()) {
		return SecretChatsProtection::Locked;
	}
	switch (_secretChatMaster->mode()) {
	case details::SecretChatMasterMode::OsKeystore:
		return SecretChatsProtection::OsKeystore;
	case details::SecretChatMasterMode::Passcode:
		return SecretChatsProtection::Passcode;
	case details::SecretChatMasterMode::Locked:
		return SecretChatsProtection::Locked;
	}
	Unexpected("Unknown secret chat master mode.");
}

bool Account::secretChatsAddPasscodeWrapper(
		const QByteArray &currentSecret,
		const QByteArray &newSecret) {
	if (!QFile::exists(_basePath + u"scmk"_q)) {
		return true;
	}
	if (_secretChatMaster && currentSecret.isEmpty()) {
		if (!_secretChatMaster->addPasscodeWrapper(newSecret)) {
			LOG(("SecretChats Error: could not add the passcode "
				"wrapper "
				"to the live master key."));
			return false;
		}
		return true;
	}
	auto master = details::SecretChatMasterKey(
		_basePath,
		CreateAccountKeystore(_basePath),
		true);
	if (!master.loadOrCreate(currentSecret, false)
		&& !master.loadOrCreate(newSecret, false)) {
		if (secretChatsRequiresPasscode()) {
			LOG(("SecretChats Error: could not open the "
				"passcode-only "
				"master key to add a passcode wrapper."));
			return false;
		}
		LOG(("SecretChats Warning: skipping an unreachable master "
			"key "
			"while adding a passcode wrapper."));
		return true;
	}
	if (!master.addPasscodeWrapper(newSecret)) {
		LOG(("SecretChats Error: could not add the passcode "
			"wrapper."));
		return false;
	}
	retrySecretChatMaster();
	return true;
}

bool Account::secretChatsRefreshWrappers(
		const QByteArray &passcodeSecret) {
	if (!QFile::exists(_basePath + u"scmk"_q)) {
		return true;
	}
	auto master = details::SecretChatMasterKey(
		_basePath,
		CreateAccountKeystore(_basePath),
		true);
	if (!master.loadOrCreate(passcodeSecret, false, true)) {
		LOG(("SecretChats Error: could not refresh the master key "
			"wrappers."));
		return false;
	}
	retrySecretChatMaster();
	return true;
}

bool Account::secretChatsAddOsKeystoreWrapper(
		const QByteArray &currentSecret,
		bool &added) {
	if (!QFile::exists(_basePath + u"scmk"_q)) {
		return true;
	} else if (!details::SecretChatMasterKey::FileHasPasscodeWrapper(
			_basePath)) {
		return true;
	}
	auto master = details::SecretChatMasterKey(
		_basePath,
		CreateAccountKeystore(_basePath),
		true);
	if (!master.loadOrCreate(currentSecret, false)) {
		LOG(("SecretChats Error: could not open the master key to "
			"add an "
			"OS keystore wrapper."));
		return false;
	}
	const auto already = (master.mode()
		== details::SecretChatMasterMode::OsKeystore);
	if (!master.addOsKeystoreWrapper()) {
		LOG(("SecretChats Error: could not add the OS keystore "
			"wrapper."));
		return false;
	}
	added = !already;
	retrySecretChatMaster();
	return true;
}

bool Account::secretChatsDropOsKeystoreWrapper(
		const QByteArray &currentSecret) {
	if (!QFile::exists(_basePath + u"scmk"_q)) {
		return true;
	}
	auto master = details::SecretChatMasterKey(
		_basePath,
		CreateAccountKeystore(_basePath),
		true);
	if (!master.loadOrCreate(currentSecret, false)) {
		LOG(("SecretChats Error: could not open the master key to "
			"drop the "
			"OS keystore wrapper."));
		return false;
	} else if (!master.dropOsKeystoreWrapper()) {
		LOG(("SecretChats Error: could not drop the OS keystore "
			"wrapper."));
		return false;
	}
	retrySecretChatMaster();
	return true;
}

bool Account::secretChatsRequiresPasscode() const {
	return details::SecretChatMasterKey::FileRequiresPasscode(
		_basePath,
		CreateAccountKeystore(_basePath));
}

void Account::retrySecretChatMaster() {
	_secretChatMaster.reset();
	_secretChatMasterTried = false;
}

bool Account::writeSecretChatOutbox(
		SecretChatId id,
		const details::SecretChatLogOp &op) {
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()) {
		return false;
	}
	const auto log = secretChatOutboxLog(id, i->second);
	if (!log) {
		return false;
	}
	auto ok = false;
	(void)log->write({ op }, &ok);
	return ok;
}

std::vector<QByteArray> Account::readSecretChatOutbox(SecretChatId id) {
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend() || !i->second.outboxLog) {
		return {};
	}
	const auto log = secretChatOutboxLog(id, i->second);
	return log ? log->readAll() : std::vector<QByteArray>{};
}

QString Account::secretChatMediaCachePath(SecretChatId id) {
	auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()) {
		return {};
	}
	if (!i->second.mediaCache) {
		i->second.mediaCache = GenerateKey(_basePath);
		if (!writeSecretChatMediaCacheKey(id)) {
			i->second.mediaCache = 0;
			return {};
		}
	}
	return _basePath
		+ SecretChatMediaCacheFolder()
		+ ToFilePart(i->second.mediaCache)
		+ QChar('/');
}

EncryptionKey Account::secretChatMediaCacheKey(SecretChatId id) {
	if (!ensureSecretChatMaster()) {
		return {};
	}
	const auto subkey = _secretChatMaster->subkey(
		"media:" + QByteArray::number(id.bare));
	auto data = bytes::vector(subkey.size());
	memcpy(data.data(), subkey.constData(), subkey.size());
	return EncryptionKey(std::move(data));
}

void Account::removeSecretChat(SecretChatId id) {
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()) {
		return;
	}
	_secretChatLogs.erase(id);
	_secretChatOutboxLogs.erase(id);
	_secretChatHeadsLogs.erase(id);
	_secretChatRecordKeysLogs.erase(id);
	_secretChatSearchLogs.erase(id);
	if (const auto keys = _secretChatRecordKeys.find(id);
		keys != _secretChatRecordKeys.cend()) {
		for (auto &[msgId, key] : keys->second) {
			SecretChats::WipeAndClear(key);
		}
		_secretChatRecordKeys.erase(keys);
	}
	_secretChatRecordKeysLoaded.erase(id);
	if (i->second.state) {
		ClearKey(i->second.state, _basePath);
	}
	if (i->second.historyLog) {
		const auto base = _basePath
			+ ToFilePart(
			i->second.historyLog);
		for (const auto prefix : {
			base, base + 'h', base + 'k', base + 's' }) {
			RemoveSecretChatLogFiles(prefix);
		}
		ClearKey(i->second.historyLog, _basePath);
	}
	if (i->second.outboxLog) {
		RemoveSecretChatLogFiles(
			_basePath
				+ ToFilePart(
			i->second.outboxLog));
		ClearKey(i->second.outboxLog, _basePath);
	}
	if (i->second.keysFile) {
		ClearKey(i->second.keysFile, _basePath);
		QFile::remove(
			_basePath + ToFilePart(i->second.keysFile) + 't');
	}
	if (i->second.mediaCache) {
		QDir(
			_basePath
			+ SecretChatMediaCacheFolder()
			+ ToFilePart(
				i->second.mediaCache)).removeRecursively();
	}
	if (const auto keys = _secretChatKeysWritten.find(id);
		keys != _secretChatKeysWritten.cend()) {
		SecretChats::WipeAndClear(keys->second);
		_secretChatKeysWritten.erase(id);
	}
	if (const auto snapshot = _secretChatKeysSnapshot.find(id);
		snapshot != _secretChatKeysSnapshot.cend()) {
		SecretChats::WipeAndClear(snapshot->second);
		_secretChatKeysSnapshot.erase(id);
	}
	_secretChatKeysGeneration.erase(id);
	_secretChatsMap.erase(i);
	writeSecretChatsIndex();
}

void Account::addSecretChatTombstone(int32 rawId, bool deleteHistory) {
	_secretChatsTombstones[rawId] = deleteHistory;
	writeSecretChatsIndex();
}

void Account::removeSecretChatTombstone(int32 rawId) {
	if (_secretChatsTombstones.remove(rawId)) {
		writeSecretChatsIndex();
	}
}

void Account::setSecretChatsDhVerified(const QByteArray &hash) {
	if (_secretChatsDhVerified != hash) {
		_secretChatsDhVerified = hash;
		writeSecretChatsIndex();
	}
}

QByteArray Account::readBotStorage(PeerId botId) {
	if (!_botStoragesNotReadMap.remove(botId)) {
		return {};
	}

	const auto j = _botStoragesMap.find(botId);
	if (j == _botStoragesMap.cend()) {
		return {};
	}
	FileReadDescriptor storage;
	if (!ReadEncryptedFile(storage, j->second, _basePath, _localKey)) {
		ClearKey(j->second, _basePath);
		_botStoragesMap.erase(j);
		writeMapDelayed();
		return {};
	}

	auto result = QByteArray();
	storage.stream >> result;
	if (storage.stream.status() != QDataStream::Ok) {
		ClearKey(j->second, _basePath);
		_botStoragesMap.erase(j);
		writeMapDelayed();
		return {};
	}
	return result;
}

WalletEngineValue Account::readWalletEngineValue(const QString &key) {
	const auto i = _walletEngineStoragesMap.find(key);
	if (i == _walletEngineStoragesMap.cend()) {
		return { .state = WalletEngineValue::State::Absent };
	}
	// A record that exists but cannot be read (or was written by a newer
	// format) is reported as Broken and kept on disk untouched: the wallet
	// engine send journal must never see file corruption as "nothing
	// pending", which would silently abandon an interrupted transfer.
	FileReadDescriptor file;
	if (!ReadEncryptedFile(file, i->second, _basePath, _localKey)) {
		return { .state = WalletEngineValue::State::Broken };
	}
	quint32 formatVersion = 0;
	file.stream >> formatVersion;
	if (!CheckStreamStatus(file.stream)
		|| formatVersion > kWalletEngineFormatVersion) {
		return { .state = WalletEngineValue::State::Broken };
	}
	auto bytes = QByteArray();
	file.stream >> bytes;
	if (!CheckStreamStatus(file.stream)) {
		return { .state = WalletEngineValue::State::Broken };
	}
	return { .state = WalletEngineValue::State::Read, .bytes = bytes };
}

bool Account::writeWalletEngineValue(
		const QString &key,
		const QByteArray &bytes) {
	auto i = _walletEngineStoragesMap.find(key);
	const auto created = (i == _walletEngineStoragesMap.cend());
	if (created) {
		i = _walletEngineStoragesMap.emplace(
			key,
			GenerateKey(_basePath)).first;
	}
	const auto size = quint32(sizeof(quint32))
		+ quint32(Serialize::bytearraySize(bytes));
	EncryptedDescriptor data(size);
	data.stream << quint32(kWalletEngineFormatVersion) << bytes;
	// The sync record write reports failure: finish() returns false when
	// both the QSaveFile commit and the plain fallback fail to persist
	// the bytes, the platform host surfaces that as kUnavailable, and so
	// the journal compare-exchange never claims a record durable that
	// never reached disk. A failed first write of a key also rolls the
	// freshly created map key back, so the record stays truthfully
	// absent and retryable. On success a brand new file key reaches the
	// on-disk map only after the record file is committed (the scope
	// below closes, and its sync flag blocks on QSaveFile's atomic
	// rename), and the map is flushed before returning; a crash between
	// the two leaves an orphaned record file and a truthful "absent",
	// never a map key pointing at a missing record. The map write itself
	// stays fire-and-forget behind Sync(): a failed map write is still
	// only logged, the record file then stands orphaned and reads Absent
	// after restart, and the engine's resolve_pending() reconciliation
	// is the backstop, as it also is for the power-loss window (an
	// abrupt power loss can still roll back a committed rename, no
	// directory fsync). The Sync() call drains every queued storage
	// write, not only the map -- accepted, this runs a few times per
	// wallet lifetime.
	auto written = false;
	{
		FileWriteDescriptor file(i->second, _basePath, true);
		file.writeEncrypted(data, _localKey);
		written = file.finish();
	}
	if (!written) {
		if (created) {
			_walletEngineStoragesMap.erase(i);
		}
		return false;
	}
	if (created) {
		_mapChanged = true;
		writeMap();
		Sync();
	}
	return true;
}

bool Account::removeWalletEngineValue(const QString &key) {
	const auto i = _walletEngineStoragesMap.find(key);
	if (i == _walletEngineStoragesMap.cend()) {
		return false;
	}
	const auto fileKey = i->second;
	_walletEngineStoragesMap.erase(i);
	// Drop the key from the on-disk map before deleting the file, so that
	// a crash between the two leaves an orphaned file, not a key pointing
	// at nothing that the next read would report as a broken record.
	_mapChanged = true;
	writeMap();
	Sync();
	ClearKey(fileKey, _basePath);
	return true;
}

std::vector<QString> Account::walletEngineStorageKeys(
		const QString &prefix) const {
	auto result = std::vector<QString>();
	for (const auto &[key, fileKey] : _walletEngineStoragesMap) {
		if (key.startsWith(prefix)) {
			result.push_back(key);
		}
	}
	return result;
}

bool Account::encrypt(
		const void *src,
		void *dst,
		uint32 len,
		const void *key128) const {
	if (!_localKey) {
		return false;
	}
	MTP::aesEncryptLocal(src, dst, len, _localKey, key128);
	return true;
}

bool Account::decrypt(
		const void *src,
		void *dst,
		uint32 len,
		const void *key128) const {
	if (!_localKey) {
		return false;
	}
	MTP::aesDecryptLocal(src, dst, len, _localKey, key128);
	return true;
}

Webview::StorageId TonSiteStorageId() {
	auto result = Webview::StorageId{
		.path = BaseGlobalPath() + u"webview-tonsite"_q,
		.token = Core::App().settings().tonsiteStorageToken(),
	};
	if (result.token.isEmpty()) {
		result.token = QByteArray::fromStdString(
			Webview::GenerateStorageToken());
		Core::App().settings().setTonsiteStorageToken(result.token);
		Core::App().saveSettingsDelayed();
	}
	return result;
}

void Account::clearPref(std::string_view key) {
	const auto i = _prefs.find(QByteArray(key.data(), key.size()));
	if (i == end(_prefs)) {
		return;
	}
	_prefs.erase(i);
	writePrefsDelayed();
}

void Account::writePrefGeneric(
		std::string_view key,
		const QByteArray &value) {
	const auto raw = QByteArray(key.data(), key.size());
	if (const auto i = _prefs.find(raw); i != end(_prefs)) {
		if (i->second == value) {
			return;
		}
		i->second = value;
	} else {
		_prefs.emplace(raw, value);
	}
	writePrefsDelayed();
}

std::optional<QByteArray> Account::readPrefGeneric(std::string_view key) {
	const auto i = _prefs.find(QByteArray(key.data(), key.size()));
	return (i != end(_prefs)) ? i->second : std::optional<QByteArray>();
}

void Account::writePrefsDelayed() {
	_prefsChanged = true;
	_writePrefsTimer.callOnce(kDelayedWriteTimeout);
}

void Account::writePrefs() {
	_writePrefsTimer.cancel();
	if (!_prefsChanged) {
		return;
	}
	_prefsChanged = false;

	if (_prefs.empty()) {
		if (_prefsKey) {
			ClearKey(_prefsKey, _basePath);
			_prefsKey = 0;
			writeMapDelayed();
		}
	} else {
		if (!_prefsKey) {
			_prefsKey = GenerateKey(_basePath);
			writeMapQueued();
		}
		quint32 size = sizeof(quint32);
		for (const auto &[key, value] : _prefs) {
			size += 2 * sizeof(quint32) + key.size() + value.size();
		}

		EncryptedDescriptor data(size);
		data.stream << quint32(_prefs.size());
		for (const auto &[key, value] : _prefs) {
			data.stream << quint32(key.size()) << quint32(value.size());
			data.stream.writeRawData(key.constData(), key.size());
			data.stream.writeRawData(value.constData(), value.size());
		}

		FileWriteDescriptor file(_prefsKey, _basePath);
		file.writeEncrypted(data, _localKey);
	}
}

void Account::readPrefs() {
	FileReadDescriptor prefs;
	if (!ReadEncryptedFile(prefs, _prefsKey, _basePath, _localKey)) {
		ClearKey(_prefsKey, _basePath);
		_prefsKey = 0;
		writeMapDelayed();
		return;
	}

	auto count = quint32();
	prefs.stream >> count;
	if (prefs.stream.status() != QDataStream::Ok) {
		return;
	}
	auto map = base::flat_map<QByteArray, QByteArray>();
	map.reserve(count);
	for (auto i = quint32(); i != count; ++i) {
		auto keySize = quint32(), valueSize = quint32();
		prefs.stream >> keySize >> valueSize;
		auto key = QByteArray(keySize, Qt::Uninitialized);
		auto value = QByteArray(valueSize, Qt::Uninitialized);
		prefs.stream.readRawData(key.data(), keySize);
		prefs.stream.readRawData(value.data(), valueSize);
		if (prefs.stream.status() != QDataStream::Ok) {
			return;
		}
		map.emplace(std::move(key), std::move(value));
	}
	_prefs = std::move(map);
}

// Define your own pref types in the similar way.
template <>
std::optional<bool> Account::readPrefImpl<bool>(std::string_view key) {
	if (const auto data = readPrefGeneric(key)) {
		return !data->isEmpty();
	}
	return {};
}

template <>
void Account::writePrefImpl<bool>(std::string_view key, bool value) {
	writePrefGeneric(key, value ? "\x1"_q : QByteArray());
}

template <>
std::optional<int> Account::readPrefImpl<int>(std::string_view key) {
	if (const auto data = readPrefGeneric(key)) {
		auto ok = false;
		if (const auto result = data->toInt(&ok); ok) {
			return result;
		}
	}
	return {};
}

template <>
void Account::writePrefImpl<int>(std::string_view key, int value) {
	writePrefGeneric(key, QByteArray::number(value));
}

template <>
std::optional<QString> Account::readPrefImpl<QString>(
		std::string_view key) {
	if (const auto data = readPrefGeneric(key)) {
		return QString::fromUtf8(*data);
	}
	return {};
}

template <>
void Account::writePrefImpl<QString>(
		std::string_view key,
		QString value) {
	writePrefGeneric(key, value.toUtf8());
}

template <>
std::optional<QByteArray> Account::readPrefImpl<QByteArray>(
		std::string_view key) {
	return readPrefGeneric(key);
}

template <>
void Account::writePrefImpl<QByteArray>(
		std::string_view key,
		QByteArray value) {
	writePrefGeneric(key, std::move(value));
}

bool Account::removeSecretChatHistoryRecords(
		SecretChatId id,
		const std::vector<int64> &msgIds) {
	if (msgIds.empty()) {
		return true;
	}
	const auto i = _secretChatsMap.find(id);
	if (i == _secretChatsMap.cend()) {
		return false;
	}
	if (!i->second.historyLog) {
		return false;
	}
	const auto path = _basePath
		+ details::ToFilePart(i->second.historyLog);
	auto &keys = secretChatRecordKeys(id, i->second);
	if (!keys.empty() || QFile::exists(path + 'k')) {
		const auto log = secretChatRecordKeysLog(id, i->second);
		if (!log
			|| !details::ShredSecretChatRecordKeys(
			*log,
			keys,
			msgIds)) {
			LOG(
				("SecretChats Error: could not shred removed "
					"record keys "
				"of chat %1.")
					.arg(id.bare));
			return false;
		}
		if (!details::SyncPathToDisk(path + 'k')
			|| !details::SyncDirectoryToDisk(path + 'k')) {
			return false;
		}
	}
	auto ops = std::vector<details::SecretChatLogOp>();
	ops.reserve(msgIds.size());
	for (const auto msgId : msgIds) {
		ops.push_back({
			.type = details::SecretChatLogOp::Type::Remove,
			.key = msgId,
		});
	}
	auto result = true;
	for (const auto suffix : { "", "h", "s" }) {
		if (!QFile::exists(path + suffix)) {
			continue;
		}
		const auto log = (*suffix == 'h')
			? secretChatHeadsLog(id, i->second)
			: (*suffix == 's')
			? secretChatSearchLog(id, i->second)
			: secretChatLog(id, i->second);
		auto written = false;
		if (log) {
			log->setDurable(true);
			const auto locations = log->write(ops, &written);
			if (*suffix == 's') {
				log->setDurable(false);
			}
			written = written
				&& details::SyncPathToDisk(path + suffix)
				&& details::SyncDirectoryToDisk(path + suffix);
		}
		result = written && result;
	}
	return result;
}

} // namespace Storage
