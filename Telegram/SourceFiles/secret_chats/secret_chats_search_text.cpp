#include "secret_chats/secret_chats_search_text.h"

namespace SecretChats::Search {

QString Fold(const QString &text) {
	auto result = text;
	auto data = result.data();
	const auto count = int(result.size());
	for (auto i = 0; i != count; ) {
		const auto high = data[i].unicode();
		if (QChar::isHighSurrogate(high)
			&& i + 1 < count
			&& QChar::isLowSurrogate(data[i + 1].unicode())) {
			const auto folded = QChar::toCaseFolded(
				QChar::surrogateToUcs4(
					high,
					data[i + 1].unicode()));
			data[i] = QChar::highSurrogate(folded);
			data[i + 1] = QChar::lowSurrogate(folded);
			i += 2;
		} else {
			data[i] = data[i].toCaseFolded();
			++i;
		}
	}
	return result;
}

bool Matches(const QString &text, const QString &query) {
	return Fold(text).contains(Fold(query));
}

} // namespace SecretChats::Search
