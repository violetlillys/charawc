/*
 * Exercises src/ipc.c directly: command-table invariants, dispatch guards,
 * and Unix-socket wire framing driven synchronously through stubbed
 * wl_event_loop callbacks.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "config.h"

struct wm wm;
struct config config;

static int failures;

static void
check(const char *what, bool ok)
{
	printf("%-58s %s\n", what, ok ? "ok" : "FAILED");
	if (!ok)
		++failures;
}

/* ------------------------------------------------------------ socket path */

static char sock_dir[64];
static char sock_path[108];

const char *
chara_socket_path(void)
{
	return sock_path[0] ? sock_path : NULL;
}

/* ---------------------------------------------------------- fake event loop */

#define MAX_SOURCES 256

struct wl_event_source {
	bool used;
	bool is_timer;
	int fd;
	uint32_t mask;
	int timeout_ms;
	wl_event_loop_fd_func_t fd_func;
	wl_event_loop_timer_func_t timer_func;
	void *data;
};

static struct wl_event_source sources[MAX_SOURCES];
static struct wl_event_source *listen_source_slot;
static int fake_loop_obj;

static struct wl_event_source *
alloc_source(void)
{
	for (unsigned i = 0; i < MAX_SOURCES; ++i) {
		if (!sources[i].used) {
			memset(&sources[i], 0, sizeof(sources[i]));
			sources[i].used = true;
			sources[i].fd = -1;
			return &sources[i];
		}
	}
	return NULL;
}

struct wl_event_source *
wl_event_loop_add_fd(struct wl_event_loop *loop, int fd, uint32_t mask,
                     wl_event_loop_fd_func_t func, void *data)
{
	(void)loop;
	struct wl_event_source *src = alloc_source();
	if (!src)
		return NULL;
	src->is_timer = false;
	src->fd = fd;
	src->mask = mask;
	src->fd_func = func;
	src->data = data;
	if (!listen_source_slot)
		listen_source_slot = src;
	return src;
}

struct wl_event_source *
wl_event_loop_add_timer(struct wl_event_loop *loop,
                        wl_event_loop_timer_func_t func, void *data)
{
	(void)loop;
	struct wl_event_source *src = alloc_source();
	if (!src)
		return NULL;
	src->is_timer = true;
	src->timer_func = func;
	src->data = data;
	return src;
}

int
wl_event_source_fd_update(struct wl_event_source *src, uint32_t mask)
{
	if (src)
		src->mask = mask;
	return 0;
}

int
wl_event_source_timer_update(struct wl_event_source *src, int ms_delay)
{
	if (src)
		src->timeout_ms = ms_delay;
	return 0;
}

int
wl_event_source_remove(struct wl_event_source *src)
{
	if (src) {
		src->used = false;
		src->fd = -1;
		src->fd_func = NULL;
		src->timer_func = NULL;
		src->data = NULL;
		if (src == listen_source_slot)
			listen_source_slot = NULL;
	}
	return 0;
}

static unsigned
active_conn_sources(void)
{
	unsigned count = 0;
	for (unsigned i = 0; i < MAX_SOURCES; ++i)
		if (sources[i].used && !sources[i].is_timer && &sources[i] != listen_source_slot)
			++count;
	return count;
}

static struct wl_event_source *
latest_conn_source(void)
{
	struct wl_event_source *found = NULL;
	for (unsigned i = 0; i < MAX_SOURCES; ++i)
		if (sources[i].used && !sources[i].is_timer && &sources[i] != listen_source_slot)
			found = &sources[i];
	return found;
}

static bool
source_is_open(const struct wl_event_source *src)
{
	return src && src->used && src->fd >= 0;
}

/* ----------------------------------------------------------- logging stubs */

void _inf(const char *fmt, ...) { (void)fmt; }
void _wrn(const char *fmt, ...) { (void)fmt; }

/* ------------------------------------------------------ compositor stubs */

static struct swc_screen fake_swc_screen;
static struct screen fake_screen;
static struct swc_window fake_win;
static struct client fake_client;
static struct tile_ws fake_ws;
static bool tiling_on;
static bool reload_called;
static bool stop_called;
static float last_zoom;

static void
reset_state(void)
{
	memset(&fake_swc_screen, 0, sizeof(fake_swc_screen));
	memset(&fake_screen, 0, sizeof(fake_screen));
	memset(&fake_win, 0, sizeof(fake_win));
	memset(&fake_client, 0, sizeof(fake_client));
	tile_ws_init(&fake_ws);
	wl_list_init(&wm.clients);
	wl_list_init(&wm.screens);
	wm.running = true;
	wm.cur = NULL;
	wm.scr = &fake_screen;
	wm.grab = (struct grab){0};
	config.tiling.resize_step = 40;
	tiling_on = false;
	reload_called = false;
	stop_called = false;
	last_zoom = 1.0f;

	fake_swc_screen.geometry = (struct swc_rectangle){ 0, 0, 1920, 1080 };
	fake_swc_screen.usable_geometry = fake_swc_screen.geometry;
	fake_screen.scr = &fake_swc_screen;
	fake_screen.width = 1920;
	fake_screen.height = 1080;
	fake_screen.ws = 1;
	wl_list_insert(wm.screens.prev, &fake_screen.link);
}

static void
attach_client(bool tiled)
{
	fake_win.title = (char *)"hello\tworld\nline2";
	fake_win.app_id = (char *)"demo";
	fake_client.win = &fake_win;
	fake_client.scr = &fake_screen;
	fake_client.ws = 1;
	fake_client.id = 1;
	fake_client.x = 10;
	fake_client.y = 20;
	fake_client.width = 640;
	fake_client.height = 480;
	fake_client.tiled = tiled;
	fake_client.visible = true;
	wl_list_insert(wm.clients.prev, &fake_client.link);
	wm.cur = &fake_client;
}

struct screen *chara_active_screen(void) { return wm.scr; }
uint8_t chara_active_ws(void) { return wm.scr ? wm.scr->ws : 1; }
struct client *
chara_lookup(const char *selector)
{
	if (!selector || !*selector || !strcmp(selector, "focused"))
		return wm.cur;
	if (!strcmp(selector, "#1") && fake_client.id == 1)
		return &fake_client;
	return NULL;
}
void
chara_client_label(const struct client *c, char *out, size_t size)
{
	if (!c) {
		if (size) out[0] = '\0';
		return;
	}
	snprintf(out, size, "#%u", c->id);
}
void chara_place(struct client *c, struct swc_rectangle g)
{ c->x = g.x; c->y = g.y; c->width = g.width; c->height = g.height; }
bool chara_set_fullscreen(struct client *c, bool on, struct swc_screen *s)
{ (void)s; c->fullscreen = on; return true; }
bool chara_set_maximized(struct client *c, bool on)
{ c->maximized = on; return true; }
bool chara_set_pinned(struct client *c, bool on)
{ c->pinned = on; return true; }
void chara_minimize(struct client *c) { c->minimized = 1; }
void chara_restore(struct client *c) { if (c) c->minimized = 0; }
void chara_set_hidden(struct client *c, bool h) { c->hidden = h; }
void chara_bring_up(struct client *c) { (void)c; }
void chara_focus(struct client *c) { wm.cur = c; }
void chara_focus_step(int dir) { (void)dir; }
bool chara_focus_dir(enum tile_dir dir) { (void)dir; return false; }
void chara_ws_go_to(struct screen *s, uint8_t ws) { if (s) s->ws = ws; }
void chara_ws_move_to(uint8_t ws, struct client *c) { if (c) c->ws = ws; }
void chara_request_reload(void) { reload_called = true; }
void chara_stop(void) { stop_called = true; }
bool chara_overview_on_screen(const struct screen *s) { (void)s; return false; }
void chara_overview_cancel(void) {}
bool chara_overview_toggle(void) { return true; }
bool chara_tiling_set(struct client *c, bool on) { c->tiled = on; return true; }
bool chara_tiling_ws_enabled(const struct screen *s, uint8_t ws)
{ (void)s; (void)ws; return tiling_on; }
void chara_tiling_ws_enable(struct screen *s, uint8_t ws, bool on)
{ (void)s; (void)ws; tiling_on = on; }
bool chara_tiling_promote(struct client *c) { (void)c; return false; }
bool chara_tiling_swap(struct client *a, struct client *b)
{ (void)a; (void)b; return false; }
void chara_tiling_equalize(struct screen *s, uint8_t ws)
{ (void)s; (void)ws; }
bool chara_tiling_move_dir(struct client *c, enum tile_dir d)
{ (void)c; (void)d; return false; }
bool chara_tiling_resize_dir(struct client *c, enum tile_dir d, int32_t px)
{ (void)c; (void)d; (void)px; return false; }
void chara_tiling_set_layout(struct screen *s, uint8_t ws, enum tile_layout l)
{ (void)s; (void)ws; fake_ws.layout = l; }
void chara_tiling_cycle_layout(struct screen *s, uint8_t ws, int d)
{ (void)s; (void)ws; (void)d; }
bool chara_tiling_master_count(struct screen *s, uint8_t ws, int32_t delta)
{ (void)s; (void)ws; (void)delta; return true; }
bool chara_tiling_master_ratio(struct screen *s, uint8_t ws, int32_t pct)
{ (void)s; (void)ws; (void)pct; return true; }
struct tile_ws *chara_tiling_ws(struct screen *s, uint8_t ws)
{ (void)ws; return s ? &fake_ws : NULL; }
unsigned chara_tiling_count(struct screen *s, uint8_t ws)
{ (void)s; (void)ws; return 0; }

bool swc_window_get_geometry(const struct swc_window *w, struct swc_rectangle *g)
{
	(void)w;
	*g = (struct swc_rectangle){ fake_client.x, fake_client.y,
	                             fake_client.width, fake_client.height };
	return true;
}
void swc_window_raise(struct swc_window *w) { (void)w; }
void swc_window_stack(struct swc_window *w, int32_t d) { (void)w; (void)d; }
void swc_window_close(struct swc_window *w) { (void)w; }
void swc_set_zoom(float level) { last_zoom = level; }
pid_t swc_window_get_pid(struct swc_window *w) { (void)w; return 4242; }
bool swc_cursor_position(int32_t *x, int32_t *y)
{ *x = 100 * 256; *y = 200 * 256; return true; }
const char *swc_screen_get_name(const struct swc_screen *s)
{ (void)s; return "TEST-1"; }

/* ----------------------------------------------------------- socket helpers */

static int
dial(void)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	if (fd < 0)
		return -1;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", sock_path);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static void
pump_accept(void)
{
	if (listen_source_slot && listen_source_slot->fd_func)
		listen_source_slot->fd_func(listen_source_slot->fd, WL_EVENT_READABLE,
		                            listen_source_slot->data);
}

static void
pump_conn(struct wl_event_source *src)
{
	if (source_is_open(src) && src->fd_func)
		src->fd_func(src->fd, WL_EVENT_READABLE, src->data);
}

static ssize_t
read_all_nonblock(int fd, char *buf, size_t cap)
{
	size_t total = 0;
	int flags = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	while (total + 1 < cap) {
		ssize_t n = read(fd, buf + total, cap - total - 1);
		if (n > 0) {
			total += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		break;
	}
	fcntl(fd, F_SETFL, flags);
	buf[total] = '\0';
	return (ssize_t)total;
}

static bool
exchange(const char *msg, size_t len, char *reply, size_t cap, bool half_close,
         bool *closed_out)
{
	int cfd = dial();
	if (cfd < 0)
		return false;
	pump_accept();
	struct wl_event_source *conn = latest_conn_source();
	if (!conn) {
		close(cfd);
		return false;
	}
	if (len && write(cfd, msg, len) != (ssize_t)len) {
		close(cfd);
		return false;
	}
	if (half_close) {
		pump_conn(conn);
		shutdown(cfd, SHUT_WR);
		pump_conn(conn);
	} else {
		pump_conn(conn);
	}
	if (closed_out)
		*closed_out = !source_is_open(conn);
	read_all_nonblock(cfd, reply, cap);
	if (source_is_open(conn)) {
		shutdown(cfd, SHUT_WR);
		pump_conn(conn);
	}
	close(cfd);
	return true;
}

/* ------------------------------------------------------------------- tests */

static void
test_command_table_invariants(void)
{
	bool ok = true;
	for (int i = 0; i < cmd_last; ++i) {
		const struct command *cmd = &commands[i];
		if (!cmd->name || !cmd->name[0] || !cmd->usage ||
		    cmd->command != (enum cmd)i ||
		    cmd->argc < 0 || cmd->optional < 0 ||
		    cmd->argc + cmd->optional > 4 ||
		    strpbrk(cmd->name, " \t\r\n") != NULL) {
			printf("   (bad command slot %d: %s)\n", i,
			       cmd->name ? cmd->name : "(null)");
			ok = false;
			break;
		}
		bool usage_selects = strncmp(cmd->usage, "<window>", 8) == 0 ||
		                     strncmp(cmd->usage, "[window]", 8) == 0;
		if (cmd->selects != usage_selects) {
			printf("   (selects/usage mismatch: %s -> '%s')\n",
			       cmd->name, cmd->usage);
			ok = false;
			break;
		}
		for (int j = i + 1; j < cmd_last; ++j) {
			if (commands[j].name && !strcmp(cmd->name, commands[j].name)) {
				printf("   (duplicate command name: %s)\n", cmd->name);
				ok = false;
				break;
			}
		}
	}
	check("commands[] slots, names, arity and selectors are consistent", ok);
}

static void
test_framing_and_dispatch(void)
{
	char reply[1024];
	bool closed = false;

	reset_state();
	check("empty line returns empty request error",
	      exchange("\n", 1, reply, sizeof(reply), false, NULL) &&
	      strcmp(reply, "error empty request\n") == 0);

	check("unknown command returns error",
	      exchange("no_such_cmd\n", 12, reply, sizeof(reply), false, NULL) &&
	      strcmp(reply, "error unknown command: no_such_cmd\n") == 0);

	check("pipelined two-line request returns two replies",
	      exchange("get_workspace\nget_focus\n", 24, reply, sizeof(reply), false, NULL) &&
	      strcmp(reply, "ok 1\nok\n") == 0);

	check("EOF with partial line returns newline error and closes",
	      exchange("get_workspace", 13, reply, sizeof(reply), true, &closed) &&
	      strcmp(reply, "error request must end with a newline\n") == 0 && closed);

	char too_long[MAXSIZE + 1];
	memset(too_long, 'a', MAXSIZE);
	too_long[MAXSIZE] = '\0';
	check("4096-byte line without newline fails and closes",
	      exchange(too_long, MAXSIZE, reply, sizeof(reply), false, &closed) &&
	      strcmp(reply, "error request too long\n") == 0 && closed);

	const char nul_msg[] = "get_workspace\0get_focus\n";
	reload_called = false;
	check("embedded NUL closes connection without dispatching",
	      exchange(nul_msg, sizeof(nul_msg) - 1, reply, sizeof(reply), false, &closed) &&
	      reply[0] == '\0' && closed);

	const char many_tokens[] =
	    "bogus a b c d e f g h i j k l m n o p q r s t\n";
	check("more than 16 tokens stays bounded",
	      exchange(many_tokens, sizeof(many_tokens) - 1, reply, sizeof(reply), false, NULL) &&
	      strcmp(reply, "error unknown command: bogus\n") == 0);

	attach_client(true);
	check("move refuses a tiled window",
	      exchange("move focused 10 20\n", 19, reply, sizeof(reply), false, NULL) &&
	      strncmp(reply, "error window is tiled", 21) == 0);

	check("zoom rejects out-of-range value",
	      exchange("zoom 5\n", 7, reply, sizeof(reply), false, NULL) &&
	      strcmp(reply, "error zoom must be between 10 and 1000 percent\n") == 0);

	check("get_title sanitizes tabs and newlines",
	      exchange("get_title focused\n", 18, reply, sizeof(reply), false, NULL) &&
	      strcmp(reply, "ok hello world line2\n") == 0);

	check("get_tiling prints expected tab-separated format",
	      exchange("get_tiling\n", 11, reply, sizeof(reply), false, NULL) &&
	      strcmp(reply, "ok master\t0\tleft 1 0.50\toff\n") == 0);

	wm.cur = NULL;
	check("restore with no focus succeeds via fallback",
	      exchange("restore\n", 8, reply, sizeof(reply), false, NULL) &&
	      strcmp(reply, "ok\n") == 0);
}

static void
test_connection_cap(void)
{
	int fds[65];
	unsigned opened = 0;

	for (unsigned i = 0; i < 65; ++i)
		fds[i] = -1;
	for (unsigned i = 0; i < 64; ++i) {
		fds[i] = dial();
		if (fds[i] < 0)
			break;
		pump_accept();
		++opened;
	}
	bool capped_ok = opened == 64 && active_conn_sources() == 64;

	fds[64] = dial();
	if (fds[64] >= 0) {
		pump_accept();
		char byte;
		ssize_t n = read(fds[64], &byte, 1);
		capped_ok = capped_ok && active_conn_sources() == 64 && n == 0;
	} else {
		capped_ok = false;
	}
	check("listener caps concurrent connections at 64", capped_ok);

	for (unsigned i = 0; i < 65; ++i)
		if (fds[i] >= 0)
			close(fds[i]);
	for (unsigned i = 0; i < MAX_SOURCES; ++i) {
		if (sources[i].used && !sources[i].is_timer && &sources[i] != listen_source_slot)
			pump_conn(&sources[i]);
	}
}

int
main(void)
{
	test_command_table_invariants();

	snprintf(sock_dir, sizeof(sock_dir), "/tmp/charawc-ipc-XXXXXX");
	if (!mkdtemp(sock_dir)) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(sock_path, sizeof(sock_path), "%s/s.sock", sock_dir);
	memset(sources, 0, sizeof(sources));
	listen_source_slot = NULL;
	reset_state();

	bool init_ok = chara_ipc_init((struct wl_event_loop *)&fake_loop_obj);
	check("chara_ipc_init listens on a private Unix socket", init_ok);
	if (init_ok) {
		struct stat st;
		check("IPC socket mode is 0600",
		      stat(sock_path, &st) == 0 && (st.st_mode & 0777) == 0600);
		test_framing_and_dispatch();
		test_connection_cap();
		chara_ipc_finish();
	}
	unlink(sock_path);
	rmdir(sock_dir);

	printf("\n%s\n", failures ? "FAILURES" : "all ok");
	return failures ? 1 : 0;
}
