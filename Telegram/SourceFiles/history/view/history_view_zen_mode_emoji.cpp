/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "history/view/history_view_zen_mode_emoji.h"

#include "lang/lang_keys.h"
#include "ui/emoji_config.h"
#include "ui/text/text.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/text/text_utilities.h"

namespace HistoryView {
namespace {

constexpr auto kHiddenEmojiData = "zen-mode-emoji"_cs;

class HiddenEmoji final : public Ui::Text::CustomEmoji {
public:
	explicit HiddenEmoji(QStringView data);

	int width() override;
	QString entityData() override;
	Ui::Text::CustomEmojiSemantics semantics() override;
	void paint(QPainter &p, const Context &context) override;
	void unload() override;
	bool ready() override;
	bool readyInDefaultState() override;

private:
	const QString _data;

};

HiddenEmoji::HiddenEmoji(QStringView data) : _data(data.toString()) {
}

int HiddenEmoji::width() {
	return 0;
}

QString HiddenEmoji::entityData() {
	return _data;
}

Ui::Text::CustomEmojiSemantics HiddenEmoji::semantics() {
	return {
		.isEmoji = true,
		.isRealCustomEmoji = false,
		.exportEntity = (_data != kHiddenEmojiData.utf16()),
		.unloadPersistentAnimation = false,
		.allowCustomEmojiClick = false,
	};
}

void HiddenEmoji::paint(QPainter &p, const Context &context) {
}

void HiddenEmoji::unload() {
}

bool HiddenEmoji::ready() {
	return true;
}

bool HiddenEmoji::readyInDefaultState() {
	return true;
}

template <typename Callback>
void EnumerateEmoji(const TextWithEntities &text, Callback &&callback) {
	const auto begin = text.text.constData();
	const auto end = begin + text.text.size();
	auto entity = text.entities.begin();
	for (auto ch = begin; ch != end;) {
		const auto offset = int(ch - begin);
		while (entity != text.entities.end()
			&& (entity->type() != EntityType::CustomEmoji
				|| entity->offset() + entity->length() <= offset)) {
			++entity;
		}
		auto length = 0;
		const auto custom = (entity != text.entities.end())
			&& (entity->offset() <= offset);
		if (custom) {
			length = entity->offset() + entity->length() - offset;
		} else if (!Ui::Emoji::Find(ch, end, &length)) {
			length = 0;
		}
		if (!callback(offset, length, custom)) {
			return;
		}
		ch += std::clamp(length, 1, int(end - ch));
	}
}

[[nodiscard]] bool HasOnlyEmoji(const TextWithEntities &text) {
	const auto invisible = [](QChar ch) {
		return ch.isSpace() || (ch.category() == QChar::Other_Format);
	};
	auto result = false;
	EnumerateEmoji(text, [&](int offset, int length, bool) {
		if (length > 0) {
			result = true;
		} else if (!invisible(text.text[offset])) {
			result = false;
			return false;
		}
		return true;
	});
	return result;
}

} // namespace

Ui::Text::MarkedContext HiddenEmojiContext(
		Ui::Text::MarkedContext context) {
	context.customEmojiFactory = [](
			QStringView data,
			const Ui::Text::MarkedContext &) {
		return std::make_unique<HiddenEmoji>(data);
	};
	return context;
}

TextWithEntities HideEmoji(TextWithEntities text) {
	auto added = EntitiesInText();
	EnumerateEmoji(text, [&](int offset, int length, bool custom) {
		if (length > 0 && !custom) {
			added.push_back({
				EntityType::CustomEmoji,
				offset,
				length,
				kHiddenEmojiData.utf16(),
			});
		}
		return true;
	});
	if (!added.isEmpty()) {
		text.entities.append(added);
		ranges::stable_sort(
			text.entities,
			ranges::less(),
			&EntityInText::offset);
	}
	return text;
}

TextWithEntities HideEmojiInPreview(TextWithEntities text) {
	return HasOnlyEmoji(text)
		? Ui::Text::Colorized(tr::lng_zen_mode_emoji(tr::now))
		: HideEmoji(std::move(text));
}

} // namespace HistoryView
