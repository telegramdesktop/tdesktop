void Refresh() {
	legacy.callOnce(0);
	timer.callOnce(
		// Dispatch after refresh.
		0,
		Qt::PreciseTimer);
	repeat->callEach(0L);
	base::call_delayed(crl::time{}, Refresh);
	startTimer(0ms);
	timer.callOnce(1);
	timer.callOnce(0 + delay);
	auto example = R"(timer.callOnce(0);)";
}
