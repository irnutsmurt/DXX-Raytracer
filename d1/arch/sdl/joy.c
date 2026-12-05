/*
 *
 * SDL joystick support
 *
 * On Windows, XInput gamepads (Xbox controllers and everything that emulates
 * one) are read directly through XInput and exposed as one virtual "PAD"
 * device that always occupies the first axes/buttons. That way the default
 * bindings work without mapping anything, both triggers are separate axes and
 * usable as fire buttons, and controllers can be plugged in at any time.
 * SDL 1.2 only sees these pads through winmm (triggers merged into one axis,
 * no hotplug), so those duplicate winmm devices are skipped.
 *
 */

#include <string.h>   // for memset
#include <stdlib.h>
#include <math.h>

#include "joy.h"
#include "timer.h"
#include "console.h"
#include "event.h"
#include "text.h"
#include "u_mem.h"
#include "playsave.h"
#include "logger.h"
#include "window.h"
#include "kconfig.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#include <xinput.h>
#endif

extern char *joybutton_text[]; //from kconfig.c
extern char *joyaxis_text[]; //from kconfig.c
extern struct window *Game_wind; //from game.c
extern void key_handler(SDL_KeyboardEvent *kevent); //from key.c

int num_joysticks = 0;
int joy_num_axes = 0;

/* This struct is a "virtual" joystick, which includes all the axes
 * and buttons of every joystick found.
 */
static struct joyinfo {
	int n_axes;
	int n_buttons;
	int axis_value[JOY_MAX_AXES];
	ubyte button_state[JOY_MAX_BUTTONS];
	ubyte button_last_state[JOY_MAX_BUTTONS]; // for HAT movement only
} Joystick;

typedef struct d_event_joystickbutton
{
	event_type type;
	int button;
} d_event_joystickbutton;

typedef struct d_event_joystick_moved
{
	event_type	type;	// EVENT_JOYSTICK_MOVED
	int		axis;
	int 		value;
} d_event_joystick_moved;

/* This struct is an array, with one entry for each physical joystick
 * opened through SDL.
 */
static struct {
	SDL_Joystick *handle;
	int n_axes;
	int n_buttons;
	int n_hats;
	int hat_map[MAX_HATS_PER_JOYSTICK];  //Note: Descent expects hats to be buttons, so these are indices into Joystick.buttons
	int axis_map[MAX_AXES_PER_JOYSTICK];
	int button_map[MAX_BUTTONS_PER_JOYSTICK];
} SDL_Joysticks[MAX_JOYSTICKS];

// SDL device index -> SDL_Joysticks slot (-1 if not opened). Devices can be skipped, so these differ.
#define MAX_SDL_DEVICES 32
static int sdl_device_slot[MAX_SDL_DEVICES];

static int joy_get_slot(int which)
{
	if (which < 0 || which >= MAX_SDL_DEVICES)
		return -1;
	return sdl_device_slot[which];
}

static void joy_send_button(int button, int down)
{
	d_event_joystickbutton event;

	Joystick.button_state[button] = down;
	event.type = down ? EVENT_JOYSTICK_BUTTON_DOWN : EVENT_JOYSTICK_BUTTON_UP;
	event.button = button;
	event_send((d_event *)&event);
}

static int joy_send_axis(int axis, int value)
{
	d_event_joystick_moved event;

	if (Joystick.axis_value[axis] == value)
		return 0;

	event.type = EVENT_JOYSTICK_MOVED;
	event.axis = axis;
	event.value = Joystick.axis_value[axis] = value;
	event_send((d_event *)&event);
	return 1;
}

void joy_button_handler(SDL_JoyButtonEvent *jbe)
{
	int slot = joy_get_slot(jbe->which);

	if (slot < 0 || jbe->button >= SDL_Joysticks[slot].n_buttons)
		return;

	joy_send_button(SDL_Joysticks[slot].button_map[jbe->button], jbe->state == SDL_PRESSED);
}

void joy_hat_handler(SDL_JoyHatEvent *jhe)
{
	int slot = joy_get_slot(jhe->which);
	int hat;
	int hbi;
	d_event_joystickbutton event;

	if (slot < 0 || jhe->hat >= SDL_Joysticks[slot].n_hats)
		return;

	hat = SDL_Joysticks[slot].hat_map[jhe->hat];

	//Save last state of the hat-button
	Joystick.button_last_state[hat  ] = Joystick.button_state[hat  ];
	Joystick.button_last_state[hat+1] = Joystick.button_state[hat+1];
	Joystick.button_last_state[hat+2] = Joystick.button_state[hat+2];
	Joystick.button_last_state[hat+3] = Joystick.button_state[hat+3];

	//get current state of the hat-button
	Joystick.button_state[hat  ] = ((jhe->value & SDL_HAT_UP)>0);
	Joystick.button_state[hat+1] = ((jhe->value & SDL_HAT_RIGHT)>0);
	Joystick.button_state[hat+2] = ((jhe->value & SDL_HAT_DOWN)>0);
	Joystick.button_state[hat+3] = ((jhe->value & SDL_HAT_LEFT)>0);

	//determine if a hat-button up or down event based on state and last_state
	for(hbi=0;hbi<4;hbi++)
	{
		if( !Joystick.button_last_state[hat+hbi] && Joystick.button_state[hat+hbi]) //last_state up, current state down
		{
			event.type = EVENT_JOYSTICK_BUTTON_DOWN;
			event.button = hat+hbi;
			event_send((d_event *)&event);
		}
		else if(Joystick.button_last_state[hat+hbi] && !Joystick.button_state[hat+hbi])  //last_state down, current state up
		{
			event.type = EVENT_JOYSTICK_BUTTON_UP;
			event.button = hat+hbi;
			event_send((d_event *)&event);
		}
	}
}

int joy_axis_handler(SDL_JoyAxisEvent *jae)
{
	int slot = joy_get_slot(jae->which);

	if (slot < 0 || jae->axis >= SDL_Joysticks[slot].n_axes)
		return 0;

	// inaccurate stick is inaccurate. SDL might send SDL_JoyAxisEvent even if the value is the same as before.
	return joy_send_axis(SDL_Joysticks[slot].axis_map[jae->axis], jae->value/256);
}


/* ----------------------------------------------- */
/* XInput gamepad                                  */
/* ----------------------------------------------- */

#ifdef _WIN32

enum {
	PAD_AXIS_LX, PAD_AXIS_LY, PAD_AXIS_RX, PAD_AXIS_RY, PAD_AXIS_LT, PAD_AXIS_RT,
	PAD_NUM_AXES
};

// Order matters: DefaultKeySettings[1] in kconfig.c refers to these indices.
enum {
	PAD_BTN_A, PAD_BTN_B, PAD_BTN_X, PAD_BTN_Y, PAD_BTN_LB, PAD_BTN_RB, PAD_BTN_BACK, PAD_BTN_START,
	PAD_BTN_LS, PAD_BTN_RS, PAD_BTN_LT, PAD_BTN_RT, PAD_BTN_DUP, PAD_BTN_DRIGHT, PAD_BTN_DDOWN, PAD_BTN_DLEFT,
	PAD_NUM_BUTTONS
};

static const char *const pad_axis_names[PAD_NUM_AXES] = { "LS X", "LS Y", "RS X", "RS Y", "LT", "RT" };
static const char *const pad_button_names[PAD_NUM_BUTTONS] = {
	"A", "B", "X", "Y", "LB", "RB", "BACK", "START",
	"LS", "RS", "LT", "RT", "DPAD U", "DPAD R", "DPAD D", "DPAD L"
};
static const WORD pad_button_masks[PAD_NUM_BUTTONS] = {
	XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
	XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_START,
	XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB, 0, 0,
	XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_RIGHT, XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_LEFT
};

#define PAD_TRIGGER_DEADZONE   XINPUT_GAMEPAD_TRIGGER_THRESHOLD
#define PAD_TRIGGER_PRESSED    40
#define PAD_NAV_STICK_THRESHOLD 80   // in -128..127 units, for menu navigation with the stick

typedef DWORD (WINAPI *XInputGetState_t)(DWORD dwUserIndex, XINPUT_STATE *pState);

static HMODULE xinput_dll = NULL;
static XInputGetState_t pXInputGetState = NULL;

static struct {
	int enabled;          // XInput available; the PAD axes/buttons are registered
	int axis_base, button_base;
	int connected[XUSER_MAX_COUNT];
	fix64 next_probe[XUSER_MAX_COUNT];  // probing empty slots is slow, so only do it once a second
	int axis[PAD_NUM_AXES];
	ubyte button[PAD_NUM_BUTTONS];
} Pad;

// Menu navigation: gamepad buttons are translated into the keys the menus already understand.
enum { NAV_UP, NAV_DOWN, NAV_LEFT, NAV_RIGHT, NAV_A, NAV_B, NAV_START, NAV_NUM_SOURCES };
static struct {
	ubyte held;
	int sent_sym;          // key currently held down on behalf of this source, 0 if none
	fix64 next_repeat;
} Nav[NAV_NUM_SOURCES];

static void pad_load_xinput()
{
	static const char *const dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
	int i;

	for (i = 0; i < sizeof(dlls)/sizeof(dlls[0]) && !xinput_dll; i++)
		xinput_dll = LoadLibraryA(dlls[i]);

	if (!xinput_dll)
	{
		RT_LOG(RT_LOGSERVERITY_MEDIUM, "xinput: no XInput DLL found, gamepads only through winmm\n");
		return;
	}

	pXInputGetState = (XInputGetState_t)GetProcAddress(xinput_dll, "XInputGetState");
	if (!pXInputGetState)
	{
		FreeLibrary(xinput_dll);
		xinput_dll = NULL;
	}
}

/* Applies a radial deadzone to a stick and scales it to -127..127.
 * Y is flipped so that up is negative, like every other joystick.
 */
static void pad_stick(SHORT sx, SHORT sy, int deadzone, int *out_x, int *out_y)
{
	float x = sx, y = -(float)sy;
	float mag = sqrtf(x*x + y*y);
	float scale;

	if (mag <= deadzone)
	{
		*out_x = *out_y = 0;
		return;
	}

	scale = (mag - deadzone) / (32767.0f - deadzone);
	if (scale > 1.0f)
		scale = 1.0f;
	scale = scale * 127.0f / mag;

	*out_x = (int)(x * scale);
	*out_y = (int)(y * scale);
	if (*out_x > 127) *out_x = 127;
	if (*out_x < -127) *out_x = -127;
	if (*out_y > 127) *out_y = 127;
	if (*out_y < -127) *out_y = -127;
}

static int pad_trigger(BYTE t)
{
	if (t <= PAD_TRIGGER_DEADZONE)
		return 0;
	return ((t - PAD_TRIGGER_DEADZONE) * 127) / (255 - PAD_TRIGGER_DEADZONE);
}

/* Reads all connected XInput pads and merges them into one: buttons are or'ed,
 * for axes the strongest deflection wins. Single player only needs one pad and
 * this way it doesn't matter which slot Windows assigned.
 */
static void pad_read(int axis[PAD_NUM_AXES], ubyte button[PAD_NUM_BUTTONS])
{
	fix64 now = timer_query();
	DWORD user;
	int i;

	memset(axis, 0, sizeof(int) * PAD_NUM_AXES);
	memset(button, 0, PAD_NUM_BUTTONS);

	for (user = 0; user < XUSER_MAX_COUNT; user++)
	{
		XINPUT_STATE state;
		int a[PAD_NUM_AXES];

		if (!Pad.connected[user] && now < Pad.next_probe[user])
			continue;

		memset(&state, 0, sizeof(state));
		if (pXInputGetState(user, &state) != ERROR_SUCCESS)
		{
			if (Pad.connected[user])
				RT_LOGF(RT_LOGSERVERITY_MEDIUM, "xinput: gamepad %d disconnected\n", user + 1);
			Pad.connected[user] = 0;
			Pad.next_probe[user] = now + F1_0;
			continue;
		}
		if (!Pad.connected[user])
			RT_LOGF(RT_LOGSERVERITY_MEDIUM, "xinput: gamepad %d connected\n", user + 1);
		Pad.connected[user] = 1;

		pad_stick(state.Gamepad.sThumbLX, state.Gamepad.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, &a[PAD_AXIS_LX], &a[PAD_AXIS_LY]);
		pad_stick(state.Gamepad.sThumbRX, state.Gamepad.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE, &a[PAD_AXIS_RX], &a[PAD_AXIS_RY]);
		a[PAD_AXIS_LT] = pad_trigger(state.Gamepad.bLeftTrigger);
		a[PAD_AXIS_RT] = pad_trigger(state.Gamepad.bRightTrigger);

		for (i = 0; i < PAD_NUM_AXES; i++)
			if (abs(a[i]) > abs(axis[i]))
				axis[i] = a[i];

		for (i = 0; i < PAD_NUM_BUTTONS; i++)
			if (pad_button_masks[i] && (state.Gamepad.wButtons & pad_button_masks[i]))
				button[i] = 1;
		if (state.Gamepad.bLeftTrigger > PAD_TRIGGER_PRESSED)
			button[PAD_BTN_LT] = 1;
		if (state.Gamepad.bRightTrigger > PAD_TRIGGER_PRESSED)
			button[PAD_BTN_RT] = 1;
	}
}

static void nav_send_key(int sym, int down)
{
	SDL_KeyboardEvent ke;

	memset(&ke, 0, sizeof(ke));
	ke.type = down ? SDL_KEYDOWN : SDL_KEYUP;
	ke.state = down ? SDL_PRESSED : SDL_RELEASED;
	ke.keysym.sym = sym;
	key_handler(&ke);
}

/* Translates gamepad input to keys for menus: D-pad/left stick = arrows,
 * A = Enter, B = Escape, Start = Enter.
 * During gameplay nothing is translated, everything goes through the bindings.
 */
static void pad_navigate(int suppress)
{
	int in_game = Game_wind && window_get_front() == Game_wind;
	fix64 now = timer_query();
	ubyte held[NAV_NUM_SOURCES];
	int i;

	held[NAV_UP]    = Pad.button[PAD_BTN_DUP]    || Pad.axis[PAD_AXIS_LY] < -PAD_NAV_STICK_THRESHOLD;
	held[NAV_DOWN]  = Pad.button[PAD_BTN_DDOWN]  || Pad.axis[PAD_AXIS_LY] >  PAD_NAV_STICK_THRESHOLD;
	held[NAV_LEFT]  = Pad.button[PAD_BTN_DLEFT]  || Pad.axis[PAD_AXIS_LX] < -PAD_NAV_STICK_THRESHOLD;
	held[NAV_RIGHT] = Pad.button[PAD_BTN_DRIGHT] || Pad.axis[PAD_AXIS_LX] >  PAD_NAV_STICK_THRESHOLD;
	held[NAV_A]     = Pad.button[PAD_BTN_A];
	held[NAV_B]     = Pad.button[PAD_BTN_B];
	held[NAV_START] = Pad.button[PAD_BTN_START];

	for (i = 0; i < NAV_NUM_SOURCES; i++)
	{
		int is_direction = i <= NAV_RIGHT;

		if (held[i] && !Nav[i].held)
		{
			// The key is picked on press and released with the button, so a context change in between can't leave keys stuck.
			int sym = 0;

			if (suppress)
				sym = 0;
			else if (in_game)
				sym = 0; // Start opens the pause menu through its joystick event, see ReadControls()
			else switch (i)
			{
				case NAV_UP:    sym = SDLK_UP; break;
				case NAV_DOWN:  sym = SDLK_DOWN; break;
				case NAV_LEFT:  sym = SDLK_LEFT; break;
				case NAV_RIGHT: sym = SDLK_RIGHT; break;
				case NAV_A:     sym = SDLK_RETURN; break;
				case NAV_B:     sym = SDLK_ESCAPE; break;
				case NAV_START: sym = SDLK_RETURN; break;
			}

			Nav[i].sent_sym = sym;
			Nav[i].next_repeat = now + F1_0*2/5;
			if (sym)
				nav_send_key(sym, 1);
		}
		else if (held[i] && Nav[i].sent_sym && is_direction && now >= Nav[i].next_repeat)
		{
			nav_send_key(Nav[i].sent_sym, 0);
			nav_send_key(Nav[i].sent_sym, 1);
			Nav[i].next_repeat = now + F1_0/10;
		}
		else if (!held[i] && Nav[i].held && Nav[i].sent_sym)
		{
			nav_send_key(Nav[i].sent_sym, 0);
			Nav[i].sent_sym = 0;
		}

		Nav[i].held = held[i];
	}
}

static int pad_poll()
{
	int axis[PAD_NUM_AXES];
	ubyte button[PAD_NUM_BUTTONS];
	// While a binding is being changed, the pad input must only reach the binding, not navigate the menu.
	int suppress_nav = kconfig_is_changing();
	int active = 0;
	int i;

	if (!Pad.enabled)
		return 0;

	pad_read(axis, button);

	for (i = 0; i < PAD_NUM_AXES; i++)
	{
		Pad.axis[i] = axis[i];
		active |= joy_send_axis(Pad.axis_base + i, axis[i]);
	}

	for (i = 0; i < PAD_NUM_BUTTONS; i++)
	{
		if (button[i] != Pad.button[i])
		{
			Pad.button[i] = button[i];
			// Start can open the pause menu from inside joy_send_button(); mark the press as seen first,
			// or the menu's own polling would take it as Enter and close right away.
			if (i == PAD_BTN_START && button[i])
				Nav[NAV_START].held = 1;
			joy_send_button(Pad.button_base + i, button[i]);
			active = 1;
		}
	}

	pad_navigate(suppress_nav);
	return active;
}

static void pad_init()
{
	int i;

	memset(&Pad, 0, sizeof(Pad));
	memset(Nav, 0, sizeof(Nav));

	pad_load_xinput();
	if (!pXInputGetState)
		return;

	// Always register the pad, even if none is connected yet, so bindings stay valid and hotplug works.
	Pad.enabled = 1;
	Pad.axis_base = Joystick.n_axes;
	Pad.button_base = Joystick.n_buttons;

	for (i = 0; i < PAD_NUM_AXES; i++)
		joyaxis_text[Joystick.n_axes++] = d_strdup((char *)pad_axis_names[i]);
	for (i = 0; i < PAD_NUM_BUTTONS; i++)
		joybutton_text[Joystick.n_buttons++] = d_strdup((char *)pad_button_names[i]);

	// Find out what's connected right away instead of on the first poll.
	{
		int axis[PAD_NUM_AXES];
		ubyte button[PAD_NUM_BUTTONS];
		pad_read(axis, button);
	}

	RT_LOG(RT_LOGSERVERITY_MEDIUM, "xinput: gamepad support enabled\n");
}

/* Collects the VID/PID of every XInput device. XInput devices have "IG_" in their raw input device path. */
#define MAX_XINPUT_IDS 16
static int xinput_ids[MAX_XINPUT_IDS][2];
static int num_xinput_ids;

static void pad_find_xinput_ids()
{
	UINT n = 0, i;
	RAWINPUTDEVICELIST *list;

	num_xinput_ids = 0;

	if (GetRawInputDeviceList(NULL, &n, sizeof(RAWINPUTDEVICELIST)) != 0 || n == 0)
		return;
	list = (RAWINPUTDEVICELIST *)malloc(sizeof(RAWINPUTDEVICELIST) * n);
	if (!list)
		return;
	n = GetRawInputDeviceList(list, &n, sizeof(RAWINPUTDEVICELIST));
	if (n == (UINT)-1)
		n = 0;

	for (i = 0; i < n && num_xinput_ids < MAX_XINPUT_IDS; i++)
	{
		RID_DEVICE_INFO info;
		char name[512];
		UINT size;

		if (list[i].dwType != RIM_TYPEHID)
			continue;

		size = sizeof(name);
		if (GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICENAME, name, &size) == (UINT)-1)
			continue;
		name[sizeof(name) - 1] = '\0';
		if (!strstr(name, "IG_") && !strstr(name, "ig_"))
			continue;

		memset(&info, 0, sizeof(info));
		info.cbSize = size = sizeof(info);
		if (GetRawInputDeviceInfoA(list[i].hDevice, RIDI_DEVICEINFO, &info, &size) == (UINT)-1)
			continue;

		xinput_ids[num_xinput_ids][0] = info.hid.dwVendorId;
		xinput_ids[num_xinput_ids][1] = info.hid.dwProductId;
		num_xinput_ids++;
	}

	free(list);
}

static int name_contains(const char *name, const char *what)
{
	size_t n = strlen(what);
	for (; *name; name++)
		if (_strnicmp(name, what, n) == 0)
			return 1;
	return 0;
}

/* Is SDL joystick 'index' an XInput pad we already read directly?
 * Mirrors the device enumeration of SDL 1.2's winmm driver to get at the VID/PID.
 */
static int pad_is_xinput_device(int index)
{
	UINT id, maxdevs = joyGetNumDevs();
	int sdl_index = 0;
	const char *name = SDL_JoystickName(index);

	if (!Pad.enabled)
		return 0;

	if (name && (name_contains(name, "xbox") || name_contains(name, "xinput")))
		return 1;

	for (id = JOYSTICKID1; id < maxdevs; id++)
	{
		JOYINFOEX info;
		JOYCAPSA caps;

		info.dwSize = sizeof(info);
		info.dwFlags = JOY_RETURNALL;
		if (joyGetPosEx(id, &info) != JOYERR_NOERROR)
			continue;
		if (joyGetDevCapsA(id, &caps, sizeof(caps)) != JOYERR_NOERROR)
			continue;

		if (sdl_index++ == index)
		{
			int i;
			for (i = 0; i < num_xinput_ids; i++)
				if (xinput_ids[i][0] == caps.wMid && xinput_ids[i][1] == caps.wPid)
					return 1;
			return 0;
		}
	}
	return 0;
}

#else

static void pad_init() {}
static int pad_poll() { return 0; }
static void pad_find_xinput_ids() {}
static int pad_is_xinput_device(int index) { return 0; }

#endif // _WIN32

int joy_have_gamepad()
{
#ifdef _WIN32
	return Pad.enabled;
#else
	return 0;
#endif
}

int joy_gamepad_start_button()
{
#ifdef _WIN32
	if (Pad.enabled)
		return Pad.button_base + PAD_BTN_START;
#endif
	return -1;
}

int joy_poll()
{
	return pad_poll();
}

/* ----------------------------------------------- */

void joy_init()
{
	int i,j,n;
	char temp[10];

	if (SDL_Init(SDL_INIT_JOYSTICK) < 0) {
		RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: initialisation failed: %s.", SDL_GetError());
		return;
	}

	memset(&Joystick,0,sizeof(Joystick));
	memset(joyaxis_text, 0, JOY_MAX_AXES * sizeof(char *));
	memset(joybutton_text, 0, JOY_MAX_BUTTONS * sizeof(char *));
	for (i = 0; i < MAX_SDL_DEVICES; i++)
		sdl_device_slot[i] = -1;

	// The gamepad goes first so the default bindings always point at it.
	pad_init();
	pad_find_xinput_ids();

	n = SDL_NumJoysticks();

	RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: found %d joysticks\n", n);
	for (i = 0; i < n && i < MAX_SDL_DEVICES && num_joysticks < MAX_JOYSTICKS; i++) {
		RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick %d: %s\n", i, SDL_JoystickName(i));

		if (pad_is_xinput_device(i)) {
			RT_LOG(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: is an XInput gamepad, using XInput instead\n");
			continue;
		}

		SDL_Joysticks[num_joysticks].handle = SDL_JoystickOpen(i);
		if (SDL_Joysticks[num_joysticks].handle) {
			int label = num_joysticks + 1;

			SDL_Joysticks[num_joysticks].n_axes
				= SDL_JoystickNumAxes(SDL_Joysticks[num_joysticks].handle);
			if(SDL_Joysticks[num_joysticks].n_axes > MAX_AXES_PER_JOYSTICK)
			{
				RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: found %d axes, only %d supported.\n", SDL_Joysticks[num_joysticks].n_axes, MAX_AXES_PER_JOYSTICK);
				SDL_Joysticks[num_joysticks].n_axes = MAX_AXES_PER_JOYSTICK;
			}

			SDL_Joysticks[num_joysticks].n_buttons
				= SDL_JoystickNumButtons(SDL_Joysticks[num_joysticks].handle);
			if(SDL_Joysticks[num_joysticks].n_buttons > MAX_BUTTONS_PER_JOYSTICK)
			{
				RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: found %d buttons, only %d supported.\n", SDL_Joysticks[num_joysticks].n_buttons, MAX_BUTTONS_PER_JOYSTICK);
				SDL_Joysticks[num_joysticks].n_buttons = MAX_BUTTONS_PER_JOYSTICK;
			}

			SDL_Joysticks[num_joysticks].n_hats
				= SDL_JoystickNumHats(SDL_Joysticks[num_joysticks].handle);
			if(SDL_Joysticks[num_joysticks].n_hats > MAX_HATS_PER_JOYSTICK)
			{
				RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: found %d hats, only %d supported.\n", SDL_Joysticks[num_joysticks].n_hats, MAX_HATS_PER_JOYSTICK);
				SDL_Joysticks[num_joysticks].n_hats = MAX_HATS_PER_JOYSTICK;
			}

			RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: %d axes\n", SDL_Joysticks[num_joysticks].n_axes);
			RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: %d buttons\n", SDL_Joysticks[num_joysticks].n_buttons);
			RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: %d hats\n", SDL_Joysticks[num_joysticks].n_hats);

			for (j=0; j < SDL_Joysticks[num_joysticks].n_axes; j++)
			{
				sprintf(temp, "J%d A%d", label, j + 1);
				joyaxis_text[Joystick.n_axes] = d_strdup(temp);
				SDL_Joysticks[num_joysticks].axis_map[j] = Joystick.n_axes++;
			}
			for (j=0; j < SDL_Joysticks[num_joysticks].n_buttons; j++)
			{
				sprintf(temp, "J%d B%d", label, j + 1);
				joybutton_text[Joystick.n_buttons] = d_strdup(temp);
				SDL_Joysticks[num_joysticks].button_map[j] = Joystick.n_buttons++;
			}
			for (j=0; j < SDL_Joysticks[num_joysticks].n_hats; j++)
			{
				SDL_Joysticks[num_joysticks].hat_map[j] = Joystick.n_buttons;
				//a hat counts as four buttons
				sprintf(temp, "J%d H%d%c", label, j + 1, 0202);
				joybutton_text[Joystick.n_buttons++] = d_strdup(temp);
				sprintf(temp, "J%d H%d%c", label, j + 1, 0177);
				joybutton_text[Joystick.n_buttons++] = d_strdup(temp);
				sprintf(temp, "J%d H%d%c", label, j + 1, 0200);
				joybutton_text[Joystick.n_buttons++] = d_strdup(temp);
				sprintf(temp, "J%d H%d%c", label, j + 1, 0201);
				joybutton_text[Joystick.n_buttons++] = d_strdup(temp);
			}

			sdl_device_slot[i] = num_joysticks;
			num_joysticks++;
		}
		else
			RT_LOG(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: initialization failed!\n");

		RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: %d axes (total)\n", Joystick.n_axes);
		RT_LOGF(RT_LOGSERVERITY_MEDIUM, "sdl-joystick: %d buttons (total)\n", Joystick.n_buttons);
	}

	joy_num_axes = Joystick.n_axes;
}

void joy_close()
{
	int i;

	for (i = 0; i < num_joysticks; i++)
		SDL_JoystickClose(SDL_Joysticks[i].handle);
	num_joysticks = 0;

	while (Joystick.n_axes--)
		d_free(joyaxis_text[Joystick.n_axes]);
	while (Joystick.n_buttons--)
		d_free(joybutton_text[Joystick.n_buttons]);

#ifdef _WIN32
	Pad.enabled = 0;
	pXInputGetState = NULL;
	if (xinput_dll)
		FreeLibrary(xinput_dll);
	xinput_dll = NULL;
#endif
}

void event_joystick_get_axis(d_event *event, int *axis, int *value)
{
	Assert(event->type == EVENT_JOYSTICK_MOVED);

	*axis  = ((d_event_joystick_moved *)event)->axis;
	*value = ((d_event_joystick_moved *)event)->value;
}

void joy_flush()
{
	int i;

	for (i = 0; i < Joystick.n_buttons; i++)
		Joystick.button_state[i] = SDL_RELEASED;

	// Controls get cleared on flush; make the next poll resend the gamepad axes so a held stick keeps working.
	// Held buttons are not resent: they have to be pressed again.
	for (i = 0; i < Joystick.n_axes; i++)
		Joystick.axis_value[i] = 0x7fff;
}

int event_joystick_get_button(d_event *event)
{
	Assert((event->type == EVENT_JOYSTICK_BUTTON_DOWN) || (event->type == EVENT_JOYSTICK_BUTTON_UP));
	return ((d_event_joystickbutton *)event)->button;
}
