/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

namespace ChatHelpers {
class Show;
} // namespace ChatHelpers

namespace Iv {
struct RichPage;
} // namespace Iv

namespace Iv::Editor {

[[nodiscard]] TextWithEntities SecretChatFallbackText(RichPage page);

[[nodiscard]] bool SubmitSecretChatArticle(
	std::shared_ptr<ChatHelpers::Show> show,
	const RichPage &page,
	Fn<bool(TextWithEntities)> send,
	Fn<void()> close);

} // namespace Iv::Editor
