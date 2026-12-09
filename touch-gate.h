// SPDX-License-Identifier: MIT
#ifndef FTE4800_TOUCH_GATE_H
#define FTE4800_TOUCH_GATE_H

#include <stdbool.h>
#include <stdint.h>

enum touch_state { WAIT_RELEASE, WAIT_PRESS, HELD };
enum touch_event { NO_EDGE, RELEASED, PRESSED };

struct touch_gate {
	enum touch_state state;
	unsigned int streak;
};

// Two valid polls are required for each transition. An unrecognized value
// breaks the streak; it must never arm the next capture as if it were release.
static inline enum touch_event touch_update(struct touch_gate *gate, uint8_t status)
{
	bool want_press = gate->state == WAIT_PRESS;
	if (status != (want_press ? 0x11 : 0x00)) {
		gate->streak = 0;
		return NO_EDGE;
	}
	if (++gate->streak < 2)
		return NO_EDGE;
	gate->streak = 0;
	gate->state = want_press ? HELD : WAIT_PRESS;
	return want_press ? PRESSED : RELEASED;
}

#endif
