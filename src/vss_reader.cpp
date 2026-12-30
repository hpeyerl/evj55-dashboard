// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  vss_reader.cpp - Linux/CM3 VSS reader: pulse edges via libgpiod v1
//  on a thread, period average + EMA to mph. See vss_reader.h. Not yet
//  run against the truck's sensor; the calibration is an estimate.
// =============================================================
#include "vss_reader.h"

#include <gpiod.h>
#include <pthread.h>
#include <time.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <atomic>

#define VSS_MAX_AVG_DEPTH 16

static struct gpiod_chip *s_chip = nullptr;
static struct gpiod_line *s_line = nullptr;
static pthread_t s_thread;
static std::atomic<bool> s_run {false};

static vss_cal_t s_cal;
static double s_usec_per_pulse_at_1mph = 0.0;

/* Shared outputs: written by the event thread, read by the main loop. */
static std::atomic<double> s_speed_mph {0.0};
static std::atomic<uint64_t> s_total_pulses {0};

/* Event-thread period state. */
static uint64_t s_periods[VSS_MAX_AVG_DEPTH];
static int s_period_idx = 0;
static int s_period_count = 0;
static uint64_t s_last_ts_us = 0;
static double s_ema = 0.0;
static bool s_ema_init = false;

static uint64_t
now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (
	    (uint64_t)t.tv_sec * 1000000ull + (uint64_t)t.tv_nsec / 1000ull);
}

static void
derive_cal(void)
{

	/* us per pulse at 1 mph = 3.6e9 us/h / pulses per mile */
	s_usec_per_pulse_at_1mph = 3600000000.0 / s_cal.pulses_per_mile;
}

/* A pulse at ts_us: averaged mph, or -1 to discard it. */
static double
process_ts(uint64_t ts_us)
{
	uint64_t period, sum;
	double instant;
	int i;

	if (s_last_ts_us == 0) {
		s_last_ts_us = ts_us;
		return (-1.0);
	}
	period = ts_us - s_last_ts_us;
	s_last_ts_us = ts_us;
	if (period == 0)
		return (-1.0);
	instant = s_usec_per_pulse_at_1mph / (double)period;
	if (instant > s_cal.max_plausible_mph || instant < 0.1)
		return (-1.0);

	s_periods[s_period_idx] = period;
	s_period_idx = (s_period_idx + 1) % s_cal.avg_depth;
	if (s_period_count < s_cal.avg_depth)
		s_period_count++;

	sum = 0;
	for (i = 0; i < s_period_count; i++)
		sum += s_periods[i];
	return (s_usec_per_pulse_at_1mph /
	    (double)(sum / (uint64_t)s_period_count));
}

/* EMA: the fast alpha for a jump larger than the threshold. */
static double
ema_update(double sample)
{
	double err;

	if (!s_ema_init) {
		s_ema = sample;
		s_ema_init = true;
		return (s_ema);
	}
	err = sample - s_ema;
	s_ema +=
	    (fabs(err) > s_cal.ema_fast_threshold_mph ? s_cal.ema_alpha_fast :
							s_cal.ema_alpha_slow) *
	    err;
	return (s_ema);
}

static void
reset_state(void)
{

	s_period_idx = s_period_count = 0;
	s_last_ts_us = 0;
	s_ema = 0.0;
	s_ema_init = false;
	s_speed_mph.store(0.0);
}

static void *
event_loop(void *)
{
	struct gpiod_line_event ev;
	struct timespec to;
	double spd;
	int r;

	while (s_run.load()) {
		/* an edge, or a timeout: no pulses = stopped, speed to 0 */
		to.tv_sec = (time_t)(s_cal.stale_timeout_ms / 1000.0);
		to.tv_nsec =
		    (long)((s_cal.stale_timeout_ms - to.tv_sec * 1000.0) * 1e6);
		if ((r = gpiod_line_event_wait(s_line, &to)) < 0)
			continue;
		if (r == 0) {
			reset_state();
			continue;
		}
		if (gpiod_line_event_read(s_line, &ev) < 0 ||
		    ev.event_type != GPIOD_LINE_EVENT_RISING_EDGE)
			continue; /* one edge per pulse */
		s_total_pulses.fetch_add(1);
		if ((spd = process_ts(now_us())) >= 0.0)
			s_speed_mph.store(ema_update(spd));
	}
	return (nullptr);
}

extern "C" void
vss_default_cal(vss_cal_t *c)
{

	c->pulses_per_mile = 19312.0; /* ~12 pulses/m; calibrate in the truck */
	c->max_plausible_mph = 160.0;
	c->avg_depth = 8;
	c->ema_alpha_slow = 0.15;
	c->ema_alpha_fast = 0.55;
	c->ema_fast_threshold_mph = 5.0;
	c->stale_timeout_ms = 750.0; /* fewer pulses than this = stopped */
}

extern "C" int
vss_start(const char *chip, unsigned int line, const vss_cal_t *cal)
{

	if (s_run.load())
		return (-1);
	s_cal = *cal;
	if (s_cal.avg_depth < 1)
		s_cal.avg_depth = 1;
	if (s_cal.avg_depth > VSS_MAX_AVG_DEPTH)
		s_cal.avg_depth = VSS_MAX_AVG_DEPTH;
	derive_cal();
	reset_state();

	if ((s_chip = gpiod_chip_open_by_name(chip)) == nullptr) {
		fprintf(stderr, "vss: open chip %s failed\n", chip);
		return (-2);
	}
	if ((s_line = gpiod_chip_get_line(s_chip, line)) == nullptr) {
		fprintf(stderr, "vss: get line %u failed\n", line);
		gpiod_chip_close(s_chip);
		s_chip = nullptr;
		return (-3);
	}
	if (gpiod_line_request_both_edges_events(s_line, "vss") < 0) {
		fprintf(stderr, "vss: request edges failed (line busy?)\n");
		gpiod_chip_close(s_chip);
		s_chip = nullptr;
		return (-4);
	}
	s_run.store(true);
	if (pthread_create(&s_thread, nullptr, event_loop, nullptr) != 0) {
		s_run.store(false);
		gpiod_line_release(s_line);
		gpiod_chip_close(s_chip);
		s_chip = nullptr;
		return (-5);
	}
	return (0);
}

extern "C" double
vss_speed_mph(void)
{

	return (s_speed_mph.load());
}

extern "C" double
vss_miles(void)
{

	return ((double)s_total_pulses.load() / s_cal.pulses_per_mile);
}

extern "C" void
vss_stop(void)
{

	if (!s_run.load())
		return;
	s_run.store(false);
	pthread_join(s_thread, nullptr);
	if (s_line)
		gpiod_line_release(s_line);
	if (s_chip)
		gpiod_chip_close(s_chip);
	s_line = nullptr;
	s_chip = nullptr;
}
