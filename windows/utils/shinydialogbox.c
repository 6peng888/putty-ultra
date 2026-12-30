/*
 * PuTTY's own reimplementation of DialogBox() and EndDialog() which
 * provide extra capabilities.
 *
 * Originally introduced in 2003 to work around a problem with our
 * message loops, in which keystrokes pressed in the 'Change Settings'
 * dialog in mid-session would _also_ be delivered to the main
 * terminal window.
 *
 * But once we had our own wrapper it was convenient to put further
 * things into it. In particular, this system allows you to provide a
 * context pointer at setup time that's easy to retrieve from the
 * window procedure.
 */

#include "putty.h"

struct ShinyDialogBoxState {
    bool ended;
    int result;
    ShinyDlgProc proc;
    void *ctx;
};

/*
 * For use in re-entrant calls to the dialog procedure from
 * CreateDialog itself, temporarily store the state pointer that we
 * won't store in the usual window-memory slot until later.
 *
 * I don't _intend_ that this system will need to be used in multiple
 * threads at all, let alone concurrently, but just in case, declaring
 * sdb_tempstate as thread-local will protect against that possibility.
 */
static THREADLOCAL struct ShinyDialogBoxState *sdb_tempstate;
static ShinyDialogBoxEventPumpFn sdb_event_pump = NULL;
static ShinyDialogBoxEventPumpFn sdb_modal_pump_begin = NULL;
static ShinyDialogBoxEventPumpFn sdb_modal_pump_end = NULL;

void ShinyDialogBoxSetEventPump(ShinyDialogBoxEventPumpFn fn)
{
    sdb_event_pump = fn;
}

void ShinyModalPumpSetHooks(ShinyDialogBoxEventPumpFn begin,
                            ShinyDialogBoxEventPumpFn end)
{
    sdb_modal_pump_begin = begin;
    sdb_modal_pump_end = end;
}

void ShinyModalPumpBegin(void)
{
    if (sdb_modal_pump_begin)
        sdb_modal_pump_begin();
}

void ShinyModalPumpEnd(void)
{
    if (sdb_modal_pump_end)
        sdb_modal_pump_end();
}

static inline struct ShinyDialogBoxState *ShinyDialogGetState(HWND hwnd)
{
    if (sdb_tempstate)
        return sdb_tempstate;
    return (struct ShinyDialogBoxState *)GetWindowLongPtr(
        hwnd, DLGWINDOWEXTRA);
}

static INT_PTR CALLBACK ShinyRealDlgProc(HWND hwnd, UINT msg,
                                         WPARAM wParam, LPARAM lParam)
{
    struct ShinyDialogBoxState *state = ShinyDialogGetState(hwnd);
    return state->proc(hwnd, msg, wParam, lParam, state->ctx);
}

int ShinyDialogBox(HINSTANCE hinst, LPCTSTR tmpl, const char *winclass,
                   HWND hwndparent, ShinyDlgProc proc, void *ctx)
{
    /*
     * Register the window class ourselves in such a way that we
     * allocate an extra word of window memory to store the state
     * pointer.
     *
     * It would be nice in principle to load the dialog template
     * resource and dig the class name out of it. But DLGTEMPLATEEX is
     * a nasty variable-layout structure not declared conveniently in
     * a header file, so I think that's too much effort. Callers of
     * this function will just have to provide the right window class
     * name to match their template resource via the 'winclass'
     * parameter.
     */
    /*
     * Register the class as a Unicode class and create the dialog with
     * CreateDialogW, so that the window itself is a Unicode window.
     * The dialog owners set their translated titles with
     * SetWindowTextW; on an ANSI window that has to round-trip the
     * title through the system code page, which truncates it to a
     * single character on Windows configured to use UTF-8 as the ANSI
     * code page. A Unicode window stores the UTF-16 title directly.
     */
    wchar_t wclass[64];
    size_t i;
    for (i = 0; winclass[i] && i + 1 < lenof(wclass); i++)
        wclass[i] = (wchar_t)(unsigned char)winclass[i];
    wclass[i] = L'\0';

    WNDCLASSW wc;
    wc.style = CS_DBLCLKS | CS_SAVEBITS | CS_BYTEALIGNWINDOW;
    wc.lpfnWndProc = DefDlgProcW;
    wc.cbClsExtra = 0;
    wc.cbWndExtra = DLGWINDOWEXTRA + sizeof(LONG_PTR);
    wc.hInstance = hinst;
    wc.hIcon = NULL;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH) (COLOR_BACKGROUND +1);
    wc.lpszMenuName = NULL;
    wc.lpszClassName = wclass;
    RegisterClassW(&wc);

    struct ShinyDialogBoxState state[1];
    state->ended = false;
    state->proc = proc;
    state->ctx = ctx;

    sdb_tempstate = state;
    /* All callers pass a resource id via MAKEINTRESOURCE. */
    HWND hwnd = CreateDialogW(hinst, (LPCWSTR)tmpl, hwndparent,
                              ShinyRealDlgProc);
    SetWindowLongPtr(hwnd, DLGWINDOWEXTRA, (LONG_PTR)state);
    sdb_tempstate = NULL;

    MSG msg;
    int gm = 1;
    while (!state->ended) {
        /*
         * Let the front end service any asynchronous work (network
         * events, toplevel callbacks, handle waits) that would
         * otherwise be held up by this modal message loop.
         */
        if (sdb_event_pump)
            sdb_event_pump();
        if (state->ended)
            break;

        gm = GetMessage(&msg, NULL, 0, 0);
        if (gm <= 0)
            break;
        if (!IsDialogMessage(hwnd, &msg))
            DispatchMessage(&msg);
        if (sdb_event_pump)
            sdb_event_pump();
    }

    if (gm == 0)
        PostQuitMessage(msg.wParam); /* We got a WM_QUIT, pass it on */

    DestroyWindow(hwnd);
    return state->result;
}

void ShinyEndDialog(HWND hwnd, int ret)
{
    struct ShinyDialogBoxState *state = ShinyDialogGetState(hwnd);
    state->result = ret;
    state->ended = true;
}
