#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static unsigned long long now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

static void sleep_ns(unsigned long long ns)
{
	struct timespec ts = {.tv_sec = ns / 1000000000ULL,
			      .tv_nsec = ns % 1000000000ULL};

	nanosleep(&ts, NULL);
}

int main(int argc, char **argv)
{
	unsigned long long delay_ms, busy_us, sleep_us, run_s, end, burst_end;

	if (argc != 5) {
		fprintf(stderr, "usage: %s DELAY_MS BUSY_US SLEEP_US RUN_S\n",
			argv[0]);
		return 2;
	}
	delay_ms = strtoull(argv[1], NULL, 10);
	busy_us = strtoull(argv[2], NULL, 10);
	sleep_us = strtoull(argv[3], NULL, 10);
	run_s = strtoull(argv[4], NULL, 10);

	sleep_ns(delay_ms * 1000000ULL);
	end = now_ns() + run_s * 1000000000ULL;
	while (now_ns() < end) {
		burst_end = now_ns() + busy_us * 1000ULL;
		while (now_ns() < burst_end)
			;
		sleep_ns(sleep_us * 1000ULL);
	}
	return 0;
}
