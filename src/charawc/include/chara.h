#ifndef CHARA_H
#define CHARA_H

#include <stdint.h>

#include <wayland-util.h>

#define CHARA_NAME_MAX 32   /* window id names set by rules */
#define CHARA_APP_ID_MAX 64
#define CHARA_MAX_RINGS 2   /* neuswc renders an inner and an outer ring */
#define CHARA_WORKSPACES 9
#define MAXSIZE 4096        /* IPC line buffer */
/* Pointer motion is sampled no faster than this. Resizing a window faster
 * than it can answer only makes it fall further behind. */
#define CHARA_MOTION_THROTTLE_MS (1000 / 85)

/* Logging. _err never returns. */
#if defined(__GNUC__) || defined(__clang__)
#define CHARA_NORETURN __attribute__((noreturn))
#define CHARA_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#else
#define CHARA_NORETURN
#define CHARA_PRINTF(fmt, args)
#endif
CHARA_PRINTF(1, 2) void _inf(const char *, ...);
CHARA_PRINTF(1, 2) void _wrn(const char *, ...);
CHARA_NORETURN CHARA_PRINTF(2, 3) void _err(int, const char *, ...);

/* Convert a 24.8 Wayland fixed-point coordinate to an integer pixel. */
static inline int
chara_fixed_to_int(wl_fixed_t v)
{
	return wl_fixed_to_int(v);
}

/* Re-apply config.rules to all existing clients after a reload. */
void chara_reapply_rules(void);

/* Path of the IPC socket: CHARAWC_SOCKET if set, otherwise inside
 * XDG_RUNTIME_DIR, or a private 0700 /tmp/charawc-<uid>/ directory when
 * XDG_RUNTIME_DIR is unset or relative. Returns NULL if the path would
 * exceed sun_path or if the private fallback directory cannot be created
 * and verified safely. Memoized on first successful call. */
const char *chara_socket_path(void);

#endif /* CHARA_H */
