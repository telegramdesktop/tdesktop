/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "secret_scheme.h"

#include <QtCore/QByteArray>
#include <cstring>

namespace SecretChats {

class PrimesView final {
public:
	explicit PrimesView(const QByteArray &data)
	: _size(data.size() / int(sizeof(mtpPrime)))
	, _data(reinterpret_cast<const mtpPrime*>(data.constData())) {
		if (reinterpret_cast<quintptr>(_data) % alignof(mtpPrime)) {
			_buffer.resize(_size);
			std::memcpy(
				_buffer.data(),
				data.constData(),
				_size * int(sizeof(mtpPrime)));
			_data = _buffer.constData();
		}
	}

	PrimesView(const QByteArray &&) = delete;
	PrimesView(const PrimesView &) = delete;
	PrimesView &operator=(const PrimesView &) = delete;

	[[nodiscard]] const mtpPrime *data() const & {
		return _data;
	}
	const mtpPrime *data() const && = delete;

	[[nodiscard]] int size() const {
		return _size;
	}

private:
	mtpBuffer _buffer;
	int _size = 0;
	const mtpPrime *_data = nullptr;

};

} // namespace SecretChats
