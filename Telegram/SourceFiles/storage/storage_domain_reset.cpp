#include "storage/storage_domain_reset.h"

#include "main/main_domain.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/storage_domain.h"
#include "storage/storage_secret_chat_context.h"
#include "tgw/tgw_storage.h"

#include <QtCore/QFileInfo>

namespace Storage {

bool RemoveKeyringFiles(const QString &base) {
	auto result = true;
	for (const auto suffix : { 's', '0', '1' }) {
		const auto path = base + suffix;
		if (QFileInfo::exists(path) && !QFile::remove(path)) {
			result = false;
		}
	}
	return details::SyncDirectoryToDisk(base + 's') && result;
}

void Domain::prepareReset(Fn<void(bool)> done) {
	Expects(!_owner->started());

	const auto commit = crl::guard(_owner, [=](MTP::AuthKeyPtr key) {
		commitResetKey(std::move(key), done);
	});
	crl::async([
		commit,
		release = SecretChatContext::HoldExit()
	]() mutable {
		crl::on_main([
			commit,
			key = NewLocalKey(),
			release = std::move(release)
		]() mutable {
			commit(std::move(key));
			release();
		});
	});
}

void Domain::resumeReset(Fn<void(bool)> done) {
	Expects(!_owner->started());

	const auto finish = crl::guard(_owner, [=] {
		finishResetFromScratch(done);
	});
	const auto erase = crl::guard(_owner, [=] {
		Tgw::EraseDomainStorage(
			_owner,
			_dataName,
			[finish, release = SecretChatContext::HoldExit()]() mutable {
				finish();
				release();
			});
	});
	eraseSecretChatStores(crl::guard(_owner, [=](bool erased) {
		if (!erased) {
			LOG(("SecretChats Error: incomplete account store cleanup."));
		}
		crl::async([
			path = walletKeyringPath(),
			erase,
			release = SecretChatContext::HoldExit()
		]() mutable {
			if (!RemoveKeyringFiles(path)) {
				LOG(("Wallet Error: could not remove device keyring."));
			}
			crl::on_main([erase, release = std::move(release)]() mutable {
				erase();
				release();
			});
		});
	}));
}

} // namespace Storage
