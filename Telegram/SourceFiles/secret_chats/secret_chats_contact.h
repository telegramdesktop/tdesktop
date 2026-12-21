#pragma once

#include "secret_scheme.h"

struct TextWithTags;

namespace Api {
struct SendAction;
} // namespace Api

namespace Data {
struct SharedContact;
} // namespace Data

namespace SecretChats {

[[nodiscard]] bool CanShareContact(const Data::SharedContact &contact);

[[nodiscard]] SecretApi::MTPDecryptedMessageMedia ContactMedia(
	const Data::SharedContact &contact);

void ShareContact(
	const Data::SharedContact &contact,
	const Api::SendAction &action,
	const TextWithTags &caption,
	Fn<void(bool)> done);

} // namespace SecretChats
