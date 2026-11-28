#ifndef SCHEDULE_EDITOR_H
#define SCHEDULE_EDITOR_H

#include "schedule.h"

BOOL edit_brightness_schedule(HWND parent, const wchar_t *path,
                              ScheduleRule rules[MAX_RULES], int *count);

#endif
