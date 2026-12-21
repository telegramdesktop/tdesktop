#pragma once

#include "secret_chats/secret_chats_task.h"

struct FilePrepareResult;

namespace SecretChats {

struct ForwardStep;

class Chat;
struct FileSecret;

Task<> SendPreparedFile(
	not_null<Chat*> chat,
	std::shared_ptr<FilePrepareResult> file,
	uint64 groupedId,
	const FileSecret &secret,
	std::shared_ptr<ForwardStep> forward,
	Fn<bool()> valid,
	Fn<void()> failed);

} // namespace SecretChats
