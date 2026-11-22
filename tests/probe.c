#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <time.h>

#define NSEC_PER_SEC 1000000000ULL

struct thread {
	pthread_t tid;
	unsigned long long first, interval, work, end;
	unsigned long long *lat;
	unsigned long nr, cap;
};

static unsigned long long now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * NSEC_PER_SEC + ts.tv_nsec;
}

static void sleep_until(unsigned long long t)
{
	struct timespec ts = {.tv_sec = t / NSEC_PER_SEC,
			      .tv_nsec = t % NSEC_PER_SEC};

	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL))
		;
}

static void *run(void *arg)
{
	struct thread *t = arg;
	unsigned long long target = t->first, now, stop;

	prctl(PR_SET_TIMERSLACK, 1);
	while (target < t->end) {
		sleep_until(target);
		now = now_ns();
		if (t->nr < t->cap)
			t->lat[t->nr++] = now - target;
		stop = now + t->work;
		while (now_ns() < stop)
			;
		target += t->interval;
		while (target <= now_ns())
			target += t->interval;
	}
	return NULL;
}

static int cmp(const void *a, const void *b)
{
	unsigned long long x = *(const unsigned long long *)a;
	unsigned long long y = *(const unsigned long long *)b;

	return x < y ? -1 : x > y;
}

static double pct(unsigned long long *v, unsigned long n, double q)
{
	unsigned long i = (unsigned long)(q * (n - 1));

	return v[i] / 1000.0;
}

int main(int argc, char **argv)
{
	unsigned long long interval, work, run_s, start;
	unsigned long nr_threads, total = 0;
	unsigned long long *all;
	struct thread *th;

	if (argc != 5) {
		fprintf(stderr, "usage: %s THREADS INTERVAL_US WORK_US RUN_S\n",
			argv[0]);
		return 2;
	}
	nr_threads = strtoul(argv[1], NULL, 10);
	interval = strtoull(argv[2], NULL, 10) * 1000;
	work = strtoull(argv[3], NULL, 10) * 1000;
	run_s = strtoull(argv[4], NULL, 10);
	if (!nr_threads || !interval || !run_s) {
		fprintf(stderr,
			"probe: THREADS, INTERVAL_US and RUN_S must be > 0\n");
		return 2;
	}

	th = calloc(nr_threads, sizeof(*th));
	start = now_ns();
	for (unsigned long i = 0; i < nr_threads; i++) {
		th[i].interval = interval;
		th[i].work = work;
		th[i].first = start + interval + i * interval / nr_threads;
		th[i].end = start + run_s * NSEC_PER_SEC;
		th[i].cap = run_s * NSEC_PER_SEC / interval + 1;
		th[i].lat = malloc(th[i].cap * sizeof(*th[i].lat));
		if (!th[i].lat ||
		    pthread_create(&th[i].tid, NULL, run, &th[i])) {
			fprintf(stderr, "probe: cannot start thread %lu\n", i);
			return 1;
		}
	}
	for (unsigned long i = 0; i < nr_threads; i++) {
		pthread_join(th[i].tid, NULL);
		total += th[i].nr;
	}

	all = malloc((total ?: 1) * sizeof(*all));
	total = 0;
	for (unsigned long i = 0; i < nr_threads; i++)
		for (unsigned long j = 0; j < th[i].nr; j++)
			all[total++] = th[i].lat[j];
	if (!total) {
		printf("probe: samples=0\n");
		return 1;
	}
	qsort(all, total, sizeof(*all), cmp);
	printf("probe: samples=%lu p50_us=%.1f p99_us=%.1f p999_us=%.1f "
	       "max_us=%.1f\n",
	       total, pct(all, total, 0.50), pct(all, total, 0.99),
	       pct(all, total, 0.999), all[total - 1] / 1000.0);
	return 0;
}
