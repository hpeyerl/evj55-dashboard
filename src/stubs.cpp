// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// =============================================================
//  stubs.cpp - Linux side of the external symbols the UI uses:
//  wifi_manager_is_connected (wifi_manager.h, extern "C").
// =============================================================
#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "wifi_manager.h"

/*
 * true if any wireless interface is up. A wireless interface has
 * /sys/class/net/<if>/wireless; operstate "up" = associated, with
 * carrier. Works for wlan0 and wlp* alike.
 */
bool
wifi_manager_is_connected(void)
{
	DIR *d;
	struct dirent *e;
	struct stat st;
	FILE *f;
	char path[300], s[16];
	bool up;

	if ((d = opendir("/sys/class/net")) == NULL)
		return (false);
	up = false;
	while (!up && (e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/sys/class/net/%s/wireless",
		    e->d_name);
		if (stat(path, &st) != 0)
			continue;
		snprintf(path, sizeof(path), "/sys/class/net/%s/operstate",
		    e->d_name);
		if ((f = fopen(path, "r")) == NULL)
			continue;
		if (fgets(s, sizeof(s), f) != NULL && strncmp(s, "up", 2) == 0)
			up = true;
		fclose(f);
	}
	closedir(d);
	return (up);
}
