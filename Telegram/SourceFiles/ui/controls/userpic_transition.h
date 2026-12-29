/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtGui/QImage>

namespace Ui {

class UserpicTransition final {
public:
	[[nodiscard]] static QImage Capture(
		UserpicTransition *transition,
		const QImage &current,
		float64 progress);

	explicit UserpicTransition(QImage previous);

	UserpicTransition(const UserpicTransition &other) = delete;
	UserpicTransition &operator=(const UserpicTransition &other) = delete;

	~UserpicTransition();

	void start(QImage next);
	[[nodiscard]] bool watercolor() const;
	[[nodiscard]] const QImage &frame(float64 progress);

private:
	QImage _previous;
	QImage _next;
	QImage _mask;
	QImage _frame;
	int _step = -1;

};

} // namespace Ui
