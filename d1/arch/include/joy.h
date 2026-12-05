/*
 *
 * Header for joystick functions
 *
 */

#ifndef _JOY_H
#define _JOY_H

#include "pstypes.h"
#include "fix.h"
#include <SDL/SDL.h>

struct d_event;

#define MAX_JOYSTICKS				8
#define MAX_AXES_PER_JOYSTICK		128
#define MAX_BUTTONS_PER_JOYSTICK	128
#define MAX_HATS_PER_JOYSTICK		4
#define JOY_MAX_AXES				(MAX_AXES_PER_JOYSTICK * MAX_JOYSTICKS)
#define JOY_MAX_BUTTONS				(MAX_BUTTONS_PER_JOYSTICK * MAX_JOYSTICKS)

extern int joy_num_axes; // set to Joystick.n_axes. solve different?
extern void joy_init();
extern void joy_close();
extern void event_joystick_get_axis(struct d_event *event, int *axis, int *value);
extern void joy_flush();
extern int event_joystick_get_button(struct d_event *event);
extern void joy_button_handler(SDL_JoyButtonEvent *jbe);
extern void joy_hat_handler(SDL_JoyHatEvent *jhe);
extern int joy_axis_handler(SDL_JoyAxisEvent *jae);
extern int joy_poll(); // reads polled devices (XInput gamepads), returns nonzero if anything changed
extern int joy_have_gamepad(); // nonzero if the XInput gamepad occupies the first axes/buttons
// Buttons of the XInput gamepad. Order matters: DefaultKeySettings[1] in kconfig.c refers to these indices.
enum {
	PAD_BTN_A, PAD_BTN_B, PAD_BTN_X, PAD_BTN_Y, PAD_BTN_LB, PAD_BTN_RB, PAD_BTN_BACK, PAD_BTN_START,
	PAD_BTN_LS, PAD_BTN_RS, PAD_BTN_LT, PAD_BTN_RT, PAD_BTN_DUP, PAD_BTN_DRIGHT, PAD_BTN_DDOWN, PAD_BTN_DLEFT,
	PAD_NUM_BUTTONS
};
extern int joy_gamepad_button(int pad_button); // joystick button index of a PAD_BTN_*, -1 if there is no gamepad

#endif // _JOY_H
