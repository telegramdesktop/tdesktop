/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "secret_scheme.h"
#include "ui/text/text_entity.h"

namespace Main {
class Session;
} // namespace Main

namespace SecretChats {

[[nodiscard]] QVector<SecretApi::MTPMessageEntity> EntitiesToSecret(
	const EntitiesInText &entities,
	int32 layer);

[[nodiscard]] EntitiesInText EntitiesFromSecret(
	not_null<Main::Session*> session,
	const QVector<SecretApi::MTPMessageEntity> &entities);

[[nodiscard]] EntitiesInText InboundEntities(
	not_null<Main::Session*> session,
	const QString &text,
	const QVector<SecretApi::MTPMessageEntity> &entities);

[[nodiscard]] QByteArray SerializeEntities(
	const QVector<SecretApi::MTPMessageEntity> &entities);

[[nodiscard]] QVector<SecretApi::MTPMessageEntity> ParseEntities(
	const QByteArray &serialized);

} // namespace SecretChats
