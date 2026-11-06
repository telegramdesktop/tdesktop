#pragma once

namespace Main {
class Domain;
} // namespace Main

namespace Storage {

void RetrySecretChatMasters(not_null<Main::Domain*> owner);

} // namespace Storage
