int inner(int value);
void sink(int value);
void run() {
	sink(
		inner(
			/*value=*/1
		)
	);
}
