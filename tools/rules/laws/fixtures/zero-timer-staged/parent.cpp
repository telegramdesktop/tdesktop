void Refresh() {
	legacy.callOnce(0);
	timer.callOnce(
		// Dispatch after refresh.
		50,
		Qt::PreciseTimer);
}
