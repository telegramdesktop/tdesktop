#pragma once

#include "secret_chats/secret_chats_task.h"

struct FilePrepareResult;

namespace SecretChats {

class Chat;
struct FileSecret;

Task<> SendPreparedFile(
	not_null<Chat*> chat,
	std::shared_ptr<FilePrepareResult> file,
	uint64 groupedId,
	const FileSecret &secret);

} // namespace SecretChats
