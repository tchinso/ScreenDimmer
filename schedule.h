#ifndef SCHEDULE_H
#define SCHEDULE_H

#include <windows.h>

#define MAX_RULES 128
#define SCHEDULE_ALL_DAYS 127u

typedef struct {
    int start_minutes;
    int end_minutes;
    int value;
    unsigned int days;
} ScheduleRule;

int schedule_load(const wchar_t *path, ScheduleRule rules[MAX_RULES], BOOL *using_built_in);
BOOL schedule_save(const wchar_t *path, const ScheduleRule *rules, int count);
int schedule_pick(const ScheduleRule *rules, int count, int weekday, int minutes);

#endif
