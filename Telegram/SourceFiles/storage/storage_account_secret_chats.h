#pragma once

#include "base/flat_map.h"
#include "data/data_peer_id.h"

namespace MTP {
class AuthKey;
using AuthKeyPtr = std::shared_ptr<AuthKey>;
} // namespace MTP

namespace Storage {

struct SecretChatProfile {
QString path;
MTP::AuthKeyPtr key;
std::optional<QByteArray> generation;
};

} // namespace Storage
