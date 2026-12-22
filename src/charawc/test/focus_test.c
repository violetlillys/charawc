/*
 * Exercises the real window.c and border.c against stubbed compositor calls.
 *
 * Three regressions live here:
 *   - screen->focus is remembered per monitor, so a window focused on more
 *     than one is pointed at from more than one place. Destroying it, or
 *     moving it, has to clear every one of them.
 *   - a client asking to go fullscreen names a monitor, and the one it names
 *     is usually just the first output rather than one the user picked.
 *   - decorations are painted outside the content they frame, so a fullscreen
 *     window drawn with a border paints it onto the monitor next door.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "overview.h"
#include <xkbcommon/xkbcommon-keysyms.h>
#include <linux/input-event-codes.h>

#define MAX_WINDOWS 4
#define MAX_SCREENS 2

struct wm wm;
struct config config;
static struct swc_window windows[MAX_WINDOWS];
static unsigned window_index(const struct swc_window *w);

static const struct swc_input_mode_handler *overview_input;
static struct swc_overview_item overview_items[16];
static unsigned overview_count;
static unsigned overview_publish_count;
static bool mode_busy;
static bool overview_begin_fails;

bool swc_input_mode_begin(struct swc_screen *s, const struct swc_input_mode_handler *h, void *d)
{
	if (mode_busy || !s || !h)
		return false;
	overview_input = h;
	return true;
}
void swc_input_mode_end(void) { overview_input = NULL; }
bool swc_overview_begin(struct swc_screen *s, const struct swc_overview_item *items, unsigned n)
{
	/* Mirror libswc's contract (compositor.c:1378-1393): reject empty batches
	 * and any item with zero source or destination dimensions. */
	if (overview_begin_fails || !s || !n || n > 16)
		return false;
	for (unsigned i = 0; i < n; ++i) {
		if (!items[i].source.width || !items[i].source.height ||
		    !items[i].rect.width || !items[i].rect.height)
			return false;
	}
	memcpy(overview_items, items, n * sizeof(*items));
	overview_count = n;
	++overview_publish_count;
	return true;
}
void swc_overview_end(void) { overview_count = 0; }

/* Mirror swc.h:800-801: overview source includes the window frame (borders and
 * titlebar) around the content cell, and returns false on a zero-size result. */
bool swc_window_overview_geometry(struct swc_window *w, struct swc_rectangle *g)
{
	if (!swc_window_get_geometry(w, g) || !g->width || !g->height)
		return false;
	int32_t border = chara_border_width();
	int32_t tb = config.decoration && config.decoration->titlebar.enabled
	    ? (int32_t)config.decoration->bar_height : 0;
	g->x -= border;
	g->y -= border + tb;
	g->width += (uint32_t)(2 * border);
	g->height += (uint32_t)(2 * border + tb);
	return g->width && g->height;
}

/* Stubs: the window manager talks to swc and to the control socket. */
static struct swc_screen *fullscreen_on;
static struct swc_window *fullscreen_win;
static uint32_t border_inner_width, border_outer_width;
static uint32_t border_inner_color[MAX_WINDOWS], border_outer_color[MAX_WINDOWS];
static const struct swc_window *border_win;
static bool decor_cleared, decor_prepared, decor_prepare_fails;
static struct swc_decor last_decor;
static int fake_prepared_decor;
static struct swc_prepared_decor *applied_decor;
static struct swc_window *applied_decor_win;

void swc_window_set_border(struct swc_window *w, uint32_t ic, uint32_t iw,
                           uint32_t oc, uint32_t ow)
{
	unsigned i = window_index(w);
	border_win = w;
	border_inner_width = iw;
	border_outer_width = ow;
	if (i < MAX_WINDOWS) {
		border_inner_color[i] = ic;
		border_outer_color[i] = oc;
	}
}
void swc_window_set_decor(struct swc_window *w, const struct swc_decor *d)
{
	decor_cleared = d == NULL;
	if (!d) {
		applied_decor = NULL;
		applied_decor_win = NULL;
	}
}
struct swc_prepared_decor *swc_decor_prepare(const struct swc_decor *d, uint32_t width)
{
	decor_prepared = true;
	last_decor = *d;
	if (decor_prepare_fails)
		return NULL;
	return (struct swc_prepared_decor *)&fake_prepared_decor;
}
void swc_decor_discard(struct swc_prepared_decor *p) {}
void swc_window_apply_decor(struct swc_window *w, struct swc_prepared_decor *p)
{
	applied_decor_win = w;
	applied_decor = p;
}

void swc_window_set_fullscreen(struct swc_window *w, struct swc_screen *s)
{
	fullscreen_win = w;
	fullscreen_on = s;
}

/* The tiling writes geometry rather than reading it back, so record what each
 * window was given and hand the same thing back when it is asked for. */
static struct swc_rectangle geometry[MAX_WINDOWS];
static bool geometry_set[MAX_WINDOWS];
static uint32_t tiled_edges_rec[MAX_WINDOWS];
static bool tiled_edges_set[MAX_WINDOWS];
static unsigned window_index(const struct swc_window *w);

void swc_window_set_geometry(struct swc_window *w, const struct swc_rectangle *g)
{ unsigned i = window_index(w); if (i < MAX_WINDOWS) { geometry[i] = *g; geometry_set[i] = true; } }
void swc_window_set_tiled_edges(struct swc_window *w, uint32_t edges)
{ unsigned i = window_index(w); if (i < MAX_WINDOWS) { tiled_edges_rec[i] = edges; tiled_edges_set[i] = true; } }
void swc_overlay_set_box(int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                         uint32_t color, uint32_t width) {}
void swc_overlay_clear(void) {}
void swc_set_cursor(enum swc_cursor_kind kind) {}
static bool grab_ok = true;
static swc_pointer_motion_handler grab_motion_cb;
bool swc_pointer_grab_begin(swc_pointer_motion_handler h, void *d)
{
	(void)d;
	if (!grab_ok)
		return false;
	grab_motion_cb = h;
	return true;
}
void swc_pointer_grab_end(void) { grab_motion_cb = NULL; }
void swc_window_set_tiled(struct swc_window *w) {}
void swc_window_set_stacked(struct swc_window *w) {}
static bool pinned_state[MAX_WINDOWS];
void swc_window_set_pinned(struct swc_window *w, bool p)
{ unsigned i = window_index(w); if (i < MAX_WINDOWS) pinned_state[i] = p; }
void swc_window_set_minimized(struct swc_window *w, bool m) {}
void swc_window_set_workspace(struct swc_window *w, uint32_t ws) {}
void swc_window_set_movable(struct swc_window *w, bool movable) {}
void swc_window_set_resizable(struct swc_window *w, bool resizable) {}
void swc_workspace_set_active(struct swc_screen *s, uint32_t ws) {}
void swc_window_show(struct swc_window *w) {}
void swc_window_show_in_place(struct swc_window *w) {}
void swc_window_hide(struct swc_window *w) {}
static const struct swc_window *last_raised;
static unsigned raise_count;
void swc_window_raise(struct swc_window *w) { last_raised = w; ++raise_count; }
void swc_window_focus(struct swc_window *w) {}
static struct swc_window *closed_window;
void swc_window_close(struct swc_window *w) { closed_window = w; }
void swc_window_begin_move(struct swc_window *w) {}
void swc_window_end_move(struct swc_window *w) {}
void swc_window_begin_resize(struct swc_window *w, uint32_t e) {}
void swc_window_end_resize(struct swc_window *w) {}
static const struct swc_window_handler *window_handlers[MAX_WINDOWS];
static void *window_data[MAX_WINDOWS];
void swc_window_set_handler(struct swc_window *w, const struct swc_window_handler *h, void *d)
{ unsigned i = window_index(w); if (i < MAX_WINDOWS) { window_handlers[i] = h; window_data[i] = d; } }
bool swc_window_get_geometry(const struct swc_window *w, struct swc_rectangle *g)
{
	unsigned i = window_index(w);
	if (i >= MAX_WINDOWS || !geometry_set[i])
		return false;
	*g = geometry[i];
	return true;
}
struct swc_window *swc_window_at(int32_t x, int32_t y)
{
	for (unsigned i = MAX_WINDOWS; i > 0; --i) {
		unsigned k = i - 1;
		if (!geometry_set[k])
			continue;
		struct swc_rectangle g = geometry[k];
		if (x >= g.x && y >= g.y &&
		    x < g.x + (int32_t)g.width && y < g.y + (int32_t)g.height)
			return (struct swc_window *)&windows[k];
	}
	return NULL;
}
static bool cursor_known;
static int32_t cursor_x, cursor_y;
bool swc_cursor_position(int32_t *x, int32_t *y)
{ if (x) *x = cursor_x; if (y) *y = cursor_y; return cursor_known; }
int swc_add_binding(enum swc_binding_type t, uint32_t m, uint32_t v,
                    swc_binding_handler h, void *d) { return 0; }
void swc_remove_binding(enum swc_binding_type t, uint32_t m, uint32_t v) {}
bool swc_binding_batch_add(struct swc_binding_batch *b, enum swc_binding_type t,
                           uint32_t m, uint32_t v, swc_binding_handler h, void *d)
{ (void)b; (void)t; (void)m; (void)v; (void)h; (void)d; return true; }
void swc_finalize(void) {}
void wl_display_terminate(struct wl_display *d) { (void)d; }
struct wl_event_source *wl_event_loop_add_idle(struct wl_event_loop *l,
                                               wl_event_loop_idle_func_t f, void *d)
{ (void)l; (void)f; (void)d; return NULL; }

status chara_ipc_dispatch(const struct command *cmd, int argc, char **argv)
{ (void)cmd; (void)argc; (void)argv; return (status){ .ok = true }; }
const struct command commands[cmd_last] = {
	[cmd_overview] = { "overview", cmd_overview, 0, false, "" },
	[cmd_close]    = { "close", cmd_close, 0, true, "<window>" },
	[cmd_focus]    = { "focus", cmd_focus, 0, true, "<window>" },
};

/* Two monitors side by side, as in the crash report. */
static struct swc_screen swc_screens[MAX_SCREENS];
static struct screen screens[MAX_SCREENS];
static struct client clients[MAX_WINDOWS];

_Static_assert(sizeof(windows) / sizeof(*windows) == MAX_WINDOWS, "windows size");
_Static_assert(sizeof(clients) / sizeof(*clients) == MAX_WINDOWS, "clients size");
_Static_assert(sizeof(geometry) / sizeof(*geometry) == MAX_WINDOWS, "geometry size");
_Static_assert(sizeof(screens) / sizeof(*screens) == MAX_SCREENS, "screens size");
_Static_assert(sizeof(swc_screens) / sizeof(*swc_screens) == MAX_SCREENS, "swc_screens size");

static unsigned
window_index(const struct swc_window *w)
{
	for (unsigned i = 0; i < MAX_WINDOWS; ++i)
		if (&windows[i] == w)
			return i;
	return MAX_WINDOWS;
}

struct screen *
chara_screen_of(struct swc_screen *scr)
{
	for (unsigned i = 0; i < MAX_SCREENS; ++i)
		if (screens[i].scr == scr)
			return &screens[i];
	return NULL;
}

static void
install_overview_binding(uint32_t mods, uint32_t key)
{
	struct binding *b = calloc(1, sizeof(*b));
	if (!b)
		abort();
	b->modifiers = mods;
	b->key = key;
	b->action.command = cmd_overview;
	if (!chara_binding_install(b))
		abort();
}

static int failures;

static void
check(const char *what, bool ok)
{
	printf("%-58s %s\n", what, ok ? "ok" : "FAILED");
	if (!ok)
		++failures;
}

static void
setup(void)
{
	chara_overview_reset();
	chara_bindings_finish();
	wm.running = true;
	wl_list_init(&wm.clients);
	wl_list_init(&wm.screens);
	wm.cur = NULL;
	wm.grab = (struct grab){0};
	memset(screens, 0, sizeof(screens));
	memset(clients, 0, sizeof(clients));
	memset(windows, 0, sizeof(windows));
	memset(window_handlers, 0, sizeof(window_handlers));
	memset(window_data, 0, sizeof(window_data));
	memset(overview_items, 0, sizeof(overview_items));
	overview_input = NULL;
	overview_count = 0;
	overview_publish_count = 0;
	mode_busy = false;
	overview_begin_fails = false;
	fullscreen_on = NULL;
	fullscreen_win = NULL;
	closed_window = NULL;
	border_win = NULL;
	border_inner_width = border_outer_width = 0;
	memset(border_inner_color, 0, sizeof(border_inner_color));
	memset(border_outer_color, 0, sizeof(border_outer_color));
	memset(&last_decor, 0, sizeof(last_decor));
	decor_cleared = decor_prepared = decor_prepare_fails = false;
	applied_decor = NULL;
	applied_decor_win = NULL;
	cursor_known = false;
	cursor_x = cursor_y = 0;
	grab_ok = true;
	grab_motion_cb = NULL;

	memset(geometry, 0, sizeof(geometry));
	memset(geometry_set, 0, sizeof(geometry_set));
	memset(tiled_edges_rec, 0, sizeof(tiled_edges_rec));
	memset(tiled_edges_set, 0, sizeof(tiled_edges_set));
	memset(pinned_state, 0, sizeof(pinned_state));
	last_raised = NULL;
	raise_count = 0;
	/* config is a zeroed global here, so the list head is only a list once
	 * it has been initialised; the rules themselves are static. */
	if (!config.rules.next)
		wl_list_init(&config.rules);
	while (!wl_list_empty(&config.rules))
		wl_list_remove(config.rules.next);

	/* Tiling with no gaps, so the numbers below are the frame and nothing
	 * else. A 2px ring and a 24px titlebar: 2 to the sides and the bottom,
	 * 26 off the top. */
	config.tiling = (struct tiling_config){
		.enabled = true,
		.layout = TILE_MASTER,
		.master_side = TILE_SIDE_LEFT,
		.master_ratio = 0.5,
		.master_count = 1,
		.resize_step = 40,
		.insert = TILE_INSERT_END,
	};
	config.overview = (struct overview_config){0};

	if (!config.decoration)
		config.decoration = decor_create();
	config.decoration->titlebar.enabled = true;
	free(config.values.title_format);
	config.values = (struct values){0};
	config.values.ring_count = 1;
	config.values.rings[0] = (struct ring){
		.width = 2, .focused = 0xffffffffu, .unfocused = 0x3c3836ffu,
	};
	config.values.title_format = strdup("%t");

	for (unsigned i = 0; i < MAX_SCREENS; ++i) {
		chara_tiling_ws_init(&screens[i]);
		swc_screens[i].geometry = (struct swc_rectangle){ (int32_t)i * 1920, 0, 1920, 1080 };
		swc_screens[i].usable_geometry = swc_screens[i].geometry;
		screens[i].scr = &swc_screens[i];
		screens[i].x = (int32_t)i * 1920;
		screens[i].y = 0;
		screens[i].width = 1920;
		screens[i].height = 1080;
		screens[i].ws = 1;
		wl_list_insert(wm.screens.prev, &screens[i].link);
	}
	wm.scr = &screens[0];
	check("harness starts idle",
	      !overview_input && !overview_count && !chara_overview_active() && !wm.cur);
}

static struct client *
add_client(unsigned n, struct screen *on)
{
	struct client *c = &clients[n];

	c->win = &windows[n];
	c->scr = on;
	c->ws = on->ws;
	c->id = ++wm.last_id;
	c->visible = true;
	c->movable = c->resizable = c->titlebar = true;
	wl_list_insert(wm.clients.prev, &c->link);
	return c;
}

/* A window focused on one monitor and then moved to the other used to leave
 * the first monitor pointing at it. */
static void
test_moving_clears_the_old_monitor(void)
{
	struct client *c;

	setup();
	c = add_client(0, &screens[1]);
	chara_focus(c);
	check("focusing records the window on its own monitor",
	      screens[1].focus == c);

	chara_forget_focus(c, &screens[0]);
	c->scr = &screens[0];
	chara_focus(c);
	check("moving to the other monitor clears the first",
	      screens[1].focus == NULL && screens[0].focus == c);
}

/* The crash: the game opened on one monitor, went fullscreen on the other,
 * and quit. Whatever cleans up after it has to clear both monitors, or the
 * next pointer crossing focuses freed memory. */
static void
test_closing_clears_every_monitor(void)
{
	struct client *c;

	setup();
	c = add_client(0, &screens[1]);
	chara_focus(c);
	config.values.fullscreen_follows_client = true;
	chara_set_fullscreen(c, true, &swc_screens[0]);
	chara_focus(c);
	check("fullscreen on another monitor moves the window there",
	      c->scr == &screens[0] && screens[0].focus == c);
	check("and clears the monitor it came from", screens[1].focus == NULL);

	chara_forget_focus(c, NULL);
	check("forgetting it outright leaves no monitor pointing at it",
	      screens[0].focus == NULL && screens[1].focus == NULL);
}

/* A client naming a monitor is a hint, and by default not a good one. */
static void
test_fullscreen_monitor_choice(void)
{
	struct client *c;

	setup();
	c = add_client(0, &screens[1]);
	chara_focus(c);
	config.values.fullscreen_follows_client = false;
	fullscreen_on = NULL;
	fullscreen_win = NULL;
	chara_set_fullscreen(c, true, &swc_screens[0]);
	check("by default fullscreen stays on the window's own monitor",
	      c->scr == &screens[1] && fullscreen_on == &swc_screens[1] &&
	      fullscreen_win == c->win);

	setup();
	c = add_client(0, &screens[1]);
	chara_focus(c);
	config.values.fullscreen_follows_client = true;
	fullscreen_on = NULL;
	fullscreen_win = NULL;
	chara_set_fullscreen(c, true, &swc_screens[0]);
	check("fullscreen_follows_client honors the monitor asked for",
	      c->scr == &screens[0] && fullscreen_on == &swc_screens[0] &&
	      fullscreen_win == c->win);

	/* A monitor charaWC does not know about is no reason to go nowhere. */
	setup();
	c = add_client(0, &screens[1]);
	chara_focus(c);
	config.values.fullscreen_follows_client = true;
	fullscreen_on = NULL;
	fullscreen_win = NULL;
	chara_set_fullscreen(c, true, &(struct swc_screen){0});
	check("an unknown monitor falls back to the window's own",
	      c->scr == &screens[1] && fullscreen_on == &swc_screens[1] &&
	      fullscreen_win == c->win);
}

/*
 * The frame is drawn outside the content, so on a window that already fills
 * the monitor it can only land on the next one along -- and take the window
 * into that monitor's outputs with it, since a view's screens come from what
 * it paints.
 */
static void
test_fullscreen_is_undecorated(void)
{
	struct client *c;

	setup();
	c = add_client(0, &screens[0]);
	chara_decorate(c, true);
	check("a normal window gets a border",
	      border_win == c->win && border_inner_width == 2 &&
	      border_inner_color[0] == 0xffffffffu);
	check("and a titlebar applied to the window",
	      decor_prepared && last_decor.titlebar.enabled &&
	      applied_decor == (struct swc_prepared_decor *)&fake_prepared_decor &&
	      applied_decor_win == c->win);

	/* A failed prepare leaves the previously applied decoration alone. */
	decor_prepare_fails = true;
	decor_prepared = false;
	chara_decorate(c, false);
	check("unfocused uses the distinct unfocused ring color",
	      border_inner_color[0] == 0x3c3836ffu);
	check("failed decor prepare leaves prior applied decor in place",
	      decor_prepared && applied_decor == (struct swc_prepared_decor *)&fake_prepared_decor);
	decor_prepare_fails = false;

	border_inner_width = 99;
	decor_cleared = decor_prepared = false;
	c->fullscreen = true;
	chara_decorate(c, true);
	check("a fullscreen window gets no border at all",
	      border_inner_width == 0 && border_outer_width == 0 &&
	      border_inner_color[0] == 0 && border_outer_color[0] == 0);
	check("and no titlebar or edge decoration",
	      decor_cleared && !decor_prepared && applied_decor == NULL);
	check("its titlebar takes up no height either",
	      chara_titlebar_height(c) == 0);

	/* Leaving fullscreen puts the frame back. */
	c->fullscreen = false;
	chara_decorate(c, true);
	check("leaving fullscreen restores the frame",
	      border_inner_width == 2 && decor_prepared &&
	      applied_decor == (struct swc_prepared_decor *)&fake_prepared_decor);

	/* CHATESTSFOCUS-11: two-ring border sums both widths and forwards colors. */
	setup();
	config.values.ring_count = 2;
	config.values.rings[0] = (struct ring){
		.width = 2, .focused = 0x111111ffu, .unfocused = 0x222222ffu,
	};
	config.values.rings[1] = (struct ring){
		.width = 3, .focused = 0x333333ffu, .unfocused = 0x444444ffu,
	};
	c = add_client(0, &screens[0]);
	chara_decorate(c, true);
	check("two rings sum their widths and pass both colors",
	      chara_border_width() == 5 &&
	      border_inner_width == 2 && border_inner_color[0] == 0x111111ffu &&
	      border_outer_width == 3 && border_outer_color[0] == 0x333333ffu);
	c->fullscreen = true;
	chara_decorate(c, true);
	check("fullscreen clears both rings and colors",
	      border_inner_width == 0 && border_outer_width == 0 &&
	      border_inner_color[0] == 0 && border_outer_color[0] == 0);
}

/* ------------------------------------------------------------- tiling */

static bool
is_rect(unsigned window, int32_t x, int32_t y, uint32_t width, uint32_t height)
{
	return geometry_set[window] && geometry[window].x == x &&
	       geometry[window].y == y && geometry[window].width == width &&
	       geometry[window].height == height;
}

/*
 * The glue, rather than the geometry: tiling_test already checks that the
 * layout engine divides a rectangle correctly. What is worth checking here is
 * that charaWC's windows reach it and come back with the frame allowed for.
 */
static void
test_tiling_places_windows(void)
{
	struct client *a, *b;

	setup();
	a = add_client(0, &screens[0]);
	chara_tiling_set(a, true);
	chara_tiling_flush();
	check("one tiled window fills the workspace inside its frame",
	      is_rect(0, 2, 26, 1916, 1052));

	b = add_client(1, &screens[0]);
	chara_tiling_set(b, true);
	chara_tiling_flush();
	check("a second splits it, master first",
	      is_rect(0, 2, 26, 956, 1052) && is_rect(1, 962, 26, 956, 1052));
	check("and they are ordered as they arrived",
	      a->tile_order == 0 && b->tile_order == 1);
}

static void
test_tiling_survives_fullscreen(void)
{
	struct client *a, *b;

	setup();
	a = add_client(0, &screens[0]);
	b = add_client(1, &screens[0]);
	chara_tiling_set(a, true);
	chara_tiling_set(b, true);
	chara_tiling_flush();

	chara_set_fullscreen(a, true, NULL);
	chara_tiling_flush();
	check("a window going fullscreen leaves the grid to the others",
	      is_rect(1, 2, 26, 1916, 1052));
	check("but keeps its membership and its place",
	      a->tiled && a->tile_order == 0);

	chara_set_fullscreen(a, false, NULL);
	chara_tiling_flush();
	check("and comes back to the cell it had",
	      is_rect(0, 2, 26, 956, 1052) && is_rect(1, 962, 26, 956, 1052));
}

static void
test_tiling_swaps_and_resizes(void)
{
	struct client *a, *b;

	setup();
	a = add_client(0, &screens[0]);
	b = add_client(1, &screens[0]);
	chara_tiling_set(a, true);
	chara_tiling_set(b, true);
	chara_tiling_flush();

	check("moving right trades places with the neighbour",
	      chara_tiling_move_dir(a, TILE_RIGHT));
	chara_tiling_flush();
	check("so the windows change cells and the cells stay put",
	      is_rect(1, 2, 26, 956, 1052) && is_rect(0, 962, 26, 956, 1052) &&
	      b->tile_order == 0 && a->tile_order == 1);

	check("moving off the right of the monitor carries on to the next one",
	      chara_tiling_move_dir(a, TILE_RIGHT) && a->scr == &screens[1]);
	chara_tiling_flush();
	check("where it fills the workspace on its own",
	      is_rect(0, 1922, 26, 1916, 1052));
	a->scr = &screens[0];
	chara_tiling_reseat(a, &screens[1], a->ws);
	chara_tiling_flush();

	check("growing the master's right edge moves the fence",
	      chara_tiling_resize_dir(b, TILE_RIGHT, 100));
	chara_tiling_flush();
	check("by the pixels asked for, out of the other window",
	      is_rect(1, 2, 26, 1056, 1052) && is_rect(0, 1062, 26, 856, 1052));
}

static void
test_untiling_restores_the_window(void)
{
	struct client *a, *b;

	setup();
	a = add_client(0, &screens[0]);
	a->x = 300;
	a->y = 200;
	a->width = 640;
	a->height = 480;
	chara_tiling_set(a, true);
	b = add_client(1, &screens[0]);
	chara_tiling_set(b, true);
	chara_tiling_flush();
	check("tiling remembers where a window was floating",
	      a->floating.x == 300 && a->floating.width == 640);

	chara_tiling_set(a, false);
	chara_tiling_flush();
	check("and puts it back there when it leaves",
	      is_rect(0, 300, 200, 640, 480) && !a->tiled);
	check("while the one still tiled takes the whole workspace",
	      is_rect(1, 2, 26, 1916, 1052));
	check("and the orders close up behind it", b->tile_order == 0);
}

/*
 * Monocle hands every window the same rectangle, so the only thing that
 * decides what you can see is which one is on top. Focusing has to raise, or
 * cycling through them changes nothing visible -- which is exactly what went
 * wrong the first time.
 */
static void
test_monocle_focus_raises(void)
{
	struct client *a, *b;

	setup();
	a = add_client(0, &screens[0]);
	b = add_client(1, &screens[0]);
	chara_tiling_set(a, true);
	chara_tiling_set(b, true);
	chara_tiling_set_layout(&screens[0], 1, TILE_MONOCLE);
	chara_tiling_flush();
	check("in monocle both windows fill the workspace",
	      is_rect(0, 2, 26, 1916, 1052) && is_rect(1, 2, 26, 1916, 1052));

	last_raised = NULL;
	chara_focus(a);
	check("focusing one brings it to the front", last_raised == a->win);
	last_raised = NULL;
	chara_focus(b);
	check("and focusing the other brings that one", last_raised == b->win);

	/* Outside monocle the windows are side by side, and raising on focus
	 * would shuffle the stack for nothing. */
	chara_tiling_set_layout(&screens[0], 1, TILE_COLUMNS);
	chara_tiling_flush();
	last_raised = NULL;
	chara_focus(a);
	check("in a layout that does not overlap, focus leaves the stack alone",
	      last_raised == NULL);
}

static void
test_monocle_cycles_with_the_directions(void)
{
	struct client *a, *b, *cc;

	setup();
	a = add_client(0, &screens[0]);
	b = add_client(1, &screens[0]);
	cc = add_client(2, &screens[0]);
	chara_tiling_set(a, true);
	chara_tiling_set(b, true);
	chara_tiling_set(cc, true);
	chara_tiling_set_layout(&screens[0], 1, TILE_MONOCLE);
	chara_tiling_flush();
	wm.scr = &screens[0];

	chara_focus(a);
	check("right steps to the next window in monocle",
	      chara_focus_dir(TILE_RIGHT) && wm.cur == b);
	check("and on to the one after", chara_focus_dir(TILE_DOWN) && wm.cur == cc);
	check("the end wraps round to the start",
	      chara_focus_dir(TILE_RIGHT) && wm.cur == a);
	check("and left goes back the other way, wrapping too",
	      chara_focus_dir(TILE_LEFT) && wm.cur == cc);
}

/*
 * A launcher wants to be left out of the layout and kept above everything,
 * fullscreen windows included. Both come from its rule.
 */
static void
test_rule_can_float_and_pin(void)
{
	static struct rule rule;
	struct client *c;

	setup();
	memset(&rule, 0, sizeof(rule));
	snprintf(rule.app_id, sizeof(rule.app_id), "mylauncher");
	snprintf(rule.name, sizeof(rule.name), "launcher");
	rule.width = 500;
	rule.height = 800;
	rule.center = true;
	rule.has_tiled = true;
	rule.tiled = false;
	rule.has_pinned = true;
	rule.pinned = true;
	wl_list_insert(config.rules.prev, &rule.link);

	windows[0].app_id = (char *)"mylauncher";
	chara_new_window(&windows[0]);
	chara_tiling_flush();
	c = wm.cur;

	check("a rule saying tiling = false keeps the window out of the layout",
	      c && !c->tiled);
	check("pinned = true puts it above everything", c && pinned_state[0]);
	check("and its size and centring still apply",
	      is_rect(0, 710, 140, 500, 800));

	/* The window that opens next must not be affected by any of it. */
	windows[1].app_id = NULL;
	chara_new_window(&windows[1]);
	chara_tiling_flush();
	check("while an ordinary window still tiles",
	      wm.cur && wm.cur->tiled && !pinned_state[1]);
}

/*
 * Every workspace on every monitor carries its own layout, master count and
 * master ratio, so two workspaces on one screen can be arranged differently
 * and switching between them switches the arrangement with it.
 */
static void
test_each_workspace_keeps_its_own_layout(void)
{
	struct client *a, *b, *c, *d;

	setup();
	a = add_client(0, &screens[0]);
	b = add_client(1, &screens[0]);
	chara_tiling_set(a, true);
	chara_tiling_set(b, true);
	chara_tiling_set_layout(&screens[0], 1, TILE_COLUMNS);
	chara_tiling_flush();
	check("workspace 1 puts its two windows side by side",
	      is_rect(0, 2, 26, 956, 1052) && is_rect(1, 962, 26, 956, 1052));

	chara_ws_go_to(&screens[0], 2);
	c = add_client(2, &screens[0]);
	d = add_client(3, &screens[0]);
	chara_tiling_set(c, true);
	chara_tiling_set(d, true);
	chara_tiling_set_layout(&screens[0], 2, TILE_ROWS);
	chara_tiling_master_count(&screens[0], 2, 2);
	chara_tiling_flush();
	check("workspace 2 of the same monitor stacks its own instead",
	      is_rect(2, 2, 26, 1916, 512) && is_rect(3, 2, 566, 1916, 512));

	/* The monitor next door is not touched by any of it. */
	chara_tiling_set_layout(&screens[1], 1, TILE_GRID);

	chara_ws_go_to(&screens[0], 1);
	chara_tiling_flush();
	check("coming back finds workspace 1 exactly as it was",
	      chara_tiling_ws(&screens[0], 1)->layout == TILE_COLUMNS &&
	      is_rect(0, 2, 26, 956, 1052) && is_rect(1, 962, 26, 956, 1052));
	check("while workspace 2 still holds its own layout",
	      chara_tiling_ws(&screens[0], 2)->layout == TILE_ROWS);
	check("and its own master count",
	      chara_tiling_ws(&screens[0], 1)->master_count == 1 &&
	      chara_tiling_ws(&screens[0], 2)->master_count == 3);
	check("and the other monitor's workspace 1 is separate again",
	      chara_tiling_ws(&screens[1], 1)->layout == TILE_GRID &&
	      chara_tiling_ws(&screens[0], 1)->layout == TILE_COLUMNS);
}

/*
 * Whether the workspace tiles is what decides how a window arrives on it. A
 * rule overrides it either way, so a mostly-floating session can still have
 * one application that always tiles, and the other way round.
 */
static void
test_default_decides_how_windows_arrive(void)
{
	static struct rule always_tiles;

	setup();
	chara_tiling_ws_enable(&screens[0], 1, false);
	chara_new_window(&windows[0]);
	chara_tiling_flush();
	check("with tiling off a new window floats", wm.cur && !wm.cur->tiled);

	chara_tiling_ws_enable(&screens[0], 1, true);
	chara_new_window(&windows[1]);
	chara_tiling_flush();
	check("with it on a new window tiles", wm.cur && wm.cur->tiled);

	/* A rule wins over whichever way the default is set. */
	setup();
	memset(&always_tiles, 0, sizeof(always_tiles));
	snprintf(always_tiles.app_id, sizeof(always_tiles.app_id), "editor");
	always_tiles.has_tiled = true;
	always_tiles.tiled = true;
	wl_list_insert(config.rules.prev, &always_tiles.link);
	chara_tiling_ws_enable(&screens[0], 1, false);

	windows[0].app_id = (char *)"editor";
	chara_new_window(&windows[0]);
	chara_tiling_flush();
	check("a rule can tile one application in a floating session",
	      wm.cur && wm.cur->tiled);

	windows[1].app_id = NULL;
	chara_new_window(&windows[1]);
	chara_tiling_flush();
	check("without taking anything else with it", wm.cur && !wm.cur->tiled);
}

/*
 * Tiling is the workspace's, not the session's: the switch takes the windows
 * already there in or out with it, the workspace next door keeps its own
 * answer, and a window sent across arrives as that workspace does things.
 */
static void
test_tiling_is_per_workspace(void)
{
	struct client *a, *b;

	setup();
	chara_tiling_ws_enable(&screens[0], 1, false);
	chara_new_window(&windows[0]);
	chara_tiling_flush();
	a = wm.cur;
	check("a window opening on a floating workspace floats", a && !a->tiled);

	chara_tiling_ws_enable(&screens[0], 1, true);
	chara_tiling_flush();
	check("turning the workspace's tiling on takes it in", a && a->tiled);
	check("and lays it out", is_rect(0, 2, 26, 1916, 1052));

	chara_tiling_ws_enable(&screens[0], 1, false);
	chara_tiling_flush();
	check("turning it off leaves it floating again", a && !a->tiled);

	/* Workspace 2 was never touched and still tiles what opens on it. */
	chara_ws_go_to(&screens[0], 2);
	chara_new_window(&windows[1]);
	chara_tiling_flush();
	b = wm.cur;
	check("the workspace next door is not touched by either",
	      chara_tiling_ws_enabled(&screens[0], 2) && b && b->tiled);

	chara_ws_move_to(1, b);
	chara_tiling_flush();
	check("a window sent to a floating workspace leaves the tiling",
	      b && !b->tiled);

	chara_ws_move_to(2, b);
	chara_tiling_flush();
	check("and one sent back to a tiling workspace joins it", b && b->tiled);
}

static void overview_point(unsigned index)
{
	cursor_known = true;
	cursor_x = wl_fixed_from_int(overview_items[index].rect.x + 3);
	cursor_y = wl_fixed_from_int(overview_items[index].rect.y + 3);
	overview_input->motion(NULL, cursor_x, cursor_y);
}

static void test_overview(void)
{
	setup();
	install_overview_binding(SWC_MOD_LOGO, XKB_KEY_Tab);
	config.overview = (struct overview_config){ .include_minimized=true, .labels=true,
	    .inner_gap=8, .outer_gap=30 };
	chara_tiling_ws_enable(&screens[0], 1, false);
	chara_tiling_ws_enable(&screens[0], 2, false);
	chara_tiling_ws_enable(&screens[1], 1, false);
	chara_new_window(&windows[0]);
	struct client *a = wm.cur;
	chara_new_window(&windows[1]);
	struct client *b = wm.cur;
	chara_ws_move_to(2, b);
	chara_minimize(b);
	wm.scr = &screens[1];
	chara_new_window(&windows[2]);
	wm.scr = &screens[0];
	chara_focus(a);
	struct swc_rectangle saved[MAX_WINDOWS];
	memcpy(saved, geometry, sizeof(saved));
	check("overview opens", chara_overview_toggle());
	check("monitor scope includes exactly a then b",
	      overview_count == 2 &&
	      overview_items[0].window == a->win &&
	      overview_items[1].window == b->win);
	chara_focus(b);
	check("ordinary focus cannot steal modal keyboard", wm.cur == a);
	check("overview does not resize clients", !memcmp(saved, geometry, sizeof(saved)));
	cursor_known = true;
	cursor_x = wl_fixed_from_int(2000); cursor_y = wl_fixed_from_int(100);
	overview_input->motion(NULL, cursor_x, cursor_y);
	check("crossing to another monitor restores its focus", wm.cur == window_data[2]);
	check("overview remains on its original monitor", chara_overview_on_screen(&screens[0]) && overview_count == 2);
	overview_input->button(NULL, BTN_LEFT);
	check("clicking the other monitor does not dismiss overview", overview_input && overview_count == 2);
	chara_ws_go_to(&screens[1], 2);
	check("workspace changes on the other monitor keep overview", overview_input && screens[1].ws == 2);
	chara_ws_go_to(&screens[1], 1);
	window_handlers[2]->request_activate(window_data[2]);
	check("other monitor can activate its windows", wm.cur == window_data[2] && overview_input);
	check("overview shortcut on other monitor leaves this one alone", chara_overview_toggle() && overview_input);
	overview_point(0);
	overview_input->key(NULL, XKB_KEY_Escape, 0);
	check("Escape removes mode and restores focus", !overview_input && !overview_count && wm.cur == a);

	config.overview.workspace = true;
	check("workspace scope opens", chara_overview_toggle());
	check("workspace scope contains only a",
	      overview_count == 1 && overview_items[0].window == a->win);
	chara_overview_cancel();
	config.overview.workspace = false;
	check("overview opens again", chara_overview_toggle());
	overview_point(1);
	overview_input->button(NULL, BTN_RIGHT);
	check("right click requests close without leaving overview", closed_window == b->win && overview_input);
	overview_input->key(NULL, XKB_KEY_Tab, SWC_MOD_LOGO);
	check("hover then Mod+Tab switches workspace and restores window",
	      screens[0].ws == 2 && !b->minimized && wm.cur == b && !overview_input);
	cursor_known = false;
	check("overview can reopen after a pick", chara_overview_toggle());
	cursor_known = true; cursor_x = cursor_y = 0;
	overview_input->button(NULL, BTN_LEFT);
	check("background click cancels", !overview_input && wm.cur == b);
	cursor_known = false;
	check("overview enters before forced cancellation", chara_overview_toggle());
	overview_input->cancel(NULL);
	check("forced exit removes input and rendering", !overview_input && !overview_count && !chara_overview_active());
	check("overview opens before cancelling from another output", chara_overview_toggle());
	cursor_known = true; cursor_x = wl_fixed_from_int(2000); cursor_y = wl_fixed_from_int(100);
	overview_input->motion(NULL, cursor_x, cursor_y);
	chara_overview_cancel();
	check("cancellation preserves focus on the other monitor", wm.cur == window_data[2]);
	cursor_known = false; wm.scr = &screens[0]; chara_focus(b);

	check("overview enters before new window", chara_overview_toggle());
	chara_new_window(&windows[3]);
	check("new window joins without stealing focus", overview_count == 3 && wm.cur == b);
	window_handlers[3]->destroy(window_data[3]);
	check("destroyed window leaves the plan", overview_count == 2 && overview_input);
	window_handlers[1]->destroy(window_data[1]);
	check("destroying saved focus keeps remaining overview valid", overview_count == 1 && overview_input);
	window_handlers[0]->destroy(window_data[0]);
	check("last eligible window closing exits", !overview_input && !chara_overview_active());
	window_handlers[2]->destroy(window_data[2]);
}

/* Return/KP_Enter, plain Tab/ISO_Left_Tab stepping (as opposed to the
 * Mod+Tab shortcut, which picks through chara_overview_toggle() instead),
 * the label-strip hit test in at(), and button() with no cursor position. */
static void
test_overview_keys(void)
{
	struct client *a, *b;

	setup();
	install_overview_binding((uint32_t)SWC_MOD_ANY, XKB_KEY_Tab);
	check("real bindings.c matches SWC_MOD_ANY overview binding",
	      chara_binding_is_overview(0, XKB_KEY_Tab) &&
	      chara_binding_is_overview(SWC_MOD_LOGO, XKB_KEY_Tab));
	chara_bindings_finish();
	check("unbound Mod+Tab is not reported as overview binding",
	      !chara_binding_is_overview(SWC_MOD_LOGO, XKB_KEY_Tab));
	install_overview_binding(SWC_MOD_LOGO, XKB_KEY_Tab);

	cursor_known = false;
	config.overview = (struct overview_config){ .include_minimized = true,
	    .labels = true, .inner_gap = 8, .outer_gap = 30 };
	geometry[0] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[0] = true;
	geometry[1] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[1] = true;
	a = add_client(0, &screens[0]);
	b = add_client(1, &screens[0]);
	chara_focus(a);

	check("overview opens for the key tests", chara_overview_toggle());
	check("focus starts the selection", overview_items[0].highlighted);

	overview_input->key(NULL, XKB_KEY_Tab, 0);
	check("plain Tab steps the selection forward", overview_items[1].highlighted);
	overview_input->key(NULL, XKB_KEY_Tab, 0);
	check("Tab wraps back round", overview_items[0].highlighted);
	overview_input->key(NULL, XKB_KEY_Tab, SWC_MOD_SHIFT);
	check("Shift+Tab steps backward", overview_items[1].highlighted);
	overview_input->key(NULL, XKB_KEY_ISO_Left_Tab, 0);
	check("ISO_Left_Tab also steps backward", overview_items[0].highlighted);

	struct swc_rectangle br = overview_items[1].rect;
	cursor_known = true;
	cursor_x = wl_fixed_from_int(br.x + 3);
	cursor_y = wl_fixed_from_int(br.y + (int32_t)br.height +
	    (int32_t)overview_items[1].label_height / 2);
	overview_input->motion(NULL, cursor_x, cursor_y);
	check("clicking in the label strip below a card selects it",
	      overview_items[1].highlighted);

	cursor_known = false;
	closed_window = NULL;
	overview_input->button(NULL, BTN_LEFT);
	check("button() with no cursor position is a no-op",
	      overview_input && closed_window == NULL && overview_items[1].highlighted);

	raise_count = 0;
	overview_input->key(NULL, XKB_KEY_Return, 0);
	check("Return picks the selected window",
	      !overview_input && wm.cur == b && raise_count == 1);

	check("overview reopens for KP_Enter", chara_overview_toggle());
	raise_count = 0;
	overview_input->key(NULL, XKB_KEY_KP_Enter, 0);
	check("KP_Enter also picks the selected window",
	      !overview_input && wm.cur == b && raise_count == 1);
}

/* The arrow/hjkl handler in key(), including its calloc/tile_neighbour/free
 * round trip and the "no neighbour that way" boundary. A screen too narrow
 * for two columns forces the packer to stack the cards in one column instead
 * of side by side, so up/down has a neighbour and left/right does not. */
static void
test_overview_directional(void)
{
	struct client *a;

	setup();
	install_overview_binding((uint32_t)SWC_MOD_ANY, XKB_KEY_Tab);
	check("real bindings.c matches SWC_MOD_ANY overview binding",
	      chara_binding_is_overview(0, XKB_KEY_Tab) &&
	      chara_binding_is_overview(SWC_MOD_LOGO, XKB_KEY_Tab));
	chara_bindings_finish();
	check("unbound Mod+Tab is not reported as overview binding",
	      !chara_binding_is_overview(SWC_MOD_LOGO, XKB_KEY_Tab));
	install_overview_binding(SWC_MOD_LOGO, XKB_KEY_Tab);

	cursor_known = false;
	config.overview = (struct overview_config){ .include_minimized = true,
	    .inner_gap = 8, .outer_gap = 30 };
	swc_screens[0].usable_geometry = (struct swc_rectangle){0, 0, 460, 1080};
	geometry[0] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[0] = true;
	geometry[1] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[1] = true;
	a = add_client(0, &screens[0]);
	add_client(1, &screens[0]);
	chara_focus(a);

	check("overview opens for the directional tests", chara_overview_toggle());
	check("too narrow for a second column stacks the cards vertically",
	      overview_items[0].rect.x == overview_items[1].rect.x &&
	      overview_items[1].rect.y > overview_items[0].rect.y);
	check("focus starts the selection", overview_items[0].highlighted);

	overview_input->key(NULL, XKB_KEY_Left, 0);
	check("left has no neighbour in a single column", overview_items[0].highlighted);
	overview_input->key(NULL, XKB_KEY_h, 0);
	check("h has no neighbour either", overview_items[0].highlighted);

	overview_input->key(NULL, XKB_KEY_Down, 0);
	check("down moves to the card below", overview_items[1].highlighted);
	overview_input->key(NULL, XKB_KEY_j, 0);
	check("j has no further neighbour below", overview_items[1].highlighted);

	overview_input->key(NULL, XKB_KEY_Right, 0);
	check("right has no neighbour in a single column", overview_items[1].highlighted);
	overview_input->key(NULL, XKB_KEY_l, 0);
	check("l has no neighbour either", overview_items[1].highlighted);

	overview_input->key(NULL, XKB_KEY_Up, 0);
	check("up moves back to the top card", overview_items[0].highlighted);
	overview_input->key(NULL, XKB_KEY_k, 0);
	check("k has no further neighbour above", overview_items[0].highlighted);

	chara_overview_cancel();

	/* CHATESTSFOCUS-9: wide two-column layout exercises Right/l/Left/h positively. */
	setup();
	cursor_known = false;
	config.overview = (struct overview_config){ .include_minimized = true,
	    .inner_gap = 8, .outer_gap = 30 };
	swc_screens[0].usable_geometry = (struct swc_rectangle){0, 0, 1920, 1080};
	geometry[0] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[0] = true;
	geometry[1] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[1] = true;
	a = add_client(0, &screens[0]);
	add_client(1, &screens[0]);
	chara_focus(a);

	check("wide overview opens for horizontal directional test", chara_overview_toggle());
	check("wide layout places the two cards side by side",
	      overview_items[0].rect.y == overview_items[1].rect.y &&
	      overview_items[1].rect.x > overview_items[0].rect.x);
	overview_input->key(NULL, XKB_KEY_Right, 0);
	check("Right moves to the card on the right", overview_items[1].highlighted);
	overview_input->key(NULL, XKB_KEY_Left, 0);
	check("Left moves back to the card on the left", overview_items[0].highlighted);
	overview_input->key(NULL, XKB_KEY_l, 0);
	check("l moves to the card on the right", overview_items[1].highlighted);
	overview_input->key(NULL, XKB_KEY_h, 0);
	check("h moves back to the card on the left", overview_items[0].highlighted);
	chara_overview_cancel();
}

/* The extreme-count reclaim loop: labels are dropped first, then the gaps
 * shrink, before it gives up and cancels rather than looping forever. */
static void
test_overview_reclaim(void)
{
	struct client *a;

	setup();
	install_overview_binding((uint32_t)SWC_MOD_ANY, XKB_KEY_Tab);
	check("real bindings.c matches SWC_MOD_ANY overview binding",
	      chara_binding_is_overview(0, XKB_KEY_Tab) &&
	      chara_binding_is_overview(SWC_MOD_LOGO, XKB_KEY_Tab));
	chara_bindings_finish();
	check("unbound Mod+Tab is not reported as overview binding",
	      !chara_binding_is_overview(SWC_MOD_LOGO, XKB_KEY_Tab));
	install_overview_binding(SWC_MOD_LOGO, XKB_KEY_Tab);

	cursor_known = false;
	config.overview = (struct overview_config){ .include_minimized = true,
	    .labels = true, .inner_gap = 8, .outer_gap = 30 };
	swc_screens[0].usable_geometry = (struct swc_rectangle){0, 0, 1920, 80};
	geometry[0] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[0] = true;
	a = add_client(0, &screens[0]);
	chara_focus(a);

	check("a footer that does not fit is reclaimed rather than failing",
	      chara_overview_toggle());
	check("the label strip was dropped to make room",
	      overview_items[0].label_height == 0);
	chara_overview_cancel();

	/* CHATESTSFOCUS-13: climb inner-gap and outer-gap halving rungs. */
	setup();
	config.overview = (struct overview_config){ .include_minimized = true,
	    .labels = false, .inner_gap = 8, .outer_gap = 30 };
	swc_screens[0].usable_geometry = (struct swc_rectangle){0, 0, 62, 62};
	geometry[0] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[0] = true;
	geometry[1] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[1] = true;
	a = add_client(0, &screens[0]);
	add_client(1, &screens[0]);
	chara_focus(a);
	check("inner gap halving allows two cards to fit in 62x62",
	      chara_overview_toggle() && overview_count == 2);
	{
		struct swc_rectangle r0 = overview_items[0].rect;
		struct swc_rectangle r1 = overview_items[1].rect;
		bool ok = r0.x >= 0 && r0.y >= 0 &&
		          r0.x + (int32_t)r0.width <= 62 && r0.y + (int32_t)r0.height <= 62 &&
		          r1.x >= 0 && r1.y >= 0 &&
		          r1.x + (int32_t)r1.width <= 62 && r1.y + (int32_t)r1.height <= 62 &&
		          (r0.x + (int32_t)r0.width <= r1.x || r1.x + (int32_t)r1.width <= r0.x ||
		           r0.y + (int32_t)r0.height <= r1.y || r1.y + (int32_t)r1.height <= r0.y);
		check("reclaimed inner-gap cards stay in bounds without overlap", ok);
	}
	chara_overview_cancel();

	swc_screens[0].usable_geometry = (struct swc_rectangle){0, 0, 61, 61};
	config.overview.inner_gap = 0;
	config.overview.outer_gap = 30;
	check("outer gap halving allows two cards to fit in 61x61",
	      chara_overview_toggle() && overview_count == 2);
	chara_overview_cancel();

	swc_screens[0].usable_geometry = (struct swc_rectangle){0, 0, 0, 1080};
	check("an area that can never fit ends the overview instead of looping forever",
	      !chara_overview_toggle());
	check("the failed rebuild leaves overview inactive",
	      !chara_overview_active() && overview_input == NULL);
}

/* CHATESTSFOCUS-1, CHATESTSFOCUS-4, CHACONTRACTS-04: failure branches and
 * skipping degenerate zero-size windows instead of cancelling the overview. */
static void
test_overview_failures_and_zero_window(void)
{
	struct client *a, *b;

	setup();
	config.overview = (struct overview_config){ .include_minimized = true,
	    .labels = false, .inner_gap = 8, .outer_gap = 30 };
	geometry[0] = (struct swc_rectangle){0, 0, 200, 200}; geometry_set[0] = true;
	a = add_client(0, &screens[0]);
	a->width = 200; a->height = 200;
	chara_focus(a);

	mode_busy = true;
	check("busy input mode prevents overview from opening",
	      !chara_overview_toggle() && !chara_overview_active());
	mode_busy = false;

	wm.grab.active = true;
	check("active pointer grab prevents overview from opening",
	      !chara_overview_toggle() && !chara_overview_active());
	wm.grab.active = false;

	overview_begin_fails = true;
	check("swc_overview_begin failure tears overview down cleanly",
	      !chara_overview_toggle() && !chara_overview_active() && overview_input == NULL);
	overview_begin_fails = false;

	/* CHACONTRACTS-04: zero-size window is skipped so the healthy card survives. */
	b = add_client(1, &screens[0]);
	b->width = 0; b->height = 0;
	geometry_set[1] = false;
	check("zero-size window does not abort overview for healthy windows",
	      chara_overview_toggle() && overview_count == 1 &&
	      overview_items[0].window == a->win);
	chara_overview_cancel();
}

/* CHATESTSTILING-08: smart_gaps drops gaps when a workspace shows one window. */
static void
test_smart_gaps(void)
{
	struct client *a, *b;

	setup();
	config.tiling.smart_gaps = true;
	config.tiling.inner_gap = 6;
	config.tiling.outer_gap = 6;
	a = add_client(0, &screens[0]);
	chara_tiling_set(a, true);
	chara_tiling_flush();
	check("smart_gaps removes gaps for a single showing window",
	      is_rect(0, 2, 26, 1916, 1052));

	b = add_client(1, &screens[0]);
	chara_tiling_set(b, true);
	chara_tiling_flush();
	check("a second showing window restores inner and outer gaps",
	      is_rect(0, 8, 32, 947, 1040) && is_rect(1, 965, 32, 947, 1040));

	chara_minimize(b);
	chara_tiling_flush();
	check("minimizing back to one showing window drops gaps again",
	      is_rect(0, 2, 26, 1916, 1052));
}

/* Queue A regressions: CW-01, CW-07, CHACONTRACTS-05. */
static void
test_queue_a_regressions(void)
{
	/* CW-01: chara_reapply_rules clears tile_ruled and name when rule vanishes. */
	static struct rule rule;
	struct client *c;
	setup();
	memset(&rule, 0, sizeof(rule));
	snprintf(rule.app_id, sizeof(rule.app_id), "specialapp");
	snprintf(rule.name, sizeof(rule.name), "special");
	rule.has_tiled = true;
	rule.tiled = false;
	wl_list_insert(config.rules.prev, &rule.link);
	windows[0].app_id = (char *)"specialapp";
	chara_new_window(&windows[0]);
	c = wm.cur;
	check("rule sets tile_ruled and name at creation",
	      c && c->tile_ruled && !c->tiled && strcmp(c->name, "special") == 0);
	wl_list_remove(&rule.link);
	chara_reapply_rules();
	check("reload removing rule clears tile_ruled and name",
	      c && !c->tile_ruled && c->name[0] == '\0');

	/* CW-07: huge client min_width must not wrap in minimum(). */
	setup();
	struct client *a = add_client(0, &screens[0]);
	struct client *b = add_client(1, &screens[0]);
	a->win->min_width = 0xFFFFFFF0u;
	chara_tiling_set(a, true);
	chara_tiling_set(b, true);
	chara_tiling_flush();
	check("huge client min_width prevents shrinking past minimum",
	      !chara_tiling_resize_dir(b, TILE_LEFT, 50));

	/* CHACONTRACTS-05: zero-size geometry callback does not clobber client size. */
	setup();
	c = add_client(0, &screens[0]);
	c->x = 100; c->y = 100; c->width = 400; c->height = 300;
	geometry[0] = (struct swc_rectangle){ 100, 100, 0, 0 };
	geometry_set[0] = true;
	chara_window_changed(c);
	check("chara_window_changed ignores zero-size geometry",
	      c->width == 400 && c->height == 300);
}

/*
 * Clipboard tools such as wl-copy, which micro runs on every copy, paste and
 * mouse selection, open a throwaway window to get keyboard focus and close it
 * straight away. Focus has to go back to the window that had it, not to
 * whichever window happens to have been opened first -- which used to throw
 * the user out of their editor and into their browser.
 */
static void
test_closing_returns_focus_to_the_last_window(void)
{
	struct client *browser, *editor, *other;

	setup();
	chara_tiling_ws_enable(&screens[0], 1, false);
	chara_new_window(&windows[0]);
	browser = wm.cur;
	chara_new_window(&windows[1]);
	chara_new_window(&windows[2]);
	other = wm.cur;
	editor = window_data[1];
	chara_focus(browser);
	chara_focus(other);
	chara_focus(editor);

	chara_new_window(&windows[3]);
	window_handlers[3]->destroy(window_data[3]);
	check("closing a window gives focus back to the one before it",
	      wm.cur == editor);

	chara_minimize(editor);
	check("and minimizing one hands it to the last one used",
	      wm.cur == other);
}

/*
 * A window that did not have the focus closing -- a notification on the other
 * monitor, say -- is no reason to move it. It used to be handed to whatever
 * was left on the closing window's monitor.
 */
static void
test_closing_elsewhere_leaves_focus_alone(void)
{
	struct client *editor, *popup;

	setup();
	cursor_known = false;
	chara_tiling_ws_enable(&screens[0], 1, false);
	chara_tiling_ws_enable(&screens[1], 1, false);
	wm.scr = &screens[1];
	chara_new_window(&windows[0]);
	chara_new_window(&windows[1]);
	popup = wm.cur;
	wm.scr = &screens[0];
	chara_new_window(&windows[2]);
	editor = wm.cur;
	check("the editor has the focus on the first monitor",
	      editor->scr == &screens[0] && popup->scr == &screens[1]);

	window_handlers[1]->destroy(window_data[1]);
	check("a window closing on the other monitor leaves it there",
	      wm.cur == editor);
}

/*
 * Stepping onto another monitor with focus_left/right lands on the window used
 * last there, as closing a window does, not on the one opened first.
 */
static void
test_directional_focus_arrives_on_the_last_used(void)
{
	struct client *first, *used, *here;

	setup();
	cursor_known = false;
	first = add_client(0, &screens[1]);
	used = add_client(1, &screens[1]);
	here = add_client(2, &screens[0]);
	chara_focus(first);
	chara_focus(used);
	chara_focus(here);
	/* As when the remembered window went away and the memory with it. */
	screens[1].focus = NULL;

	check("focus_right crosses to the other monitor",
	      chara_focus_dir(TILE_RIGHT));
	check("and arrives on the window used there last", wm.cur == used);
}

int
main(void)
{
	test_overview();
	test_overview_keys();
	test_overview_directional();
	test_overview_reclaim();
	test_overview_failures_and_zero_window();
	test_moving_clears_the_old_monitor();
	test_closing_clears_every_monitor();
	test_fullscreen_monitor_choice();
	test_fullscreen_is_undecorated();
	test_tiling_places_windows();
	test_tiling_survives_fullscreen();
	test_tiling_is_per_workspace();
	test_tiling_swaps_and_resizes();
	test_smart_gaps();
	test_untiling_restores_the_window();
	test_monocle_focus_raises();
	test_monocle_cycles_with_the_directions();
	test_rule_can_float_and_pin();
	test_each_workspace_keeps_its_own_layout();
	test_default_decides_how_windows_arrive();
	test_queue_a_regressions();
	test_closing_returns_focus_to_the_last_window();
	test_closing_elsewhere_leaves_focus_alone();
	test_directional_focus_arrives_on_the_last_used();
	printf("\n%s\n", failures ? "FAILURES" : "all ok");
	return failures ? 1 : 0;
}
