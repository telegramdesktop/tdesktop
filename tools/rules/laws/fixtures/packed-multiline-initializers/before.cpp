void run() {
	const auto top = std::max({ skip, padding.top(),
		cover,
	});
	tabs.push_back(
		{ .id = code, .text = tr::marked(
			BotInfoLanguageName(code)) });
	const float values[] = {
		1.f,
		float(width()), float(height()), 0.f, 0.f,
	};
	spans.push_back({ at.item, 0,
		int(text.size()) });
}
