/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/flags.h"
#include "history/view/history_view_object.h"
#include "ui/text/text.h"

class QPainter;

namespace Ui {
struct ChatPaintContext;
class AnimatedIcon;
struct ReactionFlyAnimationArgs;
class ReactionFlyAnimation;
} // namespace Ui

namespace Data {
class Reactions;
} // namespace Data

namespace HistoryView {

using PaintContext = Ui::ChatPaintContext;

class Element;
class Message;
struct TextState;

class BottomInfo final : public Object {
public:
	struct Data {
		enum class Flag : uint16 {
			Edited         = 0x001,
			OutLayout      = 0x002,
			Sending        = 0x004,
			RepliesContext = 0x008,
			Sponsored      = 0x010,
			Pinned         = 0x020,
			Imported       = 0x040,
			Shortcut       = 0x080,
			EstimateDate   = 0x100,
			ForwardedDate  = 0x200,
			Silent         = 0x400,
			EditedPrimary  = 0x800,
			Ephemeral      = 0x1000,
			Updated        = 0x2000,
			FullDate       = 0x4000,
			NameLine       = 0x8000,
			//Unread, // We don't want to pass and update it in Date for now.
		};
		friend inline constexpr bool is_flag_type(Flag) { return true; };
		using Flags = base::flags<Flag>;

		QDateTime date;
		QDateTime editedDate;
		QString author;
		EffectId effectId = 0;
		int64 tonStake = 0;
		int stars = 0;
		TimeId scheduleRepeatPeriod = 0;
		std::optional<int> views;
		std::optional<int> replies;
		std::optional<int> forwardsCount;
		Flags flags;

		[[nodiscard]] bool showsEditedDate() const;
		[[nodiscard]] bool showsLongDate() const;
		[[nodiscard]] int64 shownMinute() const;
	};
	BottomInfo(not_null<::Data::Reactions*> reactionsOwner, Data &&data);
	~BottomInfo();

	void update(Data &&data, int availableWidth);
	int fitNameLine(int availableWidth);

	[[nodiscard]] int firstLineWidth() const;
	[[nodiscard]] bool isWide() const;
	[[nodiscard]] TextState textState(
		not_null<const Message*> view,
		QPoint position) const;
	[[nodiscard]] bool isSignedAuthorElided() const;
	[[nodiscard]] int64 shownMinute() const;

	void paint(
		QPainter &p,
		QPoint position,
		int outerWidth,
		bool unread,
		bool inverted,
		bool leftToRight,
		const PaintContext &context) const;

	[[nodiscard]] auto takeEffectAnimation()
		-> std::unique_ptr<Ui::ReactionFlyAnimation>;
	void continueEffectAnimation(
		std::unique_ptr<Ui::ReactionFlyAnimation> animation);

	QRect effectIconGeometry() const;

private:
	struct Effect;

	void layout();
	void layoutDateText();
	void fitDateText();
	[[nodiscard]] QString dateText(bool compact) const;
	void layoutViewsText();
	void layoutRepliesText();
	void layoutEffectText();

	[[nodiscard]] int countEffectMaxWidth() const;
	[[nodiscard]] int countEffectHeight(int newWidth) const;
	void paintEffect(
		QPainter &p,
		QPoint origin,
		int left,
		int top,
		int availableWidth,
		const PaintContext &context) const;

	QSize countOptimalSize() override;
	QSize countCurrentSize(int newWidth) override;

	[[nodiscard]] Effect prepareEffectWithId(EffectId id);
	[[nodiscard]] ClickHandlerPtr replayEffectLink(
		not_null<const Message*> view,
		QPoint position) const;
	[[nodiscard]] ClickHandlerPtr replayEffectLink(
		not_null<const Message*> view) const;

	const not_null<::Data::Reactions*> _reactionsOwner;
	Data _data;
	Ui::Text::String _authorEditedDate;
	Ui::Text::String _views;
	Ui::Text::String _replies;
	std::unique_ptr<Effect> _effect;
	mutable ClickHandlerPtr _replayLink;
	int _effectMaxWidth = 0;
	QString _shownAuthor;
	int _shownAuthorLimit = 0;
	int _nameLineWidth = 0;
	int _fullWidth = 0;
	int _fullAuthorWidth = 0;
	int _compactDateSaves = 0;
	bool _compactDate = false;

};

[[nodiscard]] BottomInfo::Data BottomInfoDataFromMessage(
	not_null<Message*> message);
[[nodiscard]] int64 BottomInfoMinuteFromView(not_null<const Element*> view);

} // namespace HistoryView
