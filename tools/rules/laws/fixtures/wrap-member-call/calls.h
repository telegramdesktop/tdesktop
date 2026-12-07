struct Controller {
	void showNotificationWithIcon(int message);
};
extern Controller *controller;
inline constexpr auto messageToDisplayInTheNotificationBodyText = 1;
