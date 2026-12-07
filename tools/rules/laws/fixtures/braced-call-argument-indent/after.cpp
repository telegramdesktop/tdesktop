void send() {
	enqueueAndSend(
		{
			.seq = seq,
			.wrapper = std::move(wrapper),
		},
		&record);
}
