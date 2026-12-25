/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/cli/cli_folders.h"

#include "base/basic_types.h"
#include "core/cli/cli_ipc.h"
#include "core/cli/cli_output.h"
#include "core/control/cli_control.h"
#include "platform/platform_cli.h"

#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Core::Cli {
namespace {

[[nodiscard]] QByteArray FormatPlan(const QJsonObject &result) {
	auto text = "Account "
		+ result.value("account").toString().toUtf8()
		+ "\nRevision "
		+ result.value("revision").toString().toUtf8()
		+ '\n';
	if (result.value("unchanged").toBool()) {
		return text + "No changes.\n";
	}
	const auto format = [](QJsonValue value) {
		const auto json = QJsonDocument(QJsonArray{ value }).toJson(
			QJsonDocument::Compact);
		return json.mid(1, json.size() - 2);
	};
	for (const auto change : result.value("changes").toArray()) {
		const auto fields = change.toObject();
		const auto prefix = fields.contains("id")
			? "#" + QByteArray::number(fields.value("id").toInt()) + ' '
			: QByteArray();
		for (auto i = fields.begin(); i != fields.end(); ++i) {
			if (i.key() != u"id"_q) {
				const auto diff = i.value().toObject();
				text += prefix
					+ i.key().toUtf8()
					+ ' '
					+ format(diff.value("from"))
					+ " -> "
					+ format(diff.value("to"))
					+ '\n';
			}
		}
	}
	return text;
}

} // namespace

int PrintFoldersHelp() {
	const auto help = R"(Telegram --folders ACTION [--account ID] [--json]
                          [--workdir PATH]

  list [--full]       Show folders in tab order
  get ID              Show rules, chat IDs and title entities
  icons | limits      Show icon names or account limits
  rename ID TITLE     Replace the plain title
  icon ID NAME        Set an icon or use auto to reset
  color ID N          Set a tag color (0-6 or none)
  reorder 0,3,2       Supply every folder ID, including All Chats (0)
  update JSON         Change one folder, e.g. {"id":3,"icon":"work"}
  plan JSON           Preview changes without writing
  apply JSON          Apply changes sequentially, stopping on error

Use - for JSON on stdin. If list returns ACCOUNT_REQUIRED, pass --account ID
using one of the returned IDs. Use --json for compact machine-readable output.
Example batch (copy account and revision from list):
{"account":"123","revision":"...","update":[{"id":3,"title":"Work"}],
 "order":[0,3]}
Omit unchanged fields. Set icon or color to null to clear it.
After a timeout or partial result, list again before retrying.
)";
	return Platform::WriteCliOutput(help, false) ? 0 : 1;
}

int RunFolders(const Folders &folders, const QString &directory) {
	const auto &args = folders.args;
	const auto verb = args.front();
	const auto invalid = [] { return PrintError({ Error::InvalidFolders }); };
	if (folders.full && verb != u"list"_q) {
		return invalid();
	}
	auto command = "folders-" + verb.toLatin1();
	auto body = QJsonObject();
	const auto id = args.value(1).toInt();
	if (verb == u"list"_q && args.size() == 1) {
		command = "folders";
		if (folders.full) {
			body.insert("full", true);
		}
	} else if ((verb == u"icons"_q || verb == u"limits"_q)
			&& args.size() == 1) {
		command = "folder-" + verb.toLatin1();
	} else if (verb == u"get"_q
			&& args.size() == 2
			&& QString::number(id) == args[1]) {
		command = "folder-get";
		body.insert("id", id);
	} else if (verb == u"reorder"_q && args.size() == 2) {
		auto order = QJsonArray();
		for (const auto &part : args[1].split(',')) {
			if (QString::number(part.toInt()) != part) {
				return invalid();
			}
			order.append(part.toInt());
		}
		body.insert("order", order);
	} else if (args.size() == 3 && id > 0) {
		command = "folder-update";
		body.insert("id", id);
		const auto &value = args[2];
		if (verb == u"rename"_q) {
			body.insert("title", value);
		} else if (verb == u"icon"_q) {
			body["icon"] = value == u"auto"_q
				? QJsonValue()
				: QJsonValue(value);
		} else if (verb == u"color"_q
				&& (value == u"none"_q
					|| QString::number(value.toInt()) == value)) {
			body["color"] = value == u"none"_q
				? QJsonValue()
				: QJsonValue(value.toInt());
		} else {
			return invalid();
		}
	} else if (args.size() == 2
			&& (verb == u"plan"_q
				|| verb == u"apply"_q
				|| verb == u"update"_q)) {
		if (verb == u"update"_q) {
			command = "folder-update";
		}
		auto input = args[1].toUtf8();
		if (input == "-") {
			auto file = QFile();
			if (!file.open(stdin, QIODevice::ReadOnly)) {
				return PrintFailure(u"Could not read stdin."_q);
			}
			input = file.read(kMaxRequestSize);
			if (input.size() >= kMaxRequestSize) {
				return invalid();
			}
		}
		const auto doc = QJsonDocument::fromJson(input);
		if (!doc.isObject()) {
			return invalid();
		}
		body = doc.object();
	} else {
		return invalid();
	}
	if (!folders.account.isEmpty()) {
		if (body.contains("account")
			&& body.value("account") != folders.account) {
			return invalid();
		}
		body.insert("account", folders.account);
	}
	auto request = "CTRL:" + command;
	if (!body.isEmpty()) {
		const auto json = QJsonDocument(body).toJson(QJsonDocument::Compact);
		request += ':' + json.toBase64(QByteArray::Base64UrlEncoding);
	} else if (args.size() > 1) {
		return invalid();
	}
	if (request.size() >= kMaxRequestSize) {
		return invalid();
	}
	const auto print = [&](const QByteArray &data) {
		const auto doc = QJsonDocument::fromJson(data);
		const auto ok = doc.object().value("ok");
		if (!ok.isBool()) {
			return PrintFailure(u"Invalid folder response."_q);
		}
		const auto output = folders.json
			? doc.toJson(QJsonDocument::Compact) + '\n'
			: (ok.toBool() && verb == u"plan"_q)
			? FormatPlan(doc.object())
			: doc.toJson();
		return (Platform::WriteCliOutput(output, !ok.toBool()) && ok.toBool())
			? 0
			: 1;
	};
	return RunControl(directory, request, 60000, print);
}

} // namespace Core::Cli
