#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "schedule_editor.h"

enum {
    RULE_LIST = 101, ADD_RULE, EDIT_RULE, DELETE_RULE, MOVE_UP, MOVE_DOWN,
    ALL_DAYS, DAY_FIRST, DAY_LAST = DAY_FIRST + 6,
    START_TIME, END_TIME, BRIGHTNESS
};

static const unsigned int weekdays[] = { 1, 2, 3, 4, 5, 6, 0 };
static const wchar_t weekday_letters[] = L"일월화수목금토";
static const wchar_t editor_title[] = L"자동 밝기 시간표";

typedef struct {
    DLGTEMPLATE dialog;
    WORD menu;
    WORD window_class;
    WCHAR title;
    WORD point_size;
    WCHAR typeface[14];
} DialogTemplate;

typedef struct {
    const wchar_t *path;
    ScheduleRule rules[MAX_RULES];
    int count;
} Editor;

typedef struct {
    ScheduleRule rule;
    BOOL adding;
} RuleEditor;

static INT_PTR show_dialog(HWND parent, short width, short height,
                           DLGPROC procedure, LPARAM data)
{
    _Alignas(DWORD) DialogTemplate definition = {
        .dialog = {
            .style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER | DS_SETFONT,
            .cx = width,
            .cy = height
        },
        .point_size = 9,
        .typeface = L"맑은 고딕"
    };

    return DialogBoxIndirectParamW(GetModuleHandleW(NULL), &definition.dialog,
                                  parent, procedure, data);
}

static HWND control(HWND dialog, DWORD extended_style, const wchar_t *class_name,
                    const wchar_t *text, DWORD style, int id, int x, int y, int w, int h)
{
    RECT bounds = { x, y, x + w, y + h };
    HWND child;

    MapDialogRect(dialog, &bounds);
    child = CreateWindowExW(extended_style, class_name, text, WS_CHILD | WS_VISIBLE | style,
                            bounds.left, bounds.top, bounds.right - bounds.left,
                            bounds.bottom - bounds.top, dialog, (HMENU)(INT_PTR)id,
                            GetModuleHandleW(NULL), NULL);
    if (child) SendMessageW(child, WM_SETFONT, SendMessageW(dialog, WM_GETFONT, 0, 0), FALSE);
    return child;
}

static void button(HWND dialog, int id, const wchar_t *text, int x, int y,
                   int width, DWORD style)
{
    control(dialog, 0, L"BUTTON", text, WS_TABSTOP | style, id, x, y, width, 16);
}

static void label(HWND dialog, const wchar_t *text, int x, int y, int width, int height)
{
    control(dialog, 0, L"STATIC", text, SS_LEFT, -1, x, y, width, height);
}

static unsigned int checked_days(HWND dialog)
{
    unsigned int days = 0;

    for (int i = 0; i < 7; ++i) {
        if (IsDlgButtonChecked(dialog, DAY_FIRST + i) == BST_CHECKED) {
            days |= 1u << weekdays[i];
        }
    }
    return days;
}

static BOOL make_time_picker(HWND dialog, int id, int x, int minutes)
{
    HWND picker = control(dialog, 0, DATETIMEPICK_CLASSW, L"", WS_TABSTOP | DTS_TIMEFORMAT,
                          id, x, 32, 68, 15);
    SYSTEMTIME time = { .wYear = 2000, .wMonth = 1, .wDay = 1,
                        .wHour = (WORD)(minutes / 60), .wMinute = (WORD)(minutes % 60) };

    return picker && SendMessageW(picker, DTM_SETFORMATW, 0, (LPARAM)L"HH:mm") &&
        SendMessageW(picker, DTM_SETSYSTEMTIME, GDT_VALID, (LPARAM)&time);
}

static BOOL create_rule_controls(HWND dialog, const RuleEditor *editor)
{
    const ScheduleRule *rule = &editor->rule;
    HWND edit, spinner;

    SetWindowTextW(dialog, editor->adding ? L"규칙 추가" : L"규칙 수정");
    button(dialog, ALL_DAYS, L"매일", 7, 8, 36, BS_AUTOCHECKBOX);
    for (int i = 0; i < 7; ++i) {
        wchar_t name[] = { weekday_letters[weekdays[i]], L'\0' };
        button(dialog, DAY_FIRST + i, name, 48 + i * 23, 8, 22, BS_AUTOCHECKBOX);
        CheckDlgButton(dialog, DAY_FIRST + i,
                       (rule->days & (1u << weekdays[i])) ? BST_CHECKED : BST_UNCHECKED);
    }
    CheckDlgButton(dialog, ALL_DAYS, rule->days == SCHEDULE_ALL_DAYS ? BST_CHECKED : BST_UNCHECKED);

    label(dialog, L"시작", 7, 35, 21, 12);
    label(dialog, L"종료", 110, 35, 21, 12);
    if (!make_time_picker(dialog, START_TIME, 31, rule->start_minutes) ||
        !make_time_picker(dialog, END_TIME, 134, rule->end_minutes)) return FALSE;

    label(dialog, L"밝기", 7, 59, 21, 12);
    edit = control(dialog, WS_EX_CLIENTEDGE, L"EDIT", L"", WS_TABSTOP | ES_NUMBER | ES_RIGHT,
                   BRIGHTNESS, 31, 55, 53, 16);
    spinner = control(dialog, 0, UPDOWN_CLASSW, L"", UDS_ALIGNRIGHT | UDS_ARROWKEYS |
                      UDS_SETBUDDYINT | UDS_NOTHOUSANDS, -1, 0, 0, 0, 0);
    if (!edit || !spinner) return FALSE;
    SendMessageW(edit, EM_SETLIMITTEXT, 3, 0);
    SendMessageW(spinner, UDM_SETBUDDY, (WPARAM)edit, 0);
    SendMessageW(spinner, UDM_SETRANGE32, 5, 100);
    SendMessageW(spinner, UDM_SETPOS32, 0, rule->value);
    label(dialog, L"%", 88, 59, 11, 12);

    label(dialog, L"종료가 시작보다 이르면 다음 날까지 적용됩니다.\n"
                  L"시작과 종료가 같으면 24시간 동안 적용됩니다.", 7, 79, 201, 22);
    button(dialog, IDOK, L"확인", 107, 108, 49, BS_DEFPUSHBUTTON);
    button(dialog, IDCANCEL, L"취소", 159, 108, 49, BS_PUSHBUTTON);
    return TRUE;
}

static BOOL read_rule(HWND dialog, ScheduleRule *rule)
{
    unsigned int days = checked_days(dialog);
    BOOL valid;
    UINT brightness = GetDlgItemInt(dialog, BRIGHTNESS, &valid, FALSE);
    SYSTEMTIME start, end;

    if (!days) {
        MessageBoxW(dialog, L"요일을 하나 이상 선택하세요.", editor_title, MB_OK | MB_ICONWARNING);
        SetFocus(GetDlgItem(dialog, ALL_DAYS));
        return FALSE;
    }
    if (!valid || brightness < 5 || brightness > 100) {
        HWND edit = GetDlgItem(dialog, BRIGHTNESS);
        MessageBoxW(dialog, L"밝기는 5%부터 100%까지 입력할 수 있습니다.",
                    editor_title, MB_OK | MB_ICONWARNING);
        SetFocus(edit);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return FALSE;
    }
    if (SendDlgItemMessageW(dialog, START_TIME, DTM_GETSYSTEMTIME, 0, (LPARAM)&start) != GDT_VALID ||
        SendDlgItemMessageW(dialog, END_TIME, DTM_GETSYSTEMTIME, 0, (LPARAM)&end) != GDT_VALID) {
        MessageBoxW(dialog, L"시작 시간과 종료 시간을 확인하세요.",
                    editor_title, MB_OK | MB_ICONWARNING);
        return FALSE;
    }

    *rule = (ScheduleRule){ .start_minutes = start.wHour * 60 + start.wMinute,
                            .end_minutes = end.wHour * 60 + end.wMinute,
                            .value = (int)brightness, .days = days };
    return TRUE;
}

static INT_PTR CALLBACK rule_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    RuleEditor *editor = (RuleEditor *)GetWindowLongPtrW(dialog, DWLP_USER);
    int id = LOWORD(wparam);

    switch (message) {
    case WM_INITDIALOG:
        editor = (RuleEditor *)lparam;
        SetWindowLongPtrW(dialog, DWLP_USER, (LONG_PTR)editor);
        if (!create_rule_controls(dialog, editor)) EndDialog(dialog, -1);
        return TRUE;
    case WM_COMMAND:
        if (id == IDOK) {
            if (read_rule(dialog, &editor->rule)) EndDialog(dialog, IDOK);
        } else if (id == IDCANCEL) {
            EndDialog(dialog, IDCANCEL);
        } else if (id == ALL_DAYS) {
            UINT checked = IsDlgButtonChecked(dialog, ALL_DAYS);
            for (int i = DAY_FIRST; i <= DAY_LAST; ++i) CheckDlgButton(dialog, i, checked);
        } else if (id >= DAY_FIRST && id <= DAY_LAST) {
            CheckDlgButton(dialog, ALL_DAYS,
                           checked_days(dialog) == SCHEDULE_ALL_DAYS ? BST_CHECKED : BST_UNCHECKED);
        } else {
            return FALSE;
        }
        return TRUE;
    case WM_CLOSE:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

static void set_rule_buttons(HWND dialog, int count, int selected)
{
    EnableWindow(GetDlgItem(dialog, ADD_RULE), count < MAX_RULES);
    EnableWindow(GetDlgItem(dialog, EDIT_RULE), selected >= 0);
    EnableWindow(GetDlgItem(dialog, DELETE_RULE), selected >= 0);
    EnableWindow(GetDlgItem(dialog, MOVE_UP), selected > 0);
    EnableWindow(GetDlgItem(dialog, MOVE_DOWN), selected >= 0 && selected < count - 1);
}

static void format_days(wchar_t text[24], unsigned int days)
{
    int length = 0;

    if (days == SCHEDULE_ALL_DAYS) {
        wcscpy(text, L"매일");
        return;
    }
    for (int i = 0; i < 7; ++i) {
        if (!(days & (1u << weekdays[i]))) continue;
        if (length) {
            text[length++] = L',';
            text[length++] = L' ';
        }
        text[length++] = weekday_letters[weekdays[i]];
    }
    text[length] = L'\0';
}

static void populate_list(HWND dialog, const Editor *editor, int selected)
{
    HWND list = GetDlgItem(dialog, RULE_LIST);

    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(list);
    for (int i = 0; i < editor->count; ++i) {
        const ScheduleRule *rule = &editor->rules[i];
        wchar_t text[24];
        LVITEMW item = { .mask = LVIF_TEXT, .iItem = i, .pszText = text };

        format_days(text, rule->days);
        ListView_InsertItem(list, &item);
        swprintf(text, ARRAYSIZE(text), L"%02d:%02d", rule->start_minutes / 60, rule->start_minutes % 60);
        ListView_SetItemText(list, i, 1, text);
        swprintf(text, ARRAYSIZE(text), L"%02d:%02d", rule->end_minutes / 60, rule->end_minutes % 60);
        ListView_SetItemText(list, i, 2, text);
        swprintf(text, ARRAYSIZE(text), L"%d%%", rule->value);
        ListView_SetItemText(list, i, 3, text);
    }
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, NULL, TRUE);
    if (selected >= editor->count) selected = editor->count - 1;
    if (selected >= 0) {
        const UINT flags = LVIS_SELECTED | LVIS_FOCUSED;
        ListView_SetItemState(list, selected, flags, flags);
        ListView_EnsureVisible(list, selected, FALSE);
    }
    set_rule_buttons(dialog, editor->count, selected);
}

static BOOL create_editor_controls(HWND dialog, const Editor *editor)
{
    static wchar_t *column_names[] = { L"요일", L"시작", L"종료", L"밝기" };
    static const int column_widths[] = { 112, 49, 49, 45 };
    HWND list = control(dialog, WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                        WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER,
                        RULE_LIST, 7, 7, 270, 136);

    if (!list) return FALSE;
    SetWindowTextW(dialog, editor_title);
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT);
    for (int i = 0; i < 4; ++i) {
        RECT width = { 0, 0, column_widths[i], 0 };
        LVCOLUMNW column = { .mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT,
                             .fmt = i == 0 ? LVCFMT_LEFT : LVCFMT_CENTER,
                             .pszText = column_names[i] };

        MapDialogRect(dialog, &width);
        column.cx = width.right;
        if (ListView_InsertColumn(list, i, &column) == -1) return FALSE;
    }

    button(dialog, ADD_RULE, L"추가", 7, 149, 42, BS_PUSHBUTTON);
    button(dialog, EDIT_RULE, L"수정", 52, 149, 42, BS_PUSHBUTTON);
    button(dialog, DELETE_RULE, L"삭제", 97, 149, 42, BS_PUSHBUTTON);
    button(dialog, MOVE_UP, L"위로", 190, 149, 42, BS_PUSHBUTTON);
    button(dialog, MOVE_DOWN, L"아래로", 235, 149, 42, BS_PUSHBUTTON);
    label(dialog, L"위에서부터 먼저 일치하는 규칙이 적용됩니다.", 7, 174, 270, 12);
    button(dialog, IDOK, L"저장", 176, 192, 49, BS_DEFPUSHBUTTON);
    button(dialog, IDCANCEL, L"취소", 228, 192, 49, BS_PUSHBUTTON);
    populate_list(dialog, editor, 0);
    return TRUE;
}

static void open_rule_editor(HWND dialog, Editor *editor, int selected, BOOL adding)
{
    RuleEditor rule;
    INT_PTR result;

    if ((adding && editor->count >= MAX_RULES) || (!adding && selected < 0)) return;
    rule.adding = adding;
    rule.rule = adding ? (ScheduleRule){ .start_minutes = 19 * 60, .end_minutes = 22 * 60,
                                        .value = 65, .days = SCHEDULE_ALL_DAYS }
                       : editor->rules[selected];
    result = show_dialog(dialog, 215, 131, rule_proc, (LPARAM)&rule);
    if (result == -1) {
        MessageBoxW(dialog, L"규칙 편집 창을 열지 못했습니다.", editor_title, MB_OK | MB_ICONERROR);
    }
    if (result != IDOK) return;

    if (adding) {
        memmove(editor->rules + 1, editor->rules, (size_t)editor->count * sizeof(rule.rule));
        ++editor->count;
        selected = 0;
    }
    editor->rules[selected] = rule.rule;
    populate_list(dialog, editor, selected);
}

static void save_editor(HWND dialog, const Editor *editor)
{
    wchar_t message[128];

    if (schedule_save(editor->path, editor->rules, editor->count)) {
        EndDialog(dialog, IDOK);
        return;
    }
    swprintf(message, ARRAYSIZE(message), L"brightness.cfg에 시간표를 저장하지 못했습니다. (오류 %lu)",
             (unsigned long)GetLastError());
    MessageBoxW(dialog, message, editor_title, MB_OK | MB_ICONERROR);
}

static INT_PTR CALLBACK editor_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam)
{
    Editor *editor = (Editor *)GetWindowLongPtrW(dialog, DWLP_USER);
    HWND list = GetDlgItem(dialog, RULE_LIST);
    int selected = list ? ListView_GetNextItem(list, -1, LVNI_SELECTED) : -1;

    switch (message) {
    case WM_INITDIALOG:
        editor = (Editor *)lparam;
        SetWindowLongPtrW(dialog, DWLP_USER, (LONG_PTR)editor);
        if (!create_editor_controls(dialog, editor)) EndDialog(dialog, -1);
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wparam)) {
        case IDOK:
            save_editor(dialog, editor);
            return TRUE;
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        case ADD_RULE:
        case EDIT_RULE:
            open_rule_editor(dialog, editor, selected, LOWORD(wparam) == ADD_RULE);
            return TRUE;
        case DELETE_RULE:
            if (selected >= 0) {
                --editor->count;
                memmove(editor->rules + selected, editor->rules + selected + 1,
                        (size_t)(editor->count - selected) * sizeof(editor->rules[0]));
                populate_list(dialog, editor, selected);
            }
            return TRUE;
        case MOVE_UP:
        case MOVE_DOWN:
            if (selected >= 0) {
                int next = selected + (LOWORD(wparam) == MOVE_UP ? -1 : 1);
                if (next >= 0 && next < editor->count) {
                    ScheduleRule rule = editor->rules[selected];
                    editor->rules[selected] = editor->rules[next];
                    editor->rules[next] = rule;
                    populate_list(dialog, editor, next);
                }
            }
            return TRUE;
        }
        break;
    case WM_NOTIFY: {
        NMHDR *header = (NMHDR *)lparam;
        if (header->idFrom == RULE_LIST) {
            if (header->code == LVN_ITEMCHANGED) {
                set_rule_buttons(dialog, editor->count, selected);
            } else if (header->code == NM_DBLCLK) {
                open_rule_editor(dialog, editor, ((NMITEMACTIVATE *)header)->iItem, FALSE);
            }
        }
        break;
    }
    case WM_CLOSE:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

BOOL edit_brightness_schedule(HWND parent, const wchar_t *path,
                              ScheduleRule rules[MAX_RULES], int *count)
{
    const INITCOMMONCONTROLSEX controls = { sizeof(controls),
        ICC_LISTVIEW_CLASSES | ICC_DATE_CLASSES | ICC_UPDOWN_CLASS };
    Editor editor = { .path = path, .count = *count };
    INT_PTR result = -1;

    memcpy(editor.rules, rules, (size_t)*count * sizeof(*rules));
    if (InitCommonControlsEx(&controls)) {
        result = show_dialog(parent, 284, 215, editor_proc, (LPARAM)&editor);
    }
    if (result == -1) {
        MessageBoxW(parent, L"시간표 편집 창을 열지 못했습니다.", editor_title, MB_OK | MB_ICONERROR);
    }
    if (result != IDOK) return FALSE;

    memcpy(rules, editor.rules, (size_t)editor.count * sizeof(*rules));
    *count = editor.count;
    return TRUE;
}
