/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "ui/chat/forward_options_box.h"

#include "lang/lang_keys.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/labels.h"

namespace Ui {

void FillForwardOptions(
		Fn<not_null<AbstractCheckView*>(
			rpl::producer<QString> &&,
			bool)> createView,
		ForwardOptions options,
		Fn<void(ForwardOptions)> optionsChanged,
		rpl::lifetime &lifetime,
		bool allowSenderNames) {
	Expects(optionsChanged != nullptr);

	const auto names = allowSenderNames ? createView(
		(options.sendersCount == 1
			? tr::lng_forward_show_sender
			: tr::lng_forward_show_senders)(),
		!options.dropNames).get() : nullptr;
	const auto captions = options.captionsCount
		? createView(
			(options.captionsCount == 1
				? tr::lng_forward_show_caption
				: tr::lng_forward_show_captions)(),
			!options.dropCaptions).get()
		: nullptr;

	const auto notify = [=] {
		const auto dropCaptions = captions && !captions->checked();
		optionsChanged({
			.sendersCount = options.sendersCount,
			.captionsCount = options.captionsCount,
			.dropNames = dropCaptions
				|| (names ? !names->checked() : options.dropNames),
			.dropCaptions = dropCaptions,
		});
	};
	if (names) {
		names->checkedChanges(
		) | rpl::on_next([=](bool showNames) {
			if (showNames && captions && !captions->checked()) {
				captions->setChecked(true, anim::type::normal);
			} else {
				notify();
			}
		}, lifetime);
	}
	if (captions) {
		captions->checkedChanges(
		) | rpl::on_next([=](bool showCaptions) {
			if (!showCaptions && names && names->checked()) {
				names->setChecked(false, anim::type::normal);
			} else {
				notify();
			}
		}, lifetime);
	}
}

} // namespace Ui
