// SPDX-License-Identifier: MIT
#include "touch-gate.h"
#include <assert.h>

int main(void)
{
	struct touch_gate gate = { .state = WAIT_RELEASE };

	assert(touch_update(&gate, 0x11) == NO_EDGE);
	assert(touch_update(&gate, 0x00) == NO_EDGE);
	assert(touch_update(&gate, 0x02) == NO_EDGE);
	assert(touch_update(&gate, 0x00) == NO_EDGE);
	assert(touch_update(&gate, 0x00) == RELEASED);

	assert(touch_update(&gate, 0x11) == NO_EDGE);
	assert(touch_update(&gate, 0xff) == NO_EDGE);
	assert(touch_update(&gate, 0x11) == NO_EDGE);
	assert(touch_update(&gate, 0x11) == PRESSED);
	for (int i = 0; i < 20; ++i)
		assert(touch_update(&gate, 0x11) == NO_EDGE);

	assert(touch_update(&gate, 0x00) == NO_EDGE);
	assert(touch_update(&gate, 0x11) == NO_EDGE);
	assert(touch_update(&gate, 0x00) == NO_EDGE);
	assert(touch_update(&gate, 0x00) == RELEASED);
	assert(touch_update(&gate, 0x11) == NO_EDGE);
	assert(touch_update(&gate, 0x11) == PRESSED);
	return 0;
}
