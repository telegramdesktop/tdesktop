/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "base/bytes.h"
#include "base/debug_log.h"
#include "secret_chats/secret_chats_encryption.h"
#include "storage/details/storage_secret_chat_keystore.h"

#include <Security/Security.h>
#include <openssl/crypto.h>

namespace Storage::details {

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

[[nodiscard]] std::optional<QByteArray> SilentKeychainSecret(
		const QByteArray &element,
		bool allowCreate,
		SecretChatKeystore::BeforeCreate beforeCreate) {
	const auto account = CFStringCreateWithBytes(
		nullptr,
		reinterpret_cast<const UInt8*>(element.constData()),
		element.size(),
		kCFStringEncodingUTF8,
		false);
	if (!account) {
		return std::nullopt;
	}
	const auto releaseAccount = gsl::finally([&] { CFRelease(account); });
	const auto query = CFDictionaryCreateMutable(
		nullptr,
		0,
		&kCFTypeDictionaryKeyCallBacks,
		&kCFTypeDictionaryValueCallBacks);
	const auto releaseQuery = gsl::finally([&] { CFRelease(query); });
	CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
	CFDictionarySetValue(query, kSecAttrService, CFSTR("tprivate scmk"));
	CFDictionarySetValue(query, kSecAttrAccount, account);
	CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
	CFDictionarySetValue(
		query,
		kSecUseAuthenticationUI,
		kSecUseAuthenticationUIFail);
	auto value = CFTypeRef();
	const auto status = SecItemCopyMatching(query, &value);
	if (status == errSecSuccess) {
		const auto release = gsl::finally([&] { CFRelease(value); });
		const auto data = static_cast<CFDataRef>(value);
		if (CFDataGetLength(data) != kKeystoreSecretSize) {
			return std::nullopt;
		}
		return QByteArray(
			reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
			kKeystoreSecretSize);
	} else if (!allowCreate || status != errSecItemNotFound) {
		return std::nullopt;
	}
	auto fresh = GenerateKeystoreSecret();
	if (beforeCreate && !beforeCreate(fresh)) {
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	const auto data = CFDataCreate(
		nullptr,
		reinterpret_cast<const UInt8*>(fresh.constData()),
		fresh.size());
	CFDictionaryRemoveValue(query, kSecReturnData);
	CFDictionarySetValue(query, kSecValueData, data);
	CFRelease(data);
	if (SecItemAdd(query, nullptr) != errSecSuccess) {
		SecretChats::WipeAndClear(fresh);
		return std::nullopt;
	}
	return fresh;
}

inline std::optional<QByteArray> KeychainKeystore::loadOrCreate(
		const QByteArray &element,
		bool allowCreate,
		BeforeCreate beforeCreate) {
	if (cancelled()) {
		return std::nullopt;
	} else if (silent()) {
		return SilentKeychainSecret(element, allowCreate, beforeCreate);
	}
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
			const auto badSize = int64(length) != kKeystoreSecretSize;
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
						.arg(kKeystoreSecretSize));
				SecretChats::WipeAndClear(result);
				return std::nullopt;
			}
			return result;
		} else if (find == errSecUserCanceled) {
			cancel();
			return std::nullopt;
		} else if (find != errSecItemNotFound) {
			LOG(("SecretChats Error: keychain find failed (%1)."
				).arg(int(find)));
			return std::nullopt;
		} else if (!allowCreate || retriedDuplicate) {
			return std::nullopt;
		}
		auto fresh = GenerateKeystoreSecret();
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
			if (add == errSecUserCanceled) {
				cancel();
				return std::nullopt;
			} else if (add == errSecDuplicateItem) {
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
	if (silent() || cancelled()) {
		return false;
	}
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

std::unique_ptr<SecretChatKeystore> CreateOsKeystore(
		const QString &basePath) {
	return std::make_unique<KeychainKeystore>(basePath);
}

std::unique_ptr<SecretChatKeystore> CreateAccountKeystore(
		const QString &basePath) {
	return CreateOsKeystore(basePath);
}

} // namespace Storage::details
