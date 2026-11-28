#ifndef DISPLAY_MIRROR_H
#define DISPLAY_MIRROR_H

#include <windows.h>

typedef struct DisplayMirror DisplayMirror;

/* Open, update, and close the projection on the window's owning thread. */
DisplayMirror *display_mirror_open(HMONITOR monitor, BOOL horizontal, BOOL vertical);
BOOL display_mirror_set(DisplayMirror *mirror, BOOL horizontal, BOOL vertical);
BOOL display_mirror_active(const DisplayMirror *mirror);
void display_mirror_close(DisplayMirror *mirror);

#endif
