#pragma once
#include <stdint.h>
/* Save-state feasibility test (FGT_SAVETEST, see savetest.c). */
int      savetest_active(void);          /* random controls from here on */
uint16_t savetest_input(int player);
void     savetest_vblank(void);          /* at each frame boundary */
