// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  main_linux.cpp - EV Dashboard entry point (Linux, Radxa CM3).
//
//  - display: fbdev, rotated in software to 1920x720 landscape
//  - touch: evdev (the GT911 shows up as a Linux input device)
//  - data: SocketCAN can0 (Zombie, PolyBMS, IMU, shifter) and can1
//    (passive), or DASH_SIM=1 for a simulated drive (sim.c)
//
//  Usage: dashboard [fb_device] [touch_event_device]
//  Defaults: /dev/fb0, touch auto-detected.
// =============================================================
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <linux/can.h>
#include <linux/can/raw.h>

#include "lvgl.h"
#include "dashboard_ui.h"
#include "can_parser.h"
#include "vss_reader.h"
#include "bms_sdo.h"
#include "sim.h"
#include "trip_log.h"
#include "odometer.h"
#include "http_api.h"

#define SDO_TX_ID 0x603 /* to the Zombie (node 3) */
#define SDO_RX_ID 0x583 /* from the Zombie */
#define SDO_WRITE 0x23	/* expedited download, 4 bytes */
#define SDO_READ 0x40	/* initiate upload */
#define CAN_BITRATE 500000
#define LOOP_US (30 * 1000) /* ~33 fps */

/*
 * Zombie params the UI shows from SDO read-back, never from what was
 * asked for. Each is read ~1 Hz until answered, ~200 ms after our own
 * write, and every VCU_RESYNC_MS, so a Zombie reboot or an M5Dial write
 * shows up.
 */
#define REGEN_PARAM 61	    /* regenmax (slider + REGEN button) */
#define GEAR_PARAM 27	    /* Gear: 0 LOW 1 HIGH 2 AUTO 3 HI-LO */
#define MOTACTIVE_PARAM 129 /* MotActive: 0 MG1+2 1 MG1 2 MG2 3 BLEND */
#define VOLTSPNT_PARAM 40   /* Voltspnt: AC charge voltage target */
#define VCU_RESYNC_MS 5000

struct vcu_watch {
	uint16_t id;
	bool done;	 /* answered since last re-arm */
	bool resync;	 /* set by our own write */
	uint32_t req_t0; /* last read request (0 = never) */
	uint32_t ok_t0;	 /* last answer */
};

static struct vcu_watch s_watch[] = {
    {REGEN_PARAM, false, false, 0, 0},
    {GEAR_PARAM, false, false, 0, 0},
    {MOTACTIVE_PARAM, false, false, 0, 0},
    {VOLTSPNT_PARAM, false, false, 0, 0},
};
#define N_WATCH ((int)(sizeof(s_watch) / sizeof(s_watch[0])))

/* TX on the can0 RX socket (raw sockets are bidirectional); -1 = none. */
static int s_can_tx_fd = -1;
static uint64_t s_canload_bits; /* bus-load accumulator */

/* LVGL tick source: milliseconds from a monotonic clock. */
static uint32_t
millis_cb(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint32_t)((uint64_t)ts.tv_sec * 1000ULL +
	    (uint64_t)ts.tv_nsec / 1000000ULL));
}

/*
 * The touchscreen's evdev node, found by input device name; a static
 * "/dev/input/eventN", or NULL.
 */
static const char *
find_touch_device(void)
{
	static char path[64];
	DIR *d;
	struct dirent *e;
	FILE *f;
	char namep[160], name[128];
	bool hit;

	if ((d = opendir("/sys/class/input")) == NULL)
		return (NULL);
	hit = false;
	while (!hit && (e = readdir(d)) != NULL) {
		if (strncmp(e->d_name, "event", 5) != 0)
			continue;
		snprintf(namep, sizeof(namep),
		    "/sys/class/input/%.64s/device/name", e->d_name);
		if ((f = fopen(namep, "r")) == NULL)
			continue;
		/* the Rockchip BSP names the GT911 "goodix-ts" */
		if (fgets(name, sizeof(name), f) != NULL &&
		    (strstr(name, "Goodix") || strstr(name, "goodix") ||
			strstr(name, "Touch") || strstr(name, "touch"))) {
			snprintf(path, sizeof(path), "/dev/input/%.48s",
			    e->d_name);
			hit = true;
		}
		fclose(f);
	}
	closedir(d);
	return (hit ? path : NULL);
}

/* Non-blocking SocketCAN raw socket bound to iface; -1 if unavailable. */
static int
open_can_socket(const char *iface)
{
	struct ifreq ifr;
	struct sockaddr_can addr;
	int s;

	if ((s = socket(PF_CAN, SOCK_RAW, CAN_RAW)) < 0)
		return (-1);
	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, iface, IFNAMSIZ - 1);
	if (ioctl(s, SIOCGIFINDEX, &ifr) < 0) {
		close(s);
		return (-1);
	}
	memset(&addr, 0, sizeof(addr));
	addr.can_family = AF_CAN;
	addr.can_ifindex = ifr.ifr_ifindex;
	if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(s);
		return (-1);
	}
	fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
	return (s);
}

/* An SDO request frame to the Zombie: index 0x2100 | (id >> 8), sub id. */
static void
sdo_frame(struct can_frame *fr, uint8_t cmd, uint16_t param_id)
{
	uint16_t index;

	memset(fr, 0, sizeof(*fr));
	fr->can_id = SDO_TX_ID;
	fr->can_dlc = 8;
	index = 0x2100 | (param_id >> 8);
	fr->data[0] = cmd;
	fr->data[1] = (uint8_t)(index & 0xFF);
	fr->data[2] = (uint8_t)(index >> 8);
	fr->data[3] = (uint8_t)(param_id & 0xFF);
}

extern "C" void
dashboard_trip_reset(void)
{

	odo_trip_reset();
}

/*
 * UI hook: write a Zombie param (value in its units, sent x32) by
 * expedited SDO download. Re-reads it ~200 ms later.
 */
extern "C" bool
dashboard_vcu_set_param(uint16_t param_id, float value)
{
	struct can_frame fr;
	int32_t raw;
	bool ok;
	int i;

	raw = (int32_t)(value * 32.0f);
	if (s_can_tx_fd < 0) {
		printf("VCU set param %u = %.1f (raw %d): no CAN - not sent\n",
		    param_id, value, raw);
		return (false);
	}
	sdo_frame(&fr, SDO_WRITE, param_id);
	fr.data[4] = (uint8_t)(raw & 0xFF);
	fr.data[5] = (uint8_t)((raw >> 8) & 0xFF);
	fr.data[6] = (uint8_t)((raw >> 16) & 0xFF);
	fr.data[7] = (uint8_t)((raw >> 24) & 0xFF);
	ok = write(s_can_tx_fd, &fr, sizeof(fr)) == (ssize_t)sizeof(fr);
	printf("VCU set param %u = %.1f (raw %d): %s\n", param_id, value, raw,
	    ok ? "sent 0x603" : "TX FAIL");
	for (i = 0; ok && i < N_WATCH; i++)
		if (s_watch[i].id == param_id)
			s_watch[i].resync = true;
	return (ok);
}

/* SDO read request; the Zombie answers on 0x583 (process_frame). */
static bool
vcu_send_sdo_read(uint16_t param_id)
{
	struct can_frame fr;

	if (s_can_tx_fd < 0)
		return (false);
	sdo_frame(&fr, SDO_READ, param_id);
	return (write(s_can_tx_fd, &fr, sizeof(fr)) == (ssize_t)sizeof(fr));
}

/* An SDO answer: pick off reads of the watched params. */
static void
sdo_reply(const struct can_frame *fr)
{
	uint16_t index, pid;
	int32_t raw;
	int i;

	if (fr->data[0] != 0x43 && fr->data[0] != 0x4B)
		return;
	index = (uint16_t)(fr->data[1] | (fr->data[2] << 8));
	pid = (uint16_t)(((index & 0xFF) << 8) | fr->data[3]);
	raw = (int32_t)(fr->data[4] | (fr->data[5] << 8) | (fr->data[6] << 16) |
	    (fr->data[7] << 24));
	for (i = 0; i < N_WATCH; i++)
		if (s_watch[i].id == pid) {
			s_watch[i].done = true;
			s_watch[i].ok_t0 = millis_cb();
		}
	if (pid == REGEN_PARAM)
		dashboard_ui_set_regen_current(raw / 32.0f);
	else if (pid == GEAR_PARAM)
		g_dash.hl_mode = (int8_t)(raw / 32);
	else if (pid == MOTACTIVE_PARAM)
		g_dash.mg_mode = (int8_t)(raw / 32);
	else if (pid == VOLTSPNT_PARAM)
		g_dash.chg_voltspnt = raw / 32.0f;
}

/* One frame from either bus: parser, SDO read-back, bus load. */
static void
process_frame(const struct can_frame *fr)
{
	uint32_t id;
	int ov;

	id = fr->can_id & CAN_EFF_MASK;
	parse_can_frame(id, fr->data, millis_cb());
	if (id == SDO_RX_ID)
		sdo_reply(fr);
	ov = (fr->can_id & CAN_EFF_FLAG) ? 67 : 47; /* frame overhead bits */
	s_canload_bits += (uint64_t)((ov + 8 * fr->can_dlc) * 1.15f);
}

/* Drain a socket; stamp that bus's liveness. */
static void
drain(int fd, uint32_t *last_ms)
{
	struct can_frame fr;

	while (read(fd, &fr, sizeof(fr)) == (ssize_t)sizeof(fr)) {
		*last_ms = millis_cb();
		process_frame(&fr);
	}
}

/*
 * Watched-param read-back. At most one SDO read per loop pass, so a
 * re-arm of all three goes out ~30 ms apart, not as a burst.
 */
static void
watch_poll(void)
{
	struct vcu_watch *w;
	uint32_t now;
	bool sent;
	int i;

	now = millis_cb();
	sent = false;
	for (i = 0; i < N_WATCH; i++) {
		w = &s_watch[i];
		if (w->resync) {
			w->resync = false;
			w->done = false;
			w->req_t0 = now - 800;
		}
		if (w->done && now - w->ok_t0 >= VCU_RESYNC_MS)
			w->done = false;
		if (sent || w->done)
			continue;
		if (w->req_t0 == 0 || now - w->req_t0 >= 1000) {
			vcu_send_sdo_read(w->id);
			w->req_t0 = now;
			sent = true;
		}
	}
}

static void
watch_rearm(void)
{
	int i;

	for (i = 0; i < N_WATCH; i++) {
		s_watch[i].done = false;
		s_watch[i].req_t0 = 0;
	}
}

/*
 * fbdev, not DRM: LVGL's DRM driver renders straight into the
 * framebuffer and can't rotate; fbdev rotates in its flush. The panel is
 * 720x1920 portrait and 270 is upright (90 is upside down);
 * LV_ROTATE=0|90|180|270 overrides.
 */
static lv_display_t *
display_open(const char *fb_dev)
{
	lv_display_t *disp;
	lv_display_rotation_t r;
	const char *renv;
	int rot;

	if ((disp = lv_linux_fbdev_create()) == NULL)
		return (NULL);
	lv_linux_fbdev_set_file(disp, fb_dev);
	rot = (renv = getenv("LV_ROTATE")) != NULL ? atoi(renv) : 270;
	r = rot == 90  ? LV_DISPLAY_ROTATION_90 :
	    rot == 180 ? LV_DISPLAY_ROTATION_180 :
	    rot == 270 ? LV_DISPLAY_ROTATION_270 :
			 LV_DISPLAY_ROTATION_0;
	lv_display_set_rotation(disp, r);
	printf("rotation: %d\n", rot);
	printf("fbdev display %s  logical %dx%d\n", fb_dev,
	    (int)lv_display_get_horizontal_resolution(disp),
	    (int)lv_display_get_vertical_resolution(disp));
	return (disp);
}

static void
touch_open(lv_display_t *disp, const char *touch_dev)
{
	lv_indev_t *touch;

	if (touch_dev == NULL) {
		printf(
		    "touch: (none - pass event device as arg 2 to enable)\n");
		return;
	}
	if ((touch = lv_evdev_create(LV_INDEV_TYPE_POINTER, touch_dev)) ==
	    NULL) {
		fprintf(stderr,
		    "warning: lv_evdev_create(%s) failed - running without touch\n",
		    touch_dev);
		return;
	}
	lv_indev_set_display(touch, disp);
	lv_evdev_set_swap_axes(touch, true);
	/* min_x > max_x flips native x, which the 270 rotation maps to Y */
	lv_evdev_set_calibration(touch, 720, 0, 0, 1920);
	printf("touch: %s\n", touch_dev);
}

int
main(int argc, char **argv)
{
	lv_display_t *disp;
	vss_cal_t vcal;
	dash_screen_t scr, prev_screen;
	const char *fb_dev, *touch_dev, *can_iface, *trip_dir;
	uint32_t now, can_retry_t0, canload_t0;
	double vss;
	float load;
	int can_fd, can1_fd;
	bool sim, use_can;

	fb_dev = argc > 1 ? argv[1] : "/dev/fb0";
	touch_dev = argc > 2 ? argv[2] : find_touch_device();

	setvbuf(stdout, NULL, _IONBF, 0); /* logs show up live */
	lv_init();
	lv_tick_set_cb(millis_cb);
	if ((disp = display_open(fb_dev)) == NULL) {
		fprintf(stderr, "lv_linux_fbdev_create failed\n");
		return (1);
	}
	touch_open(disp, touch_dev);
	dashboard_ui_create(disp);
	http_api_start(8080);

	/*
	 * Data: CAN, or DASH_SIM=1 for a simulated drive (off by default so a
	 * real boot never shows fake numbers). SIM ignores CAN (can0 exists on
	 * the CM3 even with no traffic). can1 is passive (vehicle + charger).
	 * Either may come up after we start (systemd boot race): retried ~1 Hz.
	 */
	can_iface = getenv("CAN_IFACE") != NULL ? getenv("CAN_IFACE") : "can0";
	sim = getenv("DASH_SIM") != NULL;
	can_fd = sim ? -1 : open_can_socket(can_iface);
	can1_fd = sim ? -1 : open_can_socket("can1");
	use_can = can_fd >= 0;
	s_can_tx_fd = can_fd;
	printf("data source: %s\n",
	    use_can ? can_iface :
		sim ? "SIM (simulated drive)" :
		      "waiting for CAN (blank until can0 is up)");

	/*
	 * Trip recorder on the SD card (off if the dir is missing). The card
	 * is mounted ro (cm3/install-sd.sh); the recorder flips it rw only
	 * while writing. TRIP_DIR records elsewhere, without remounting.
	 */
	if ((trip_dir = getenv("TRIP_DIR")) != NULL)
		trip_log_start(trip_dir, NULL);
	else
		trip_log_start("/mnt/sd/trips", "/mnt/sd");
	odo_start();

	/* PolyBMS answers SDO on the Zombie's bus (truck CAN1). */
	if (!sim && bms_sdo_start(can_iface) != 0)
		fprintf(stderr, "bms: SDO reader did not start\n");

	/*
	 * VSS: pulse counter on gpiochip3 line 27 (pin 18, GPIO3_D3);
	 * overrides CAN speed while pulses come. Default calibration is the
	 * ~12 pulses/m estimate.
	 */
	vss_default_cal(&vcal);
	if (vss_start("gpiochip3", 27, &vcal) == 0)
		printf("vss: started (gpiochip3 line 27)\n");
	else
		fprintf(stderr,
		    "vss: start failed - speed will use CAN only\n");

	can_retry_t0 = canload_t0 = millis_cb();
	prev_screen = DASH_SCREEN_HOME;
	for (;;) {
		now = millis_cb();
		if (!sim && (!use_can || can1_fd < 0) &&
		    now - can_retry_t0 >= 1000) {
			can_retry_t0 = now;
			if (!use_can &&
			    (can_fd = open_can_socket(can_iface)) >= 0) {
				use_can = true;
				s_can_tx_fd = can_fd;
				printf("data source: switched to %s\n",
				    can_iface);
			}
			if (can1_fd < 0)
				can1_fd = open_can_socket("can1");
		}
		if (use_can) {
			drain(can_fd, &g_dash.last_ms_can0);
			if (can1_fd >= 0)
				drain(can1_fd, &g_dash.last_ms_can1);
		} else if (sim)
			sim_step(millis_cb());
		trip_log_poll(millis_cb());
		odo_poll(millis_cb());

		if (!sim && (vss = vss_speed_mph()) > 0.0)
			g_dash.speed = (float)vss;

		/* bus load %, ~1 Hz */
		now = millis_cb();
		if (now - canload_t0 >= 1000) {
			load = (float)s_canload_bits /
			    (CAN_BITRATE * ((now - canload_t0) / 1000.0f)) *
			    100.0f;
			g_dash.can_load_pct = fminf(load, 100.0f);
			s_canload_bits = 0;
			canload_t0 = now;
		}

		/* re-read the watched params each time the VCU screen opens */
		scr = dashboard_ui_get_screen();
		if (scr == DASH_SCREEN_VCU && prev_screen != DASH_SCREEN_VCU)
			watch_rearm();
		prev_screen = scr;
		if (use_can)
			watch_poll();

		/* PolyBMS over SDO, only while the BMS screen shows */
		bms_sdo_poll(millis_cb(), scr == DASH_SCREEN_BMS);

		dashboard_ui_update(&g_dash);
		lv_timer_handler();
		usleep(LOOP_US);
	}
	return (0);
}
