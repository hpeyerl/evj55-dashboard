// SPDX-FileCopyrightText: 2026 Herb Peyerl
// SPDX-License-Identifier: BSD-3-Clause

// The CM3 runs Debian bookworm (glibc 2.36). Newer build hosts turn strtol()
// into __isoc23_strtol (glibc 2.38), so provide that name here and pass it on
// to the plain strtol. No <stdlib.h>: it would redirect this call as well.

extern long plain_strtol(const char *, char **, int) __asm__("strtol");
long __isoc23_strtol(const char *, char **, int);

long
__isoc23_strtol(const char *s, char **end, int base)
{
	return plain_strtol(s, end, base);
}
