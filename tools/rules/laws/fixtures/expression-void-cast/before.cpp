void run(int *value) {
	static_cast<void>(read());
	(void)value;
	const auto first = static_cast<void*>(value);
	const auto second = (void*)value;
	const auto text = "static_cast<void>(read()); (void)value;";
}
