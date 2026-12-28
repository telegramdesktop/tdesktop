#pragma once

#include "base/basic_types.h"

class SecretChatData;

namespace Window {
class SessionController;
} // namespace Window

namespace SecretChats {

struct PendingDiscard {
	bool deleteHistory = false;
	bool notifyServer = false;
};

[[nodiscard]] bool CanReportSpam(not_null<SecretChatData*> chat);

void ShowReportSecretChatBox(
	not_null<Window::SessionController*> controller,
	not_null<SecretChatData*> peer);

} // namespace SecretChats
