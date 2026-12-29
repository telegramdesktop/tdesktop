/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/control/folders_control.h"

#include "apiwrap.h"
#include "core/application.h"
#include "data/data_chat_filters.h"
#include "data/data_peer.h"
#include "data/data_premium_limits.h"
#include "data/data_session.h"
#include "history/history.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/filter_icons.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <set>

namespace Core {
namespace {

constexpr auto kTitleLimit = 12;
constexpr auto kColorCount = 7;

[[nodiscard]] QJsonObject Icons() {
	auto result = QJsonObject();
	for (auto i = 0; i != int(Ui::FilterIcon::Edit); ++i) {
		const auto icon = Ui::FilterIcon(i);
		if (icon == Ui::FilterIcon::Like) {
			continue; // The server acknowledges this icon but clears it.
		}
		const auto &entry = Ui::LookupFilterIcon(icon);
		result.insert(entry.name, entry.emoji);
	}
	return result;
}

[[nodiscard]] QByteArray Response(QJsonObject result, QString error = {}) {
	result.insert("ok", error.isEmpty());
	if (!error.isEmpty()) {
		result.insert("error", error);
	}
	return QJsonDocument(result).toJson(QJsonDocument::Compact);
}

[[nodiscard]] bool OnlyKeys(
		const QJsonObject &object,
		std::initializer_list<QString> allowed) {
	for (auto i = object.begin(); i != object.end(); ++i) {
		if (!ranges::contains(allowed, i.key())) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] QJsonArray ChatIds(const auto &list) {
	auto result = QJsonArray();
	for (const auto &history : list) {
		const auto id = history->peer->id;
		result.append(peerIsUser(id)
			? QString::number(peerToUser(id).bare)
			: peerIsChat(id)
			? u"-"_q + QString::number(peerToChat(id).bare)
			: QString::number(
				-1000000000000LL - qint64(peerToChannel(id).bare)));
	}
	return result;
}

[[nodiscard]] QJsonObject Describe(
		const Data::ChatFilter &filter,
		bool full) {
	using Flag = Data::ChatFilter::Flag;
	if (!filter.id()) {
		return {
			{ "id", 0 },
			{ "type", "default" },
			{ "title", "All Chats" },
		};
	}
	const auto flags = filter.flags();
	const auto color = filter.colorIndex();
	const auto emoji = filter.iconEmoji();
	const auto icon = Ui::LookupFilterIconByEmoji(emoji);
	const auto effective = Ui::ComputeFilterIcon(filter);
	auto result = QJsonObject{
		{ "id", filter.id() },
		{ "type", filter.chatlist() ? "shared" : "regular" },
		{ "title", filter.titleText().text },
		{ "staticTitle", filter.staticTitle() },
		{ "icon", icon
			? QJsonValue(Ui::LookupFilterIcon(*icon).name)
			: QJsonValue() },
		{ "effectiveIcon", Ui::LookupFilterIcon(effective).name },
		{ "emoji", emoji },
		{ "color", color ? QJsonValue(int(*color)) : QJsonValue() },
		{ "include", QJsonObject{
			{ "contacts", !!(flags & Flag::Contacts) },
			{ "nonContacts", !!(flags & Flag::NonContacts) },
			{ "groups", !!(flags & Flag::Groups) },
			{ "channels", !!(flags & Flag::Channels) },
			{ "bots", !!(flags & Flag::Bots) },
		} },
		{ "exclude", QJsonObject{
			{ "read", !!(flags & Flag::NoRead) },
			{ "muted", !!(flags & Flag::NoMuted) },
			{ "archived", !!(flags & Flag::NoArchived) },
		} },
		{ "counts", QJsonObject{
			{ "included", int(filter.always().size()) },
			{ "excluded", int(filter.never().size()) },
			{ "pinned", int(filter.pinned().size()) },
		} },
	};
	if (full) {
		result.insert("included", ChatIds(filter.always()));
		result.insert("excluded", ChatIds(filter.never()));
		result.insert("pinned", ChatIds(filter.pinned()));
		auto entities = QJsonArray();
		for (const auto &entity : filter.titleText().entities) {
			entities.append(
				QJsonObject{
					{ "type", int(entity.type()) },
					{ "offset", entity.offset() },
					{ "length", entity.length() },
					{ "data", entity.data() },
				});
		}
		result.insert("entities", entities);
	}
	return result;
}

[[nodiscard]] MTPDialogFilter Edited(
		const MTPDialogFilter &original,
		const QString &title,
		const QString &emoji,
		int color) {
	const auto edit = [&](const auto &data) {
		using Type = std::decay_t<decltype(data)>;
		using Flag = typename Type::Flag;
		auto flags = data.vflags().v;
		if (emoji != qs(data.vemoticon().value_or_empty())) {
			flags |= Flag::f_emoticon;
		}
		if (color >= 0) {
			flags |= Flag::f_color;
		} else {
			flags &= ~Flag::f_color;
		}
		const auto text = (title == qs(data.vtitle().data().vtext()))
			? data.vtitle()
			: MTPTextWithEntities(MTP_textWithEntities(
				MTP_string(title),
				MTP_vector<MTPMessageEntity>()));
		if constexpr (std::is_same_v<Type, MTPDdialogFilter>) {
			return MTP_dialogFilter(
				MTP_flags(flags),
				data.vid(),
				text,
				MTP_string(emoji),
				MTP_int(color),
				data.vpinned_peers(),
				data.vinclude_peers(),
				data.vexclude_peers());
		} else {
			return MTP_dialogFilterChatlist(
				MTP_flags(flags),
				data.vid(),
				text,
				MTP_string(emoji),
				MTP_int(color),
				data.vpinned_peers(),
				data.vinclude_peers());
		}
	};
	return (original.type() == mtpc_dialogFilter)
		? edit(original.c_dialogFilter())
		: edit(original.c_dialogFilterChatlist());
}

struct Plan {
	QJsonObject result;
	std::vector<std::pair<int, MTPDialogFilter>> edits;
	QVector<MTPint> order;

};

struct Batch {
	not_null<Main::Session*> session;
	QPointer<QObject> context;
	Fn<void(QByteArray)> reply;
	Plan plan;
	QJsonArray applied;

};

void Save(const std::shared_ptr<Batch> &batch) {
	const auto index = int(batch->applied.size());
	const auto reorder = (index == batch->plan.edits.size());
	const auto finish = [=](QString error) {
		batch->plan.result.insert("applied", batch->applied);
		batch->reply(Response(batch->plan.result, error));
	};
	if (reorder && batch->plan.order.empty()) {
		return finish({});
	} else if (!batch->context || App().passcodeLocked()) {
		return finish(u"INTERRUPTED"_q);
	}
	const auto step = reorder
		? QJsonValue("order")
		: QJsonValue(batch->plan.edits[index].first);
	const auto failed = [=](QString error) {
		batch->plan.result.insert("failed", step);
		finish(error);
	};
	const auto fail = [=](const MTP::Error &e) { failed(e.type()); };
	const auto done = [=](const MTPBool &result) {
		if (!mtpIsTrue(result)) {
			return failed(u"UPDATE_REJECTED"_q);
		}
		auto &filters = batch->session->data().chatsFilters();
		batch->applied.append(step);
		if (reorder) {
			const auto order = MTP_vector<MTPint>(batch->plan.order);
			filters.apply(MTP_updateDialogFilterOrder(order));
			finish({});
		} else {
			filters.apply(
				MTP_updateDialogFilter(
					MTP_flags(MTPDupdateDialogFilter::Flag::f_filter),
					MTP_int(step.toInt()),
					batch->plan.edits[index].second));
			Save(batch);
		}
	};
	auto &api = batch->session->api();
	if (reorder) {
		api.request(
			MTPmessages_UpdateDialogFiltersOrder(
				MTP_vector<MTPint>(batch->plan.order)
			)).done(done).fail(fail).handleFloodErrors().send();
	} else {
		api.request(
			MTPmessages_UpdateDialogFilter(
				MTP_flags(MTPmessages_UpdateDialogFilter::Flag::f_filter),
				MTP_int(step.toInt()),
				batch->plan.edits[index].second
			)).done(done).fail(fail).handleFloodErrors().send();
	}
}

[[nodiscard]] QString Prepare(
		Plan &plan,
		bool premium,
		const QJsonObject &body,
		const QVector<MTPDialogFilter> &raw,
		const std::vector<Data::ChatFilter> &filters) {
	if (!OnlyKeys(body, { "update", "order" })
		|| (body.contains("update") && !body.value("update").isArray())
		|| (body.contains("order") && !body.value("order").isArray())) {
		return u"INVALID_BATCH"_q;
	}
	const auto updates = body.value("update").toArray();
	if (updates.empty() && !body.contains("order")) {
		return u"EMPTY_BATCH"_q;
	}
	auto seen = std::set<int>();
	auto changes = QJsonArray();
	const auto icons = Icons();
	for (const auto value : updates) {
		auto item = value.toObject();
		const auto id = item.value("id").toInt(-1);
		plan.result.insert("invalidId", id);
		if (id <= 0
			|| item.size() < 2
			|| !OnlyKeys(item, { "id", "title", "icon", "color" })
			|| !seen.insert(id).second) {
			return u"INVALID_UPDATE"_q;
		}
		const auto i = ranges::find(filters, id, &Data::ChatFilter::id);
		if (i == filters.end()) {
			return u"FOLDER_NOT_FOUND"_q;
		}
		const auto before = Describe(*i, false);
		auto title = i->titleText().text;
		auto emoji = i->iconEmoji();
		auto color = before.value("color").toInt(-1);
		if (item.contains("title")) {
			title = item.value("title").toString();
			const auto invalid = ranges::any_of(title, [](QChar ch) {
				return ch.category() == QChar::Other_Control
					|| ch.category() == QChar::Separator_Line
					|| ch.category() == QChar::Separator_Paragraph;
			});
			title = title.trimmed();
			const auto empty = ranges::all_of(title, [](QChar ch) {
				return ch.isSpace() || ch.category() == QChar::Other_Format;
			});
			const auto length = Ui::ComputeRealUnicodeCharactersCount(title);
			if (invalid || empty || length > kTitleLimit) {
				return u"INVALID_TITLE"_q;
			}
			item.insert("title", title);
		}
		if (item.contains("icon")) {
			const auto icon = item.value("icon");
			if (!icon.isNull() && !icons.contains(icon.toString())) {
				plan.result.insert("icons", icons);
				return u"INVALID_ICON"_q;
			}
			if (icon.isNull() || icon != before.value("icon")) {
				emoji = icons.value(icon.toString()).toString();
			}
		}
		if (item.contains("color")) {
			const auto field = item.value("color");
			color = field.toInt(-1);
			if (!field.isNull() && (color < 0 || color >= kColorCount)) {
				return u"INVALID_COLOR"_q;
			}
			if (color >= 0
				&& color != before.value("color").toInt(-1)
				&& !premium) {
				return u"PREMIUM_REQUIRED"_q;
			}
		}
		plan.result.remove("invalidId");
		auto diff = QJsonObject();
		for (auto field = item.begin(); field != item.end(); ++field) {
			const auto key = field.key();
			if ((key == u"icon"_q)
				? (emoji != i->iconEmoji())
				: (before.value(key) != field.value())) {
				diff[key] = QJsonObject{
					{ "from", before.value(key) },
					{ "to", field.value() },
				};
			}
		}
		if (!diff.empty()) {
			diff.insert("id", id);
			changes.append(diff);
			const auto edited = Edited(
				raw[i - filters.begin()],
				title,
				emoji,
				color);
			plan.edits.emplace_back(id, edited);
		}
	}
	if (body.contains("order")) {
		auto current = QJsonArray();
		auto remaining = std::set<int>();
		for (const auto &filter : filters) {
			current.append(filter.id());
			remaining.insert(filter.id());
		}
		const auto order = body.value("order").toArray();
		for (const auto value : order) {
			const auto id = value.toInt(-1);
			if (!remaining.erase(id)) {
				return u"INVALID_ORDER"_q;
			}
			plan.order.push_back(MTP_int(id));
		}
		if (!remaining.empty() || order.empty()) {
			return u"INVALID_ORDER"_q;
		} else if (order == current) {
			plan.order.clear();
		} else if (!premium && order.first().toInt() != 0) {
			return u"PREMIUM_REQUIRED"_q;
		} else {
			changes.append(
				QJsonObject{
					{ "order", QJsonObject{
						{ "from", current },
						{ "to", order },
					} },
				});
		}
	}
	plan.result.insert("changes", changes);
	plan.result.insert("unchanged", changes.empty());
	return {};
}

void Process(
		const std::shared_ptr<Batch> &batch,
		const QString &verb,
		const QJsonObject &input,
		const MTPmessages_DialogFilters &data) {
	const auto finish = [&](QString error = {}) {
		batch->reply(Response(batch->plan.result, error));
	};
	if (!batch->context || App().passcodeLocked()) {
		return finish(u"INTERRUPTED"_q);
	}
	auto buffer = mtpBuffer();
	data.data().vfilters().write(buffer);
	const auto revision = QString::fromLatin1(QCryptographicHash::hash(
		QByteArrayView(
			reinterpret_cast<const char*>(buffer.constData()),
			buffer.size() * sizeof(mtpPrime)),
		QCryptographicHash::Sha256).toHex());
	auto body = input;
	const auto expected = body.take("revision");
	const auto listing = (verb == u"folders"_q);
	const auto getting = (verb == u"folder-get"_q);
	const auto key = listing || getting || verb == u"folders-plan"_q
		? "revision"
		: "baseRevision";
	batch->plan.result.insert(key, revision);
	if (!expected.isUndefined() && expected.toString() != revision) {
		return finish(u"REVISION_MISMATCH"_q);
	}
	auto raw = data.data().vfilters().v;
	if (ranges::none_of(raw, [](const MTPDialogFilter &filter) {
		return filter.type() == mtpc_dialogFilterDefault;
	})) {
		raw.prepend(MTP_dialogFilterDefault());
	}
	auto filters = std::vector<Data::ChatFilter>();
	const auto owner = &batch->session->data();
	for (const auto &filter : raw) {
		filters.push_back(Data::ChatFilter::FromTL(filter, owner));
	}
	if (listing || getting) {
		const auto full = body.value("full");
		if (listing
			&& (!OnlyKeys(body, { "full" })
				|| (!full.isUndefined() && !full.isBool()))) {
			return finish(u"INVALID_LIST"_q);
		} else if (getting && !OnlyKeys(body, { "id" })) {
			return finish(u"INVALID_GET"_q);
		}
		auto result = QJsonArray();
		for (const auto &filter : filters) {
			if (listing) {
				result.append(Describe(filter, body.value("full").toBool()));
			} else if (filter.id() == body.value("id").toInt(-1)) {
				batch->plan.result.insert("folder", Describe(filter, true));
				return finish();
			}
		}
		if (getting) {
			return finish(u"FOLDER_NOT_FOUND"_q);
		}
		batch->plan.result.insert("folders", result);
		return finish();
	}
	if (verb == u"folder-update"_q) {
		body = QJsonObject{ { "update", QJsonArray{ body } } };
	} else if (verb == u"folders-reorder"_q && !OnlyKeys(body, { "order" })) {
		return finish(u"INVALID_ORDER"_q);
	}
	const auto error = Prepare(
		batch->plan,
		batch->session->premium(),
		body,
		raw,
		filters);
	if (!error.isEmpty() || verb == u"folders-plan"_q) {
		return finish(error);
	}
	Save(batch);
}

} // namespace

QByteArray HandleFoldersControl(
		const QString &command,
		not_null<QObject*> context,
		Fn<void(QByteArray)> reply) {
	if (App().passcodeLocked() || !App().domain().started()) {
		return Response({}, u"ACCOUNT_UNAVAILABLE"_q);
	}
	const auto verb = command.section(':', 0, 0);
	const auto payload = command.mid(verb.size() + 1);
	auto body = QJsonObject();
	if (command.contains(':')) {
		if (verb == u"folder-get"_q
			&& QString::number(payload.toInt()) == payload) {
			body.insert("id", payload.toInt());
		} else {
			const auto json = QByteArray::fromBase64(
				payload.toLatin1(),
				QByteArray::Base64UrlEncoding
					| QByteArray::AbortOnBase64DecodingErrors);
			const auto doc = QJsonDocument::fromJson(json);
			if (!doc.isObject()) {
				return Response({}, u"INVALID_PAYLOAD"_q);
			}
			body = doc.object();
		}
	}
	const auto account = body.take("account");
	if (verb == u"folder-icons"_q && body.empty()) {
		return Response({ { "icons", Icons() } });
	}
	auto accounts = QJsonArray();
	auto session = static_cast<Main::Session*>(nullptr);
	for (const auto &entry : App().domain().accounts()) {
		if (const auto current = entry.account->maybeSession()) {
			const auto id = QString::number(current->uniqueId());
			accounts.append(id);
			if (account.isUndefined() || account.toString() == id) {
				session = current;
			}
		}
	}
	if (!session || (account.isUndefined() && accounts.size() > 1)) {
		const auto error = session
			? u"ACCOUNT_REQUIRED"_q
			: u"ACCOUNT_NOT_FOUND"_q;
		return Response({ { "accounts", accounts } }, error);
	}
	auto result = QJsonObject{
		{ "account", QString::number(session->uniqueId()) },
	};
	if (verb == u"folder-limits"_q && body.empty()) {
		const auto limits = Data::PremiumLimits(session);
		result.insert("premium", session->premium());
		result.insert("maxFolders", limits.dialogFiltersCurrent());
		result.insert("maxChats", limits.dialogFiltersChatsCurrent());
		result.insert("maxTitleLength", kTitleLimit);
		result.insert("colorCount", kColorCount);
		return Response(result);
	} else if (!reply
		|| (verb != u"folders"_q
			&& verb != u"folder-get"_q
			&& verb != u"folder-update"_q
			&& verb != u"folders-reorder"_q
			&& verb != u"folders-plan"_q
			&& verb != u"folders-apply"_q)) {
		return Response({}, u"INVALID_COMMAND"_q);
	}
	const auto writing = (verb == u"folders-apply"_q
		|| verb == u"folders-reorder"_q
		|| verb == u"folder-update"_q);
	static auto pending = std::weak_ptr<Batch>();
	if (writing && !pending.expired()) {
		return Response(result, u"FOLDERS_BUSY"_q);
	}
	const auto batch = std::make_shared<Batch>(
		Batch{
			.session = session,
			.context = context.get(),
			.reply = std::move(reply),
			.plan = { .result = result },
		});
	if (writing) {
		pending = batch;
	}
	session->api().request(MTPmessages_GetDialogFilters()).done([=](
			const MTPmessages_DialogFilters &data) {
		Process(batch, verb, body, data);
	}).fail([=](const MTP::Error &error) {
		batch->reply(Response(result, error.type()));
	}).handleFloodErrors().send();
	return {};
}

} // namespace Core
