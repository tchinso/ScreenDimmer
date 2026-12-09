#define WIN32_LEAN_AND_MEAN
#include "schedule.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static const char *const day_names[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };

enum {
    SUNDAY_TO_THURSDAY = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4),
    MONDAY_TO_FRIDAY = (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5),
    FRIDAY_AND_SATURDAY = (1u << 5) | (1u << 6),
    SATURDAY_AND_SUNDAY = (1u << 6) | (1u << 0)
};

static const ScheduleRule default_schedule[] = {
    { 6 * 60, 6 * 60 + 10, 60, SCHEDULE_ALL_DAYS },
    { 6 * 60 + 10, 6 * 60 + 20, 70, SCHEDULE_ALL_DAYS },
    { 6 * 60 + 20, 6 * 60 + 30, 80, SCHEDULE_ALL_DAYS },
    { 6 * 60 + 30, 17 * 60, 90, SCHEDULE_ALL_DAYS },
    { 17 * 60, 19 * 60, 70, SUNDAY_TO_THURSDAY },
    { 19 * 60, 21 * 60, 65, SUNDAY_TO_THURSDAY },
    { 21 * 60, 23 * 60, 60, SUNDAY_TO_THURSDAY },
    { 23 * 60, 23 * 60 + 59, 55, SUNDAY_TO_THURSDAY },
    { 0, 1 * 60, 50, MONDAY_TO_FRIDAY },
    { 1 * 60, 2 * 60, 45, MONDAY_TO_FRIDAY },
    { 2 * 60, 6 * 60, 40, MONDAY_TO_FRIDAY },
    { 17 * 60, 23 * 60 + 59, 80, FRIDAY_AND_SATURDAY },
    { 0, 2 * 60, 70, SATURDAY_AND_SUNDAY },
    { 2 * 60, 6 * 60, 55, SATURDAY_AND_SUNDAY }
};

static const char *skip_space(const char *text)
{
    while (isspace((unsigned char)*text)) text++;
    return text;
}

static BOOL parse_days(const char **text, unsigned int *days)
{
    const char *cursor = *text;

    *days = SCHEDULE_ALL_DAYS;
    if (*cursor != '[') return TRUE;

    *days = 0;
    do {
        unsigned int day;
        cursor = skip_space(cursor + 1);
        for (day = 0; day < ARRAYSIZE(day_names); day++) {
            if (_strnicmp(cursor, day_names[day], 3) == 0) break;
        }
        if (day == ARRAYSIZE(day_names)) return FALSE;
        *days |= 1u << day;
        cursor = skip_space(cursor + 3);
    } while (*cursor == ',');

    if (*cursor != ']') return FALSE;
    *text = cursor + 1;
    return TRUE;
}

static BOOL parse_number(const char **text, long *value)
{
    char *end;

    errno = 0;
    *value = strtol(*text, &end, 10);
    if (end == *text || errno == ERANGE) return FALSE;
    *text = skip_space(end);
    return TRUE;
}

static BOOL parse_time(const char **text, int *minutes)
{
    long hour, minute;

    if (!parse_number(text, &hour) || **text != ':') return FALSE;
    (*text)++;
    if (!parse_number(text, &minute) || hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        return FALSE;
    }
    *minutes = (int)(hour * 60 + minute);
    return TRUE;
}

static BOOL parse_rule(const char *text, ScheduleRule *rule)
{
    long value;
    BOOL has_day_prefix;

    if (strncmp(text, "\xEF\xBB\xBF", 3) == 0) text += 3;
    text = skip_space(text);
    has_day_prefix = *text == '[';
    if (!parse_days(&text, &rule->days) || !parse_time(&text, &rule->start_minutes) || *text != '-') {
        return FALSE;
    }
    text++;
    if (!parse_time(&text, &rule->end_minutes) || *text != '=') return FALSE;
    text++;
    if (!parse_number(&text, &value) ||
        (has_day_prefix && *text != '\0' && *text != '#' && *text != ';')) {
        return FALSE;
    }
    rule->value = value < 5 ? 5 : value > 100 ? 100 : (int)value;
    return TRUE;
}

int schedule_load(const wchar_t *path, ScheduleRule rules[MAX_RULES], BOOL *using_built_in)
{
    FILE *file = _wfopen(path, L"rb");
    int count = 0;

    if (using_built_in) *using_built_in = !file;
    if (!file) {
        memcpy(rules, default_schedule, sizeof(default_schedule));
        return (int)ARRAYSIZE(default_schedule);
    }

    while (count < MAX_RULES) {
        char line[256];
        size_t length = 0;
        BOOL valid = TRUE;
        int character;

        while ((character = fgetc(file)) != EOF && character != '\n') {
            if (character == '\0' || length == sizeof(line) - 1) {
                valid = FALSE;
            } else {
                line[length++] = (char)character;
            }
        }
        line[length] = '\0';
        if (valid && parse_rule(line, &rules[count])) count++;
        if (character == EOF) break;
    }

    fclose(file);
    return count;
}

int schedule_pick(const ScheduleRule *rules, int count, int weekday, int minutes)
{
    unsigned int today, yesterday;
    int i;

    if (weekday < 0 || weekday > 6 || minutes < 0 || minutes >= 24 * 60) return -1;
    today = 1u << weekday;
    yesterday = 1u << ((weekday + 6) % 7);
    for (i = 0; i < count; i++) {
        const ScheduleRule *rule = &rules[i];
        if (rule->start_minutes < rule->end_minutes) {
            if ((rule->days & today) && minutes >= rule->start_minutes &&
                (minutes < rule->end_minutes || (rule->end_minutes == 1439 && minutes == 1439))) {
                return rule->value;
            }
        } else if (((rule->days & today) && minutes >= rule->start_minutes) ||
                   ((rule->days & yesterday) && minutes < rule->end_minutes)) {
            return rule->value;
        }
    }
    return -1;
}

static DWORD write_rule(HANDLE file, const ScheduleRule *rule)
{
    char line[80];
    char *cursor = line;
    int size;
    DWORD written;

    if (rule->days != SCHEDULE_ALL_DAYS) {
        unsigned int day;
        *cursor++ = '[';
        for (day = 0; day < ARRAYSIZE(day_names); day++) {
            if (!(rule->days & (1u << day))) continue;
            if (cursor[-1] != '[') *cursor++ = ',';
            memcpy(cursor, day_names[day], 3);
            cursor += 3;
        }
        *cursor++ = ']';
        *cursor++ = ' ';
    }

    size = snprintf(cursor, sizeof(line) - (size_t)(cursor - line), "%02d:%02d-%02d:%02d = %d\r\n",
                    rule->start_minutes / 60, rule->start_minutes % 60,
                    rule->end_minutes / 60, rule->end_minutes % 60, rule->value);
    if (size < 0 || (size_t)size >= sizeof(line) - (size_t)(cursor - line)) return ERROR_INVALID_DATA;
    size += (int)(cursor - line);
    if (!WriteFile(file, line, (DWORD)size, &written, NULL)) return GetLastError();
    return written == (DWORD)size ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
}

BOOL schedule_save(const wchar_t *path, const ScheduleRule *rules, int count)
{
    enum { SUFFIX_CAPACITY = 64 };
    static LONG next_temp_file;
    const wchar_t *separator, *forward_slash;
    size_t directory_length;
    wchar_t *temp_path;
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD error = ERROR_SUCCESS;
    int i;

    if (!path || !*path || count < 0 || count > MAX_RULES || (count && !rules)) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    for (i = 0; i < count; i++) {
        const ScheduleRule *rule = &rules[i];
        if (rule->start_minutes < 0 || rule->start_minutes >= 24 * 60 ||
            rule->end_minutes < 0 || rule->end_minutes >= 24 * 60 ||
            rule->value < 5 || rule->value > 100 ||
            !rule->days || (rule->days & ~SCHEDULE_ALL_DAYS)) {
            SetLastError(ERROR_INVALID_DATA);
            return FALSE;
        }
    }

    separator = wcsrchr(path, L'\\');
    forward_slash = wcsrchr(path, L'/');
    if (forward_slash && (!separator || forward_slash > separator)) separator = forward_slash;
    directory_length = separator ? (size_t)(separator - path + 1) : (path[1] == L':' ? 2 : 0);
    if (directory_length >= 32768 - SUFFIX_CAPACITY) {
        SetLastError(ERROR_FILENAME_EXCED_RANGE);
        return FALSE;
    }
    temp_path = malloc((directory_length + SUFFIX_CAPACITY) * sizeof(*temp_path));
    if (!temp_path) {
        SetLastError(ERROR_OUTOFMEMORY);
        return FALSE;
    }
    memcpy(temp_path, path, directory_length * sizeof(*temp_path));

    for (i = 0; i < 16; i++) {
        _snwprintf(temp_path + directory_length, SUFFIX_CAPACITY,
                   L".ScreenDimmer-schedule-%08lX-%08lX.tmp", (unsigned long)GetCurrentProcessId(),
                   (unsigned long)InterlockedIncrement(&next_temp_file));
        file = CreateFileW(temp_path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE) break;
        error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) break;
    }

    if (file != INVALID_HANDLE_VALUE) {
        error = ERROR_SUCCESS;
        for (i = 0; i < count && error == ERROR_SUCCESS; i++) error = write_rule(file, &rules[i]);
        if (error == ERROR_SUCCESS && !FlushFileBuffers(file)) error = GetLastError();
        if (!CloseHandle(file) && error == ERROR_SUCCESS) error = GetLastError();
        if (error == ERROR_SUCCESS && !MoveFileExW(temp_path, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            error = GetLastError();
        }
        if (error != ERROR_SUCCESS) DeleteFileW(temp_path);
    }

    free(temp_path);
    if (error == ERROR_SUCCESS) return TRUE;
    SetLastError(error);
    return FALSE;
}
