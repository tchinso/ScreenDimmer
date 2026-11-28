#ifndef DISPLAY_ROTATION_H
#define DISPLAY_ROTATION_H

#include <windows.h>

/* Negative turns are counterclockwise. Positive turns are clockwise. */
BOOL display_rotation_apply(HMONITOR monitor, int quarter_turns, LONG *error);
BOOL display_rotation_restore(HMONITOR monitor, LONG *error);
void display_rotation_restore_all(void);

#endif
