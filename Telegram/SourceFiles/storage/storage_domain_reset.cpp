#include "storage/storage_domain_reset.h"

#include "main/main_account.h"
#include "main/main_domain.h"
#include "storage/details/storage_secret_chat_file.h"
#include "storage/storage_account.h"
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

void Domain::deriveResetKey(Fn<void(MTP::AuthKeyPtr)> ready) {
	crl::async([
		ready = crl::guard(_owner, std::move(ready)),
		release = SecretChatContext::HoldExit()
	]() mutable {
		crl::on_main([
			ready = std::move(ready),
			key = NewLocalKey(),
			release = std::move(release)
		]() mutable {
			ready(std::move(key));
			release();
		});
	});
}

void Domain::prepareReset(Fn<void(bool)> done) {
	Expects(!_owner->started());

	deriveResetKey([=](MTP::AuthKeyPtr key) {
		commitResetKey(std::move(key), done);
	});
}

void Domain::clearPasscodeWithNewLocalKey(Fn<void(bool)> done) {
	if (_rotatingLocalKey
		|| !_localKey
		|| !hasPasscode()
		|| _owner->accounts().size() != 1
		|| _owner->active().sessionExists()) {
		done(false);
		return;
	}
	_rotatingLocalKey = true;
	const auto account = base::make_weak(&_owner->active());
	const auto previous = _localKey;
	account->local().cancelSecretChatJobs();
	const auto finish = crl::guard(_owner, [=](bool written) {
		_rotatingLocalKey = false;
		if (written) {
			_passcodeKeyChanged.fire({});
		}
		done(written);
	});
	deriveResetKey([=](MTP::AuthKeyPtr key) {
		if (!account
			|| account->sessionExists()
			|| _owner->accounts().size() != 1
			|| account.get() != &_owner->active()
			|| previous != _localKey
			|| !hasPasscode()) {
			finish(false);
		} else {
			commitLogoutKey(std::move(key), finish);
		}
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
