/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/

#include "base/platform/win/base_windows_safe_library.h"
#include "base/event_filter.h"
#include "data/data_passkey_deserialize.h"
#include "platform/platform_webauthn.h"
#include "webauthn/webauthn_common.h"

#include <crl/crl.h>
#include <QtCore/QEvent>
#include <QtCore/QPointer>
#include <QtWidgets/QWidget>
#include <atomic>
#include <windows.h>
#include <webauthn.h>

namespace Platform::WebAuthn {
namespace {

HRESULT(__stdcall *WebAuthNGetCancellationId)(GUID *id);
HRESULT(__stdcall *WebAuthNCancelCurrentOperation)(const GUID *id);
HRESULT(__stdcall *WebAuthNIsUserVerifyingPlatformAuthenticatorAvailable)(
	BOOL *pbIsUserVerifyingPlatformAuthenticatorAvailable);
HRESULT(__stdcall *WebAuthNAuthenticatorMakeCredential)(
	HWND hWnd,
	PCWEBAUTHN_RP_ENTITY_INFORMATION pRpInformation,
	PCWEBAUTHN_USER_ENTITY_INFORMATION pUserInformation,
	PCWEBAUTHN_COSE_CREDENTIAL_PARAMETERS pPubKeyCredParams,
	PCWEBAUTHN_CLIENT_DATA pWebAuthNClientData,
	PCWEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS
		pWebAuthNCredentialOptions,
	PWEBAUTHN_CREDENTIAL_ATTESTATION *ppWebAuthNCredentialAttestation);
void(__stdcall *WebAuthNFreeCredentialAttestation)(
	PWEBAUTHN_CREDENTIAL_ATTESTATION pWebAuthNCredentialAttestation);
HRESULT(__stdcall *WebAuthNAuthenticatorGetAssertion)(
	HWND hWnd,
	LPCWSTR pwszRpId,
	PCWEBAUTHN_CLIENT_DATA pWebAuthNClientData,
	PCWEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS
		pWebAuthNGetAssertionOptions,
	PWEBAUTHN_ASSERTION *ppWebAuthNAssertion);
void(__stdcall *WebAuthNFreeAssertion)(
	PWEBAUTHN_ASSERTION pWebAuthNAssertion);

[[nodiscard]] bool Resolve() {
	const auto webauthn = base::Platform::SafeLoadLibrary(L"webauthn.dll");
	if (!webauthn) {
		return false;
	}
	auto total = 0, resolved = 0;
#define LOAD_SYMBOL(name) \
	++total; \
	if (base::Platform::LoadMethod(webauthn, #name, name)) ++resolved;

	LOAD_SYMBOL(WebAuthNGetCancellationId);
	LOAD_SYMBOL(WebAuthNCancelCurrentOperation);
	LOAD_SYMBOL(WebAuthNIsUserVerifyingPlatformAuthenticatorAvailable);
	LOAD_SYMBOL(WebAuthNAuthenticatorMakeCredential);
	LOAD_SYMBOL(WebAuthNFreeCredentialAttestation);
	LOAD_SYMBOL(WebAuthNAuthenticatorGetAssertion);
	LOAD_SYMBOL(WebAuthNFreeAssertion);
#undef LOAD_SYMBOL

	return (total == resolved);
}

[[nodiscard]] bool Supported() {
	static const auto Result = Resolve();
	return Result;
}

[[nodiscard]] bool NativeAuthenticatorAvailable() {
	auto available = (BOOL)(FALSE);
	return SUCCEEDED(
		WebAuthNIsUserVerifyingPlatformAuthenticatorAvailable(&available))
			&& available;
}

[[nodiscard]] bool NativeCancelled(HRESULT hr) {
	return (hr == NTE_USER_CANCELLED)
		|| (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED));
}

struct Operation {
	HWND window = nullptr;
	GUID cancellationId = {};
	std::atomic<bool> cancelled = false;
};

std::weak_ptr<Operation> Pending;

template <typename Data, typename Result>
void RunNative(
		not_null<QWidget*> parent,
		const Data &data,
		Fn<void(Result)> callback,
		Result (*run)(const Data&, Operation&),
		void (*fallback)(
			not_null<QWidget*>,
			const Data&,
			Fn<void(Result)>) = nullptr) {
	if (!Pending.expired() || parent->isHidden()) {
		callback(Result{ .error = Error::Cancelled });
		return;
	}
	const auto operation = std::make_shared<Operation>();
	operation->window = HWND(parent->window()->winId());
	if (!operation->window
		|| FAILED(WebAuthNGetCancellationId(&operation->cancellationId))) {
		callback(Result{ .error = Error::Native });
		return;
	}
	Pending = operation;
	const auto cancel = [=] {
		if (!operation->cancelled.exchange(true)) {
			WebAuthNCancelCurrentOperation(&operation->cancellationId);
		}
	};
	const auto watch = [=](not_null<QEvent*> event) {
		if (event->type() == QEvent::Hide && !event->spontaneous()) {
			cancel();
		}
		return base::EventFilterResult::Continue;
	};
	const auto filter = base::install_event_filter(parent, watch);
	QObject::connect(parent, &QObject::destroyed, filter, cancel);
	const auto weak = QPointer<QObject>(filter.get());
	crl::async([=, callback = std::move(callback)]() mutable {
		const auto native = !fallback
			|| (!operation->cancelled && NativeAuthenticatorAvailable());
		auto result = (native && !operation->cancelled)
			? run(data, *operation)
			: Result();
		crl::on_main([=,
				callback = std::move(callback),
				result = std::move(result)]() mutable {
			Pending.reset();
			if (!weak) {
				return;
			}
			delete weak.data();
			if (operation->cancelled) {
				return;
			}
			if (native) {
				callback(std::move(result));
			} else {
				fallback(parent, data, std::move(callback));
			}
		});
	});
}

[[nodiscard]] RegisterResult RegisterViaNative(
		const Data::Passkey::RegisterData &data,
		Operation &operation) {
	auto rpId = data.rp.id.toStdWString();
	auto rpName = data.rp.name.toStdWString();
	auto userName = data.user.name.toStdWString();
	auto userDisplayName = data.user.displayName.toStdWString();

	auto rpInfo = WEBAUTHN_RP_ENTITY_INFORMATION();
	memset(&rpInfo, 0, sizeof(rpInfo));
	rpInfo.dwVersion =
		WEBAUTHN_RP_ENTITY_INFORMATION_CURRENT_VERSION;
	rpInfo.pwszId = rpId.c_str();
	rpInfo.pwszName = rpName.c_str();

	auto userInfo = WEBAUTHN_USER_ENTITY_INFORMATION();
	memset(&userInfo, 0, sizeof(userInfo));
	userInfo.dwVersion =
		WEBAUTHN_USER_ENTITY_INFORMATION_CURRENT_VERSION;
	userInfo.cbId = data.user.id.size();
	userInfo.pbId = (PBYTE)data.user.id.data();
	userInfo.pwszName = userName.c_str();
	userInfo.pwszDisplayName = userDisplayName.c_str();

	auto credParams = std::vector<WEBAUTHN_COSE_CREDENTIAL_PARAMETER>();
	for (const auto &param : data.pubKeyCredParams) {
		auto cp = WEBAUTHN_COSE_CREDENTIAL_PARAMETER{};
		cp.dwVersion =
			WEBAUTHN_COSE_CREDENTIAL_PARAMETER_CURRENT_VERSION;
		auto type = param.type.toStdWString();
		cp.pwszCredentialType = type == L"public-key"
			? WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY
			: L"";
		cp.lAlg = param.alg;
		credParams.push_back(cp);
	}

	auto credParamsList = WEBAUTHN_COSE_CREDENTIAL_PARAMETERS();
	memset(&credParamsList, 0, sizeof(credParamsList));
	credParamsList.cCredentialParameters = credParams.size();
	credParamsList.pCredentialParameters = credParams.data();

	auto clientDataJson = Data::Passkey::SerializeClientDataCreate(
		data.challenge);
	auto clientData = WEBAUTHN_CLIENT_DATA();
	memset(&clientData, 0, sizeof(clientData));
	clientData.dwVersion = WEBAUTHN_CLIENT_DATA_CURRENT_VERSION;
	clientData.cbClientDataJSON = clientDataJson.size();
	clientData.pbClientDataJSON = (PBYTE)clientDataJson.data();
	clientData.pwszHashAlgId = WEBAUTHN_HASH_ALGORITHM_SHA_256;

	auto options = WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS();
	memset(&options, 0, sizeof(options));
	options.dwVersion =
		WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_CURRENT_VERSION;
	options.dwTimeoutMilliseconds = data.timeout;
	options.dwAuthenticatorAttachment =
		WEBAUTHN_AUTHENTICATOR_ATTACHMENT_ANY;
	options.bRequireResidentKey = FALSE;
	options.dwUserVerificationRequirement =
		WEBAUTHN_USER_VERIFICATION_REQUIREMENT_PREFERRED;
	options.dwAttestationConveyancePreference =
		WEBAUTHN_ATTESTATION_CONVEYANCE_PREFERENCE_NONE;
	options.pCancellationId = &operation.cancellationId;

#if defined(WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_4) \
	|| defined(WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_5) \
	|| defined(WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_6) \
	|| defined(WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_7) \
	|| defined(WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_8) \
	|| defined(WEBAUTHN_AUTHENTICATOR_MAKE_CREDENTIAL_OPTIONS_VERSION_9)
	options.bPreferResidentKey = TRUE;
#endif

	if (operation.cancelled) {
		return { .error = Error::Cancelled };
	}

	auto attestation = (PWEBAUTHN_CREDENTIAL_ATTESTATION)(nullptr);
	const auto hr = WebAuthNAuthenticatorMakeCredential(
		operation.window,
		&rpInfo,
		&userInfo,
		&credParamsList,
		&clientData,
		&options,
		&attestation);

	if (SUCCEEDED(hr) && attestation) {
		auto result = RegisterResult();
		result.success = true;
		result.credentialId = QByteArray(
			(char*)attestation->pbCredentialId,
			attestation->cbCredentialId);
		result.attestationObject = QByteArray(
			(char*)attestation->pbAttestationObject,
			attestation->cbAttestationObject);
		result.clientDataJSON = QByteArray::fromStdString(clientDataJson);
		WebAuthNFreeCredentialAttestation(attestation);
		return result;
	} else {
		auto result = RegisterResult();
		if (NativeCancelled(hr)) {
			result.error = Error::Cancelled;
		} else {
			LOG(("Passkey Error: MakeCredential failed, hr 0x%1."
				).arg(ulong(hr), 0, 16));
			result.error = Error::Native;
		}
		return result;
	}
}

[[nodiscard]] LoginResult LoginViaNative(
		const Data::Passkey::LoginData &data,
		Operation &operation) {
	auto rpId = data.rpId.toStdWString();
	auto clientDataJson = Data::Passkey::SerializeClientDataGet(
		data.challenge);

	auto clientData = WEBAUTHN_CLIENT_DATA();
	memset(&clientData, 0, sizeof(clientData));
	clientData.dwVersion = WEBAUTHN_CLIENT_DATA_CURRENT_VERSION;
	clientData.cbClientDataJSON = clientDataJson.size();
	clientData.pbClientDataJSON = (PBYTE)clientDataJson.data();
	clientData.pwszHashAlgId = WEBAUTHN_HASH_ALGORITHM_SHA_256;

	auto allowCredentials = std::vector<WEBAUTHN_CREDENTIAL>();
	auto credentialIds = std::vector<QByteArray>();
	for (const auto &cred : data.allowCredentials) {
		credentialIds.push_back(cred.id);
		auto credential = WEBAUTHN_CREDENTIAL();
		memset(&credential, 0, sizeof(credential));
		credential.dwVersion = WEBAUTHN_CREDENTIAL_CURRENT_VERSION;
		credential.cbId = cred.id.size();
		credential.pbId = (PBYTE)credentialIds.back().data();
		credential.pwszCredentialType = WEBAUTHN_CREDENTIAL_TYPE_PUBLIC_KEY;
		allowCredentials.push_back(credential);
	}

	auto options = WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS();
	memset(&options, 0, sizeof(options));
	options.dwVersion =
		WEBAUTHN_AUTHENTICATOR_GET_ASSERTION_OPTIONS_CURRENT_VERSION;
	options.dwTimeoutMilliseconds = data.timeout;
	if (!allowCredentials.empty()) {
		options.CredentialList.cCredentials = allowCredentials.size();
		options.CredentialList.pCredentials = allowCredentials.data();
	}
	options.pCancellationId = &operation.cancellationId;
	if (data.userVerification == "required") {
		options.dwUserVerificationRequirement =
			WEBAUTHN_USER_VERIFICATION_REQUIREMENT_REQUIRED;
	} else if (data.userVerification == "preferred") {
		options.dwUserVerificationRequirement =
			WEBAUTHN_USER_VERIFICATION_REQUIREMENT_PREFERRED;
	} else {
		options.dwUserVerificationRequirement =
			WEBAUTHN_USER_VERIFICATION_REQUIREMENT_DISCOURAGED;
	}

	if (operation.cancelled) {
		return { .error = Error::Cancelled };
	}

	auto assertion = (PWEBAUTHN_ASSERTION)(nullptr);
	const auto hr = WebAuthNAuthenticatorGetAssertion(
		operation.window,
		rpId.c_str(),
		&clientData,
		&options,
		&assertion);

	if (SUCCEEDED(hr) && assertion) {
		auto result = LoginResult();
		result.clientDataJSON = QByteArray::fromStdString(clientDataJson);
		result.credentialId = QByteArray(
			(char*)assertion->Credential.pbId,
			assertion->Credential.cbId);
		result.authenticatorData = QByteArray(
			(char*)assertion->pbAuthenticatorData,
			assertion->cbAuthenticatorData);
		result.signature = QByteArray(
			(char*)assertion->pbSignature,
			assertion->cbSignature);
		result.userHandle = assertion->cbUserId > 0
			? QByteArray((char*)assertion->pbUserId, assertion->cbUserId)
			: QByteArray();
		WebAuthNFreeAssertion(assertion);
		return result;
	} else {
		auto result = LoginResult();
		if (NativeCancelled(hr)) {
			result.error = Error::Cancelled;
		} else {
			LOG(("Passkey Error: GetAssertion failed, hr 0x%1."
				).arg(ulong(hr), 0, 16));
			result.error = Error::Native;
		}
		return result;
	}
}

} // namespace

bool IsSupported() {
	return true;
}

bool SecurityKeyPresent() {
	return Supported() || Libfido2DevicePresent();
}

void RegisterViaSecurityKey(
		not_null<QWidget*> parent,
		const Data::Passkey::RegisterData &data,
		Fn<void(RegisterResult)> callback) {
	if (Supported()) {
		RunNative(parent, data, std::move(callback), &RegisterViaNative);
	} else {
		RegisterViaLibfido2(data, std::move(callback));
	}
}

void LoginViaSecurityKey(
		not_null<QWidget*> parent,
		const Data::Passkey::LoginData &data,
		Fn<void(LoginResult)> callback) {
	if (Supported()) {
		RunNative(parent, data, std::move(callback), &LoginViaNative);
	} else {
		LoginViaLibfido2(data, std::move(callback));
	}
}

void RegisterKey(
		not_null<QWidget*> parent,
		const Data::Passkey::RegisterData &data,
		Fn<void(RegisterResult)> callback) {
	if (Supported()) {
		RunNative(
			parent,
			data,
			std::move(callback),
			&RegisterViaNative,
			&RegisterViaCable);
	} else {
		RegisterViaCable(parent, data, std::move(callback));
	}
}

void Login(
		not_null<QWidget*> parent,
		const Data::Passkey::LoginData &data,
		Fn<void(LoginResult)> callback) {
	if (Supported()) {
		RunNative(
			parent,
			data,
			std::move(callback),
			&LoginViaNative,
			&LoginViaCable);
	} else {
		LoginViaCable(parent, data, std::move(callback));
	}
}

} // namespace Platform::WebAuthn
