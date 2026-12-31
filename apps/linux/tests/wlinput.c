/* =========================================================
 * keys, text and a pointer for a Wayland compositor that has no input devices: what xdotool is
 * to snapshot.sh on an X display, on a headless sway (docs/ui.md §10). Built by snapshot.sh
 * itself (cc, libwayland-client, libxkbcommon): not a part of the app.
 *
 *   wlinput <width>x<height> <command>...     the commands in order, each one argument:
 *     key <keys>        a key with its modifiers: "Return", "ctrl+n", "ctrl+shift+f", "shift+Tab"
 *     type <text>       text, any Unicode
 *     move <x> <y>      the pointer, in the coordinates of the output
 *     down|up [1|3]     a button: 1 the left one (default), 3 the right one
 *     sleep <ms>
 *
 * The devices are virtual ones of the compositor's own protocols (virtual-keyboard-unstable-v1,
 * wlr-virtual-pointer-unstable-v1), whose few requests are written out below rather than
 * generated: neither protocol's XML comes with a compositor's packages. The keys go through the
 * "us" layout, as a keyboard's would: Shift picks the second level, so GTK sees ctrl+shift+f as
 * it does from a real one (a keymap of bare key symbols, as wtype's, never matches such an
 * accelerator). Text that the layout has no key for is typed through a keymap made for it.
 * ========================================================= */

#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#define BTN_LEFT 0x110
#define BTN_RIGHT 0x111
// a client binds the seat's new keyboard and pointer before the first event is of use to it
#define SETTLE_MS 300
#define STEP_MS 15


/* ==== the two protocols ==== */

static const struct wl_interface *none[5];

static const struct wl_message keyboard_requests[] = {
		{"keymap",	  "uhu",  none},
		{"key",		  "uuu",  none},
		 {"modifiers", "uuuu", none},
		 {"destroy",   "",	   none}
};
static const struct wl_interface keyboard_interface = {"zwp_virtual_keyboard_v1", 1, 4, keyboard_requests, 0, NULL};
static const struct wl_interface *keyboard_new[]	= {&wl_seat_interface, &keyboard_interface};
static const struct wl_message keyboards_requests[] = {
		{"create_virtual_keyboard", "on", keyboard_new}
};
static const struct wl_interface keyboards_interface = {"zwp_virtual_keyboard_manager_v1", 1, 1, keyboards_requests, 0, NULL};
enum { KEYBOARD_KEYMAP, KEYBOARD_KEY, KEYBOARD_MODIFIERS, KEYBOARD_DESTROY };

static const struct wl_message pointer_requests[] = {
		{"motion",			"uff",	 none},
		{"motion_absolute", "uuuuu", none},
		   {"button",		   "uuu",	none},
		   {"axis",			   "uuf",	none},
		 {"frame",			 "",	  none},
		{"axis_source",		"u",	 none},
		   {"axis_stop",	   "uu",	none},
		 {"axis_discrete",	 "uufi",  none},
		 {"destroy",		 "",	  none}
};
static const struct wl_interface pointer_interface = {"zwlr_virtual_pointer_v1", 1, 9, pointer_requests, 0, NULL};
static const struct wl_interface *pointer_new[]	   = {&wl_seat_interface, &pointer_interface};
static const struct wl_message pointers_requests[] = {
		{"create_virtual_pointer", "?on", pointer_new},
		   {"destroy",				  "",	 none		}
};
static const struct wl_interface pointers_interface = {"zwlr_virtual_pointer_manager_v1", 1, 2, pointers_requests, 0, NULL};
enum { POINTER_MOTION_ABSOLUTE = 1, POINTER_BUTTON = 2, POINTER_FRAME = 4, POINTER_DESTROY = 8 };


/* ==== the connection ==== */

static struct wl_display *display;
static struct wl_seat *seat;
static struct wl_proxy *keyboards, *pointers, *keyboard, *pointer;
static uint32_t width, height;

static struct xkb_context *xkb;
static struct xkb_keymap *layout; // "us"
static struct xkb_state *state;
static bool layout_sent;

static void fail(const char *what) {
	fprintf(stderr, "wlinput: %s\n", what);
	exit(1);
}

static uint32_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static void pause_ms(int ms) {
	wl_display_flush(display);
	const struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000};
	nanosleep(&t, NULL);
}

static void on_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
	(void)data;
	(void)version;
	if (!strcmp(interface, wl_seat_interface.name) && !seat)
		seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	else if (!strcmp(interface, keyboards_interface.name))
		keyboards = wl_registry_bind(registry, name, &keyboards_interface, 1);
	else if (!strcmp(interface, pointers_interface.name))
		pointers = wl_registry_bind(registry, name, &pointers_interface, 1);
}

static void on_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
	(void)data;
	(void)registry;
	(void)name;
}

static const struct wl_registry_listener registry_listener = {on_global, on_global_remove};


/* ==== the keyboard ==== */

static void send_keymap(const char *text) {
	const size_t size = strlen(text) + 1;
	const int fd	  = memfd_create("wlinput-keymap", MFD_CLOEXEC);
	if (fd < 0 || write(fd, text, size) != (ssize_t)size)
		fail("no memory for a keymap");
	wl_proxy_marshal_flags(keyboard, KEYBOARD_KEYMAP, NULL, 1, 0, (uint32_t)WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)size);
	wl_display_roundtrip(display);
	close(fd);
}

static void need_keyboard(void) {
	if (!keyboard) {
		if (!keyboards)
			fail("the compositor has no virtual keyboards (zwp_virtual_keyboard_manager_v1)");
		keyboard	= wl_proxy_marshal_flags(keyboards, 0, &keyboard_interface, 1, 0, seat, NULL);
		layout_sent = false;
	}
	if (!layout_sent) {
		char *text = xkb_keymap_get_as_string(layout, XKB_KEYMAP_FORMAT_TEXT_V1);
		send_keymap(text);
		free(text);
		layout_sent = true;
		pause_ms(SETTLE_MS);
	}
}

// a key of the layout down or up, and the modifiers as the layout has them after it
static void send_key(xkb_keycode_t key, bool down) {
	wl_proxy_marshal_flags(keyboard, KEYBOARD_KEY, NULL, 1, 0, now_ms(), (uint32_t)(key - 8), (uint32_t)down);
	xkb_state_update_key(state, key, down ? XKB_KEY_DOWN : XKB_KEY_UP);
	wl_proxy_marshal_flags(keyboard, KEYBOARD_MODIFIERS, NULL, 1, 0, (uint32_t)xkb_state_serialize_mods(state, XKB_STATE_MODS_DEPRESSED),
			(uint32_t)xkb_state_serialize_mods(state, XKB_STATE_MODS_LATCHED),
			(uint32_t)xkb_state_serialize_mods(state, XKB_STATE_MODS_LOCKED),
			(uint32_t)xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_EFFECTIVE));
	pause_ms(STEP_MS);
}

// the key of the layout that gives sym, and whether with Shift; false if it has none
static bool find_key(xkb_keysym_t sym, xkb_keycode_t *key, bool *shift) {
	const xkb_keycode_t min = xkb_keymap_min_keycode(layout), max = xkb_keymap_max_keycode(layout);
	for (xkb_level_index_t level = 0; level < 2; level++)
		for (xkb_keycode_t k = min; k <= max; k++) {
			const xkb_keysym_t *syms;
			if (level < xkb_keymap_num_levels_for_key(layout, k, 0) && xkb_keymap_key_get_syms_by_level(layout, k, 0, level, &syms) == 1 &&
					syms[0] == sym) {
				*key   = k;
				*shift = level == 1;
				return true;
			}
		}
	return false;
}

static xkb_keycode_t modifier_key(xkb_keysym_t sym) {
	xkb_keycode_t key;
	bool shift;
	if (!find_key(sym, &key, &shift))
		fail("the layout has no such modifier");
	return key;
}

// "ctrl+shift+f": the names of xdotool (X key symbols; ctrl, shift, alt, super)
static void do_key(const char *keys) {
	need_keyboard();
	char *copy = strdup(keys), *save = NULL;
	xkb_keycode_t held[8];
	int n_held		 = 0;
	bool shift		 = false;
	const char *name = NULL;
	for (char *t = strtok_r(copy, "+", &save); t; t = strtok_r(NULL, "+", &save)) {
		if (name) {
			// the one before was a modifier
			xkb_keysym_t mod = XKB_KEY_NoSymbol;
			if (!strcasecmp(name, "ctrl") || !strcasecmp(name, "control"))
				mod = XKB_KEY_Control_L;
			else if (!strcasecmp(name, "shift")) {
				mod	  = XKB_KEY_Shift_L;
				shift = true;
			} else if (!strcasecmp(name, "alt"))
				mod = XKB_KEY_Alt_L;
			else if (!strcasecmp(name, "super") || !strcasecmp(name, "logo"))
				mod = XKB_KEY_Super_L;
			else
				fail("unknown modifier (ctrl, shift, alt, super)");
			if (n_held < 8)
				held[n_held++] = modifier_key(mod);
		}
		name = t;
	}
	if (!name)
		fail("key: no key");
	xkb_keysym_t sym = xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS);
	if (sym == XKB_KEY_NoSymbol)
		sym = xkb_keysym_from_name(name, XKB_KEYSYM_CASE_INSENSITIVE);
	xkb_keycode_t key;
	bool level2;
	if (sym == XKB_KEY_NoSymbol || !find_key(sym, &key, &level2)) {
		fprintf(stderr, "wlinput: no key \"%s\" in the layout\n", name);
		exit(1);
	}
	// "question" is Shift and "/" on the keyboard too
	if (level2 && !shift && n_held < 8)
		held[n_held++] = modifier_key(XKB_KEY_Shift_L);
	for (int i = 0; i < n_held; i++)
		send_key(held[i], true);
	send_key(key, true);
	send_key(key, false);
	for (int i = n_held; i-- > 0;)
		send_key(held[i], false);
	free(copy);
}

// text: what the layout has keys for through them, the rest through a keymap of its own (a key
// for each character, as wtype makes one), after which the layout comes back
static void do_type(const char *text) {
	need_keyboard();
	// the code points
	uint32_t *cps = calloc(strlen(text) + 1, sizeof *cps);
	size_t n	  = 0;
	for (const unsigned char *p = (const unsigned char *)text; *p;) {
		uint32_t cp;
		int len;
		if (*p < 0x80) {
			cp	= *p;
			len = 1;
		} else if ((*p & 0xe0) == 0xc0) {
			cp	= *p & 0x1f;
			len = 2;
		} else if ((*p & 0xf0) == 0xe0) {
			cp	= *p & 0x0f;
			len = 3;
		} else {
			cp	= *p & 0x07;
			len = 4;
		}
		for (int i = 1; i < len && p[i]; i++)
			cp = cp << 6 | (p[i] & 0x3f);
		p += len;
		cps[n++] = cp;
	}
	for (size_t i = 0; i < n;) {
		xkb_keycode_t key;
		bool shift;
		const xkb_keysym_t sym = cps[i] == '\n' ? XKB_KEY_Return : cps[i] == '\t' ? XKB_KEY_Tab : xkb_utf32_to_keysym(cps[i]);
		if (find_key(sym, &key, &shift)) {
			const xkb_keycode_t sk = modifier_key(XKB_KEY_Shift_L);
			if (shift)
				send_key(sk, true);
			send_key(key, true);
			send_key(key, false);
			if (shift)
				send_key(sk, false);
			i++;
			continue;
		}
		// a run the layout cannot type: a keymap with a key for each of its characters
		size_t end = i;
		while (end < n && end - i < 200) {
			const xkb_keysym_t s = xkb_utf32_to_keysym(cps[end]);
			if (cps[end] == '\n' || cps[end] == '\t' || find_key(s, &key, &shift))
				break;
			end++;
		}
		char *map	= NULL;
		size_t size = 0;
		FILE *f		= open_memstream(&map, &size);
		fprintf(f, "xkb_keymap {\nxkb_keycodes \"(unnamed)\" {\nminimum = 8;\nmaximum = %zu;\n", end - i + 8);
		for (size_t k = 0; k < end - i; k++)
			fprintf(f, "<K%zu> = %zu;\n", k + 1, k + 9);
		fprintf(f, "};\nxkb_types \"(unnamed)\" { include \"complete\" };\nxkb_compatibility \"(unnamed)\" { include \"complete\" };\n"
				   "xkb_symbols \"(unnamed)\" {\n");
		for (size_t k = 0; k < end - i; k++)
			fprintf(f, "key <K%zu> {[U%04X]};\n", k + 1, cps[i + k]);
		fprintf(f, "};\n};\n");
		fclose(f);
		send_keymap(map);
		free(map);
		pause_ms(SETTLE_MS);
		for (size_t k = 0; k < end - i; k++) {
			wl_proxy_marshal_flags(keyboard, KEYBOARD_KEY, NULL, 1, 0, now_ms(), (uint32_t)(k + 1), 1u);
			pause_ms(STEP_MS);
			wl_proxy_marshal_flags(keyboard, KEYBOARD_KEY, NULL, 1, 0, now_ms(), (uint32_t)(k + 1), 0u);
			pause_ms(STEP_MS);
		}
		layout_sent = false;
		need_keyboard();
		i = end;
	}
	free(cps);
}


/* ==== the pointer ==== */

static void need_pointer(void) {
	if (pointer)
		return;
	if (!pointers)
		fail("the compositor has no virtual pointers (zwlr_virtual_pointer_manager_v1)");
	pointer = wl_proxy_marshal_flags(pointers, 0, &pointer_interface, 1, 0, seat, NULL);
	wl_display_roundtrip(display);
	pause_ms(SETTLE_MS);
}

static void do_move(uint32_t x, uint32_t y) {
	need_pointer();
	wl_proxy_marshal_flags(pointer, POINTER_MOTION_ABSOLUTE, NULL, 1, 0, now_ms(), x, y, width, height);
	wl_proxy_marshal_flags(pointer, POINTER_FRAME, NULL, 1, 0);
	pause_ms(STEP_MS);
}

static void do_button(int button, bool down) {
	need_pointer();
	wl_proxy_marshal_flags(pointer, POINTER_BUTTON, NULL, 1, 0, now_ms(), (uint32_t)(button == 3 ? BTN_RIGHT : BTN_LEFT), (uint32_t)down);
	wl_proxy_marshal_flags(pointer, POINTER_FRAME, NULL, 1, 0);
	pause_ms(STEP_MS);
}


int main(int argc, char **argv) {
	if (argc < 3 || sscanf(argv[1], "%ux%u", &width, &height) != 2) {
		fprintf(stderr,
				"usage: wlinput <width>x<height> \"key ctrl+n\" \"type text\" \"move x y\" \"down [1|3]\" \"up [1|3]\" \"sleep ms\"\n");
		return 2;
	}
	display = wl_display_connect(NULL);
	if (!display)
		fail("no Wayland display");
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!seat)
		fail("the compositor has no seat");
	xkb	   = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	layout = xkb ? xkb_keymap_new_from_names(xkb, &(struct xkb_rule_names){.layout = "us"}, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
	state  = layout ? xkb_state_new(layout) : NULL;
	if (!state)
		fail("no \"us\" keyboard layout (xkeyboard-config)");

	for (int i = 2; i < argc; i++) {
		const char *cmd = argv[i], *arg = strchr(cmd, ' ');
		const size_t verb = arg ? (size_t)(arg - cmd) : strlen(cmd);
		arg				  = arg ? arg + 1 : "";
		unsigned x = 0, y = 0;
		if (verb == 3 && !strncmp(cmd, "key", 3))
			do_key(arg);
		else if (verb == 4 && !strncmp(cmd, "type", 4))
			do_type(arg);
		else if (verb == 4 && !strncmp(cmd, "move", 4) && sscanf(arg, "%u %u", &x, &y) == 2)
			do_move(x, y);
		else if (verb == 4 && !strncmp(cmd, "down", 4))
			do_button(atoi(arg), true);
		else if (verb == 2 && !strncmp(cmd, "up", 2))
			do_button(atoi(arg), false);
		else if (verb == 5 && !strncmp(cmd, "sleep", 5))
			pause_ms(atoi(arg));
		else {
			fprintf(stderr, "wlinput: unknown command: %s\n", cmd);
			return 2;
		}
	}
	// the last events reach the client before the devices go
	wl_display_roundtrip(display);
	pause_ms(60);
	if (keyboard)
		wl_proxy_marshal_flags(keyboard, KEYBOARD_DESTROY, NULL, 1, WL_MARSHAL_FLAG_DESTROY);
	if (pointer)
		wl_proxy_marshal_flags(pointer, POINTER_DESTROY, NULL, 1, WL_MARSHAL_FLAG_DESTROY);
	wl_display_roundtrip(display);
	wl_display_disconnect(display);
	return 0;
}
