/*
 * window.c - the PuTTY(tel)/pterm main program, which runs a PuTTY
 * terminal emulator and backend in a window.
 */

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <time.h>
#include <limits.h>
#include <assert.h>
#include <wchar.h>

#define COMPILE_MULTIMON_STUBS

#include "putty.h"
#include "i18n.h"
#include "ssh.h"
#include "terminal.h"
#include "storage.h"
#include "putty-rc.h"
#include "security-api.h"
#include "win-gui-seat.h"
#include "sftpgui.h"
#include "tree234.h"

#ifdef NO_MULTIMON
#include <multimon.h>
#endif

#include <imm.h>
#include <commctrl.h>
#include <richedit.h>
#include <mmsystem.h>

/* From MSDN: In the WM_SYSCOMMAND message, the four low-order bits of
 * wParam are used by Windows, and should be masked off, so we shouldn't
 * attempt to store information in them. Hence all these identifiers have
 * the low 4 bits clear. Also, identifiers should < 0xF000. */

#define IDM_SHOWLOG   0x0010
#define IDM_NEWSESS   0x0020
#define IDM_DUPSESS   0x0030
#define IDM_RESTART   0x0040
#define IDM_RECONF    0x0050
#define IDM_CLRSB     0x0060
#define IDM_RESET     0x0070
#define IDM_HELP      0x0140
#define IDM_ABOUT     0x0150
#define IDM_SAVEDSESS 0x0160
#define IDM_COPYALL   0x0170
#define IDM_FULLSCREEN  0x0180
#define IDM_COPY      0x0190
#define IDM_PASTE     0x01A0
#define IDM_RECONNECT 0x01B0
#define IDM_DUPCHANNEL 0x01C0
#define IDM_PREFERENCES 0x01D0
#define IDM_SPECIALSEP 0x0200
#define IDM_SELALL    0x0210
#define IDM_SPLIT_LR  0x0220     /* split the active pane left/right */
#define IDM_SPLIT_TB  0x0230     /* split the active pane top/bottom */
#define IDM_SPLIT_OFF 0x0240     /* cancel the split screen */
#define IDM_BATCHINPUT 0x0250    /* toggle the batch input panel */
#define IDM_QUICKINPUT 0x0260    /* toggle the quick input panel */
#define IDM_XFER_PANEL 0x0270    /* toggle the file transfer panel */
#define IDM_TUNNEL_PANEL 0x0280  /* toggle the tunnel management panel */

/*
 * Ids for the "+" button's right-click menu, which offers the saved
 * sessions twice (once per split direction). Selecting one opens that
 * saved session and immediately splits the active session's pane with
 * it. Each range holds MENU_SPLITS_MAX sessions.
 */
#define IDM_SPLITS_LR_MIN 0x6000 /* saved session, split left/right */
#define IDM_SPLITS_TB_MIN 0x7000 /* saved session, split top/bottom */
#define IDM_SPLITS_MAX   0x8000
#define MENU_SPLITS_MAX ((IDM_SPLITS_MAX - IDM_SPLITS_LR_MIN) / \
                         MENU_SAVED_STEP)

#define IDM_SPECIAL_MIN 0x0400
#define IDM_SPECIAL_MAX 0x0800

#define IDM_SAVED_MIN 0x1000
#define IDM_SAVED_MAX 0x5000
#define MENU_SAVED_STEP 16
/* Maximum number of sessions on saved-session submenu */
#define MENU_SAVED_MAX ((IDM_SAVED_MAX-IDM_SAVED_MIN) / MENU_SAVED_STEP)

/*
 * Ids for the hosts read from ~/.ssh/config that appear under a
 * separator at the bottom of the "+" button's session lists.
 */
#define IDM_SSHCFG_MIN 0x8000
#define IDM_SSHCFG_MAX 0x9000
#define IDM_SSHCFG_SPLITS_LR_MIN 0x9000
#define IDM_SSHCFG_SPLITS_TB_MIN 0xA000
#define IDM_SSHCFG_SPLITS_MAX 0xB000
#define MENU_SSHCFG_MAX ((IDM_SSHCFG_MAX - IDM_SSHCFG_MIN) / \
                         MENU_SAVED_STEP)
#define MENU_SSHCFG_SPLITS_LR_MAX ((IDM_SSHCFG_SPLITS_TB_MIN - \
                                    IDM_SSHCFG_SPLITS_LR_MIN) / \
                                   MENU_SAVED_STEP)
#define MENU_SSHCFG_SPLITS_TB_MAX ((IDM_SSHCFG_SPLITS_MAX - \
                                    IDM_SSHCFG_SPLITS_TB_MIN) / \
                                   MENU_SAVED_STEP)

#define WM_IGNORE_CLIP (WM_APP + 2)
#define WM_GOT_CLIPDATA (WM_APP + 4)
#define WM_TAB_RELAYOUT (WM_APP + 9)   /* posted by frame_set_title, see below */
#define WM_MODAL_PUMP (WM_APP + 10)    /* posted to service callbacks in modal loops */
#define MODAL_PUMP_TIMER_ID 0x4D50

/* Needed for Chinese support and apparently not always defined. */
#ifndef VK_PROCESSKEY
#define VK_PROCESSKEY 0xE5
#endif

/* Mouse wheel support. */
#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL 0x020A           /* not defined in earlier SDKs */
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E          /* not defined in earlier SDKs */
#endif
#ifndef WHEEL_DELTA
#define WHEEL_DELTA 120
#endif

/* DPI awareness support */
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#define WM_DPICHANGED_BEFOREPARENT 0x02E2
#define WM_DPICHANGED_AFTERPARENT 0x02E3
#define WM_GETDPISCALEDSIZE 0x02E4
#endif

/* VK_PACKET, used to send Unicode characters in WM_KEYDOWNs */
#ifndef VK_PACKET
#define VK_PACKET 0xE7
#endif

/*
 * Runtime font zoom (Ctrl+= / Ctrl+-): the size of the font as a
 * percentage of the size in the configuration, the step per keystroke,
 * and the range the zoom is clamped to.
 */
#define FONT_ZOOM_NORMAL 100
#define FONT_ZOOM_STEP 10
#define FONT_ZOOM_MIN 30
#define FONT_ZOOM_MAX 400

static Mouse_Button translate_button(WinGuiSeat *wgs, Mouse_Button button);
static void show_mouseptr(WinGuiSeat *wgs, bool show);
static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
static int TranslateKey(WinGuiSeat *wgs, UINT message, WPARAM wParam,
                        LPARAM lParam, unsigned char *output);
static void init_palette(WinGuiSeat *wgs);
static void init_fonts(WinGuiSeat *wgs, int, int);
static void init_dpi_info(WinGuiSeat *wgs);
static void another_font(WinGuiSeat *wgs, int);
static void deinit_fonts(WinGuiSeat *wgs);
static void set_input_locale(WinGuiSeat *wgs, HKL);
static void update_savedsess_menu(WinGuiSeat *wgs);
static void init_winfuncs(void);

static bool is_full_screen(WinGuiSeat *wgs);
static void make_full_screen(WinGuiSeat *wgs);
static void clear_full_screen(WinGuiSeat *wgs);
static void flip_full_screen(WinGuiSeat *wgs);
static void process_clipdata(WinGuiSeat *wgs, HGLOBAL clipdata, bool unicode);
static void setup_clipboards(Terminal *, Conf *);

/* Window layout information */
static void reset_window(WinGuiSeat *wgs, int reinit);
static void recompute_window_offset(WinGuiSeat *wgs);
static void wm_size_resize_term(WinGuiSeat *wgs, LPARAM lParam);
static bool font_zoom_key(WinGuiSeat *wgs, int vk);
static void font_zoom_apply(WinGuiSeat *wgs, int delta);
static void font_caret_rebuild(WinGuiSeat *wgs);
static void refit_terminal_to_font(WinGuiSeat *wgs);

static void flash_window(WinGuiSeat *wgs, int mode);
static void sys_cursor_update(WinGuiSeat *wgs);
static bool get_fullscreen_rect(WinGuiSeat *wgs, RECT *ss);
static bool get_workingarea_rect(WinGuiSeat *wgs, RECT *ss);

static void conf_cache_data(WinGuiSeat *wgs);

/* Tabbed multi-session support (added modification) */
static LRESULT CALLBACK FrameWndProc(HWND, UINT, WPARAM, LPARAM);
static void new_session_finish(WinGuiSeat *wgs);
static WinGuiSeat *new_session(Conf *conf, const wchar_t *tab_name,
                               const char *sessname);
static void tab_add(WinGuiSeat *wgs);
static void tab_activate(int idx);
static wchar_t *tab_name_from_session(const char *sessname);
static bool tab_switch_key(int vk);
static bool tab_close_key(int vk, LPARAM lParam);
static void tab_relayout(void);
static int frame_side_panel_width(const RECT *fr);
static int frame_side_left(const RECT *fr);
static int tab_find(WinGuiSeat *wgs);
static void frame_set_title(WinGuiSeat *wgs);
static void frame_build_saved_menu(void);
static void open_new_session_dialog(void);
static void open_pending_batch_sessions(void);
static void close_tab(int idx, bool always_warn);
static void frame_build_menu(void);
static void menu_add(HMENU menu, UINT flags, UINT_PTR id, const char *text);
static void menu_insert(HMENU menu, UINT pos, UINT flags, UINT_PTR id,
                        const char *text);
static void frame_strip_system_menu_mnemonics(HMENU menu);
static int message_box_i18n(HWND hwnd, const char *text, const char *caption,
                            UINT type);
static WinGuiSeat *frame_current_seat(void);
static void frame_sync_scrollbars(void);
static bool frame_corner_hotspot(POINT *pt);
static HWND frame_create(int width, int height);
static void frame_pane_focused(WinGuiSeat *wgs);
static void save_frame_placement(void);
static void wgs_cleanup(WinGuiSeat *wgs);
static void quick_panel_update_enabled(void);
static bool quick_panel_active_disconnected(void);
static void frame_default_size(int *width, int *height);
static int tab_row_height(void);

static struct sesslist sesslist;       /* for saved-session menu */

enum MONITOR_DPI_TYPE { MDT_EFFECTIVE_DPI, MDT_ANGULAR_DPI, MDT_RAW_DPI, MDT_DEFAULT };
DECL_WINDOWS_FUNCTION(static, BOOL, GetMonitorInfoA, (HMONITOR, LPMONITORINFO));
DECL_WINDOWS_FUNCTION(static, HMONITOR, MonitorFromPoint, (POINT, DWORD));
DECL_WINDOWS_FUNCTION(static, HMONITOR, MonitorFromWindow, (HWND, DWORD));
DECL_WINDOWS_FUNCTION(static, HRESULT, GetDpiForMonitor, (HMONITOR hmonitor, enum MONITOR_DPI_TYPE dpiType, UINT *dpiX, UINT *dpiY));
DECL_WINDOWS_FUNCTION(static, UINT, GetDpiForWindow, (HWND hwnd));
DECL_WINDOWS_FUNCTION(static, HRESULT, GetSystemMetricsForDpi, (int nIndex, UINT dpi));
DECL_WINDOWS_FUNCTION(static, HRESULT, AdjustWindowRectExForDpi, (LPRECT lpRect, DWORD dwStyle, BOOL bMenu, DWORD dwExStyle, UINT dpi));

static UINT wm_mousewheel = WM_MOUSEWHEEL;

struct WinGuiSeatListNode wgslisthead = {
    .next = &wgslisthead, .prev = &wgslisthead,
};

/* Tabbed multi-session support.
 * Each PuTTY session is a WinGuiSeat whose terminal window (term_hwnd)
 * is a child of a single frame window. The frame owns the title bar,
 * the system menu and a tab strip; session-specific commands come from
 * the tab strip's context menu (the title bar's menu keeps only the
 * commands that are not about one session), and the frame intercepts
 * New/Duplicate/Saved Session to open additional tabs. */
/*
 * Tab strip metrics. All of them are given in 96-dpi pixels and scaled
 * to the frame's actual DPI when they are used, so the strip keeps in
 * step with the terminal when the window moves to a monitor with a
 * different scale.
 */
#define TAB_H 26            /* height of one row of tabs */
#define FRAME_MIN_W 640     /* smallest main-window width, at 96 dpi */
#define FRAME_MIN_H 420     /* smallest main-window height, at 96 dpi */
#define TAB_MIN_W 120       /* minimum width of a tab */
#define TAB_PAD_W 34        /* width added to the label text in a tab */
#define TAB_CLOSE_W 16      /* width of a tab's close box */
#define TAB_PLUS_W 24       /* width of the "+" (new session) button */
#define TAB_GAP 2           /* gap around tabs and rows */
#define SPLIT_BORDER 2      /* border drawn around each pane of a split */
#define PANE_NUM_H 16       /* strip above each session window, for its tab number */
#define MAX_TABS 64
static HWND tab_frame_hwnd = NULL;

/*
 * The single Conf holding all application-wide preferences, including
 * the shared quick input items, associated with this main window. It is
 * the same object returned by gui_prefs_conf(); keeping the pointer here
 * lets the main window compare a field (such as CONF_pref_quick_input)
 * against what it last displayed and refresh only when that field has
 * actually changed.
 */
static Conf *g_main_prefs = NULL;
static Conf *main_prefs(void)
{
    if (!g_main_prefs)
        g_main_prefs = gui_prefs_conf();
    return g_main_prefs;
}
static bool g_applied_always_on_top = false;
static WinGuiSeat **tab_list = NULL;
static int tab_count = 0;
static int tab_active = -1;
static bool g_quitting = false;
static bool g_closing_all = false;   /* true while tearing down every tab on exit */
static HMENU frame_savedsess_menu = NULL;
static HMENU frame_tab_menu = NULL;    /* context menu of the tab strip */
static RECT g_tabrects[MAX_TABS];
static RECT g_plusrect;
static int g_tabcount = 0;
static int g_strip_h = 0;            /* height of the whole tab strip */
static bool g_relayout_pending = false;  /* WM_TAB_RELAYOUT already posted */
static HFONT g_tab_font = NULL;      /* label font, scaled to the DPI */
static int g_tab_font_dpi = 0;       /* DPI g_tab_font was built for */

/*
 * The batch input panel along the bottom of the frame: a text box (made
 * when the panel is first needed), a row of checkboxes picking which
 * tabs receive the text, and a painted caption. g_batch_h is the height
 * the panel takes from the bottom of the frame's client area, or 0 when
 * the panel is hidden.
 */
static HWND g_batch_edit = NULL;
static int g_batch_h = 0;
static RECT g_batch_label_rect;
static bool g_batch_edit_was_focused = false;  /* had focus when deactivated */

/*
 * The window the keyboard was in before the user reached for one of the
 * input panels. Those panels' own buttons and drop-down take the focus
 * when they are used, but a quick input item still has to be sent to
 * whichever session (or to the batch input box) the typing was going to.
 */
static HWND g_last_input_hwnd = NULL;

/*
 * Set by frame_create if the remembered geometry says the frame should
 * come up maximised, and read back when the frame is first shown.
 */
static bool g_frame_start_maximised = false;

/*
 * State of a tab drag, i.e. the left button held down on a tab. The
 * press itself is an ordinary click and activates the tab; only once
 * the pointer has travelled further than the system's drag threshold
 * does it turn into a drag, in which the tab follows the pointer and
 * is dropped wherever the button is released.
 */
static bool g_tab_dragging = false;
static bool g_tab_drag_moved = false;   /* past the drag threshold */
static int g_tab_drag_idx = -1;         /* index of the tab being dragged */
static POINT g_tab_drag_start;          /* where the button went down */

/*
 * True while the left button is held down on the "+" at the end of the
 * strip. The menu it opens is shown when the button comes back up
 * (rather than on the press), because a menu which appears while the
 * button is still down would take the release as a click on whichever
 * item happened to land under the pointer.
 */
static bool g_plus_pressed = false;

/*
 * Modal UI (popup menus, configuration dialogs) runs its own Windows
 * message loop outside the main loop in WinMain. That loop dispatches
 * window messages but never calls run_toplevel_callbacks(), so session
 * output and file transfers would freeze until the menu or dialog
 * closes. While a modal UI is active we keep pumping toplevel callbacks
 * and handle-wait events from a timer and from posted WM_MODAL_PUMP
 * messages. Nested modal UI is tracked with a depth counter.
 */
static int g_modal_pump_depth = 0;
static bool g_modal_pump_pumping = false;
static bool g_modal_pump_posted = false;

static void frame_modal_pump(void)
{
    if (g_modal_pump_pumping)
        return;
    g_modal_pump_pumping = true;

    while (run_toplevel_callbacks())
        ;

    {
        HandleWaitList *hwl = get_handle_wait_list();
        if (hwl->nhandles > 0) {
            DWORD n = WaitForMultipleObjects(hwl->nhandles, hwl->handles,
                                             false, 0);
            if ((unsigned)(n - WAIT_OBJECT_0) < (unsigned)hwl->nhandles)
                handle_wait_activate(hwl, n - WAIT_OBJECT_0);
        }
        handle_wait_list_free(hwl);
    }

    while (run_toplevel_callbacks())
        ;

    g_modal_pump_pumping = false;
}

static void frame_modal_pump_begin(void)
{
    if (g_modal_pump_depth++ == 0 && tab_frame_hwnd)
        SetTimer(tab_frame_hwnd, MODAL_PUMP_TIMER_ID, 10, NULL);
}

static void frame_modal_pump_end(void)
{
    if (--g_modal_pump_depth == 0) {
        if (tab_frame_hwnd)
            KillTimer(tab_frame_hwnd, MODAL_PUMP_TIMER_ID);
        g_modal_pump_posted = false;
        frame_modal_pump();
    }
}

static UINT frame_track_popup_menu(HMENU menu, UINT flags, int x, int y,
                                   HWND owner)
{
    UINT cmd;
    frame_modal_pump_begin();
    cmd = TrackPopupMenu(menu, flags, x, y, 0, owner, NULL);
    frame_modal_pump_end();
    return cmd;
}

/*
 * Full screen is a property of the frame, because the frame is the
 * window that owns the title bar, the borders and the on-screen
 * geometry; the terminal children simply fill it. Every tab therefore
 * shares the mode. These remember what the frame looked like before it
 * went full screen, so that coming back out puts it back exactly.
 */
static bool g_is_full_screen = false;
static DWORD g_saved_frame_style = 0;
static WINDOWPLACEMENT g_saved_placement;

#define IS_HIGH_VARSEL(wch1, wch2) \
    ((wch1) == 0xDB40 && ((wch2) >= 0xDD00 && (wch2) <= 0xDDEF))
#define IS_LOW_VARSEL(wch) \
    (((wch) >= 0x180B && (wch) <= 0x180D) || /* MONGOLIAN FREE VARIATION SELECTOR */ \
     ((wch) >= 0xFE00 && (wch) <= 0xFE0F)) /* VARIATION SELECTOR 1-16 */

static bool wintw_setup_draw_ctx(TermWin *);
static void wintw_draw_text(TermWin *, int x, int y, wchar_t *text, int len,
                            unsigned long attrs, int lattrs, truecolour tc);
static void wintw_draw_cursor(TermWin *, int x, int y, wchar_t *text, int len,
                              unsigned long attrs, int lattrs, truecolour tc);
static void wintw_draw_trust_sigil(TermWin *, int x, int y);
static int wintw_char_width(TermWin *, int uc);
static void wintw_free_draw_ctx(TermWin *);
static void wintw_set_cursor_pos(TermWin *, int x, int y);
static void wintw_set_raw_mouse_mode(TermWin *, bool enable);
static void wintw_set_raw_mouse_mode_pointer(TermWin *, bool enable);
static void wintw_set_scrollbar(TermWin *, int total, int start, int page);
static void wintw_bell(TermWin *, int mode);
static void wintw_clip_write(
    TermWin *, int clipboard, wchar_t *text, int *attrs,
    truecolour *colours, int len, bool must_deselect);
static void wintw_clip_request_paste(TermWin *, int clipboard);
static void wintw_refresh(TermWin *);
static void wintw_request_resize(TermWin *, int w, int h);
static void wintw_set_title(TermWin *, const char *title, int codepage);
static void wintw_set_icon_title(TermWin *, const char *icontitle,
                                 int codepage);
static void wintw_set_minimised(TermWin *, bool minimised);
static void wintw_set_maximised(TermWin *, bool maximised);
static void wintw_move(TermWin *, int x, int y);
static void wintw_set_zorder(TermWin *, bool top);
static void wintw_palette_set(TermWin *, unsigned, unsigned, const rgb *);
static void wintw_palette_get_overrides(TermWin *, Terminal *);
static void wintw_unthrottle(TermWin *win, size_t bufsize);

static const TermWinVtable windows_termwin_vt = {
    .setup_draw_ctx = wintw_setup_draw_ctx,
    .draw_text = wintw_draw_text,
    .draw_cursor = wintw_draw_cursor,
    .draw_trust_sigil = wintw_draw_trust_sigil,
    .char_width = wintw_char_width,
    .free_draw_ctx = wintw_free_draw_ctx,
    .set_cursor_pos = wintw_set_cursor_pos,
    .set_raw_mouse_mode = wintw_set_raw_mouse_mode,
    .set_raw_mouse_mode_pointer = wintw_set_raw_mouse_mode_pointer,
    .set_scrollbar = wintw_set_scrollbar,
    .bell = wintw_bell,
    .clip_write = wintw_clip_write,
    .clip_request_paste = wintw_clip_request_paste,
    .refresh = wintw_refresh,
    .request_resize = wintw_request_resize,
    .set_title = wintw_set_title,
    .set_icon_title = wintw_set_icon_title,
    .set_minimised = wintw_set_minimised,
    .set_maximised = wintw_set_maximised,
    .move = wintw_move,
    .set_zorder = wintw_set_zorder,
    .palette_set = wintw_palette_set,
    .palette_get_overrides = wintw_palette_get_overrides,
    .unthrottle = wintw_unthrottle,
};

static HICON trust_icon = INVALID_HANDLE_VALUE;

const bool share_can_be_downstream = true;
const bool share_can_be_upstream = true;

static bool is_utf8(WinGuiSeat *wgs)
{
    return wgs->ucsdata.line_codepage == CP_UTF8;
}

static bool win_seat_is_utf8(Seat *seat)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    return is_utf8(wgs);
}

static char *win_seat_get_ttymode(Seat *seat, const char *mode)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    return term_get_ttymode(wgs->term, mode);
}

static StripCtrlChars *win_seat_stripctrl_new(
    Seat *seat, BinarySink *bs_out, SeatInteractionContext sic)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    return stripctrl_new_term(bs_out, false, 0, wgs->term);
}

static size_t win_seat_output(
    Seat *seat, SeatOutputType type, const void *, size_t);
static bool win_seat_eof(Seat *seat);
static SeatPromptResult win_seat_get_userpass_input(Seat *seat, prompts_t *p);
static void win_seat_notify_remote_exit(Seat *seat);
static void win_seat_connection_fatal(Seat *seat, const char *msg);
static void win_seat_nonfatal(Seat *seat, const char *msg);
static void win_seat_update_specials_menu(Seat *seat);
static void win_seat_set_busy_status(Seat *seat, BusyStatus status);
static void win_seat_set_trust_status(Seat *seat, bool trusted);
static bool win_seat_can_set_trust_status(Seat *seat);
static bool win_seat_get_cursor_position(Seat *seat, int *x, int *y);
static bool win_seat_get_window_pixel_size(Seat *seat, int *x, int *y);

static const SeatVtable win_seat_vt = {
    .output = win_seat_output,
    .eof = win_seat_eof,
    .sent = nullseat_sent,
    .banner = nullseat_banner_to_stderr,
    .get_userpass_input = win_seat_get_userpass_input,
    .notify_session_started = nullseat_notify_session_started,
    .notify_remote_exit = win_seat_notify_remote_exit,
    .notify_remote_disconnect = nullseat_notify_remote_disconnect,
    .connection_fatal = win_seat_connection_fatal,
    .nonfatal = win_seat_nonfatal,
    .update_specials_menu = win_seat_update_specials_menu,
    .get_ttymode = win_seat_get_ttymode,
    .set_busy_status = win_seat_set_busy_status,
    .confirm_ssh_host_key = win_seat_confirm_ssh_host_key,
    .confirm_weak_crypto_primitive = win_seat_confirm_weak_crypto_primitive,
    .confirm_weak_cached_hostkey = win_seat_confirm_weak_cached_hostkey,
    .prompt_descriptions = win_seat_prompt_descriptions,
    .is_utf8 = win_seat_is_utf8,
    .echoedit_update = nullseat_echoedit_update,
    .get_display = nullseat_get_display,
    .get_windowid = nullseat_get_windowid,
    .get_window_pixel_size = win_seat_get_window_pixel_size,
    .stripctrl_new = win_seat_stripctrl_new,
    .set_trust_status = win_seat_set_trust_status,
    .can_set_trust_status = win_seat_can_set_trust_status,
    .has_mixed_input_stream = nullseat_has_mixed_input_stream_yes,
    .verbose = nullseat_verbose_yes,
    .interactive = nullseat_interactive_yes,
    .get_cursor_position = win_seat_get_cursor_position,
};

/*
 * Put a failure to open this session's connection in front of the user.
 * `error' describes it, and the session's own destination names the
 * connection in the message.
 */
static void show_connection_error(WinGuiSeat *wgs, const char *error)
{
    char *str = dupprintf("%s Error", appname);
    char *msg;

    if (cmdline_tooltype & TOOLTYPE_NONNETWORK) {
        /* Special case for pterm. */
        msg = dupprintf("Unable to open terminal:\n%s", error);
    } else {
        msg = dupprintf("Unable to open connection to\n%s\n%s",
                        conf_dest(wgs->conf), error);
    }
    MessageBox(tab_frame_hwnd ? tab_frame_hwnd : NULL, msg, str,
               MB_ICONERROR | MB_OK);
    sfree(str);
    sfree(msg);
}

/*
 * Start this session's backend. Returns false if the connection could
 * not even be opened (a network-layer error reported synchronously by
 * backend_init, such as a jump host that refuses to reach the target, or
 * a configuration whose protocol number has no backend behind it). In
 * that case wgs->backend is left NULL and the caller must treat the
 * session as dead rather than exiting: the other tabs in the frame are
 * not part of our connection attempt and have to survive it.
 */
static bool start_backend(WinGuiSeat *wgs)
{
    const struct BackendVtable *vt;
    char *error, *realhost;
    Backend *backend = NULL;
    int i;


    wgs->cmdline_get_passwd_state = cmdline_get_passwd_input_state_new;
    wgs->tried_configured_password = false;

    vt = backend_vt_from_conf(wgs->conf);
    if (!vt) {
        show_connection_error(wgs, "Unsupported protocol number found");
        return false;
    }

    seat_set_trust_status(&wgs->seat, true);
    error = backend_init(vt, &wgs->seat, &backend, wgs->logctx, wgs->conf,
                         conf_get_str(wgs->conf, CONF_host),
                         conf_get_int(wgs->conf, CONF_port),
                         &realhost,
                         conf_get_bool(wgs->conf, CONF_tcp_nodelay),
                         conf_get_bool(wgs->conf, CONF_tcp_keepalives));
    if (error) {

        show_connection_error(wgs, error);
        sfree(error);

        /*
         * Report the failure and give up on this connection only.
         * Quitting here would take down every other tab, including
         * sessions that are connected perfectly well, just because one
         * jump host refused to forward to its target. The caller turns
         * the tab into a dead session, whose "Restart Session" item
         * retries this same connection. (backend_init() does not hand
         * back a usable backend when it fails, so there is nothing we
         * could free, and wgs->backend stays NULL.)
         */
        return false;
    }
    wgs->backend = backend;
    term_setup_window_titles(wgs->term, realhost);
    sfree(realhost);

    /*
     * Connect the terminal to the backend for resize purposes.
     */
    term_provide_backend(wgs->term, wgs->backend);

    /*
     * Set up a line discipline.
     */
    wgs->ldisc = ldisc_create(wgs->conf, wgs->term, wgs->backend, &wgs->seat);

    /*
     * Destroy the Restart Session menu item. (This will return
     * failure if it's already absent, as it will be the very first
     * time we call this function. We ignore that, because as long
     * as the menu item ends up not being there, we don't care
     * whether it was us who removed it or not!)
     */
    for (i = 0; i < lenof(wgs->popup_menus); i++) {
        DeleteMenu(wgs->popup_menus[i].menu, IDM_RESTART, MF_BYCOMMAND);
    }

    wgs->session_closed = false;
    if (tab_frame_hwnd)
        InvalidateRect(tab_frame_hwnd, NULL, false);   /* un-strike the tab */

    return true;
}

static void close_session(void *vctx)
{
    WinGuiSeat *wgs = (WinGuiSeat *)vctx;
    char *newtitle;
    int i;

    wgs->session_closed = true;
    /*
     * Repaint the tab strip ourselves rather than relying on the title
     * change below: wintw_set_title does nothing if the title happens
     * to be unchanged, and the tab has to show that the session has
     * ended either way.
     */
    if (tab_frame_hwnd)
        InvalidateRect(tab_frame_hwnd, NULL, false);
    newtitle = dupprintf("%s (inactive)", appname);
    win_set_icon_title(&wgs->termwin, newtitle, DEFAULT_CODEPAGE);
    win_set_title(&wgs->termwin, newtitle, DEFAULT_CODEPAGE);
    sfree(newtitle);

    if (wgs->ldisc) {
        ldisc_free(wgs->ldisc);
        wgs->ldisc = NULL;
    }
    if (wgs->backend) {
        sftpgui_panel_close(wgs->backend);
        backend_free(wgs->backend);
        wgs->backend = NULL;
        term_provide_backend(wgs->term, NULL);
        seat_update_specials_menu(&wgs->seat);
        if (tab_frame_hwnd && !g_closing_all)
            tab_relayout();
    }

    /*
     * Show the Restart Session menu item. Do a precautionary
     * delete first to ensure we never end up with more than one.
     */
    for (i = 0; i < lenof(wgs->popup_menus); i++) {
        DeleteMenu(wgs->popup_menus[i].menu, IDM_RESTART, MF_BYCOMMAND);
        menu_insert(wgs->popup_menus[i].menu, IDM_DUPSESS,
                    MF_BYCOMMAND | MF_ENABLED, IDM_RESTART, "&Restart Session");
    }
}

/*
 * Some machinery to deal with switching the window type between ANSI
 * and Unicode. We prefer Unicode, but some PuTTY builds still try to
 * run on machines so old that they don't support that mode. So we're
 * prepared to fall back to an ANSI window if we have to. For this
 * purpose, we swap out a few Windows API functions, and wrap
 * SetWindowText so that if we're not in Unicode mode we first convert
 * the wide string we're given.
 */
static bool unicode_window;
static BOOL (WINAPI *sw_PeekMessage)(LPMSG, HWND, UINT, UINT, UINT);
static LRESULT (WINAPI *sw_DispatchMessage)(const MSG *);
static LRESULT (WINAPI *sw_DefWindowProc)(HWND, UINT, WPARAM, LPARAM);
static void sw_SetWindowText(HWND hwnd, wchar_t *text)
{
    if (unicode_window) {
        SetWindowTextW(hwnd, text);
    } else {
        char *mb = dup_wc_to_mb(DEFAULT_CODEPAGE, text, "?");
        SetWindowTextA(hwnd, mb);
        sfree(mb);
    }
}

static HINSTANCE hprev;

/*
 * Also, registering window classes has to be done in a fiddly way.
 */
#define SETUP_WNDCLASS(wndclass, classname) do {                        \
        wndclass.style = 0;                                             \
        wndclass.lpfnWndProc = WndProc;                                 \
        wndclass.cbClsExtra = 0;                                        \
        wndclass.cbWndExtra = 0;                                        \
        wndclass.hInstance = hinst;                                     \
        wndclass.hIcon = LoadIcon(hinst, MAKEINTRESOURCE(IDI_MAINICON)); \
        wndclass.hCursor = LoadCursor(NULL, IDC_IBEAM);                 \
        wndclass.hbrBackground = NULL;                                  \
        wndclass.lpszMenuName = NULL;                                   \
        wndclass.lpszClassName = classname;                             \
    } while (0)
wchar_t *terminal_window_class_w(void)
{
    static wchar_t *classname = NULL;
    if (!classname)
        classname = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
    if (!hprev) {
        WNDCLASSW wndclassw;
        SETUP_WNDCLASS(wndclassw, classname);
        RegisterClassW(&wndclassw);
    }
    return classname;
}
char *terminal_window_class_a(void)
{
    static char *classname = NULL;
    if (!classname)
        classname = dupcat(appname, ".ansi");
    if (!hprev) {
        WNDCLASSA wndclassa;
        SETUP_WNDCLASS(wndclassa, classname);
        RegisterClassA(&wndclassa);
    }
    return classname;
}

HINSTANCE hinst;
bool gui_start_main_window_only = false;

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{

    MSG msg;
    HRESULT hr;
    int guess_width, guess_height;

    dll_hijacking_protection();
    enable_dit();

    /* Load the UI translation table (if the user has one) before any
     * menu or dialog is built. */
    i18n_init();

    /* Application-wide preferences, likewise before the first menu is
     * built and before any keystroke can be interpreted. */
    gui_prefs_init();
    g_main_prefs = gui_prefs_conf();

    hinst = inst;
    hprev = prev;

    sk_init();

    init_common_controls();

    /* Set Explicit App User Model Id so that jump lists don't cause
       PuTTY to hang on to removable media. */

    set_explicit_app_user_model_id();

    /* Ensure a Maximize setting in Explorer doesn't maximise the
     * config box. */
    defuse_showwindow();

    init_winver();

    /*
     * If we're running a version of Windows that doesn't support
     * WM_MOUSEWHEEL, find out what message number we should be
     * using instead.
     */
    if (osMajorVersion < 4 ||
        (osMajorVersion == 4 && osPlatformId != VER_PLATFORM_WIN32_NT))
        wm_mousewheel = RegisterWindowMessage("MSWHEEL_ROLLMSG");

    init_help();

    init_winfuncs();

    setup_gui_timing();

    /* Keep asynchronous session and file-transfer work running while
     * ShinyDialogBox (e.g. the session configuration box) or a native
     * modal loop such as DialogBox or the title bar system menu is
     * open. */
    ShinyDialogBoxSetEventPump(frame_modal_pump);
    ShinyModalPumpSetHooks(frame_modal_pump_begin, frame_modal_pump_end);

    /*
     * Make sure the local secret key used to encrypt saved passwords
     * exists. This is normally the first time the program has run, so
     * this is where the key file is generated.
     */
    init_local_secret_key();

    WinGuiSeat *wgs = snew(WinGuiSeat);
    memset(wgs, 0, sizeof(*wgs));
    wgs_link(wgs);

    wgs->seat.vt = &win_seat_vt;
    wgs->logpolicy.vt = &win_gui_logpolicy_vt;
    wgs->termwin.vt = &windows_termwin_vt;

    wgs->caret_x = wgs->caret_y = -1;
    wgs->busy_status = BUSY_NOT;
    wgs->font_zoom = FONT_ZOOM_NORMAL;
    wgs->batch_input_target = true;

    wgs->conf = conf_new();

    /*
     * Initialize COM.
     */
    hr = CoInitialize(NULL);
    if (hr != S_OK && hr != S_FALSE) {
        char *str = dupprintf("%s Fatal Error", appname);
        MessageBox(NULL, "Failed to initialize COM subsystem",
                   str, MB_OK | MB_ICONEXCLAMATION);
        sfree(str);
        return 1;
    }

    /*
     * Process the command line.
     * (If the command line doesn't provide enough info to start a
     * session, this will detour via the config box.)
     */
    gui_term_process_cmdline(wgs->conf, cmdline);

    /*
     * Caption this session's tab with the name of the saved session it
     * was started from, if any ('putty -load name', a '@name' command
     * line, or a session picked in the configuration box). This is the
     * last moment at which the name is still known, since it isn't part
     * of the Conf.
     */
    wgs->tab_name = tab_name_from_session(settings_loaded_session_name());
    if (settings_loaded_session_name() && *settings_loaded_session_name())
        wgs->sessname = dupstr(settings_loaded_session_name());

    memset(&wgs->ucsdata, 0, sizeof(wgs->ucsdata));

    conf_cache_data(wgs);

    /*
     * Guess some defaults for the window size. This all gets
     * updated later, so we don't really care too much. However, we
     * do want the font width/height guesses to correspond to a
     * large font rather than a small one...
     */

    wgs->font_width = 10;
    wgs->font_height = 20;
    wgs->extra_width = 25;
    wgs->extra_height = 28;
    if (gui_start_main_window_only) {
        /*
         * Opening straight into an empty window: size the frame from
         * the configured font, so that opening the first session does
         * not change the window's size or proportions.
         */
        frame_default_size(&guess_width, &guess_height);
    } else {
        guess_width = wgs->extra_width + wgs->font_width * conf_get_int(
            wgs->conf, CONF_width);
        guess_height = wgs->extra_height + wgs->font_height * conf_get_int(
            wgs->conf, CONF_height);
    }
    {
        RECT r;
        get_fullscreen_rect(wgs, &r);
        if (guess_width > r.right - r.left)
            guess_width = r.right - r.left;
        if (guess_height > r.bottom - r.top)
            guess_height = r.bottom - r.top;
    }

    {
    /*
     * Create the tabbed frame window that hosts all sessions, at the
     * size and position it had when the application was last closed.
     */
    if (!tab_frame_hwnd) {
        tab_frame_hwnd = frame_create(guess_width, guess_height + tab_row_height());
        if (!tab_frame_hwnd)
            modalfatalbox("Unable to create frame window: %s",
                          win_strerror(GetLastError()));
        frame_build_menu();
    }

        /*
         * If the "open the main window by default" preference is on and
         * the command line did not ask for a session, show the frame
         * straight away with an empty tab strip; its "+" button opens
         * sessions.
         */
        if (gui_start_main_window_only) {
            /*
             * The message loop uses these dispatch pointers, which are
             * normally set up alongside the first terminal window.
             */
            unicode_window = true;
            sw_PeekMessage = PeekMessageW;
            sw_DispatchMessage = DispatchMessageW;
            sw_DefWindowProc = DefWindowProcW;
            wgs_cleanup(wgs);
            if (g_frame_start_maximised &&
                (show == SW_SHOWNORMAL || show == SW_SHOWDEFAULT))
                show = SW_SHOWMAXIMIZED;
            ShowWindow(tab_frame_hwnd, show);
            SetForegroundWindow(tab_frame_hwnd);
            goto main_loop;
        }

        /*
         * Deliberately without WS_VSCROLL: the session's scrollbar is a
         * window of its own (see pane_scrollbar), which the frame puts
         * beside the terminal and shortens at the top so that the tab
         * number above it costs the terminal no height.
         */
        int winmode = WS_CHILD;
        int exwinmode = 0;
        /* Tab child windows must be borderless: no caption, border,
         * resize frame or system-menu buttons, so they cannot be dragged
         * or resized independently within the frame. */
        winmode &= ~(WS_CAPTION | WS_BORDER | WS_THICKFRAME |
                     WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU |
                     WS_DLGFRAME);
        wchar_t *uappname = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        wgs->window_name = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        wgs->icon_name = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        if (conf_get_bool(wgs->conf, CONF_sunken_edge))
            exwinmode |= WS_EX_CLIENTEDGE;

#ifdef TEST_ANSI_WINDOW
        /* For developer testing of ANSI window support, pretend
         * CreateWindowExW failed */
        wgs->term_hwnd = NULL;
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
#else
        unicode_window = true;
        sw_PeekMessage = PeekMessageW;
        sw_DispatchMessage = DispatchMessageW;
        sw_DefWindowProc = DefWindowProcW;
        wgs->term_hwnd = CreateWindowExW(
            exwinmode, terminal_window_class_w(), uappname,
            winmode, 0, 0,
            guess_width, guess_height, tab_frame_hwnd, NULL, inst, (LPVOID)wgs);
#endif

#if defined LEGACY_WINDOWS || defined TEST_ANSI_WINDOW
        if (!wgs->term_hwnd && GetLastError() == ERROR_CALL_NOT_IMPLEMENTED) {
            /* Fall back to an ANSI window, swapping in all the ANSI
             * window message handling functions */
            unicode_window = false;
            sw_PeekMessage = PeekMessageA;
            sw_DispatchMessage = DispatchMessageA;
            sw_DefWindowProc = DefWindowProcA;
            wgs->term_hwnd = CreateWindowExA(
                exwinmode, terminal_window_class_a(), appname,
                winmode, 0, 0,
                guess_width, guess_height, tab_frame_hwnd, NULL, inst, (LPVOID)wgs);
        }
#endif

        if (!wgs->term_hwnd) {
            modalfatalbox("Unable to create terminal window: %s",
                          win_strerror(GetLastError()));
        }

        memset(&wgs->dpi_info, 0, sizeof(struct _dpi_info));
        init_dpi_info(wgs);
        sfree(uappname);
    }

    SetWindowLongPtr(wgs->term_hwnd, GWLP_USERDATA, (LONG_PTR)wgs);

    /*
     * Initialise the fonts, simultaneously correcting the guesses
     * for font_{width,height}.
     */
    init_fonts(wgs, 0, 0);

    /*
     * Prepare a logical palette.
     */
    init_palette(wgs);

    /*
     * Initialise the terminal. (We have to do this _after_
     * creating the window, since the terminal is the first thing
     * which will call schedule_timer(), which will in turn call
     * timer_change_notify() which will expect hwnd to exist.)
     */
    wgs->term = term_init(wgs->conf, &wgs->ucsdata, &wgs->termwin);
    setup_clipboards(wgs->term, wgs->conf);
    wgs->logctx = log_init(&wgs->logpolicy, wgs->conf);
    term_provide_logctx(wgs->term, wgs->logctx);
    term_size(wgs->term, conf_get_int(wgs->conf, CONF_height),
              conf_get_int(wgs->conf, CONF_width),
              conf_get_int(wgs->conf, CONF_savelines));

    /*
     * Correct the guesses for extra_{width,height}.
     */
    {
        RECT cr, wr;
        GetWindowRect(wgs->term_hwnd, &wr);
        GetClientRect(wgs->term_hwnd, &cr);
        wgs->offset_width = wgs->offset_height =
            conf_get_int(wgs->conf, CONF_window_border);
        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top +wgs->offset_height*2;
    }

    /*
     * Compute what size we _really_ want the window to be.
     */
    guess_width = wgs->extra_width + wgs->font_width * wgs->term->cols;
    guess_height = wgs->extra_height + wgs->font_height * wgs->term->rows;

    /*
     * Resize the window to that size, also repositioning it if it's extended
     * off the edge of a monitor.
     *
     * For tabbed child windows, the frame owns position and size; do not
     * use screen coordinates (which SetWindowPos interprets as relative to
     * the parent for a WS_CHILD window) to move the child.
     */
    if (!(GetWindowLongPtr(wgs->term_hwnd, GWL_STYLE) & WS_CHILD)) {
        /* Find the previous coordinates of the window */
        RECT winr;
        GetWindowRect(wgs->term_hwnd, &winr);

        int x = winr.left;
        int y = winr.top;

        /* Adjust them if necessary */
        RECT war;
        if (get_workingarea_rect(wgs, &war)) {
            /*
             * Try to ensure the window is entirely within the monitor's
             * working area, by adjusting its position if not.
             *
             * We first move it left, if it overlaps off the right side. Then
             * we move it right if it overlaps off the left side. This means
             * that if it's wider than the working area (so that some overlap
             * is unavoidable), we prefer to get its left edge in bounds than
             * its right edge. Similarly, we do the y checks in the same
             * order, privileging the top edge over the bottom.
             */
            if (x + guess_width > war.right)
                x = war.right - guess_width;
            if (x < war.left)
                x = war.left;
            if (y + guess_height > war.bottom)
                y = war.bottom - guess_height;
            if (y < war.top)
                y = war.top;
        }

        /* And set the window to the final size and position we've chosen */
        SetWindowPos(wgs->term_hwnd, NULL, x, y, guess_width, guess_height,
                    SWP_NOREDRAW | SWP_NOZORDER);
    }

    /*
     * Set up a caret bitmap, with no content.
     */
    {
        char *bits;
        int size = (wgs->font_width + 15) / 16 * 2 * wgs->font_height;
        bits = snewn(size, char);
        memset(bits, 0, size);
        wgs->caretbm = CreateBitmap(wgs->font_width, wgs->font_height,
                                    1, 1, bits);
        sfree(bits);
    }
    CreateCaret(wgs->term_hwnd, wgs->caretbm,
                wgs->font_width, wgs->font_height);

    /*
     * Initialise the scroll bar.
     */
    {
        SCROLLINFO si;

        si.cbSize = sizeof(si);
        si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
        si.nMin = 0;
        si.nMax = wgs->term->rows - 1;
        si.nPage = wgs->term->rows;
        si.nPos = 0;
        SetScrollInfo(wgs->term_hwnd, SB_VERT, &si, false);
    }

    /*
     * Prepare the mouse handler.
     */
    wgs->lastact = MA_NOTHING;
    wgs->lastbtn = MBT_NOTHING;
    wgs->dbltime = GetDoubleClickTime();

    /*
     * Set up the session-control options on the system menu.
     */
    {
        HMENU m;
        int j;
        char *str;

        wgs->popup_menus[SYSMENU].menu = GetSystemMenu(wgs->term_hwnd, false);
        wgs->popup_menus[CTXMENU].menu = CreatePopupMenu();

        for (j = 0; j < lenof(wgs->popup_menus); j++) {
            m = wgs->popup_menus[j].menu;
            menu_add(m, MF_ENABLED, IDM_COPY, "&Copy");
            menu_add(m, MF_ENABLED, IDM_SELALL, "Select All Text");
            menu_add(m, MF_ENABLED, IDM_PASTE, "&Paste");
        }

        wgs->savedsess_menu = CreateMenu();
        get_sesslist(&sesslist, false);   /* free any previous copy */
        get_sesslist(&sesslist, true);
        update_savedsess_menu(wgs);

        for (j = 0; j < lenof(wgs->popup_menus); j++) {
            m = wgs->popup_menus[j].menu;

            AppendMenu(m, MF_SEPARATOR, 0, 0);
            menu_add(m, MF_ENABLED, IDM_SHOWLOG, "&Event Log");
            AppendMenu(m, MF_SEPARATOR, 0, 0);
            menu_add(m, MF_ENABLED, IDM_NEWSESS, "Ne&w Session...");
            menu_add(m, MF_ENABLED, IDM_DUPSESS, "Duplicate Session");
            menu_add(m, MF_POPUP | MF_ENABLED, (UINT_PTR)wgs->savedsess_menu,
                     "Sa&ved Sessions");
            menu_add(m, MF_ENABLED, IDM_RECONF, "Chan&ge Settings...");
            AppendMenu(m, MF_SEPARATOR, 0, 0);
            menu_add(m, MF_ENABLED, IDM_COPYALL, "C&opy All to Clipboard");
            menu_add(m, MF_ENABLED, IDM_CLRSB, "C&lear Scrollback");
            menu_add(m, MF_ENABLED, IDM_RESET, "Rese&t Terminal");
            AppendMenu(m, MF_SEPARATOR, 0, 0);
            menu_add(m, (conf_get_int(wgs->conf, CONF_resize_action)
                         == RESIZE_DISABLED) ? MF_GRAYED : MF_ENABLED,
                     IDM_FULLSCREEN, "&Full Screen");
            AppendMenu(m, MF_SEPARATOR, 0, 0);
            if (has_help())
                menu_add(m, MF_ENABLED, IDM_HELP, "&Help");
            str = dupprintf("&About %s", appname);
            menu_add(m, MF_ENABLED, IDM_ABOUT, str);
            sfree(str);
        }
    }

    if (restricted_acl()) {
        lp_eventlog(&wgs->logpolicy, "Running with restricted process ACL");
    }

    /* Socket notifications go to the frame; see frame_create. */
    bool backend_started = start_backend(wgs);

    /*
     * Set up the initial input locale.
     */
    set_input_locale(wgs, GetKeyboardLayout(0));

    /*
     * Add this session as a tab in the frame, then show the frame.
     */
    tab_add(wgs);
    term_set_focus(wgs->term, true);
    UpdateWindow(wgs->term_hwnd);

    gui_terminal_ready(wgs->term_hwnd, &wgs->seat, wgs->backend);

    /*
     * A session whose connection could not be opened at all stays in
     * the strip as a dead tab, offering "Restart Session" and "Change
     * Settings...", rather than bringing the whole program down.
     */
    if (!backend_started)
        close_session(wgs);

    /*
     * Come up maximised if that is how the application was closed, but
     * only when the shell hasn't asked for some other initial state
     * (such as starting minimised).
     */
    if (g_frame_start_maximised &&
        (show == SW_SHOWNORMAL || show == SW_SHOWDEFAULT))
        show = SW_SHOWMAXIMIZED;

    ShowWindow(tab_frame_hwnd, show);
    SetForegroundWindow(tab_frame_hwnd);

    /*
     * If the startup configuration box was used to ask for a whole
     * folder of sessions to be opened, the first one is the session
     * above; start the rest in their own tabs now that the frame is up.
     */
    open_pending_batch_sessions();

  main_loop:
    while (1) {
        int n;
        DWORD timeout;

        if (toplevel_callback_pending() ||
            PeekMessage(&msg, NULL, 0, 0, PM_NOREMOVE)) {
            /*
             * If we have anything we'd like to do immediately, set
             * the timeout for MsgWaitForMultipleObjects to zero so
             * that we'll only do a quick check of our handles and
             * then get on with whatever that was.
             *
             * One such option is a pending toplevel callback. The
             * other is a non-empty Windows message queue, which you'd
             * think we could leave to MsgWaitForMultipleObjects to
             * check for us along with all the handles, but in fact we
             * can't because once PeekMessage in one iteration of this
             * loop has removed a message from the queue, the whole
             * queue is considered uninteresting by the next
             * invocation of MWFMO. So we check ourselves whether the
             * message queue is non-empty, and if so, set this timeout
             * to zero to ensure MWFMO doesn't block.
             */
            timeout = 0;
        } else {
            timeout = INFINITE;
            /*
             * The messages seem unreliable; especially if we're being
             * tricky. The terminal windows are children of the frame in
             * this build, so the window that holds the keyboard is
             * GetFocus(), not GetForegroundWindow() (which is the frame
             * itself): comparing against the latter would mark every
             * session as unfocused, leaving the active pane's cursor
             * hollow and never blinking.
             */
            if (tab_active >= 0 && tab_active < tab_count)
                term_set_focus(tab_list[tab_active]->term,
                               GetFocus() ==
                               tab_list[tab_active]->term_hwnd);
        }

        HandleWaitList *hwl = get_handle_wait_list();

        n = MsgWaitForMultipleObjects(hwl->nhandles, hwl->handles, false,
                                      timeout, QS_ALLINPUT);

        if ((unsigned)(n - WAIT_OBJECT_0) < (unsigned)hwl->nhandles)
            handle_wait_activate(hwl, n - WAIT_OBJECT_0);
        handle_wait_list_free(hwl);

        while (sw_PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                goto finished;         /* two-level break */

            HWND logbox = event_log_window();
            if (!(IsWindow(logbox) && IsDialogMessage(logbox, &msg))) {
                /*
                 * The terminal windows translate their keys themselves,
                 * so the loop normally never calls TranslateMessage.
                 * Ordinary edit controls (the batch input box, tunnel
                 * panel fields, quick input items and so on) do need
                 * their keystrokes translated into WM_CHAR. Enter is
                 * left to the edit box's own procedure, which either
                 * sends the text or inserts a line break.
                 */
                if (msg.message == WM_KEYDOWN && msg.wParam != VK_RETURN) {
                    wchar_t cls[16];

                    if ((g_batch_edit && msg.hwnd == g_batch_edit) ||
                        (GetClassNameW(msg.hwnd, cls,
                                       sizeof(cls) / sizeof(cls[0])) &&
                         _wcsicmp(cls, L"Edit") == 0))
                        TranslateMessage(&msg);
                }
                sw_DispatchMessage(&msg);
            }

            /*
             * The quick input items may only be used while the keyboard
             * focus is in a session terminal or the batch input box (or
             * on the quick input controls themselves, so a click can
             * complete). Recheck after every message, since focus can
             * move between child windows at any time.
             */
            quick_panel_update_enabled();

            /*
             * WM_NETEVENT messages seem to jump ahead of others in
             * the message queue. I'm not sure why; the docs for
             * PeekMessage mention that messages are prioritised in
             * some way, but I'm unclear on which priorities go where.
             *
             * Anyway, in practice I observe that WM_NETEVENT seems to
             * jump to the head of the queue, which means that if we
             * were to only process one message every time round this
             * loop, we'd get nothing but NETEVENTs if the server
             * flooded us with data, and stop responding to any other
             * kind of window message. So instead, we keep on round
             * this loop until we've consumed at least one message
             * that _isn't_ a NETEVENT, or run out of messages
             * completely (whichever comes first). And we don't go to
             * run_toplevel_callbacks (which is where the netevents
             * are actually processed, causing fresh NETEVENT messages
             * to appear) until we've done this.
             */
            if (msg.message != WM_NETEVENT)
                break;
        }

        run_toplevel_callbacks();
    }

  finished:
    cleanup_exit(msg.wParam);          /* this doesn't return... */
    return msg.wParam;                 /* ... but optimiser doesn't know */
}

static void wgs_cleanup(WinGuiSeat *wgs)
{
    /*
     * Drop everything that still holds a pointer to this session before
     * the memory goes away. Two kinds of thing can be in flight when a
     * tab is closed:
     *
     *  - a top-level callback (close_session, exit_callback) queued
     *    while some modal window - the configuration box, say - was
     *    holding up the main loop, and not yet run;
     *  - the bell/flash timer scheduled with this session as its
     *    context.
     *
     * Either would otherwise run against freed memory. The terminal and
     * the backend do the same for their own contexts.
     */
    delete_callbacks_for_context(wgs);
    expire_timer_context(wgs);

    if (wgs->backend)
        sftpgui_panel_close(wgs->backend);

    if (wgs->ldisc) {
        ldisc_free(wgs->ldisc);
        wgs->ldisc = NULL;
    }
    if (wgs->backend) {
        backend_free(wgs->backend);
        wgs->backend = NULL;
    }
    if (wgs->logctx) {
        log_free(wgs->logctx);
        wgs->logctx = NULL;
    }
    if (wgs->term) {
        term_free(wgs->term);
        wgs->term = NULL;
    }
    deinit_fonts(wgs);
    sfree(wgs->logpal);
    if (wgs->pal)
        DeleteObject(wgs->pal);
    if (wgs->window_name)
        sfree(wgs->window_name);
    if (wgs->icon_name)
        sfree(wgs->icon_name);
    if (wgs->tab_name)
        sfree(wgs->tab_name);
    sfree(wgs->sessname);
    if (wgs->savedsess_menu)
        DestroyMenu(wgs->savedsess_menu);
    if (wgs->specials_menu)
        DestroyMenu(wgs->specials_menu);
    if (wgs->batch_check) {
        if (IsWindow(wgs->batch_check))
            DestroyWindow(wgs->batch_check);
        wgs->batch_check = NULL;
    }
    if (wgs->vscroll) {
        if (IsWindow(wgs->vscroll))
            DestroyWindow(wgs->vscroll);
        wgs->vscroll = NULL;
    }
    if (wgs->popup_menus[CTXMENU].menu)
        DestroyMenu(wgs->popup_menus[CTXMENU].menu);
    /* The SYSMENU is the window's own system menu; let Windows free it. */
    if (wgs->conf)
        conf_free(wgs->conf);
    wgs_unlink(wgs);
    sfree(wgs);
}

/* ===== Tabbed multi-session support (added modification) ===== */

static POINT mpt(int x, int y)
{
    POINT p;
    p.x = x; p.y = y;
    return p;
}

/*
 * The DPI the tab strip is drawn at: that of the active session's
 * monitor, since the frame always sits on the same monitor as its
 * active terminal.
 */
static int tab_dpi(void)
{
    int dpi = 0;

    if (tab_active >= 0 && tab_active < tab_count &&
        tab_list && tab_list[tab_active])
        dpi = tab_list[tab_active]->dpi_info.cur_dpi.y;

    /*
     * With no session open there is no terminal to ask, so use the DPI
     * of the monitor the frame is actually on rather than the system
     * DPI. On a per-monitor-aware process those can differ (e.g. a 100%
     * monitor on a machine whose default scale is 125%), and the empty
     * window then draws its strip and panels at the wrong scale until a
     * session is opened and corrects it - a visible jump in proportions.
     */
    if (dpi <= 0 && tab_frame_hwnd && IsWindow(tab_frame_hwnd)) {
        if (p_GetDpiForWindow)
            dpi = (int)p_GetDpiForWindow(tab_frame_hwnd);
        if (dpi <= 0 && p_GetDpiForMonitor && p_MonitorFromWindow) {
            UINT dpiX, dpiY;
            HMONITOR mon = p_MonitorFromWindow(tab_frame_hwnd,
                                               MONITOR_DEFAULTTOPRIMARY);
            if (p_GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)
                == S_OK)
                dpi = (int)dpiY;
        }
    }

    if (dpi <= 0 && tab_frame_hwnd && IsWindow(tab_frame_hwnd)) {
        HDC hdc = GetDC(tab_frame_hwnd);
        dpi = GetDeviceCaps(hdc, LOGPIXELSY);
        ReleaseDC(tab_frame_hwnd, hdc);
    }

    return dpi > 0 ? dpi : 96;
}

/* Convert one of the 96-dpi tab metrics above into real pixels */
static int tab_scale(int px)
{
    return MulDiv(px, tab_dpi(), 96);
}

static int tab_row_height(void)
{
    return tab_scale(TAB_H);
}

/*
 * The font used for the tab labels and the "+" button, scaled to the
 * current DPI. Cached per DPI, and previous handles are deliberately
 * kept alive rather than deleted: a control may still hold one of them
 * (a relayout re-applies the new font, but a repaint can arrive first),
 * and drawing with a deleted HFONT makes Windows fall back to a default
 * device font, which on some systems looks quite different.
 */
static HFONT tab_label_font(void)
{
    static struct { int dpi; HFONT font; } cache[8];
    static int ncache = 0;
    int dpi = tab_dpi();
    int i;

    for (i = 0; i < ncache; i++)
        if (cache[i].dpi == dpi)
            return cache[i].font;

    {
        LOGFONTW lf;
        HFONT newfont;

        if (GetObjectW(GetStockObject(DEFAULT_GUI_FONT), sizeof(lf), &lf)) {
            lf.lfHeight = (lf.lfHeight < 0) ?
                -MulDiv(-lf.lfHeight, dpi, 96) :
                MulDiv(lf.lfHeight, dpi, 96);
            lf.lfWidth = 0;
        } else {
            memset(&lf, 0, sizeof(lf));
            lf.lfHeight = -MulDiv(9, dpi, 72);
            lf.lfCharSet = DEFAULT_CHARSET;
            wcscpy(lf.lfFaceName, L"Segoe UI");
        }

        newfont = CreateFontIndirectW(&lf);
        if (!newfont)
            return (HFONT)GetStockObject(DEFAULT_GUI_FONT);

        if (ncache < (int)lenof(cache)) {
            cache[ncache].dpi = dpi;
            cache[ncache].font = newfont;
            ncache++;
        }
        g_tab_font = newfont;
        g_tab_font_dpi = dpi;
        return newfont;
    }
}

/*
 * Work out the fixed caption for a tab opened from the saved session
 * called `sessname', or from no saved session if `sessname' is NULL.
 *
 * The name may have folder components in it (a session called
 * "prod/web-01" lives in the "prod" folder), but the tab is too narrow
 * to waste on the folder path, so only the last component is used.
 *
 * Returns NULL when the session wasn't started from a saved session,
 * in which case the tab falls back to the window title.
 */
static wchar_t *tab_name_from_session(const char *sessname)
{
    const char *slash;

    if (!sessname || !*sessname)
        return NULL;

    slash = strrchr(sessname, '/');
    if (slash)
        sessname = slash + 1;
    if (!*sessname)
        return NULL;

    return dup_mb_to_wc(DEFAULT_CODEPAGE, sessname);
}

/* The name a tab is captioned with, before any "[n]" suffix: the name
 * of the saved session the tab was opened from if there is one, else
 * the window title. Never NULL. */
static const wchar_t *tab_base_name(const WinGuiSeat *wgs)
{
    const wchar_t *name = wgs->tab_name;

    if (!name || !*name)
        name = wgs->window_name;
    return name ? name : L"";
}

/*
 * The ordinal for a new child session of the tab `up': one more than
 * the highest ordinal any open child of that tab already carries.
 * Ordinals are given out once, when a tab is created, and are otherwise
 * kept - in particular, dragging the tabs around the strip does not
 * renumber them, so a suffix always identifies the same child session.
 * The only way a tab loses its ordinal is by ceasing to be a child at
 * all (see tab_drop_shared_identity).
 */
static int next_child_index(WinGuiSeat *up)
{
    int n = 0;

    for (int i = 0; i < tab_count; i++) {
        int d = tab_list[i]->dup_index;

        if (d > n && tab_list[i]->share_parent == up)
            n = d;
    }
    return n + 1;
}

/*
 * A "Duplicate channel" tab is presented as a child session only for as
 * long as it really is one. The dedicated listening socket it attached
 * to is named after the upstream that owned it and a counter that is
 * never reused, so once that connection has gone, the name can never be
 * dialled again: a reconnect makes a connection of its own instead.
 * Forget the dead name, so the reconnect doesn't try to attach to a
 * socket that cannot exist, and the ordinal, so the tab is no longer
 * captioned as a child session.
 */
static void tab_drop_shared_identity(WinGuiSeat *wgs)
{
    if (!wgs->share_parent && wgs->dup_index <= 0 &&
        !*conf_get_str(wgs->conf, CONF_ssh_share_pipe))
        return;

    conf_set_str(wgs->conf, CONF_ssh_share_pipe, "");
    if (wgs->share_parent || wgs->dup_index > 0) {
        wgs->share_parent = NULL;
        wgs->dup_index = 0;
        tab_relayout();
    }
}

/*
 * Compose the caption of tab idx: its 1-based number (so the tabs can
 * be told apart at a glance) followed by the name of the saved session
 * the tab was opened from. That name never changes, unlike the window
 * title, which the remote shell can rewrite at any time with an OSC
 * 0/2 escape; a tab whose session wasn't opened from a saved one shows
 * the window title as before.
 *
 * A tab opened by "Duplicate channel" says which tab it reuses the
 * connection of, and which of that tab's child sessions it is, in
 * square brackets after the name: "name [parent:child]" (see
 * share_parent and dup_index). The parent part is worked out here,
 * from that tab's current position, so it follows the parent around
 * when the tabs are reordered.
 *
 * Nothing about the text depends on whether the tab is the active one:
 * the active tab is indicated by its background instead (see the
 * WM_PAINT handler), so that switching tabs cannot change how wide any
 * tab is.
 */
static void tab_label(int idx, wchar_t *buf, size_t buflen)
{
    WinGuiSeat *wgs = tab_list[idx];
    const wchar_t *name = tab_base_name(wgs);
    int parent = wgs->share_parent ? tab_find(wgs->share_parent) : -1;

    if (parent >= 0 && wgs->dup_index > 0)
        _snwprintf(buf, buflen, L"%d: %s [%d:%d]", idx + 1, name,
                   parent + 1, wgs->dup_index);
    else
        _snwprintf(buf, buflen, L"%d: %s", idx + 1, name);
    buf[buflen - 1] = L'\0';
}

static int tab_strip_height(void)
{
    return g_strip_h > 0 ? g_strip_h : tab_row_height();
}

/*
 * Height of the strip left free above every session window. The frame
 * paints the window's tab number in it, directly above the top of the
 * window's scrollbar, so that a pane can be matched with its tab (and
 * with the Ctrl+<digit> that switches to it) at a glance.
 */
static int pane_number_height(void)
{
    return tab_scale(PANE_NUM_H);
}

/* ===== Batch input panel (added modification) =====
 *
 * A strip along the bottom of the frame, shown when the Preferences
 * option asks for it: checkboxes select which tabs receive the text,
 * and a multiline edit box holds the text to broadcast. Enter or
 * Ctrl+Enter (whichever the Preferences option selects) sends it to
 * every ticked tab, just as if it had been typed into each session.
 */

/* Send the text in the batch input box to every ticked tab. Each line
 * break becomes a carriage return (what Enter sends to a terminal), and
 * a final one is added if missing, so the text is submitted the way a
 * typed command would be. The box is then cleared. */
static void batch_input_send(void)
{
    int len, i, outlen = 0;
    wchar_t *text, *out, *p;

    if (!g_batch_edit || !IsWindow(g_batch_edit))
        return;
    len = GetWindowTextLengthW(g_batch_edit);
    if (len <= 0)
        return;

    text = snewn(len + 2, wchar_t);
    GetWindowTextW(g_batch_edit, text, len + 1);
    text[len] = L'\0';

    out = snewn(len + 2, wchar_t);
    for (p = text; *p; p++) {
        if (*p == L'\r') {
            if (p[1] == L'\n')
                p++;
            out[outlen++] = L'\r';
        } else if (*p == L'\n') {
            out[outlen++] = L'\r';
        } else {
            out[outlen++] = *p;
        }
    }
    if (outlen > 0 && out[outlen - 1] != L'\r')
        out[outlen++] = L'\r';

    if (outlen > 0) {
        for (i = 0; i < tab_count; i++) {
            WinGuiSeat *w = tab_list[i];
            bool saved_no_bracketed;

            if (!w || !w->batch_input_target || !w->term || !w->backend)
                continue;
            /*
             * Send the text the way a paste is fed to the terminal: it
             * gets converted to the session's input encoding, and the
             * line breaks count as Return keypresses (so they also end
             * lines in modes with local line editing). Bracketed paste
             * is suppressed for the moment so that the text really is
             * submitted rather than just placed in the shell's editor.
             */
            saved_no_bracketed = w->term->no_bracketed_paste;
            w->term->no_bracketed_paste = true;
            term_do_paste(w->term, out, outlen);
            w->term->no_bracketed_paste = saved_no_bracketed;
        }
        SetWindowTextW(g_batch_edit, L"");
    }

    sfree(text);
    sfree(out);
}

/* Should the Enter key as currently modified send the batch input? */
static bool batch_send_chord(bool ctrl)
{
    return ctrl == conf_get_bool(main_prefs(),
                                 CONF_pref_batch_input_send_ctrl_enter);
}

/*
 * Window procedure of the batch input edit box. Enter either sends the
 * text or inserts a line break, depending on which chord the
 * Preferences option made the send key.
 */
static WNDPROC g_batch_edit_oldproc = NULL;
static LRESULT CALLBACK batch_edit_proc(HWND hwnd, UINT message,
                                        WPARAM wParam, LPARAM lParam)
{
    if (message == WM_SETFOCUS) {
        /* Remember that typing was going here (see g_last_input_hwnd). */
        g_last_input_hwnd = hwnd;
    }
    if (message == WM_KEYDOWN && wParam == VK_RETURN) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

        if (batch_send_chord(ctrl)) {
            batch_input_send();
        } else {
            SendMessageW(hwnd, EM_REPLACESEL, TRUE, (LPARAM)L"\r\n");
        }
        return 0;
    }
    return CallWindowProcW(g_batch_edit_oldproc, hwnd, message,
                           wParam, lParam);
}

/* Create the text box on first use. */
static void batch_panel_create_edit(void)
{
    if (g_batch_edit || !tab_frame_hwnd)
        return;
    g_batch_edit = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_MULTILINE | ES_LEFT |
        ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL,
        0, 0, 100, 40, tab_frame_hwnd, NULL, hinst, NULL);
    if (g_batch_edit) {
        SendMessageW(g_batch_edit, WM_SETFONT,
                     (WPARAM)tab_label_font(), FALSE);
        g_batch_edit_oldproc = (WNDPROC)(LONG_PTR)SetWindowLongPtrW(
            g_batch_edit, GWLP_WNDPROC, (LONG_PTR)batch_edit_proc);
    }
}

/* How many tabs are ticked to receive the batch input. */
static int batch_selected_count(void)
{
    int n = 0;

    for (int i = 0; i < tab_count; i++)
        if (tab_list[i] && tab_list[i]->batch_input_target)
            n++;
    return n;
}

/* Gray out the batch input box when no session is selected for it. */
static void batch_panel_update_enabled(void)
{
    if (g_batch_edit && IsWindow(g_batch_edit))
        EnableWindow(g_batch_edit, batch_selected_count() > 0);
}

/* The caption shown to the left of the text box, as a wide string. */
static wchar_t *batch_caption_wide(void)
{
    return dup_mb_to_wc(CP_UTF8, i18n_or("Batch input:"));
}

/*
 * Lay out the batch input panel for the right-hand area starting at
 * `x0' and `cw' wide, whose bottom edge is `ch' from the top of the
 * frame, creating its controls if needed, and set g_batch_h to the
 * height it takes from the bottom (0 when the panel is hidden). Called
 * from tab_update_layout so the panel follows tab changes and resizes.
 */
static void batch_panel_layout(int x0, int cw, int ch)
{
    bool show = conf_get_bool(main_prefs(), CONF_pref_batch_input_show);
    int i, pad, row_h, gap, edit_h, x, y, width, panel_top, panel_h;
    int chk_x[MAX_TABS], chk_y[MAX_TABS], chk_w[MAX_TABS];
    HDC hdc;
    HFONT oldfont;
    wchar_t *caption;
    SIZE sz;
    int capw;
    TEXTMETRICW tm;

    if (!tab_frame_hwnd)
        return;

    if (!show) {
        for (i = 0; i < tab_count; i++) {
            WinGuiSeat *w = tab_list[i];

            if (w->batch_check)
                ShowWindow(w->batch_check, SW_HIDE);
        }
        if (g_batch_edit)
            ShowWindow(g_batch_edit, SW_HIDE);
        g_batch_h = 0;
        SetRectEmpty(&g_batch_label_rect);
        return;
    }

    batch_panel_create_edit();

    hdc = GetDC(tab_frame_hwnd);
    oldfont = SelectObject(hdc, tab_label_font());
    GetTextMetricsW(hdc, &tm);

    pad = tab_scale(4);
    gap = tab_scale(4);
    row_h = tab_scale(18);
    if (row_h < tm.tmHeight + tab_scale(4))
        row_h = tm.tmHeight + tab_scale(4);
    edit_h = tab_scale(36);
    if (edit_h < row_h + tab_scale(8))
        edit_h = row_h + tab_scale(8);

    /* The checkboxes, in tab order, wrapping onto further rows. */
    x = x0 + pad;
    y = pad;
    for (i = 0; i < tab_count; i++) {
        WinGuiSeat *w = tab_list[i];
        wchar_t label[1024];
        wchar_t cur[1024];
        SIZE tsz;
        int box_w;

        if (!w->batch_check) {
            tab_label(i, label, lenof(label));
            w->batch_check = CreateWindowExW(
                0, L"BUTTON", label,
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                0, 0, 10, row_h, tab_frame_hwnd, NULL, hinst, NULL);
            if (w->batch_check) {
                SetWindowLongPtrW(w->batch_check, GWLP_USERDATA, (LONG_PTR)w);
                SendMessageW(w->batch_check, WM_SETFONT,
                             (WPARAM)tab_label_font(), FALSE);
            }
        }
        if (!w->batch_check) {
            chk_x[i] = chk_y[i] = 0;
            chk_w[i] = 0;
            continue;
        }

        tab_label(i, label, lenof(label));
        GetWindowTextW(w->batch_check, cur, lenof(cur));
        if (wcscmp(cur, label))
            SetWindowTextW(w->batch_check, label);
        SendMessageW(w->batch_check, BM_SETCHECK,
                     w->batch_input_target ? BST_CHECKED : BST_UNCHECKED, 0);

        GetTextExtentPoint32W(hdc, label, (int)wcslen(label), &tsz);
        box_w = tsz.cx + tab_scale(22);
        if (box_w < tab_scale(40))
            box_w = tab_scale(40);
        if (box_w > cw - 2 * pad)
            box_w = cw - 2 * pad;
        if (box_w < 1)
            box_w = 1;
        if (x > x0 + pad && x + box_w > x0 + cw - pad) {
            x = x0 + pad;
            y += row_h;
        }
        chk_x[i] = x;
        chk_y[i] = y;
        chk_w[i] = box_w;
        x += box_w + gap;
    }
    y += row_h + gap;

    /* Caption and text box on the row below the checkboxes. */
    caption = batch_caption_wide();
    if (caption)
        GetTextExtentPoint32W(hdc, caption, (int)wcslen(caption), &sz);
    else
        sz.cx = 0;
    capw = sz.cx + tab_scale(6);
    sfree(caption);

    panel_h = y + edit_h + pad;
    panel_top = ch - panel_h;
    if (panel_top < 0)
        panel_top = 0;
    g_batch_h = ch - panel_top;
    if (g_batch_h < 0)
        g_batch_h = 0;

    for (i = 0; i < tab_count; i++) {
        WinGuiSeat *w = tab_list[i];

        if (!w->batch_check || chk_w[i] <= 0)
            continue;
        SetWindowPos(w->batch_check, NULL,
                     chk_x[i], panel_top + chk_y[i], chk_w[i], row_h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(w->batch_check, NULL, TRUE);
        ShowWindow(w->batch_check, SW_SHOW);
    }

    g_batch_label_rect.left = x0 + pad;
    g_batch_label_rect.right = x0 + pad + capw;
    g_batch_label_rect.top = panel_top + y;
    g_batch_label_rect.bottom = panel_top + y + edit_h;

    if (g_batch_edit) {
        width = cw - (pad + capw + gap) - pad;
        if (width < 1)
            width = 1;
        SetWindowPos(g_batch_edit, NULL, x0 + pad + capw + gap, panel_top + y,
                     width, edit_h, SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(g_batch_edit, NULL, TRUE);
        ShowWindow(g_batch_edit, SW_SHOW);
    }

    batch_panel_update_enabled();

    SelectObject(hdc, oldfont);
    ReleaseDC(tab_frame_hwnd, hdc);
}

/* Paint the batch input panel's caption (the controls paint themselves). */
static void batch_panel_paint(HDC hdc)
{
    HFONT oldf;
    wchar_t *caption;

    if (g_batch_h <= 0 || !tab_frame_hwnd)
        return;
    caption = batch_caption_wide();
    if (!caption)
        return;

    oldf = SelectObject(hdc, tab_label_font());
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, GetSysColor(COLOR_BTNTEXT));
    DrawTextW(hdc, caption, -1, &g_batch_label_rect,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(hdc, oldf);
    sfree(caption);
}

/* Re-apply the Preferences settings to the panel (called after the
 * Preferences dialogue is accepted). */
static void batch_panel_refresh(void)
{
    if (!tab_frame_hwnd)
        return;
    tab_relayout();
}

/* ===== Quick input panel (added modification) =====
 *
 * Two rows along the bottom of the frame, below the batch input panel:
 * the upper one holds the active session's own quick input items, and the
 * lower one the global items shared by every window. Each item is a
 * snippet of text the user defines; picking one sends it to whatever had
 * the keyboard - a session's pane, or the batch input box - without a
 * line break, so that it can still be corrected (or completed) before it
 * is submitted.
 *
 * The items are kept in the order the user gave them. As many of them as
 * fit across the frame get a button of their own, in that order; the ones
 * that do not fit are listed in the drop-down at the right-hand end, so a
 * narrow window still offers every item. The button on the left opens the
 * box that edits the set and reorders it.
 */

#define QUICK_MAX 99               /* most items we keep */

struct quick_input {
    char *name;                    /* what its button or list entry says */
    char *text;                    /* what picking it sends (UTF-8) */
};

/*
 * There are two of these rows. The lower one, `global', is the same set
 * of items in every window and is kept in the preferences folder. The
 * upper one, `session', belongs to the active session: its items are
 * saved in that session's configuration folder, so each saved session has
 * a set of its own, and a session started without a saved name has none.
 */
struct quick_row {
    char *sessname;                /* session key, or NULL for the global row */
    Conf *conf;                    /* the session's config, or NULL */
    char *source;                  /* global row: last loaded CONF_pref_quick_input */
    struct quick_input *items;
    int count;
    bool loaded;                   /* items read from storage yet? */
    bool dirty;                    /* the row's contents need redoing */
    int height;                    /* height taken from the bottom */
    HWND edit_btn;
    HWND *btns;                    /* one button per item that fits */
    int btn_count;                 /* how many of those have been made */
    int shown;                     /* how many are on show at the moment */
    HWND combo;
    bool combo_shown;              /* is the drop-down up just now? */
    RECT label_rect;               /* where the caption goes */
    int items_enabled;             /* -1 until first applied */
    int edit_enabled;              /* -1 until first applied */
};

static struct quick_row g_quick_rows[2];
#define g_quick_global (g_quick_rows[0])
#define g_quick_session (g_quick_rows[1])
static bool g_quick_inited = false;
static int g_quick_h = 0;             /* height both rows take together */
static int g_quick_glob_h = 0;        /* height of the lower (global) row */
static int g_quick_disabled = -1;     /* active session disconnected? */

static void quick_row_init(struct quick_row *r)
{
    r->sessname = NULL;
    r->conf = NULL;
    r->source = NULL;
    r->combo_shown = false;
    r->shown = 0;
    r->btn_count = 0;
    r->items = NULL;
    r->btns = NULL;
    r->count = 0;
    r->loaded = false;
    r->dirty = true;
    r->height = 0;
    r->edit_btn = NULL;
    r->combo = NULL;
    r->items_enabled = -1;
    r->edit_enabled = -1;
    SetRectEmpty(&r->label_rect);
}

/* Read the stored items. Called on first use, and when the editor opens. */
static void quick_inputs_load(struct quick_row *r)
{
    const char *value;
    char **names = NULL, **texts = NULL;
    int count = 0;

    if (r->loaded)
        return;
    r->loaded = true;
    r->dirty = true;

    if (r == &g_quick_global) {
        /* The global items live in the preferences Conf as
         * CONF_pref_quick_input, in the same encoded format as a
         * session's CONF_quick_input. */
        value = conf_get_str(main_prefs(), CONF_pref_quick_input);
        sfree(r->source);
        r->source = dupstr(value);
    } else {
        /* The session row reads its items out of the session's config. */
        if (!r->conf)
            return;
        value = conf_get_str(r->conf, CONF_quick_input);
    }

    quick_input_list_decode(value, &names, &texts, &count);
    for (int i = 0; i < count && r->count < QUICK_MAX; i++) {
        r->items = sresize(r->items, r->count + 1, struct quick_input);
        r->items[r->count].name = names[i];
        r->items[r->count].text = texts[i];
        r->count++;
    }
    /* Free anything past the cap (or every entry if none were kept). */
    for (int i = r->count; i < count; i++) {
        sfree(names[i]);
        sfree(texts[i]);
    }
    sfree(names);
    sfree(texts);
}

/* Write the items back into the session's config and save it. */
static void quick_inputs_save(struct quick_row *r)
{
    strbuf *sb;

    if (r == &g_quick_global) {
        /* Store in the preferences Conf, which keeps the shared items in
         * the same encoded format as a session's CONF_quick_input. */
        char **names = snewn(r->count, char *);
        char **texts = snewn(r->count, char *);
        char *value;

        for (int i = 0; i < r->count; i++) {
            names[i] = r->items[i].name;
            texts[i] = r->items[i].text;
        }
        value = quick_input_list_encode(names, texts, r->count);
        conf_set_str(main_prefs(), CONF_pref_quick_input, value);
        sfree(r->source);
        r->source = dupstr(value);
        gui_prefs_save(main_prefs());
        sfree(value);
        sfree(names);
        sfree(texts);
        return;
    }

    if (!r->conf || !r->sessname || !*r->sessname)
        return;                    /* nowhere to keep a nameless session's set */

    /* Build the name/text arrays the encoder wants. */
    {
        char **names = snewn(r->count, char *);
        char **texts = snewn(r->count, char *);
        char *value;

        for (int i = 0; i < r->count; i++) {
            names[i] = r->items[i].name;
            texts[i] = r->items[i].text;
        }
        value = quick_input_list_encode(names, texts, r->count);
        conf_set_str(r->conf, CONF_quick_input, value);
        sfree(value);
        sfree(names);
        sfree(texts);
    }

    /* Persist the session's config, so the change survives a restart. */
    {
        char *errmsg = save_settings(r->sessname, r->conf);
        if (errmsg)
            sfree(errmsg);
    }
}

/*
 * The `Change Settings' box applies its edits to the very same Conf the
 * active session already holds (its pointer never changes), so the
 * session quick input row can't tell from the pointer that its
 * CONF_quick_input has been rewritten. After such an Apply we drop the
 * cached items and lay the row out again, which re-reads them.
 */
static void quick_session_row_reload(void)
{
    int i;

    for (i = 0; i < g_quick_session.count; i++) {
        sfree(g_quick_session.items[i].name);
        sfree(g_quick_session.items[i].text);
    }
    sfree(g_quick_session.items);
    g_quick_session.items = NULL;
    g_quick_session.count = 0;
    g_quick_session.loaded = false;
    g_quick_session.dirty = true;
    tab_relayout();
}

/* True if the shared quick input field in the preferences Conf differs
 * from what the global row last loaded. */
static bool quick_global_needs_reload(void)
{
    const char *cur;

    if (!g_quick_inited || !g_quick_global.loaded)
        return false;
    cur = conf_get_str(main_prefs(), CONF_pref_quick_input);
    return !g_quick_global.source ||
        strcmp(g_quick_global.source, cur) != 0;
}

/* Drop the cached shared items so the next layout reloads them. */
static void quick_global_clear(void)
{
    for (int i = 0; i < g_quick_global.count; i++) {
        sfree(g_quick_global.items[i].name);
        sfree(g_quick_global.items[i].text);
    }
    sfree(g_quick_global.items);
    sfree(g_quick_global.source);
    g_quick_global.items = NULL;
    g_quick_global.source = NULL;
    g_quick_global.count = 0;
    g_quick_global.loaded = false;
    g_quick_global.dirty = true;
}

/*
 * The shared items were changed outside the bottom panel (by the
 * Preferences dialogue's Quick Input page). Reload them only if the
 * preferences Conf's quick input field actually changed.
 */
void win_quick_input_refresh(void)
{
    if (!quick_global_needs_reload())
        return;
    quick_global_clear();
    tab_relayout();
}

/* Replace the item at `idx', which must be in range. */
static void quick_input_set(struct quick_row *r, int idx, const char *name,
                            const char *text)
{
    sfree(r->items[idx].name);
    r->items[idx].name = dupstr(name);
    sfree(r->items[idx].text);
    r->items[idx].text = dupstr(text);
    r->dirty = true;
}

/* Add an item at the end of the list; returns its index, or -1 when the
 * list is full. */
static int quick_input_add(struct quick_row *r, const char *name,
                           const char *text)
{
    if (r->count >= QUICK_MAX)
        return -1;

    r->items = sresize(r->items, r->count + 1, struct quick_input);
    r->items[r->count].name = dupstr(name);
    r->items[r->count].text = dupstr(text);
    r->dirty = true;
    return r->count++;
}

/* Remove the item at `idx'. */
static void quick_input_delete_at(struct quick_row *r, int idx)
{
    if (idx < 0 || idx >= r->count)
        return;

    sfree(r->items[idx].name);
    sfree(r->items[idx].text);
    for (int i = idx; i + 1 < r->count; i++)
        r->items[i] = r->items[i + 1];
    r->count--;
    r->dirty = true;
}

/* Move the item at `from' to `to', shifting the ones in between. */
static void quick_input_move(struct quick_row *r, int from, int to)
{
    struct quick_input moved;

    if (from == to || from < 0 || from >= r->count ||
        to < 0 || to >= r->count)
        return;

    moved = r->items[from];
    if (from < to) {
        for (int i = from; i < to; i++)
            r->items[i] = r->items[i + 1];
    } else {
        for (int i = from; i > to; i--)
            r->items[i] = r->items[i - 1];
    }
    r->items[to] = moved;
    r->dirty = true;
}

/*
 * Send `text' to whatever has the keyboard. If the batch input box is
 * where the caret is, the text goes into it, so that it can be sent to
 * several sessions at once; otherwise it goes to the pane being typed
 * into - or, when the keyboard is on the panel itself, to the active
 * session.
 */
static void quick_input_apply(const char *text)
{
    WinGuiSeat *w = NULL;
    HWND target;
    wchar_t *wtext;

    if (!text || !*text || !tab_frame_hwnd)
        return;
    if (quick_panel_active_disconnected())
        return;

    /*
     * Where the text goes is where the keyboard was before the user
     * reached for the panel: the panel's own buttons take the focus as
     * soon as they are clicked, so it is remembered separately (see
     * g_last_input_hwnd) rather than read from GetFocus().
     */
    target = g_last_input_hwnd;

    if (g_batch_h > 0 && g_batch_edit && IsWindowVisible(g_batch_edit) &&
        target == g_batch_edit) {
        wtext = dup_mb_to_wc(CP_UTF8, text);
        if (wtext) {
            SendMessageW(g_batch_edit, EM_REPLACESEL, TRUE, (LPARAM)wtext);
            sfree(wtext);
        }
        SetFocus(g_batch_edit);
        return;
    }

    for (int i = 0; i < tab_count; i++)
        if (tab_list[i]->term_hwnd == target)
            w = tab_list[i];
    if (!w && tab_active >= 0 && tab_active < tab_count)
        w = tab_list[tab_active];
    if (!w || !w->term || !w->backend || w->session_closed)
        return;

    /*
     * Feed it to the terminal the way a paste is fed: it is converted to
     * the session's input encoding, and it is not bracketed, so that the
     * session's line editor really receives the characters.
     */
    wtext = dup_mb_to_wc(CP_UTF8, text);
    if (!wtext)
        return;
    {
        bool saved_no_bracketed = w->term->no_bracketed_paste;

        w->term->no_bracketed_paste = true;
        term_do_paste(w->term, wtext, wcslen(wtext));
        w->term->no_bracketed_paste = saved_no_bracketed;
    }
    sfree(wtext);

    /* Leave the caret where the text went, so typing can carry on. */
    SetFocus(w->term_hwnd);
}

/* Is the keyboard focus somewhere quick input may send text to? */
static bool quick_panel_focus_ok(void)
{
    HWND f = GetFocus();

    if (!f)
        return false;
    if (g_batch_edit && f == g_batch_edit)
        return true;
    for (int i = 0; i < tab_count; i++)
        if (tab_list[i] && tab_list[i]->term_hwnd == f)
            return true;
    /*
     * Clicking one of the quick input controls moves the focus to it
     * before the click finishes, so keep them active while focus is on
     * them; picking an item hands the focus back afterwards.
     */
    for (int r = 0; r < 2; r++) {
        struct quick_row *row = &g_quick_rows[r];

        if (row->combo && (f == row->combo || IsChild(row->combo, f)))
            return true;
        for (int i = 0; i < row->btn_count; i++)
            if (row->btns[i] && f == row->btns[i])
                return true;
    }
    return false;
}

/*
 * True if the active tab's session is disconnected and cannot accept
 * input. With no active tab at all this returns false: the session row is
 * hidden then, while the shared row remains usable.
 */
static bool quick_panel_active_disconnected(void)
{
    WinGuiSeat *w;

    if (tab_active < 0 || tab_active >= tab_count || !tab_list[tab_active])
        return false;
    w = tab_list[tab_active];
    return !w->backend || w->session_closed;
}

/*
 * Enable the quick input item buttons and drop-down only while the
 * keyboard focus is in a session terminal or the batch input box.
 * The "Edit..." buttons are normally left enabled, but when the active
 * session is disconnected every control in both rows - including the
 * edit buttons - is greyed out and unusable.
 */
static void quick_panel_update_enabled(void)
{
    bool disconnected = quick_panel_active_disconnected();
    bool ok = !disconnected && quick_panel_focus_ok();
    int want = ok ? 1 : 0;
    int edit_want = disconnected ? 0 : 1;

    if (g_quick_disabled != (disconnected ? 1 : 0)) {
        g_quick_disabled = disconnected ? 1 : 0;
        if (tab_frame_hwnd) {
            for (int r = 0; r < 2; r++) {
                struct quick_row *row = &g_quick_rows[r];

                if (row->height > 0 && !IsRectEmpty(&row->label_rect))
                    InvalidateRect(tab_frame_hwnd, &row->label_rect, FALSE);
            }
        }
    }

    for (int r = 0; r < 2; r++) {
        struct quick_row *row = &g_quick_rows[r];

        if (row->edit_enabled != edit_want) {
            row->edit_enabled = edit_want;
            if (row->edit_btn && IsWindow(row->edit_btn))
                EnableWindow(row->edit_btn, edit_want);
        }
        if (row->items_enabled == want)
            continue;
        row->items_enabled = want;

        for (int i = 0; i < row->btn_count; i++)
            if (row->btns[i] && IsWindow(row->btns[i]))
                EnableWindow(row->btns[i], ok);
        if (row->combo && IsWindow(row->combo))
            EnableWindow(row->combo, ok);
    }
}

/* Make a row's fixed controls, once. */
static void quick_panel_create(struct quick_row *row)
{
    wchar_t *label;

    if (!tab_frame_hwnd)
        return;

    if (!row->edit_btn) {
        label = i18n_lookup_w("Edit...");
        if (!label)
            label = dup_mb_to_wc(DEFAULT_CODEPAGE, "Edit...");
        row->edit_btn = CreateWindowExW(
            0, L"BUTTON", label ? label : L"",
            WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 10, 10, tab_frame_hwnd, NULL, hinst, NULL);
        sfree(label);
        if (row->edit_btn)
            SendMessageW(row->edit_btn, WM_SETFONT,
                         (WPARAM)tab_label_font(), FALSE);
    }

    if (!row->combo) {
        row->combo = CreateWindowExW(
            0, L"COMBOBOX", NULL,
            WS_CHILD | WS_TABSTOP | CBS_DROPDOWNLIST | CBS_HASSTRINGS |
            WS_VSCROLL,
            0, 0, 10, 100, tab_frame_hwnd, NULL, hinst, NULL);
        if (row->combo)
            SendMessageW(row->combo, WM_SETFONT,
                         (WPARAM)tab_label_font(), FALSE);
        row->items_enabled = -1;
    }
}

/* Make sure there is a button for the first `n' items. */
static HWND quick_item_button(struct quick_row *row, int n)
{
    if (n >= row->btn_count) {
        int old = row->btn_count;

        row->btns = sresize(row->btns, n + 1, HWND);
        for (int i = old; i <= n; i++) {
            row->btns[i] = CreateWindowExW(
                0, L"BUTTON", L"",
                WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                0, 0, 10, 10, tab_frame_hwnd, NULL, hinst, NULL);
            if (row->btns[i])
                SendMessageW(row->btns[i], WM_SETFONT,
                             (WPARAM)tab_label_font(), FALSE);
        }
        row->btn_count = n + 1;
        row->items_enabled = -1;
    }
    return row->btns[n];
}

/* Put the items that have no button into the drop-down list. */
static void quick_combo_fill(struct quick_row *row, int first)
{
    int i;

    if (!row->combo)
        return;

    SendMessageW(row->combo, CB_RESETCONTENT, 0, 0);
    for (i = first; i < row->count; i++) {
        wchar_t *wname = dup_mb_to_wc(CP_UTF8, row->items[i].name);
        LRESULT pos;

        if (!wname)
            continue;
        pos = SendMessageW(row->combo, CB_ADDSTRING, 0, (LPARAM)wname);
        if (pos != CB_ERR)
            SendMessageW(row->combo, CB_SETITEMDATA, pos, (LPARAM)i);
        sfree(wname);
    }
    /*
     * Nothing stays selected: picking the same item twice has to send it
     * twice, and a selection left behind would not.
     */
    SendMessageW(row->combo, CB_SETCURSEL, (WPARAM)-1, 0);
}

/* Take one row off the screen. */
static void quick_row_hide(struct quick_row *row)
{
    int i;

    if (row->edit_btn)
        ShowWindow(row->edit_btn, SW_HIDE);
    for (i = 0; i < row->btn_count; i++)
        if (row->btns[i])
            ShowWindow(row->btns[i], SW_HIDE);
    if (row->combo)
        ShowWindow(row->combo, SW_HIDE);

    row->shown = 0;
    row->combo_shown = false;
    row->height = 0;
    SetRectEmpty(&row->label_rect);
}

/* The caption shown at the left-hand end of a row, as a wide string. */
static wchar_t *quick_caption_wide(struct quick_row *row)
{
    if (row == &g_quick_session)
        return dup_mb_to_wc(CP_UTF8, i18n_or("Session quick input:"));
    return dup_mb_to_wc(CP_UTF8, i18n_or("Shared quick input:"));
}

/*
 * Place one row's item buttons between `x0' and `limit', with their top at
 * `y' and height `btn_h'. Returns how many were shown.
 */
static int quick_place_buttons(struct quick_row *row, HDC hdc, int x0,
                               int limit, int y, int btn_h, int gap)
{
    int x = x0, shown = 0;

    for (int i = 0; i < row->count; i++) {
        wchar_t *wname = dup_mb_to_wc(CP_UTF8, row->items[i].name);
        SIZE sz;
        int w;

        if (!wname)
            break;
        GetTextExtentPoint32W(hdc, wname, (int)wcslen(wname), &sz);
        w = sz.cx + tab_scale(22);
        if (w < tab_scale(36))
            w = tab_scale(36);
        if (x + w > limit) {
            sfree(wname);
            break;
        }

        if (!quick_item_button(row, i)) {
            sfree(wname);
            break;
        }
        SetWindowTextW(row->btns[i], wname);
        SetWindowPos(row->btns[i], NULL, x, y, w, btn_h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(row->btns[i], SW_SHOW);
        InvalidateRect(row->btns[i], NULL, TRUE);
        x += w + gap;
        shown++;
        sfree(wname);
    }

    /* Buttons left over from a wider window go away again. */
    for (int i = shown; i < row->btn_count; i++)
        if (row->btns[i])
            ShowWindow(row->btns[i], SW_HIDE);

    return shown;
}

/*
 * Lay one row out across a strip `cw' wide whose bottom edge is at
 * `bottom'. The row reads: the caption, then the items in their own order
 * - each with a button just as wide as its name needs - then the drop-down
 * of the items that did not fit, and the "Edit..." button at the very end.
 * When every item fits, there is nothing left over and the drop-down is
 * not shown at all, so the buttons get its width. Returns the height used.
 */
static int quick_row_layout(struct quick_row *row, int x0, int cw, int bottom)
{
    bool need_combo;
    int pad, btn_h, gap, x, y, edit_w, combo_w, capw, limit, shown;
    wchar_t *caption;
    SIZE sz;
    HDC hdc;
    HFONT oldfont;
    TEXTMETRICW tm;

    quick_inputs_load(row);

    quick_panel_create(row);

    pad = tab_scale(4);
    gap = tab_scale(4);

    hdc = GetDC(tab_frame_hwnd);
    oldfont = SelectObject(hdc, tab_label_font());
    GetTextMetricsW(hdc, &tm);

    btn_h = tab_scale(20);
    if (btn_h < tm.tmHeight + tab_scale(6))
        btn_h = tm.tmHeight + tab_scale(6);

    row->height = btn_h + 2 * pad;
    y = bottom - row->height + pad;

    /*
     * Keep the row's controls using the current DPI's font. The font is
     * rebuilt when the window moves to a monitor of another scale, and
     * a re-layout is the natural moment to hand the new one over (the
     * panel is not a child of any tab, so a tab switch alone would
     * otherwise leave it with the old one).
     */
    {
        HFONT font = tab_label_font();
        int j;

        if (row->edit_btn && IsWindow(row->edit_btn))
            SendMessageW(row->edit_btn, WM_SETFONT, (WPARAM)font, FALSE);
        if (row->combo && IsWindow(row->combo))
            SendMessageW(row->combo, WM_SETFONT, (WPARAM)font, FALSE);
        for (j = 0; j < row->btn_count; j++)
            if (row->btns[j] && IsWindow(row->btns[j]))
                SendMessageW(row->btns[j], WM_SETFONT, (WPARAM)font, FALSE);
    }

    /* Leftmost: the caption for the row. */
    caption = quick_caption_wide(row);
    if (caption)
        GetTextExtentPoint32W(hdc, caption, (int)wcslen(caption), &sz);
    else
        sz.cx = 0;
    capw = sz.cx + tab_scale(6);
    sfree(caption);

    row->label_rect.left = x0 + pad;
    row->label_rect.right = x0 + pad + capw;
    row->label_rect.top = y;
    row->label_rect.bottom = y + btn_h;

    /*
     * Rightmost: the button that opens the item editor. Its width is
     * whatever its own label needs - "Edit..." is not the same length in
     * every language, and the label is drawn in the tab font - plus room
     * for the button's frame.
     */
    edit_w = tab_scale(52);
    if (row->edit_btn) {
        wchar_t label[128];

        GetWindowTextW(row->edit_btn, label, lenof(label));
        label[lenof(label) - 1] = L'\0';
        GetTextExtentPoint32W(hdc, label, (int)wcslen(label), &sz);
        if (sz.cx + tab_scale(22) > edit_w)
            edit_w = sz.cx + tab_scale(22);

        SetWindowPos(row->edit_btn, NULL, x0 + cw - pad - edit_w, y,
                     edit_w, btn_h, SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(row->edit_btn, SW_SHOW);
        InvalidateRect(row->edit_btn, NULL, TRUE);
    }

    /* The items take everything between the caption and the button. */
    x = x0 + pad + capw + gap;
    limit = x0 + cw - pad - edit_w - gap;
    shown = quick_place_buttons(row, hdc, x, limit, y, btn_h, gap);

    /*
     * If they all fit there is nothing for the drop-down to offer, and it
     * stays off the screen altogether. Otherwise it takes its own column
     * just before the edit button, and the items are laid out again in
     * what is left.
     */
    need_combo = (shown < row->count);
    if (need_combo) {
        combo_w = tab_scale(150);
        if (combo_w > (cw - 2 * pad) / 3)
            combo_w = (cw - 2 * pad) / 3;
        if (combo_w < tab_scale(60))
            combo_w = tab_scale(60);

        limit -= combo_w + gap;
        shown = quick_place_buttons(row, hdc, x, limit, y, btn_h, gap);

        if (row->combo) {
            SetWindowPos(row->combo, NULL,
                         x0 + cw - pad - edit_w - gap - combo_w, y,
                         combo_w, btn_h + tab_scale(140),
                         SWP_NOZORDER | SWP_NOACTIVATE);
            ShowWindow(row->combo, SW_SHOW);
            InvalidateRect(row->combo, NULL, TRUE);
        }
    } else if (row->combo) {
        ShowWindow(row->combo, SW_HIDE);
    }

    SelectObject(hdc, oldfont);
    ReleaseDC(tab_frame_hwnd, hdc);

    /*
     * The drop-down holds whatever did not fit. It is rebuilt only when
     * that changes, so that an open list is not reset by an unrelated
     * relayout.
     */
    if (row->dirty || need_combo != row->combo_shown || shown != row->shown)
        quick_combo_fill(row, need_combo ? shown : row->count);

    row->combo_shown = need_combo;
    row->shown = shown;
    row->dirty = false;

    return row->height;
}

/*
 * Lay both rows out in the strip of the frame `cw' wide whose bottom edge
 * is at `ch', and set g_quick_h to the height the pair takes from the
 * bottom (0 when hidden). The session row sits above the global one.
 *
 * Called from tab_update_layout, which then puts the batch input panel
 * above them.
 */
static void quick_panel_layout(int x0, int cw, int ch)
{
    bool show = conf_get_bool(main_prefs(), CONF_pref_quick_input_show);
    bool have_session;
    const char *active_sess;
    Conf *session_conf;
    int ses_h, glob_h;

    if (!tab_frame_hwnd)
        return;

    if (!g_quick_inited) {
        quick_row_init(&g_quick_global);
        quick_row_init(&g_quick_session);
        g_quick_inited = true;
    }

    /* Pick up any change to the shared items made in the preferences Conf
     * (e.g. reloaded from disk or saved by the Preferences dialogue). */
    if (quick_global_needs_reload())
        quick_global_clear();

    /*
     * The session row follows the active tab: its items come out of that
     * session's own config (CONF_quick_input). When the tab or its config
     * changes, the row is re-read. With no usable active tab there is no
     * session to offer items for, so the whole session row stays hidden
     * (no caption, items or edit button).
     */
    have_session = (tab_active >= 0 && tab_active < tab_count &&
                    tab_list[tab_active] != NULL);
    active_sess = have_session ? tab_list[tab_active]->sessname : NULL;
    session_conf = have_session ? tab_list[tab_active]->conf : NULL;
    if ((active_sess != g_quick_session.sessname &&
         (active_sess == NULL || g_quick_session.sessname == NULL ||
          strcmp(active_sess, g_quick_session.sessname))) ||
        session_conf != g_quick_session.conf) {
        for (int i = 0; i < g_quick_session.count; i++) {
            sfree(g_quick_session.items[i].name);
            sfree(g_quick_session.items[i].text);
        }
        sfree(g_quick_session.items);
        sfree(g_quick_session.sessname);
        g_quick_session.items = NULL;
        g_quick_session.count = 0;
        g_quick_session.sessname = active_sess ? dupstr(active_sess) : NULL;
        g_quick_session.conf = session_conf;
        g_quick_session.loaded = false;
        g_quick_session.dirty = true;
    }

    if (!show) {
        quick_row_hide(&g_quick_global);
        quick_row_hide(&g_quick_session);
        g_quick_h = 0;
        g_quick_glob_h = 0;
        return;
    }

    /* The global row is the lower one, against the frame's bottom edge. */
    glob_h = quick_row_layout(&g_quick_global, x0, cw, ch);

    /* The session row sits directly above it, unless the active tab is
     * unavailable (e.g. all tabs closed); then it is hidden entirely. */
    if (have_session) {
        ses_h = quick_row_layout(&g_quick_session, x0, cw, ch - glob_h);
    } else {
        quick_row_hide(&g_quick_session);
        ses_h = 0;
    }

    g_quick_h = glob_h + ses_h;
    g_quick_glob_h = glob_h;
    quick_panel_update_enabled();
}

/* Paint a quick input row's caption (the controls paint themselves). */
static void quick_row_paint(struct quick_row *row, HDC hdc)
{
    HFONT oldf;
    wchar_t *caption;

    if (!tab_frame_hwnd || row->height <= 0)
        return;
    caption = quick_caption_wide(row);
    if (!caption)
        return;

    oldf = SelectObject(hdc, tab_label_font());
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, GetSysColor(g_quick_disabled == 1 ?
                                  COLOR_GRAYTEXT : COLOR_BTNTEXT));
    DrawTextW(hdc, caption, -1, &row->label_rect,
              DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(hdc, oldf);
    sfree(caption);
}

static void quick_panel_paint(HDC hdc)
{
    if (!tab_frame_hwnd)
        return;
    quick_row_paint(&g_quick_session, hdc);
    quick_row_paint(&g_quick_global, hdc);
}

/* ===== Tunnel management panel =====
 *
 * Shares the left-hand partition of the main window with the file
 * transfer panel, so the two are mutually exclusive. For an SSH session
 * it offers the same port-forwarding controls as the configuration
 * box's Tunnels page, applying changes to the active session; any other
 * session gets an "unsupported" placeholder.
 */

#define TUNNEL_PANEL_WIDTH 300

#define TUN_ID_LACCEPT     3201
#define TUN_ID_RACCEPT     3202
#define TUN_ID_LBL_PORTS   3203
#define TUN_ID_REMOVE      3204
#define TUN_ID_LIST        3205
#define TUN_ID_LBL_ADD     3206
#define TUN_ID_LBL_SRC     3207
#define TUN_ID_SOURCE      3208
#define TUN_ID_ADD         3209
#define TUN_ID_LBL_DST     3210
#define TUN_ID_DEST        3211
#define TUN_ID_RAD_LOCAL   3212
#define TUN_ID_RAD_REMOTE  3213
#define TUN_ID_RAD_DYNAMIC 3214
#define TUN_ID_RAD_AUTO    3215
#define TUN_ID_RAD_V4      3216
#define TUN_ID_RAD_V6      3217

static HWND g_tunnel_hwnd = NULL;
static bool g_tunnel_visible = false;
static bool g_tunnel_supported = false;
static bool g_tunnel_contents_valid = false;
static WinGuiSeat *g_tunnel_wgs = NULL;
static HWND g_tun_laccept, g_tun_raccept, g_tun_list, g_tun_remove;
static HWND g_tun_source, g_tun_dest, g_tun_add;
static HWND g_tun_rad_local, g_tun_rad_remote, g_tun_rad_dynamic;
static HWND g_tun_rad_auto, g_tun_rad_v4, g_tun_rad_v6;

static void tunnel_panel_place_controls(void);
static void tunnel_panel_create_controls(void);

/* Height of the strip at the top of the left-hand partition that says
 * which panel is currently on show. */
static int side_panel_header_height(void)
{
    return tab_scale(24);
}

static wchar_t *tunnel_text_w(const char *english)
{
    wchar_t *w = i18n_lookup_w(english);

    if (!w)
        w = dup_mb_to_wc(CP_UTF8, english);
    return w;
}

static void tunnel_panel_apply_backend(void)
{
    if (g_tunnel_wgs && g_tunnel_wgs->conf && g_tunnel_wgs->backend)
        backend_reconfig(g_tunnel_wgs->backend, g_tunnel_wgs->conf);
}

static void tunnel_list_add(const char *key, const char *val)
{
    char *line;
    wchar_t *w;

    if (!strcmp(val, "D")) {
        char *p;

        line = dupstr(key);
        p = strchr(line, 'L');
        if (p)
            *p = 'D';              /* dynamic forwards display as D... */
    } else {
        line = dupprintf("%s  ->  %s", key, val);
    }
    w = dup_mb_to_wc(DEFAULT_CODEPAGE, line);
    if (w) {
        SendMessageW(g_tun_list, LB_ADDSTRING, 0, (LPARAM)w);
        sfree(w);
    }
    sfree(line);
}

/* Size the listbox's horizontal scroll range so long forwarding entries
 * can be scrolled into view instead of being clipped. */
static void tunnel_list_update_extent(void)
{
    int count = (int)SendMessageW(g_tun_list, LB_GETCOUNT, 0, 0);
    int maxw = 0, i;
    HDC hdc;
    HFONT oldf;

    if (count == LB_ERR || count < 0)
        count = 0;
    hdc = GetDC(g_tun_list);
    oldf = (HFONT)SelectObject(hdc, tab_label_font());
    for (i = 0; i < count; i++) {
        int len = (int)SendMessageW(g_tun_list, LB_GETTEXTLEN, i, 0);

        if (len > 0) {
            wchar_t *w = snewn(len + 1, wchar_t);

            if (SendMessageW(g_tun_list, LB_GETTEXT, i,
                             (LPARAM)w) != LB_ERR) {
                SIZE sz;
                if (GetTextExtentPoint32W(hdc, w, len, &sz) &&
                    sz.cx > maxw)
                    maxw = sz.cx;
            }
            sfree(w);
        }
    }
    SelectObject(hdc, oldf);
    ReleaseDC(g_tun_list, hdc);
    if (maxw > 0)
        maxw += tab_scale(8);
    SendMessageW(g_tun_list, LB_SETHORIZONTALEXTENT, maxw, 0);
}

/* Fill the panel's controls from the active session's configuration,
 * or hide them and show the "unsupported" placeholder. */
static void tunnel_panel_refresh_contents(void)
{
    static const int ids[] = {
        TUN_ID_LACCEPT, TUN_ID_RACCEPT, TUN_ID_LBL_PORTS, TUN_ID_REMOVE,
        TUN_ID_LIST, TUN_ID_LBL_ADD, TUN_ID_LBL_SRC, TUN_ID_SOURCE,
        TUN_ID_ADD, TUN_ID_LBL_DST, TUN_ID_DEST, TUN_ID_RAD_LOCAL,
        TUN_ID_RAD_REMOTE, TUN_ID_RAD_DYNAMIC, TUN_ID_RAD_AUTO,
        TUN_ID_RAD_V4, TUN_ID_RAD_V6,
    };
    WinGuiSeat *wgs = g_tunnel_wgs;
    bool supported = (wgs && wgs->conf &&
                      conf_get_int(wgs->conf, CONF_protocol) == PROT_SSH);
    int i;

    g_tunnel_supported = supported;
    if (!g_tunnel_hwnd || !IsWindow(g_tunnel_hwnd))
        return;

    for (i = 0; i < (int)lenof(ids); i++) {
        HWND h = GetDlgItem(g_tunnel_hwnd, ids[i]);

        if (h)
            ShowWindow(h, supported ? SW_SHOWNA : SW_HIDE);
    }

    if (supported) {
        char *key, *val;

        SendMessageW(g_tun_laccept, BM_SETCHECK,
                     conf_get_bool(wgs->conf, CONF_lport_acceptall) ?
                     BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(g_tun_raccept, BM_SETCHECK,
                     conf_get_bool(wgs->conf, CONF_rport_acceptall) ?
                     BST_CHECKED : BST_UNCHECKED, 0);

        SendMessageW(g_tun_list, LB_RESETCONTENT, 0, 0);
        for (val = conf_get_str_strs(wgs->conf, CONF_portfwd, NULL, &key);
             val != NULL;
             val = conf_get_str_strs(wgs->conf, CONF_portfwd, key, &key))
            tunnel_list_add(key, val);
        tunnel_list_update_extent();
        tunnel_panel_place_controls();
    }

    InvalidateRect(g_tunnel_hwnd, NULL, TRUE);
}

static void tunnel_panel_create_controls(void);

static HWND tunnel_make_control(const wchar_t *cls, const char *english_text,
                                DWORD style, DWORD exstyle, int id)
{
    wchar_t *wtext = english_text ? tunnel_text_w(english_text) : NULL;
    HWND h = CreateWindowExW(exstyle, cls, wtext ? wtext : L"",
                             WS_CHILD | WS_VISIBLE | style,
                             0, 0, 10, 10, g_tunnel_hwnd,
                             (HMENU)(INT_PTR)id, hinst, NULL);

    if (h)
        SendMessageW(h, WM_SETFONT, (WPARAM)tab_label_font(), FALSE);
    sfree(wtext);
    return h;
}

static void tunnel_place(int id, int x, int y, int w, int h)
{
    HWND ctl = GetDlgItem(g_tunnel_hwnd, id);

    if (ctl)
        SetWindowPos(ctl, NULL, x, y, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
}

static int tunnel_text_width(HDC hdc, const char *english)
{
    wchar_t *w = tunnel_text_w(english);
    SIZE sz;

    sz.cx = sz.cy = 0;
    if (w) {
        GetTextExtentPoint32W(hdc, w, (int)wcslen(w), &sz);
        sfree(w);
    }
    return sz.cx;
}

static void tunnel_panel_place_controls(void)
{
    RECT rc;
    int W, H, p, gap, row_h, edit_h, btn_w, lbl_w, cw, y, bottom, list_h, rw;
    int src_w, dst_w, rem_w, add_w, text_h;
    HDC hdc;
    HFONT oldf;
    TEXTMETRICW tm;

    if (!g_tunnel_hwnd || !IsWindow(g_tunnel_hwnd))
        return;
    GetClientRect(g_tunnel_hwnd, &rc);
    W = rc.right;
    H = rc.bottom;
    if (W < 40 || H < 40)
        return;

    /*
     * Size everything from the scaled tab font so labels and controls
     * are not clipped or overlapping at high DPI.
     */
    hdc = GetDC(g_tunnel_hwnd);
    oldf = SelectObject(hdc, tab_label_font());
    GetTextMetricsW(hdc, &tm);
    text_h = tm.tmHeight;
    p = tab_scale(8);
    gap = tab_scale(4);
    row_h = tab_scale(18);
    if (row_h < text_h + tab_scale(4))
        row_h = text_h + tab_scale(4);
    edit_h = row_h + tab_scale(2);

    rem_w = tunnel_text_width(hdc, "Remove");
    add_w = tunnel_text_width(hdc, "Add");
    btn_w = (rem_w > add_w ? rem_w : add_w) + tab_scale(18);
    if (btn_w < tab_scale(48))
        btn_w = tab_scale(48);

    src_w = tunnel_text_width(hdc, "Source port");
    dst_w = tunnel_text_width(hdc, "Destination");
    lbl_w = (src_w > dst_w ? src_w : dst_w) + tab_scale(4);

    SelectObject(hdc, oldf);
    ReleaseDC(g_tunnel_hwnd, hdc);

    if (lbl_w > W / 2)
        lbl_w = W / 2;
    cw = W - 2 * p;
    if (cw < 20)
        cw = 20;

    y = p;
    tunnel_place(TUN_ID_LACCEPT, p, y, cw, row_h);
    y += row_h + gap;
    tunnel_place(TUN_ID_RACCEPT, p, y, cw, row_h);
    y += row_h + gap + gap;

    tunnel_place(TUN_ID_LBL_PORTS, p, y, cw - btn_w - gap, row_h);
    tunnel_place(TUN_ID_REMOVE, W - p - btn_w, y, btn_w, row_h);
    y += row_h + gap;

    bottom = row_h + gap + edit_h + gap + edit_h + gap +
        row_h + gap + row_h + p;
    list_h = H - y - gap - bottom;
    if (list_h < row_h * 3)
        list_h = row_h * 3;
    tunnel_place(TUN_ID_LIST, p, y, cw, list_h);
    y += list_h + gap;

    tunnel_place(TUN_ID_LBL_ADD, p, y, cw, row_h);
    y += row_h + gap;
    tunnel_place(TUN_ID_LBL_SRC, p, y, lbl_w, edit_h);
    tunnel_place(TUN_ID_SOURCE, p + lbl_w + gap, y,
                 cw - lbl_w - gap - btn_w - gap, edit_h);
    tunnel_place(TUN_ID_ADD, W - p - btn_w, y, btn_w, edit_h);
    y += edit_h + gap;
    tunnel_place(TUN_ID_LBL_DST, p, y, lbl_w, edit_h);
    tunnel_place(TUN_ID_DEST, p + lbl_w + gap, y, cw - lbl_w - gap, edit_h);
    y += edit_h + gap;

    rw = cw / 3;
    tunnel_place(TUN_ID_RAD_LOCAL, p, y, rw, row_h);
    tunnel_place(TUN_ID_RAD_REMOTE, p + rw, y, rw, row_h);
    tunnel_place(TUN_ID_RAD_DYNAMIC, p + 2 * rw, y, rw, row_h);
    y += row_h + gap;
    tunnel_place(TUN_ID_RAD_AUTO, p, y, rw, row_h);
    tunnel_place(TUN_ID_RAD_V4, p + rw, y, rw, row_h);
    tunnel_place(TUN_ID_RAD_V6, p + 2 * rw, y, rw, row_h);
}

static void tunnel_panel_remove_forwarding(void)
{
    WinGuiSeat *wgs = g_tunnel_wgs;
    int sel;
    char *key;

    if (!wgs || !wgs->conf)
        return;
    sel = (int)SendMessageW(g_tun_list, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) {
        MessageBeep(MB_OK);
        return;
    }
    key = conf_get_str_nthstrkey(wgs->conf, CONF_portfwd, sel);
    if (key) {
        conf_del_str_str(wgs->conf, CONF_portfwd, key);
        tunnel_panel_apply_backend();
        tunnel_panel_refresh_contents();
    }
}

static void tunnel_panel_add_forwarding(void)
{
    WinGuiSeat *wgs = g_tunnel_wgs;
    wchar_t *wsrc, *wdst;
    char *src, *dst, *key, *val;
    const char *family, *type;
    bool dynamic, remote;
    HWND h;

    if (!wgs || !wgs->conf)
        return;

    wsrc = GetDlgItemTextW_alloc(g_tunnel_hwnd, TUN_ID_SOURCE);
    wdst = GetDlgItemTextW_alloc(g_tunnel_hwnd, TUN_ID_DEST);
    src = dup_wc_to_mb(DEFAULT_CODEPAGE, wsrc ? wsrc : L"", "?");
    dst = dup_wc_to_mb(DEFAULT_CODEPAGE, wdst ? wdst : L"", "?");
    sfree(wsrc);
    sfree(wdst);

    if (!*src) {
        message_box_i18n(tab_frame_hwnd,
                         "You need to specify a source port number",
                         "PuTTY", MB_ICONWARNING | MB_OK);
        goto out;
    }

    h = GetDlgItem(g_tunnel_hwnd, TUN_ID_RAD_DYNAMIC);
    dynamic = h && SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
    h = GetDlgItem(g_tunnel_hwnd, TUN_ID_RAD_REMOTE);
    remote = !dynamic && h &&
        SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;

    if (!dynamic && (!*dst || !strchr(dst, ':'))) {
        message_box_i18n(tab_frame_hwnd,
                         "You need to specify a destination address\n"
                         "in the form \"host.name:port\"",
                         "PuTTY", MB_ICONWARNING | MB_OK);
        goto out;
    }

    h = GetDlgItem(g_tunnel_hwnd, TUN_ID_RAD_V4);
    if (h && SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED) {
        family = "4";
    } else {
        h = GetDlgItem(g_tunnel_hwnd, TUN_ID_RAD_V6);
        family = (h && SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED) ?
            "6" : "";
    }
    type = dynamic ? "L" : remote ? "R" : "L";
    key = dupcat(family, type, src);
    val = dynamic ? dupstr("D") : dupstr(dst);

    if (conf_get_str_str_opt(wgs->conf, CONF_portfwd, key)) {
        message_box_i18n(tab_frame_hwnd, "Specified forwarding already exists",
                         "PuTTY", MB_ICONWARNING | MB_OK);
    } else {
        conf_set_str_str(wgs->conf, CONF_portfwd, key, val);
        tunnel_panel_apply_backend();
        tunnel_panel_refresh_contents();
    }
    sfree(key);
    sfree(val);
  out:
    sfree(src);
    sfree(dst);
}

static LRESULT CALLBACK TunnelPanelProc(HWND hwnd, UINT message,
                                        WPARAM wParam, LPARAM lParam)
{
    switch (message) {
      case WM_SIZE:
        if (hwnd == g_tunnel_hwnd)
            tunnel_panel_place_controls();
        return 0;

      case WM_CTLCOLORSTATIC:
      case WM_CTLCOLORBTN:
        SetBkColor((HDC)wParam, GetSysColor(COLOR_BTNFACE));
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);

      case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;

        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, GetSysColorBrush(COLOR_BTNFACE));
        if (!g_tunnel_supported && g_tunnel_wgs) {
            HFONT oldf = SelectObject(hdc, tab_label_font());
            wchar_t *w = dup_mb_to_wc(CP_UTF8, "不支持");

            if (w) {
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, GetSysColor(COLOR_BTNTEXT));
                DrawTextW(hdc, w, -1, &rc,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE |
                          DT_NOPREFIX);
                sfree(w);
            }
            SelectObject(hdc, oldf);
        }
        EndPaint(hwnd, &ps);
        return 0;
      }

      case WM_COMMAND: {
        int id = LOWORD(wParam);

        if (HIWORD(wParam) == BN_CLICKED) {
            if (id == TUN_ID_LACCEPT || id == TUN_ID_RACCEPT) {
                WinGuiSeat *wgs = g_tunnel_wgs;

                if (wgs && wgs->conf) {
                    HWND ctl = GetDlgItem(hwnd, id);
                    bool checked = ctl &&
                        SendMessageW(ctl, BM_GETCHECK, 0, 0) == BST_CHECKED;

                    conf_set_bool(wgs->conf,
                                  id == TUN_ID_LACCEPT ?
                                  CONF_lport_acceptall : CONF_rport_acceptall,
                                  checked);
                    tunnel_panel_apply_backend();
                }
                return 0;
            }
            if (id == TUN_ID_REMOVE) {
                tunnel_panel_remove_forwarding();
                return 0;
            }
            if (id == TUN_ID_ADD) {
                tunnel_panel_add_forwarding();
                return 0;
            }
        }
        return 0;
      }
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

static void tunnel_panel_create_controls(void)
{
    g_tun_laccept = tunnel_make_control(
        L"BUTTON", "Local ports accept connections from other hosts",
        BS_AUTOCHECKBOX | WS_TABSTOP, 0, TUN_ID_LACCEPT);
    g_tun_raccept = tunnel_make_control(
        L"BUTTON", "Remote ports do the same (SSH-2 only)",
        BS_AUTOCHECKBOX | WS_TABSTOP, 0, TUN_ID_RACCEPT);
    tunnel_make_control(L"STATIC", "Forwarded ports:",
                        SS_LEFT | SS_CENTERIMAGE, 0, TUN_ID_LBL_PORTS);
    g_tun_remove = tunnel_make_control(
        L"BUTTON", "Remove", BS_PUSHBUTTON | WS_TABSTOP, 0, TUN_ID_REMOVE);
    g_tun_list = tunnel_make_control(
        L"LISTBOX", NULL,
        LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_HSCROLL |
        WS_TABSTOP, WS_EX_CLIENTEDGE, TUN_ID_LIST);
    tunnel_make_control(L"STATIC", "Add new forwarded port:",
                        SS_LEFT | SS_CENTERIMAGE, 0, TUN_ID_LBL_ADD);
    tunnel_make_control(L"STATIC", "Source port",
                        SS_LEFT | SS_CENTERIMAGE, 0, TUN_ID_LBL_SRC);
    g_tun_source = tunnel_make_control(
        L"EDIT", "", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE,
        TUN_ID_SOURCE);
    g_tun_add = tunnel_make_control(
        L"BUTTON", "Add", BS_PUSHBUTTON | WS_TABSTOP, 0, TUN_ID_ADD);
    tunnel_make_control(L"STATIC", "Destination",
                        SS_LEFT | SS_CENTERIMAGE, 0, TUN_ID_LBL_DST);
    g_tun_dest = tunnel_make_control(
        L"EDIT", "", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE,
        TUN_ID_DEST);

    g_tun_rad_local = tunnel_make_control(
        L"BUTTON", "Local", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
        0, TUN_ID_RAD_LOCAL);
    g_tun_rad_remote = tunnel_make_control(
        L"BUTTON", "Remote", BS_AUTORADIOBUTTON | WS_TABSTOP,
        0, TUN_ID_RAD_REMOTE);
    g_tun_rad_dynamic = tunnel_make_control(
        L"BUTTON", "Dynamic", BS_AUTORADIOBUTTON | WS_TABSTOP,
        0, TUN_ID_RAD_DYNAMIC);
    g_tun_rad_auto = tunnel_make_control(
        L"BUTTON", "Auto", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,
        0, TUN_ID_RAD_AUTO);
    g_tun_rad_v4 = tunnel_make_control(
        L"BUTTON", "IPv4", BS_AUTORADIOBUTTON | WS_TABSTOP,
        0, TUN_ID_RAD_V4);
    g_tun_rad_v6 = tunnel_make_control(
        L"BUTTON", "IPv6", BS_AUTORADIOBUTTON | WS_TABSTOP,
        0, TUN_ID_RAD_V6);

    SendMessageW(g_tun_rad_local, BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(g_tun_rad_auto, BM_SETCHECK, BST_CHECKED, 0);
}

static void tunnel_panel_create(HWND parent)
{
    static bool registered = false;

    if (!registered) {
        WNDCLASSW wc;

        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = TunnelPanelProc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"PuTTYTunnelPanel";
        if (!RegisterClassW(&wc))
            return;
        registered = true;
    }

    g_tunnel_hwnd = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"PuTTYTunnelPanel", L"",
        WS_CHILD | WS_CLIPCHILDREN,
        0, 0, 10, 10, parent, NULL, hinst, NULL);
    if (!g_tunnel_hwnd)
        return;
    tunnel_panel_create_controls();
    tunnel_panel_place_controls();
}

/* Re-read the active session's tunnel settings into the controls; used
 * after the session's configuration changes elsewhere. */
static void tunnel_panel_reload(void)
{
    if (!g_tunnel_visible || !g_tunnel_hwnd || !IsWindow(g_tunnel_hwnd))
        return;
    tunnel_panel_refresh_contents();
}

/*
 * Place the tunnel panel over the shared left partition and refresh its
 * contents for the active session, or hide it when rc is NULL.
 */
static void tunnel_panel_layout(WinGuiSeat *wgs, const RECT *rc)
{
    if (!g_tunnel_visible || !rc || !tab_frame_hwnd) {
        if (g_tunnel_hwnd && IsWindow(g_tunnel_hwnd))
            ShowWindow(g_tunnel_hwnd, SW_HIDE);
        g_tunnel_contents_valid = false;
        return;
    }

    if (!g_tunnel_hwnd || !IsWindow(g_tunnel_hwnd)) {
        tunnel_panel_create(tab_frame_hwnd);
        if (!g_tunnel_hwnd)
            return;
    }

    if (!g_tunnel_contents_valid || g_tunnel_wgs != wgs) {
        bool changed = (g_tunnel_wgs != wgs);

        g_tunnel_wgs = wgs;
        if (changed) {
            SetWindowTextW(g_tun_source, L"");
            SetWindowTextW(g_tun_dest, L"");
            SendMessageW(g_tun_rad_local, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(g_tun_rad_remote, BM_SETCHECK, BST_UNCHECKED, 0);
            SendMessageW(g_tun_rad_dynamic, BM_SETCHECK, BST_UNCHECKED, 0);
            SendMessageW(g_tun_rad_auto, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(g_tun_rad_v4, BM_SETCHECK, BST_UNCHECKED, 0);
            SendMessageW(g_tun_rad_v6, BM_SETCHECK, BST_UNCHECKED, 0);
        }
        tunnel_panel_refresh_contents();
        g_tunnel_contents_valid = true;
    }

    SetWindowPos(g_tunnel_hwnd, NULL, rc->left, rc->top,
                 rc->right - rc->left, rc->bottom - rc->top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    tunnel_panel_place_controls();
    ShowWindow(g_tunnel_hwnd, SW_SHOWNA);
}

/*
 * Re-apply the (possibly newly DPI-scaled) tab font to every frame-owned
 * control so the input panels and the tunnel panel do not keep a stale
 * or deleted font after the window moves to a monitor of another scale.
 */
static void frame_update_panel_fonts(void)
{
    static const int tun_ids[] = {
        TUN_ID_LACCEPT, TUN_ID_RACCEPT, TUN_ID_LBL_PORTS, TUN_ID_REMOVE,
        TUN_ID_LIST, TUN_ID_LBL_ADD, TUN_ID_LBL_SRC, TUN_ID_SOURCE,
        TUN_ID_ADD, TUN_ID_LBL_DST, TUN_ID_DEST, TUN_ID_RAD_LOCAL,
        TUN_ID_RAD_REMOTE, TUN_ID_RAD_DYNAMIC, TUN_ID_RAD_AUTO,
        TUN_ID_RAD_V4, TUN_ID_RAD_V6,
    };
    HFONT font = tab_label_font();
    int i;

    if (g_batch_edit && IsWindow(g_batch_edit))
        SendMessageW(g_batch_edit, WM_SETFONT, (WPARAM)font, FALSE);
    for (i = 0; i < tab_count; i++) {
        HWND h = tab_list[i]->batch_check;

        if (h && IsWindow(h))
            SendMessageW(h, WM_SETFONT, (WPARAM)font, FALSE);
    }
    for (int r = 0; r < 2; r++) {
        struct quick_row *row = &g_quick_rows[r];

        if (row->edit_btn && IsWindow(row->edit_btn))
            SendMessageW(row->edit_btn, WM_SETFONT, (WPARAM)font, FALSE);
        if (row->combo && IsWindow(row->combo))
            SendMessageW(row->combo, WM_SETFONT, (WPARAM)font, FALSE);
        for (i = 0; i < row->btn_count; i++) {
            HWND h = row->btns[i];

            if (h && IsWindow(h))
                SendMessageW(h, WM_SETFONT, (WPARAM)font, FALSE);
        }
    }
    if (g_tunnel_hwnd && IsWindow(g_tunnel_hwnd)) {
        for (i = 0; i < (int)lenof(tun_ids); i++) {
            HWND h = GetDlgItem(g_tunnel_hwnd, tun_ids[i]);

            if (h)
                SendMessageW(h, WM_SETFONT, (WPARAM)font, FALSE);
        }
        if (g_tunnel_visible)
            tunnel_panel_reload();
    }
}

/*
 * The item editor. The list on the left shows what is defined, in the
 * order the row will use; picking one fills in its name and text on the
 * right, and the buttons add, change and remove items. Items are dragged
 * up and down in the list to put them in another order. The set is
 * written out when the box closes, whatever it was used for.
 *
 * The same box edits either row: the row it was opened on is carried in
 * the dialogue's user data.
 */

static struct quick_row *quick_dlg_row(HWND hwnd)
{
    return (struct quick_row *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
}

/* Fill the fields from item `idx', or clear them when it is -1. */
static void quick_dlg_show_item(HWND hwnd, int idx)
{
    struct quick_row *row = quick_dlg_row(hwnd);
    wchar_t *w;

    if (idx >= 0 && idx < row->count) {
        w = dup_mb_to_wc(CP_UTF8, row->items[idx].name);
        SetDlgItemTextW(hwnd, IDC_QUICK_NAME, w ? w : L"");
        sfree(w);
        w = dup_mb_to_wc(CP_UTF8, row->items[idx].text);
        SetDlgItemTextW(hwnd, IDC_QUICK_TEXT, w ? w : L"");
        sfree(w);
    } else {
        SetDlgItemTextW(hwnd, IDC_QUICK_NAME, L"");
        SetDlgItemTextW(hwnd, IDC_QUICK_TEXT, L"");
    }
}

/* Rebuild the list, selecting entry `select' if it is in range. */
static void quick_dlg_fill(HWND hwnd, int select)
{
    struct quick_row *row = quick_dlg_row(hwnd);
    HWND list = GetDlgItem(hwnd, IDC_QUICK_LIST);

    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < row->count; i++) {
        wchar_t *wname = dup_mb_to_wc(CP_UTF8, row->items[i].name);
        LRESULT pos;

        pos = SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)(wname ? wname : L""));
        if (pos != LB_ERR)
            SendMessageW(list, LB_SETITEMDATA, pos, (LPARAM)i);
        sfree(wname);
    }

    if (select >= 0 && select < row->count) {
        SendMessageW(list, LB_SETCURSEL, select, 0);
        quick_dlg_show_item(hwnd, select);
    } else {
        SendMessageW(list, LB_SETCURSEL, (WPARAM)-1, 0);
    }
}

/* The array index of the entry selected in the list, or -1. */
static int quick_dlg_selected(HWND hwnd)
{
    HWND list = GetDlgItem(hwnd, IDC_QUICK_LIST);
    LRESULT sel = SendMessageW(list, LB_GETCURSEL, 0, 0);

    if (sel == LB_ERR)
        return -1;
    return (int)SendMessageW(list, LB_GETITEMDATA, sel, 0);
}

/*
 * Dragging an item up or down the list puts it in another place in the
 * order. The list is subclassed for this: a press that never moves stays
 * an ordinary selection, and only once the pointer has travelled past the
 * system's drag threshold does the item start following it. Crossing
 * another row moves the item there, in the list and in the array alike, so
 * the two never disagree.
 */
static WNDPROC g_quick_list_oldproc = NULL;
static bool g_quick_drag_pressed = false;  /* button is down on a row */
static bool g_quick_dragging = false;      /* ... and moving the item */
static POINT g_quick_drag_start;
static int g_quick_drag_from = -1;

/* The row under a client point, or -1 when it is not over one. */
static int quick_dlg_row_at(HWND list, int x, int y)
{
    LRESULT hit = SendMessageW(list, LB_ITEMFROMPOINT, 0,
                               MAKELPARAM(x, y));

    if (HIWORD(hit))
        return -1;
    return (int)LOWORD(hit);
}

/* Move the item at `from' to `to', in the list and in the array, and
 * leave it selected. */
static void quick_dlg_move_item(HWND list, int from, int to)
{
    struct quick_row *row = quick_dlg_row(GetParent(list));
    wchar_t label[256];
    int i;

    if (!row)
        return;
    if (from == to || from < 0 || to < 0 ||
        from >= row->count || to >= row->count)
        return;
    if (SendMessageW(list, LB_GETTEXTLEN, from, 0) >=
        (LRESULT)lenof(label))
        return;

    SendMessageW(list, LB_GETTEXT, from, (LPARAM)label);
    SendMessageW(list, LB_DELETESTRING, from, 0);
    SendMessageW(list, LB_INSERTSTRING, to, (LPARAM)label);
    /* The rows are in array order again: bring the item data back into
     * step with them. */
    for (i = 0; i < row->count; i++)
        SendMessageW(list, LB_SETITEMDATA, i, (LPARAM)i);
    SendMessageW(list, LB_SETCURSEL, to, 0);

    quick_input_move(row, from, to);
}

static LRESULT CALLBACK quick_list_proc(HWND hwnd, UINT message,
                                        WPARAM wParam, LPARAM lParam)
{
    switch (message) {
      case WM_LBUTTONDOWN:
        g_quick_drag_pressed = true;
        g_quick_dragging = false;
        g_quick_drag_from = quick_dlg_row_at(hwnd,
                                             (int)(short)LOWORD(lParam),
                                             (int)(short)HIWORD(lParam));
        g_quick_drag_start.x = (int)(short)LOWORD(lParam);
        g_quick_drag_start.y = (int)(short)HIWORD(lParam);
        break;                     /* the list selects the row as usual */

      case WM_MOUSEMOVE: {
        int x = (int)(short)LOWORD(lParam);
        int y = (int)(short)HIWORD(lParam);

        if (g_quick_drag_pressed && !g_quick_dragging &&
            g_quick_drag_from >= 0) {
            int tx = GetSystemMetrics(SM_CXDRAG) / 2;
            int ty = GetSystemMetrics(SM_CYDRAG) / 2;

            if (x - g_quick_drag_start.x < -tx ||
                x - g_quick_drag_start.x > tx ||
                y - g_quick_drag_start.y < -ty ||
                y - g_quick_drag_start.y > ty)
                g_quick_dragging = true;
        }
        if (g_quick_dragging) {
            int to = quick_dlg_row_at(hwnd, x, y);

            SetCursor(LoadCursor(NULL, IDC_SIZEALL));
            if (to >= 0 && to != g_quick_drag_from) {
                quick_dlg_move_item(hwnd, g_quick_drag_from, to);
                g_quick_drag_from = to;
            }
            return 0;              /* no rubber-band selection */
        }
        break;
      }

      case WM_LBUTTONUP:
        if (g_quick_dragging)
            SetCursor(LoadCursor(NULL, IDC_ARROW));
        g_quick_drag_pressed = false;
        g_quick_dragging = false;
        g_quick_drag_from = -1;
        break;
    }
    return CallWindowProcW(g_quick_list_oldproc, hwnd, message,
                           wParam, lParam);
}

static INT_PTR CALLBACK QuickEditProc(HWND hwnd, UINT msg, WPARAM wParam,
                                      LPARAM lParam)
{
    switch (msg) {
      case WM_INITDIALOG: {
        static const struct { int id; const char *text; } labels[] = {
            {IDC_QUICK_NAME_LABEL, "Name:"},
            {IDC_QUICK_TEXT_LABEL, "Text:"},
            {IDC_QUICK_HINT, "Items (drag to reorder):"},
            {IDC_QUICK_NEW, "New"},
            {IDC_QUICK_SAVE, "Modify"},
            {IDC_QUICK_DEL, "Delete"},
            {IDCANCEL, "Close"},
        };
        struct quick_row *row = (struct quick_row *)lParam;
        wchar_t *w;

        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)row);

        w =
            i18n_lookup_w(row == &g_quick_session ?
                          "Session Quick Input Items" :
                          "Shared Quick Input Items");
        if (w) {
            SetWindowTextW(hwnd, w);
            sfree(w);
        }
        for (size_t i = 0; i < lenof(labels); i++) {
            w = i18n_lookup_w(labels[i].text);
            if (w) {
                SetDlgItemTextW(hwnd, labels[i].id, w);
                sfree(w);
            }
        }

        /* Let the list be dragged in, for reordering the items. */
        {
            HWND list = GetDlgItem(hwnd, IDC_QUICK_LIST);

            g_quick_list_oldproc = (WNDPROC)(LONG_PTR)SetWindowLongPtrW(
                list, GWLP_WNDPROC, (LONG_PTR)quick_list_proc);
        }

        quick_inputs_load(row);
        quick_dlg_fill(hwnd, row->count > 0 ? 0 : -1);
        quick_dlg_show_item(hwnd, row->count > 0 ? 0 : -1);
        return 1;
      }

      case WM_COMMAND: {
        struct quick_row *row = quick_dlg_row(hwnd);

        switch (LOWORD(wParam)) {
          case IDC_QUICK_LIST:
            if (HIWORD(wParam) == LBN_SELCHANGE)
                quick_dlg_show_item(hwnd, quick_dlg_selected(hwnd));
            return 0;

          case IDC_QUICK_NEW:
            /*
             * A new item: the fields are emptied and nothing is left
             * selected, so that "Save" appends rather than replaces.
             */
            SetDlgItemTextW(hwnd, IDC_QUICK_NAME, L"");
            SetDlgItemTextW(hwnd, IDC_QUICK_TEXT, L"");
            SendMessageW(GetDlgItem(hwnd, IDC_QUICK_LIST), LB_SETCURSEL,
                         (WPARAM)-1, 0);
            SetFocus(GetDlgItem(hwnd, IDC_QUICK_NAME));
            return 0;

          case IDC_QUICK_SAVE: {
            int idx = quick_dlg_selected(hwnd);
            wchar_t wname[256], wtext[8192];
            char *name, *text;

            GetDlgItemTextW(hwnd, IDC_QUICK_NAME, wname, lenof(wname));
            GetDlgItemTextW(hwnd, IDC_QUICK_TEXT, wtext, lenof(wtext));

            if (!wname[0]) {
                message_box_i18n(hwnd, "Give the item a name.",
                                 "Quick Input Items",
                                 MB_ICONINFORMATION | MB_OK);
                SetFocus(GetDlgItem(hwnd, IDC_QUICK_NAME));
                return 0;
            }

            name = dup_wc_to_mb(CP_UTF8, wname, "?");
            text = dup_wc_to_mb(CP_UTF8, wtext, "?");

            if (idx >= 0 && idx < row->count) {
                quick_input_set(row, idx, name, text);
            } else {
                idx = quick_input_add(row, name, text);
                if (idx < 0)
                    message_box_i18n(hwnd,
                                     "No room for another item.",
                                     "Quick Input Items",
                                     MB_ICONINFORMATION | MB_OK);
            }
            sfree(name);
            sfree(text);

            if (idx >= 0)
                quick_dlg_fill(hwnd, idx);
            return 0;
          }

          case IDC_QUICK_DEL: {
            int idx = quick_dlg_selected(hwnd);

            if (idx >= 0 && idx < row->count) {
                quick_input_delete_at(row, idx);
                quick_dlg_fill(hwnd, idx < row->count ?
                               idx : row->count - 1);
                quick_dlg_show_item(hwnd, idx < row->count ?
                                    idx : row->count - 1);
            }
            return 0;
          }

          case IDOK:
            /*
             * Enter is the default button of the box, and the box has no
             * OK button of its own: treat it as "save what is typed"
             * rather than as "close", so that pressing Enter after
             * filling the fields does what the user meant.
             */
            SendMessageW(hwnd, WM_COMMAND, IDC_QUICK_SAVE, 0);
            return 0;

          case IDCANCEL:
            if (row)
                quick_inputs_save(row);
            EndDialog(hwnd, 1);
            return 0;
        }
        return 0;
      }

      case WM_CLOSE: {
        struct quick_row *row = quick_dlg_row(hwnd);

        if (row)
            quick_inputs_save(row);
        EndDialog(hwnd, 1);
        return 0;
      }
    }
    return 0;
}

/*
 * A row's "Edit..." button, and the configuration box's menu items: show
 * the item editor for a row, then rebuild the row. `owner' is the window
 * the dialogue should be modal to.
 */
static void open_quick_input_dialog(HWND owner, struct quick_row *row)
{
    if (!owner)
        return;

    quick_inputs_load(row);
    EnableWindow(owner, 0);
    ShinyModalPumpBegin();
    DialogBoxParamW(hinst, MAKEINTRESOURCEW(IDD_QUICKBOX), owner,
                    QuickEditProc, (LPARAM)row);
    ShinyModalPumpEnd();
    EnableWindow(owner, 1);
    SetActiveWindow(owner);

    quick_inputs_save(row);
    row->dirty = true;
    tab_relayout();

    /* Closing the box leaves the keyboard on the frame; give it back to
     * the session, as the other boxes do. */
    if (tab_active >= 0 && tab_active < tab_count && tab_list[tab_active])
        SetFocus(tab_list[tab_active]->term_hwnd);
}

/*
 * Work out where every tab and the "+" button go. Tabs are laid out
 * left to right and wrapped onto further rows when they no longer fit
 * across the frame, so the strip grows downwards as sessions are
 * added, or as the frame is made narrower.
 */
static void tab_update_layout(void)
{
    int row_h, pad, minw, gap, plus_w;
    int left, cw, ch, max_rows, x, y, row;
    bool full = false;
    HDC hdc;
    HFONT oldfont;
    RECT fr;

    if (!tab_frame_hwnd)
        return;

    GetClientRect(tab_frame_hwnd, &fr);
    ch = fr.bottom - fr.top;
    left = fr.left + frame_side_left(&fr);
    cw = fr.right - left;
    if (cw < 1)
        cw = 1;

    row_h = tab_row_height();
    pad = tab_scale(TAB_PAD_W);
    minw = tab_scale(TAB_MIN_W);
    gap = tab_scale(TAB_GAP);
    plus_w = tab_scale(TAB_PLUS_W);

    g_tabcount = (tab_count < MAX_TABS) ? tab_count : MAX_TABS;

    /*
     * However many rows the tabs want, never let the strip eat the
     * whole window: always leave at least two rows of it for the
     * terminal. Any tab that still doesn't fit is left with an empty
     * rectangle, so it is neither drawn nor clickable; that can only
     * happen if the window is tiny compared with the number of tabs.
     */
    max_rows = (ch > 3*row_h) ? (ch - 2*row_h) / row_h : 1;
    if (max_rows < 1)
        max_rows = 1;

    hdc = GetDC(tab_frame_hwnd);
    oldfont = SelectObject(hdc, tab_label_font());

    x = left + gap;
    y = gap;
    row = 0;

    for (int i = 0; i < g_tabcount; i++) {
        wchar_t label[1024];
        SIZE sz;
        int tw;
        RECT tr;

        tab_label(i, label, lenof(label));
        GetTextExtentPoint32W(hdc, label, (int)wcslen(label), &sz);

        tw = sz.cx + pad;
        if (tw < minw)
            tw = minw;
        if (tw > cw - 2*gap)           /* never wider than the strip itself */
            tw = cw - 2*gap;
        if (tw < 1)
            tw = 1;

        /* Wrap onto the next row if this tab won't fit on the current one */
        if (x > left + gap && x + tw > left + cw - gap) {
            x = left + gap;
            y += row_h;
            row++;
        }

        if (row >= max_rows) {
            full = true;
            g_tabrects[i].left = g_tabrects[i].top = 0;
            g_tabrects[i].right = g_tabrects[i].bottom = 0;
            continue;
        }

        tr.left = x;
        tr.top = y;
        tr.right = x + tw;
        tr.bottom = y + row_h - gap;
        g_tabrects[i] = tr;

        x = tr.right + gap;
    }

    /* The "+" that opens another session goes after the last tab */
    if (!full) {
        if (x > left + gap && x + plus_w > left + cw - gap) {
            x = left + gap;
            y += row_h;
            row++;
        }
        if (row >= max_rows) {
            g_plusrect.left = g_plusrect.top = 0;
            g_plusrect.right = g_plusrect.bottom = 0;
        } else {
            g_plusrect.left = x;
            g_plusrect.top = y;
            g_plusrect.right = x + plus_w;
            g_plusrect.bottom = y + row_h - gap;
        }
    } else {
        g_plusrect.left = g_plusrect.top = 0;
        g_plusrect.right = g_plusrect.bottom = 0;
    }

    /* Height of the strip is however many rows we ended up using */
    g_strip_h = (row + 1) * row_h;
    if (g_strip_h > max_rows * row_h)
        g_strip_h = max_rows * row_h;
    if (g_strip_h > ch)
        g_strip_h = ch;

    SelectObject(hdc, oldfont);
    ReleaseDC(tab_frame_hwnd, hdc);

    /*
     * The file transfer panel, when shown, is a full-height partition on
     * the left of the main window; the tab strip, terminal area, batch
     * input panel and quick input panel share the rest of the window to
     * its right.
     *
     * The quick input row sits at the very bottom of that area, and the
     * batch input panel directly above it: both take their height from
     * the bottom, and the terminals get what is left.
     */
    quick_panel_layout(left, cw, ch);
    batch_panel_layout(left, cw, ch - g_quick_h);
}

static void frame_set_title(WinGuiSeat *wgs)
{
    if (!tab_frame_hwnd)
        return;
    if (tab_active >= 0 && tab_list[tab_active] == wgs) {
        int idx = tab_find(wgs);

        if (idx >= 0) {
            /*
             * Caption the frame the way the tab strip captions this
             * session, followed by the title the session itself set, so
             * that the taskbar says which tab is in front. The tab's
             * number is part of its label, and changes when tabs are
             * reordered (see tab_move).
             */
            wchar_t label[1024];
            const wchar_t *name = wgs->window_name ? wgs->window_name : L"";
            size_t n;
            wchar_t *caption;

            tab_label(idx, label, lenof(label));
            n = wcslen(label) + wcslen(name) + 4;
            caption = snewn(n, wchar_t);
            if (*name)
                _snwprintf(caption, n, L"%s - %s", label, name);
            else
                _snwprintf(caption, n, L"%s", label);
            caption[n-1] = L'\0';
            sw_SetWindowText(tab_frame_hwnd, caption);
            sfree(caption);

            /* The transfer window captions its tab for this session the
             * same way, and the label can change without the tab being
             * moved (a session that names its own tab, say). */
            sftpgui_tab_label_changed(wgs->backend, label);
        } else {
            sw_SetWindowText(tab_frame_hwnd, wgs->window_name);
        }
    }
    InvalidateRect(tab_frame_hwnd, NULL, true);

    /*
     * A new title changes how wide its tab wants to be, which can
     * change how many rows the strip needs, and hence where the
     * terminals have to start. Since title changes arrive while the
     * terminal is processing data (an OSC 0/2 escape, say), we must not
     * move and resize windows from here, because that would re-enter
     * the terminal's resize handling; ask for a relayout through the
     * message queue instead. (Not while we're tearing every tab down on
     * exit, when the tab list is in flux.)
     */
    if (!g_closing_all && !g_relayout_pending) {
        if (PostMessageW(tab_frame_hwnd, WM_TAB_RELAYOUT, 0, 0))
            g_relayout_pending = true;
    }
}

/*
 * Put the application's own name back in the frame's caption when the
 * last tab has gone and there is no session whose title to show.
 */
static void frame_reset_title(void)
{
    if (!tab_frame_hwnd)
        return;
    {
        wchar_t *wname = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);

        if (wname) {
            sw_SetWindowText(tab_frame_hwnd, wname);
            sfree(wname);
        }
    }
    InvalidateRect(tab_frame_hwnd, NULL, true);
}

static int tab_find(WinGuiSeat *wgs)
{
    for (int i = 0; i < tab_count; i++)
        if (tab_list[i] == wgs)
            return i;
    return -1;
}

/*
 * Caption of the tab holding `wgs', converted to `codepage', or an
 * empty string if the session is not in the tab strip. Disconnect
 * message boxes use it to name the tab they concern.
 */
static char *tab_caption_mb(WinGuiSeat *wgs, int codepage)
{
    int idx = tab_find(wgs);
    wchar_t label[1024];

    if (idx < 0)
        return dupstr("");
    tab_label(idx, label, lenof(label));
    return dup_wc_to_mb(codepage, label, "?");
}

/*
 * Move the tab at index `from' to index `to', sliding the tabs in
 * between along, and keep tab_active pointing at the same session as
 * before (the session a tab holds is what matters, not its position).
 * Only the order of the list changes: no window is created or
 * destroyed, and the terminals are untouched.
 */
static void tab_move(int from, int to)
{
    WinGuiSeat *w;

    if (from == to || from < 0 || from >= tab_count ||
        to < 0 || to >= tab_count)
        return;

    w = tab_list[from];
    if (from < to) {
        for (int i = from; i < to; i++)
            tab_list[i] = tab_list[i + 1];
    } else {
        for (int i = from; i > to; i--)
            tab_list[i] = tab_list[i - 1];
    }
    tab_list[to] = w;

    if (tab_active == from)
        tab_active = to;
    else if (from < tab_active && tab_active <= to)
        tab_active--;
    else if (to <= tab_active && tab_active < from)
        tab_active++;

    /*
     * The number is part of a tab's label, so moving tabs re-captions the
     * ones that changed places. The transfer window carries its session's
     * label in its title, so it is told about every tab: it recognises
     * the one that owns it and ignores the rest.
     */
    for (int i = 0; i < tab_count; i++) {
        wchar_t label[1024];

        tab_label(i, label, lenof(label));
        sftpgui_tab_label_changed(tab_list[i]->backend, label);
    }

    /* The active tab's number is in the frame's caption too. */
    if (tab_active >= 0 && tab_active < tab_count)
        frame_set_title(tab_list[tab_active]);
}

/* ===== Split screen (added modification) =====
 *
 * The frame can show several sessions at once, laid out as a tree of
 * panes: every leaf is one session's terminal window, and every
 * internal node divides its own rectangle in two, either side by side
 * or one above the other.
 *
 * Sessions that have been split form a group, and every group keeps its
 * own tree: splitting one pair of tabs leaves the layouts of other
 * pairs alone, so switching back to a tab of an earlier split finds its
 * panes exactly as they were. Only one group is on show at a time - the
 * one the active session belongs to.
 *
 * `tab_active' still names one session, as it always has: the split
 * view is shown while that session has a pane of its own, and a tab
 * which has no pane (one the user picked from the strip in the middle
 * of a split) is shown on its own, filling the frame, exactly as it
 * would with no split at all.
 */
struct split_pane {
    bool leaf;                    /* true: shows `wgs'; false: divides */
    bool horizontal;              /* dividing: top/bottom rather than L/R */
    WinGuiSeat *wgs;              /* leaf: the session it shows */
    RECT rect;                    /* leaf: where it goes in the frame */
    struct split_pane *a, *b;     /* a = left/top, b = right/bottom */
};

struct split_group {
    struct split_pane *root;
    struct split_group *next;
};

static struct split_group *g_split_groups = NULL;

static struct split_pane *split_leaf_new(WinGuiSeat *wgs)
{
    struct split_pane *n = snew(struct split_pane);

    memset(n, 0, sizeof(*n));
    n->leaf = true;
    n->wgs = wgs;
    return n;
}

static struct split_pane *split_node_new(bool horizontal,
                                         struct split_pane *a,
                                         struct split_pane *b)
{
    struct split_pane *n = snew(struct split_pane);

    memset(n, 0, sizeof(*n));
    n->horizontal = horizontal;
    n->a = a;
    n->b = b;
    return n;
}

static void split_free(struct split_pane *n)
{
    if (!n)
        return;
    if (!n->leaf) {
        split_free(n->a);
        split_free(n->b);
    }
    sfree(n);
}

/* The pane showing `wgs', or NULL if that session has no pane. */
static struct split_pane *split_find_leaf(struct split_pane *n, WinGuiSeat *wgs)
{
    struct split_pane *r;

    if (!n)
        return NULL;
    if (n->leaf)
        return n->wgs == wgs ? n : NULL;
    r = split_find_leaf(n->a, wgs);
    return r ? r : split_find_leaf(n->b, wgs);
}

/* The group whose layout shows `wgs', or NULL if it has no pane. */
static struct split_group *split_group_of(WinGuiSeat *wgs)
{
    for (struct split_group *g = g_split_groups; g; g = g->next)
        if (split_find_leaf(g->root, wgs))
            return g;
    return NULL;
}

/*
 * The layout on show: the group the active session belongs to. NULL
 * when that session is not in any split, in which case it fills the
 * frame on its own.
 */
static struct split_pane *split_root_current(void)
{
    struct split_group *g;

    if (tab_active < 0 || tab_active >= tab_count)
        return NULL;
    g = split_group_of(tab_list[tab_active]);
    return g ? g->root : NULL;
}

/* Is this session one of the panes of a split? */
static bool split_has_pane(WinGuiSeat *wgs)
{
    return split_group_of(wgs) != NULL;
}

/* Forget a group: both its layout and the group itself. */
static void split_group_drop(struct split_group *g)
{
    struct split_group **pp;

    if (!g)
        return;

    split_free(g->root);
    for (pp = &g_split_groups; *pp; pp = &(*pp)->next)
        if (*pp == g) {
            *pp = g->next;
            break;
        }
    sfree(g);
}

/* Forget every split there is: used while the last tabs are going. */
static void split_clear_all(void)
{
    while (g_split_groups)
        split_group_drop(g_split_groups);
}

/*
 * Turn the pane showing `target' into a division with `newseat' beside
 * it: the session already there keeps the left (or top) half, and the
 * new one takes the right (or bottom) half. Only that pane's rectangle
 * is affected, so panes outside it stay exactly as they are.
 */
static bool split_insert(struct split_pane *n, WinGuiSeat *target,
                         WinGuiSeat *newseat, bool horizontal)
{
    if (n->leaf) {
        if (n->wgs != target)
            return false;
        n->leaf = false;
        n->horizontal = horizontal;
        n->wgs = NULL;
        n->a = split_leaf_new(target);
        n->b = split_leaf_new(newseat);
        return true;
    }
    return split_insert(n->a, target, newseat, horizontal) ||
        split_insert(n->b, target, newseat, horizontal);
}

/*
 * Drop the pane showing `wgs'; its neighbour, and any pane around it,
 * takes the space over. Returns the subtree that replaces `n' (NULL if
 * nothing is left of it).
 */
static struct split_pane *split_remove_from(struct split_pane *n,
                                            WinGuiSeat *wgs)
{
    if (n->leaf) {
        if (n->wgs != wgs)
            return n;
        sfree(n);
        return NULL;
    }

    n->a = split_remove_from(n->a, wgs);
    n->b = split_remove_from(n->b, wgs);

    if (!n->a && !n->b) {
        sfree(n);
        return NULL;
    }
    if (!n->a || !n->b) {
        struct split_pane *keep = n->a ? n->a : n->b;

        sfree(n);
        return keep;
    }
    return n;
}

static void split_remove(WinGuiSeat *wgs)
{
    struct split_group *g = split_group_of(wgs);

    if (!g)
        return;

    g->root = split_remove_from(g->root, wgs);

    /*
     * One pane left is not a split at all: that session fills the frame
     * and the other tabs behave as they always have.
     */
    if (g->root && g->root->leaf) {
        sfree(g->root);
        g->root = NULL;
    }
    if (!g->root)
        split_group_drop(g);
}

/*
 * "Cancel Split Screen": throw the layout the active session is part of
 * away and go back to showing that session by itself, filling the
 * frame. Every session that was on screen in one of its panes becomes
 * an ordinary tab again; splits other tabs were given are left alone,
 * so switching to them still finds their panes in place.
 */
static void split_cancel(void)
{
    struct split_group *g = (tab_active >= 0 && tab_active < tab_count) ?
        split_group_of(tab_list[tab_active]) : NULL;

    if (!g)
        return;

    split_group_drop(g);
    tab_relayout();
}

/* Work out where each pane goes inside the frame's client area. */
static void split_compute(struct split_pane *n, RECT r)
{
    RECT a = r, b = r;
    int half;

    if (n->leaf) {
        n->rect = r;
        return;
    }

    /*
     * Panes are separated by the border each of them is inset by (see
     * frame_term_target), so the slots themselves simply meet.
     */
    if (n->horizontal) {
        half = (r.bottom - r.top) / 2;
        if (half < 1)
            half = 1;
        a.bottom = r.top + half;
        b.top = a.bottom;
        if (b.top > r.bottom)
            b.top = r.bottom;
    } else {
        half = (r.right - r.left) / 2;
        if (half < 1)
            half = 1;
        a.right = r.left + half;
        b.left = a.right;
        if (b.left > r.right)
            b.left = r.right;
    }

    split_compute(n->a, a);
    split_compute(n->b, b);
}

/* Shrink a rectangle by `inset' on every side, without letting it
 * collapse to nothing in a very small window. */
static void split_inset_rect(RECT *rc, int inset)
{
    int w = rc->right - rc->left, h = rc->bottom - rc->top;

    if (inset > (w - 2) / 2)
        inset = (w - 2) / 2;
    if (inset > (h - 2) / 2)
        inset = (h - 2) / 2;
    if (inset > 0)
        InflateRect(rc, -inset, -inset);
}

/* Is the split view - rather than one session filling the frame - the
 * thing on screen at the moment? */
static bool split_view_active(void)
{
    return split_root_current() != NULL;
}

/*
 * Move the top of a session's scrollbar rectangle down to leave the
 * strip that shows its tab number free, so that the number takes its
 * space from the scrollbar rather than from the terminal itself.
 */
static void rc_leave_pane_number(RECT *rc)
{
    int h = pane_number_height();

    if (rc->bottom - rc->top > h + 1)
        rc->top += h;
}

/* Is this session's scrollbar meant to be on show? */
static bool pane_scrollbar_shown(WinGuiSeat *wgs)
{
    return conf_get_bool(wgs->conf, is_full_screen(wgs) ?
                         CONF_scrollbar_in_fullscreen : CONF_scrollbar);
}

/*
 * Width of the column reserved on the right of a session for its
 * scrollbar, which is 0 when the session has no scrollbar and so its
 * terminal keeps the whole width of the pane.
 *
 * The width has to be the one the scrollbar is actually drawn at: a
 * standalone SCROLLBAR control takes its arrows and thumb from the visual
 * style for the DPI of the monitor it is on. GetSystemMetrics() answers
 * for the system DPI instead, so on a monitor set to another scale the
 * column came out narrower than the control's own arrows, which then did
 * not fit and left just a thin vertical thumb - the column looked like a
 * line with no arrows at either end. Ask for the metric at the frame's
 * own DPI, and fall back to the 17 pixels of a 96-dpi scrollbar when the
 * call is not available.
 */
static int pane_scrollbar_width(WinGuiSeat *wgs)
{
    int dpi, w;

    if (!pane_scrollbar_shown(wgs))
        return 0;

    dpi = tab_dpi();
    if (p_GetSystemMetricsForDpi) {
        w = p_GetSystemMetricsForDpi(SM_CXVSCROLL, (UINT)dpi);
        if (w > 0)
            return w;
    }
    return MulDiv(17, dpi, 96);
}

/*
 * The width of the left-hand partition (file transfer or tunnel panel),
 * in pixels, or 0 while it is hidden. The logical width is scaled with
 * the current DPI so the partition does not shrink relative to its
 * scaled text on high-DPI monitors. It is clamped so that a narrow
 * window always keeps room for the session panel on its right.
 */
static int frame_side_panel_width(const RECT *fr)
{
    int logical_w, w, maxw;

    if (!tab_frame_hwnd || !fr)
        return 0;
    logical_w = g_tunnel_visible ? TUNNEL_PANEL_WIDTH : sftpgui_panel_width();
    if (logical_w <= 0)
        return 0;
    w = tab_scale(logical_w);
    if (w <= 0)
        return 0;
    maxw = (fr->right - fr->left) - tab_scale(160);
    if (maxw < 0)
        maxw = 0;
    if (w > maxw)
        w = maxw;
    return w;
}

/*
 * Where the right-hand main-window partitions (tab terminal panel,
 * batch input panel and quick input panel) begin: the width of the
 * file transfer panel, or 0 when hidden.
 */
static int frame_side_left(const RECT *fr)
{
    return frame_side_panel_width(fr);
}

/* Rectangle of the close button in the left-hand partition's header, or
 * an empty rectangle when the partition is not on show. */
static void side_panel_close_rect(const RECT *fr, RECT *out)
{
    int w = frame_side_panel_width(fr);
    int h = side_panel_header_height();

    memset(out, 0, sizeof(*out));
    if (w <= 0 || fr->bottom <= h)
        return;

    /*
     * A compact close box at the right-hand end of the header. It is
     * sized from a small fraction of the header rather than the full
     * height, so it reads as a button rather than filling the strip.
     */
    {
        int sz = tab_scale(14);

        if (sz > h - tab_scale(4))
            sz = h - tab_scale(4);
        out->right = w - tab_scale(6);
        out->left = out->right - sz;
        out->top = (h - sz) / 2;
        out->bottom = out->top + sz;
        if (out->left < 0)
            out->left = 0;
    }
}

/* Draw the side panel header's close button into the given rectangle. */
static void side_panel_close_paint(HDC hdc, const RECT *cr)
{
    RECT xr;

    if (cr->right <= cr->left || cr->bottom <= cr->top)
        return;

    DrawEdge(hdc, (RECT *)cr, EDGE_RAISED, BF_RECT);
    xr = *cr;
    InflateRect(&xr, -tab_scale(3), -tab_scale(3));
    MoveToEx(hdc, xr.left, xr.top, NULL);
    LineTo(hdc, xr.right, xr.bottom);
    MoveToEx(hdc, xr.right, xr.top, NULL);
    LineTo(hdc, xr.left, xr.bottom);
}

/* True if (mx,my), in frame client coordinates, is on the side panel's
 * close button. */
static bool side_panel_close_hit(int mx, int my)
{
    RECT fr, cr;

    if (!tab_frame_hwnd)
        return false;
    GetClientRect(tab_frame_hwnd, &fr);
    side_panel_close_rect(&fr, &cr);
    return cr.right > cr.left && PtInRect(&cr, mpt(mx, my));
}

/* Draw the strip at the top of the left-hand partition naming the panel
 * currently on show there, with a close button at its right-hand end. */
static void side_panel_header_paint(HDC hdc, const RECT *fr)
{
    int w = frame_side_panel_width(fr);
    int h = side_panel_header_height();
    RECT hr, line, cr;
    HFONT oldf;
    wchar_t *title;

    if (w <= 0 || fr->bottom <= h)
        return;
    hr.left = 0;
    hr.top = 0;
    hr.right = w;
    hr.bottom = h;

    side_panel_close_rect(fr, &cr);

    oldf = SelectObject(hdc, tab_label_font());
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, GetSysColor(COLOR_BTNTEXT));
    title = i18n_lookup_w(g_tunnel_visible ?
                          "Tunnel Management Panel" : "File Transfer Panel");
    if (!title)
        title = dup_mb_to_wc(CP_UTF8, g_tunnel_visible ?
                             "Tunnel Management Panel" :
                             "File Transfer Panel");
    if (title) {
        RECT tr = hr;

        /* Keep the caption clear of the close button. */
        tr.right = cr.left - tab_scale(2);
        DrawTextW(hdc, title, -1, &tr,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        sfree(title);
    }

    side_panel_close_paint(hdc, &cr);
    SelectObject(hdc, oldf);

    line = hr;
    line.top = line.bottom - 1;
    FillRect(hdc, &line, GetSysColorBrush(COLOR_3DSHADOW));
}

/*
 * The bottom edge the terminals may use: the frame's client area less the
 * input panels along the bottom - the quick input row, and the batch
 * input panel directly above it.
 */
static int frame_terms_bottom(const RECT *fr)
{
    return fr->bottom - g_quick_h - g_batch_h;
}

/*
 * The pane a session occupies, in the frame's client coordinates:
 * normally that is the whole area below the tab strip; while the split
 * view is on show, it is the slot that session has been given, inset
 * slightly so that the frame's background shows as a border around it.
 *
 * Returns false when the frame has no place for this session at all:
 * either it cannot hold it (it is minimised, or has been shrunk below
 * the tab strip), or the split view is on show and the session has no
 * pane, in which case its windows stay hidden and untouched.
 */
static bool frame_pane_rect(WinGuiSeat *wgs, RECT *rc)
{
    RECT fr;
    int sh, left;

    if (!tab_frame_hwnd || !wgs)
        return false;

    GetClientRect(tab_frame_hwnd, &fr);
    sh = tab_strip_height();
    left = frame_side_left(&fr);
    if (fr.right - fr.left <= 0 || frame_terms_bottom(&fr) - sh <= 0 ||
        fr.right - fr.left <= left)
        return false;

    if (split_view_active()) {
        RECT area;
        struct split_pane *root = split_root_current();
        struct split_pane *pane;

        /*
         * Work the pane rectangles out afresh: this is called from the
         * terminal windows' own sizing code, which can run before the
         * next tab_relayout has refreshed them.
         */
        area.left = left;
        area.top = sh;
        area.right = fr.right;
        area.bottom = frame_terms_bottom(&fr);
        split_compute(root, area);

        pane = split_find_leaf(root, wgs);
        if (pane) {
            *rc = pane->rect;
            split_inset_rect(rc, tab_scale(SPLIT_BORDER));
            return true;
        }

        /* In the split view only its panes are on screen. */
        return false;
    }

    rc->left = left;
    rc->top = sh;
    rc->right = fr.right;
    rc->bottom = frame_terms_bottom(&fr);
    return true;
}

/*
 * The rectangle the frame wants a terminal window to occupy: its pane,
 * less the column reserved on the right for the scrollbar. The whole
 * height of the pane is the terminal's, so the strip carrying the tab
 * number never costs the terminal a row.
 */
static bool frame_term_target(WinGuiSeat *wgs, RECT *rc)
{
    int w = pane_scrollbar_width(wgs);

    if (!frame_pane_rect(wgs, rc))
        return false;
    if (w > 0 && rc->right - rc->left > w)
        rc->right -= w;
    return true;
}

/*
 * Where a session's scrollbar window goes: the column reserved on the
 * right of its pane, with its top moved down to leave the strip that
 * carries the tab number free above it.
 */
static bool frame_scrollbar_target(WinGuiSeat *wgs, RECT *rc)
{
    RECT pane;
    int w = pane_scrollbar_width(wgs);

    if (w <= 0 || !frame_pane_rect(wgs, &pane))
        return false;

    rc->left = pane.right - w;
    rc->right = pane.right;
    rc->top = pane.top;
    rc->bottom = pane.bottom;
    rc_leave_pane_number(rc);
    return true;
}

/* The strip above a session's scrollbar, where its tab number is
 * painted. */
static bool frame_number_rect(WinGuiSeat *wgs, RECT *rc)
{
    RECT sb;

    if (!frame_scrollbar_target(wgs, &sb))
        return false;

    rc->left = sb.left;
    rc->right = sb.right;
    rc->top = sb.top - pane_number_height();
    rc->bottom = sb.top;
    return true;
}

/*
 * A session's scrollbar, as a window of its own rather than the
 * terminal window's non-client scroll bar: the frame can leave a strip
 * above a window of its own, which is how the tab number gets its space
 * without shortening the terminal. Made on demand, as a child of the
 * frame, so that the WM_VSCROLL messages it sends arrive at the frame
 * (see FrameWndProc) and can be passed on to the session it belongs to.
 */
static HWND pane_scrollbar(WinGuiSeat *wgs)
{
    if (!wgs->vscroll && tab_frame_hwnd)
        wgs->vscroll = CreateWindowExW(
            0, L"SCROLLBAR", NULL, WS_CHILD | SBS_VERT,
            0, 0, 0, 0, tab_frame_hwnd, NULL, hinst, NULL);
    return wgs->vscroll;
}

/*
 * Put a session's scrollbar where its pane wants it, or hide it when
 * the session is not on screen or has its scrollbar turned off.
 */
static void tab_place_scrollbar(WinGuiSeat *w, bool on_screen)
{
    RECT r;

    if (!on_screen || !pane_scrollbar_shown(w) ||
        !frame_scrollbar_target(w, &r)) {
        if (w->vscroll)
            ShowWindow(w->vscroll, SW_HIDE);
        return;
    }

    if (!pane_scrollbar(w))
        return;
    SetWindowPos(w->vscroll, NULL, r.left, r.top,
                 r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(w->vscroll, SW_SHOW);
}

/*
 * The slot (a pane's full rectangle, its border included) of the pane
 * showing `wgs', if the split view is on show and `wgs' has a pane.
 * Every pane's window is inset inside its slot, leaving the frame's
 * background showing as a border around it.
 */
static bool split_pane_slot(WinGuiSeat *wgs, RECT *rc)
{
    RECT fr;
    int sh, left;

    if (!split_view_active() || !tab_frame_hwnd || !wgs)
        return false;

    GetClientRect(tab_frame_hwnd, &fr);
    sh = tab_strip_height();
    left = frame_side_left(&fr);
    if (fr.right - fr.left <= 0 || frame_terms_bottom(&fr) - sh <= 0 ||
        fr.right - fr.left <= left)
        return false;

    {
        RECT area;
        struct split_pane *root = split_root_current();
        struct split_pane *pane;

        area.left = left;
        area.top = sh;
        area.right = fr.right;
        area.bottom = frame_terms_bottom(&fr);
        split_compute(root, area);

        pane = split_find_leaf(root, wgs);
        if (!pane)
            return false;
        *rc = pane->rect;
    }
    return true;
}

/*
 * The slot of the pane showing the active session, if the split view is
 * on show. The frame paints the ring between the slot and the inset
 * window in the highlight colour, marking the pane the keyboard is in.
 */
static bool split_active_pane_outer(RECT *rc)
{
    if (!split_view_active() || tab_active < 0 || tab_active >= tab_count)
        return false;
    return split_pane_slot(tab_list[tab_active], rc);
}

/* The pane whose slot contains a point in the frame's client coordinates. */
static struct split_pane *split_pane_at_point(struct split_pane *n, POINT pt)
{
    if (!n)
        return NULL;
    if (n->leaf)
        return PtInRect(&n->rect, pt) ? n : NULL;
    {
        struct split_pane *r = split_pane_at_point(n->a, pt);
        return r ? r : split_pane_at_point(n->b, pt);
    }
}

/*
 * The session whose pane is under a point in screen coordinates, or
 * NULL if there is no pane there.
 */
static WinGuiSeat *split_pane_at_screen(POINT pt)
{
    RECT fr, area;
    int sh;
    struct split_pane *root, *pane;

    if (!split_view_active() || !tab_frame_hwnd)
        return NULL;

    root = split_root_current();
    if (!root)
        return NULL;

    GetClientRect(tab_frame_hwnd, &fr);
    sh = tab_strip_height();
    if (fr.right - fr.left <= 0 || frame_terms_bottom(&fr) - sh <= 0)
        return NULL;

    area.left = frame_side_left(&fr);
    area.top = sh;
    area.right = fr.right;
    area.bottom = fr.bottom - g_batch_h;
    split_compute(root, area);

    ScreenToClient(tab_frame_hwnd, &pt);
    pane = split_pane_at_point(root, pt);
    return pane ? pane->wgs : NULL;
}

/*
 * Exchange the places of the panes showing `a' and `b'. The leaf nodes
 * stay where they are in the layout tree, so each session simply takes
 * over the other's rectangle (and the other's place in any nested
 * split).
 */
static bool split_swap_panes(WinGuiSeat *a, WinGuiSeat *b)
{
    struct split_group *g;
    struct split_pane *la, *lb;

    if (!a || !b || a == b)
        return false;
    g = split_group_of(a);
    if (!g)
        return false;
    la = split_find_leaf(g->root, a);
    lb = split_find_leaf(g->root, b);
    if (!la || !lb || la == lb)
        return false;
    la->wgs = b;
    lb->wgs = a;
    return true;
}

/*
 * Dragging a pane onto another one to swap their places.
 *
 * A left-button drag inside a pane is the terminal's own text selection
 * for as long as the pointer stays in that pane. As soon as the pointer
 * is over a different pane of the split screen, the drag turns into a
 * pane move: the selection is cancelled, the destination pane is marked,
 * and releasing the button swaps the two panes. Escape (or losing the
 * mouse capture) abandons the move.
 */
static bool g_pane_drag_active = false;
static WinGuiSeat *g_pane_drag_src = NULL;   /* the pane being moved */
static WinGuiSeat *g_pane_drag_over = NULL;  /* pane under the pointer */
static HWND g_pane_drag_hwnd = NULL;         /* window holding the mouse */

/*
 * Called for each mouse move while the left button is held in the
 * terminal of pane `wgs': if the pointer has crossed into another pane,
 * start (or continue) a pane drag and say so.
 */
static bool pane_drag_check(WinGuiSeat *wgs)
{
    POINT pt;
    WinGuiSeat *over;

    if (!split_view_active() || !wgs)
        return false;
    GetCursorPos(&pt);
    over = split_pane_at_screen(pt);
    if (!over || over == wgs)
        return false;              /* still over the pane we started in */

    if (!g_pane_drag_active) {
        term_cancel_selection_drag(wgs->term);
        g_pane_drag_active = true;
        g_pane_drag_src = wgs;
        g_pane_drag_hwnd = wgs->term_hwnd;
    }
    if (g_pane_drag_over != over) {
        g_pane_drag_over = over;
        if (tab_frame_hwnd)
            InvalidateRect(tab_frame_hwnd, NULL, FALSE);
    }
    SetCursor(LoadCursor(NULL, IDC_SIZEALL));
    return true;
}

/* Follow the pointer while a pane drag is in progress. */
static void pane_drag_update(void)
{
    POINT pt;
    WinGuiSeat *over;

    if (!g_pane_drag_active)
        return;
    GetCursorPos(&pt);
    over = split_pane_at_screen(pt);
    if (over == g_pane_drag_src)
        over = NULL;
    if (over != g_pane_drag_over) {
        g_pane_drag_over = over;
        if (tab_frame_hwnd)
            InvalidateRect(tab_frame_hwnd, NULL, FALSE);
    }
    if (over)
        SetCursor(LoadCursor(NULL, IDC_SIZEALL));
}

/* Finish (or abandon) a pane drag; returns true if the panes swapped. */
static bool pane_drag_end(bool drop)
{
    bool swapped = false;

    if (!g_pane_drag_active)
        return false;
    if (drop && g_pane_drag_over && g_pane_drag_src &&
        g_pane_drag_over != g_pane_drag_src)
        swapped = split_swap_panes(g_pane_drag_src, g_pane_drag_over);

    g_pane_drag_active = false;
    g_pane_drag_src = NULL;
    g_pane_drag_over = NULL;
    g_pane_drag_hwnd = NULL;

    if (swapped)
        tab_relayout();
    else if (tab_frame_hwnd)
        InvalidateRect(tab_frame_hwnd, NULL, FALSE);
    return swapped;
}

/*
 * The session the split dialogue handed back, and the direction the
 * menu item that opened it asked for. Both are set up before the box is
 * shown and read after it returns.
 */
static WinGuiSeat *g_split_choice = NULL;
static bool g_split_horizontal = false;

/*
 * Sessions that can be put in a new pane: the ones that are not in one
 * already (a session never appears twice), other than the active one,
 * whose pane is the one being divided.
 */
static bool split_candidate(WinGuiSeat *wgs)
{
    return !split_has_pane(wgs) &&
        !(tab_active >= 0 && tab_active < tab_count &&
          tab_list[tab_active] == wgs);
}

static int split_candidate_count(void)
{
    int n = 0;

    for (int i = 0; i < tab_count; i++)
        if (split_candidate(tab_list[i]))
            n++;
    return n;
}

/*
 * The box that picks the session for the new pane. It offers the tab
 * strip's own captions, so the numbers it shows are the numbers the
 * user types at Ctrl+<digit> and sees on the strip.
 */
static INT_PTR CALLBACK SplitSelProc(HWND hwnd, UINT msg,
                                     WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
      case WM_INITDIALOG: {
        HWND list = GetDlgItem(hwnd, IDC_SPLIT_LIST);
        wchar_t *text;

        text = i18n_lookup_w("Split Screen");
        if (text) {
            SetWindowTextW(hwnd, text);
            sfree(text);
        }
        text = i18n_lookup_w("Choose a session for the new pane:");
        if (text) {
            SetDlgItemTextW(hwnd, IDC_SPLIT_LABEL, text);
            sfree(text);
        }

        for (int i = 0; i < tab_count; i++) {
            wchar_t label[1024];
            LRESULT pos;

            if (!split_candidate(tab_list[i]))
                continue;
            tab_label(i, label, lenof(label));
            pos = SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)label);
            if (pos != LB_ERR)
                SendMessageW(list, LB_SETITEMDATA, pos,
                             (LPARAM)tab_list[i]);
        }
        if (SendMessage(list, LB_GETCOUNT, 0, 0) > 0)
            SendMessage(list, LB_SETCURSEL, 0, 0);
        return 1;
      }

      case WM_COMMAND:
        switch (LOWORD(wParam)) {
          case IDOK: {
            HWND list = GetDlgItem(hwnd, IDC_SPLIT_LIST);
            LRESULT sel = SendMessage(list, LB_GETCURSEL, 0, 0);
            WinGuiSeat *w = NULL;

            if (sel != LB_ERR)
                w = (WinGuiSeat *)SendMessage(list, LB_GETITEMDATA, sel, 0);
            /*
             * The session may have ended while the box was up: its
             * window is destroyed and its tab removed, so there is
             * nothing left to put in the new pane.
             */
            if (!w || tab_find(w) < 0)
                return 0;
            g_split_choice = w;
            EndDialog(hwnd, 1);
            return 0;
          }
          case IDC_SPLIT_LIST:
            if (HIWORD(wParam) == LBN_DBLCLK)
                SendMessage(hwnd, WM_COMMAND, IDOK, 0);
            return 0;
          case IDCANCEL:
            EndDialog(hwnd, 0);
            return 0;
        }
        return 0;

      case WM_CLOSE:
        EndDialog(hwnd, 0);
        return 0;
    }
    return 0;
}

/*
 * Divide the pane showing `target', putting `newseat' to its right (or
 * below it). The pane being divided may be the whole display area, when
 * `target' is not in a split at all, or any pane of the split it is
 * part of: only that pane's rectangle is halved, so a split of a split
 * nests naturally.
 *
 * When `target' is not part of an existing split, the pair gets a group
 * of its own rather than replacing the layout that is already set up:
 * other sessions keep the splits they were given, and switching back to
 * one of them finds its panes still there.
 */
static void split_pane_of(WinGuiSeat *target, WinGuiSeat *newseat,
                          bool horizontal)
{
    struct split_group *g;

    if (!target || !newseat)
        return;

    g = split_group_of(target);
    if (g) {
        /* Divide the pane `target' already has in its own split. */
        split_insert(g->root, target, newseat, horizontal);
    } else {
        g = snew(struct split_group);
        g->root = split_node_new(horizontal, split_leaf_new(target),
                                 split_leaf_new(newseat));
        g->next = g_split_groups;
        g_split_groups = g;
    }

    tab_relayout();
}

/*
 * Divide the active session's pane, putting `newseat' to its right (or
 * below it).
 */
static void split_pane_active(WinGuiSeat *newseat, bool horizontal)
{
    if (tab_active < 0 || tab_active >= tab_count)
        return;
    split_pane_of(tab_list[tab_active], newseat, horizontal);
}

/*
 * Menu entry point for "Split Left/Right..." and "Split Top/Bottom...":
 * ask which session to put in the new pane, then divide the active
 * session's pane with it.
 */
static void open_split_dialog(bool horizontal)
{
    if (tab_active < 0 || tab_active >= tab_count || !tab_frame_hwnd)
        return;

    if (split_candidate_count() <= 0) {
        message_box_i18n(tab_frame_hwnd,
                         "There is no other session to show in the new "
                         "pane.", "PuTTY", MB_ICONINFORMATION | MB_OK);
        return;
    }

    g_split_choice = NULL;
    g_split_horizontal = horizontal;

    EnableWindow(tab_frame_hwnd, 0);
    ShinyModalPumpBegin();
    DialogBoxW(hinst, MAKEINTRESOURCEW(IDD_SPLITBOX), tab_frame_hwnd,
               SplitSelProc);
    ShinyModalPumpEnd();
    EnableWindow(tab_frame_hwnd, 1);
    SetActiveWindow(tab_frame_hwnd);

    if (g_split_choice)
        split_pane_active(g_split_choice, g_split_horizontal);
    g_split_choice = NULL;

    /*
     * Closing the box leaves the keyboard focus on the frame, which
     * ignores the tab shortcuts; give it back to the session, as the
     * Preferences box does.
     */
    if (tab_active >= 0 && tab_active < tab_count && tab_list[tab_active])
        SetFocus(tab_list[tab_active]->term_hwnd);
}

/*
 * One of the panes has just been given the keyboard focus (the user
 * clicked in it, say). Keep the tab strip pointing at the session now in
 * use, and the frame's caption with it, without disturbing the layout:
 * the split view the pane belongs to stays as it is.
 */
static void frame_pane_focused(WinGuiSeat *wgs)
{
    int idx;

    if (!tab_frame_hwnd || !wgs || !split_has_pane(wgs))
        return;

    idx = tab_find(wgs);
    if (idx < 0 || idx == tab_active)
        return;

    tab_active = idx;
    frame_set_title(wgs);
    InvalidateRect(tab_frame_hwnd, NULL, true);
}

static void tab_relayout(void)
{
    int cw, ch, sh;
    bool tiled;
    RECT fr;

    if (!tab_frame_hwnd)
        return;

    GetClientRect(tab_frame_hwnd, &fr);
    cw = fr.right - fr.left;
    ch = fr.bottom - fr.top;

    /*
     * While the frame is minimised its client area collapses to
     * nothing. Sizing the terminal children to that would make them
     * reflow their contents into a single column (which the terminal
     * cannot reliably undo afterwards), so leave the tabs alone until
     * the frame has a usable client area again.
     */
    if (IsIconic(tab_frame_hwnd) || cw <= 0 || ch <= 0)
        return;

    tab_update_layout();
    sh = tab_strip_height();

    /* Not enough room left even for one row of terminal: don't shrink it */
    if (ch - sh - g_quick_h - g_batch_h <= 0)
        return;

    /*
     * Place the main-window file transfer partition on the left, and
     * tell it which session the active tab is so that it can show that
     * session's page, chooser or unsupported placeholder. The terminals
     * and the other main-window partitions were narrowed by
     * frame_side_left to leave its width free, so nothing overlaps.
     */
    {
        Backend *active_be = NULL;
        WinGuiSeat *active_wgs = NULL;
        bool supported = false;
        const wchar_t *label = NULL;
        const char *sessname = NULL;
        Conf *sessconf = NULL;
        wchar_t labelbuf[1024];
        int panel_w = frame_side_panel_width(&fr);

        if (tab_active >= 0 && tab_active < tab_count && tab_list &&
            tab_list[tab_active]) {
            WinGuiSeat *aw = tab_list[tab_active];

            active_wgs = aw;
            tab_label(tab_active, labelbuf, lenof(labelbuf));
            label = labelbuf;
            sessname = aw->sessname;
            sessconf = aw->conf;
            if (aw->backend && aw->backend->vt->protocol == PROT_SSH) {
                active_be = aw->backend;
                supported = true;
            }
        }

        if (g_tunnel_visible) {
            sftpgui_frame_layout(tab_frame_hwnd, active_be, supported,
                                 label, sessname, sessconf, NULL);
            if (panel_w > 0) {
                RECT pr;

                pr.left = 0;
                pr.top = side_panel_header_height();
                pr.right = panel_w;
                pr.bottom = fr.bottom;
                if (pr.bottom < pr.top)
                    pr.bottom = pr.top;
                tunnel_panel_layout(active_wgs, &pr);
            } else {
                tunnel_panel_layout(active_wgs, NULL);
            }
        } else {
            tunnel_panel_layout(active_wgs, NULL);
            if (panel_w > 0) {
                RECT pr;

                pr.left = 0;
                pr.top = side_panel_header_height();
                pr.right = panel_w;
                pr.bottom = fr.bottom;
                if (pr.bottom < pr.top)
                    pr.bottom = pr.top;
                sftpgui_frame_layout(tab_frame_hwnd, active_be, supported,
                                     label, sessname, sessconf, &pr);
            } else {
                sftpgui_frame_layout(tab_frame_hwnd, active_be, supported,
                                     label, sessname, sessconf, NULL);
            }
        }
    }

    /*
     * The split view is on show while the active session has a pane of
     * its own. Activating a tab that is not part of the split shows
     * that session by itself, filling the frame, exactly as it would if
     * there were no split at all.
     */
    tiled = split_view_active();

    if (tiled) {
        struct split_pane *root = split_root_current();

        for (int i = 0; i < tab_count; i++) {
            WinGuiSeat *w = tab_list[i];
            RECT r;

            if (!split_find_leaf(root, w)) {
                ShowWindow(w->term_hwnd, SW_HIDE);
                tab_place_scrollbar(w, false);
                continue;
            }
            /* Place it before showing it, so a pane coming back does not
             * flash at its old size. */
            if (frame_term_target(w, &r))
                SetWindowPos(w->term_hwnd, NULL, r.left, r.top,
                             r.right - r.left, r.bottom - r.top,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
            ShowWindow(w->term_hwnd, SW_SHOW);
            tab_place_scrollbar(w, true);
        }
    } else {
        for (int i = 0; i < tab_count; i++) {
            WinGuiSeat *w = tab_list[i];
            RECT r;

            /*
             * Use the same rectangle the window is pinned to (see
             * frame_term_target), so that the column reserved for the
             * scrollbar on its right is honoured here as well.
             */
            if (frame_term_target(w, &r))
                SetWindowPos(w->term_hwnd, i == tab_active ? HWND_TOP : NULL,
                             r.left, r.top, r.right - r.left,
                             r.bottom - r.top,
                             SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
            ShowWindow(w->term_hwnd, i == tab_active ? SW_SHOW : SW_HIDE);
            tab_place_scrollbar(w, i == tab_active);
        }
    }
    InvalidateRect(tab_frame_hwnd, NULL, true);
}

/* Index of the tab drawn under a client-area point, or -1 if none is */
static int tab_index_at(int mx, int my)
{
    POINT p = mpt(mx, my);

    /* Only the tabs that got a rectangle from tab_update_layout can be
     * hit: any that didn't fit into the strip are neither drawn nor
     * clickable, and dragging must agree with that. */
    for (int i = 0; i < g_tabcount; i++)
        if (PtInRect(&g_tabrects[i], p))
            return i;
    return -1;
}

/*
 * A drag has moved the pointer to (mx,my): if it is over another tab,
 * move the dragged tab to that position and redraw the strip. A single
 * move is enough however fast the pointer went, because afterwards the
 * dragged tab occupies the rectangle the pointer is in, so the next
 * move can only push it further. (Moving a step at a time would lose
 * tabs that the pointer jumped clean over.)
 */
static void tab_drag_update(int mx, int my)
{
    int target = tab_index_at(mx, my);

    if (target < 0 || target == g_tab_drag_idx)
        return;

    tab_move(g_tab_drag_idx, target);
    g_tab_drag_idx = target;
    tab_relayout();
}

static void tab_activate(int idx)
{
    if (idx < 0 || idx >= tab_count)
        return;
    tab_active = idx;
    WinGuiSeat *w = tab_list[idx];
    frame_set_title(w);
    tab_relayout();
    SetFocus(w->term_hwnd);
}

/*
 * Ctrl+1 .. Ctrl+9 switch straight to the tab carrying that number in
 * its label (see tab_label). The whole chord is reserved for this: a
 * Ctrl+digit whose number has no tab is swallowed rather than handed to
 * the session, and TranslateKey correspondingly no longer turns
 * Ctrl+2 .. Ctrl+8 into control characters. Numpad digits are
 * deliberately not included, nor is the chord with Shift or Alt also
 * held (so Ctrl+Alt+digit stays available to the keyboard layout).
 *
 * Returns true if the keystroke was consumed (i.e. it was Ctrl+digit).
 */
static bool tab_switch_key(int vk)
{
    int idx;

    /* Can be switched off in the Preferences dialogue. */
    if (!conf_get_bool(main_prefs(), CONF_pref_ctrl_digit_switch))
        return false;

    if (vk < '1' || vk > '9')
        return false;
    if (!(GetKeyState(VK_CONTROL) & 0x8000) ||
        (GetKeyState(VK_MENU) & 0x8000) ||
        (GetKeyState(VK_SHIFT) & 0x8000))
        return false;

    /*
     * A Ctrl+digit beyond the last tab is still consumed; it just does
     * nothing, so the number keys behave predictably no matter how many
     * sessions are open.
     */
    idx = vk - '1';
    if (idx < tab_count && tab_list && tab_list[idx])
        tab_activate(idx);
    return true;
}

/*
 * Ctrl+Shift+W closes the active tab. The chord is taken ahead of
 * TranslateKey, so it never reaches the session. Plain Ctrl+W is
 * deliberately left alone: that is the shell's `werase' (and the local
 * line editor's delete-word), and stealing it would break ordinary
 * terminal use.
 *
 * Alt is excluded so that Ctrl+Alt+Shift+W (which some keyboard
 * layouts use for a character) stays out of the way.
 *
 * Returns true if the keystroke was consumed (i.e. it was
 * Ctrl+Shift+W).
 */
static bool tab_close_key(int vk, LPARAM lParam)
{
    /* Can be switched off in the Preferences dialogue. */
    if (!conf_get_bool(main_prefs(), CONF_pref_ctrl_shift_w_close))
        return false;

    if (vk != 'W')
        return false;
    if (!(GetKeyState(VK_CONTROL) & 0x8000) ||
        !(GetKeyState(VK_SHIFT) & 0x8000) ||
        (GetKeyState(VK_MENU) & 0x8000))
        return false;

    /*
     * Swallow key auto-repeat rather than acting on it: otherwise
     * holding the chord down would close tab after tab as fast as the
     * keyboard repeats.
     */
    if (lParam & (1 << 30))
        return true;

    close_tab(tab_active, true);
    return true;
}

/*
 * Ctrl+= / Ctrl++ enlarge the terminal font, and Ctrl+- shrink it, in
 * steps of FONT_ZOOM_STEP percent of the size in the configuration.
 * Shift is allowed, so Ctrl+Shift+= (which is what produces '+' on
 * layouts where the plus needs a shift) zooms in as well; Alt is not,
 * because Ctrl+Alt+... is AltGr on keyboard layouts that use it for
 * real characters.
 *
 * Key auto-repeat is deliberately not suppressed, so holding the chord
 * down zooms continuously.
 *
 * Returns true if the keystroke was consumed (i.e. it was a zoom
 * chord).
 */
static bool font_zoom_key(WinGuiSeat *wgs, int vk)
{
    if (!(GetKeyState(VK_CONTROL) & 0x8000) ||
        (GetKeyState(VK_MENU) & 0x8000))
        return false;

    if (vk == VK_OEM_PLUS || vk == VK_ADD)
        font_zoom_apply(wgs, +FONT_ZOOM_STEP);
    else if (vk == VK_OEM_MINUS || vk == VK_SUBTRACT)
        font_zoom_apply(wgs, -FONT_ZOOM_STEP);
    else
        return false;

    return true;
}

/*
 * The system caret is a bitmap the size of one character cell, so it
 * has to be rebuilt whenever the font metrics change, or CreateCaret
 * rejects it as being the wrong size and the caret is lost.
 */
static void font_caret_rebuild(WinGuiSeat *wgs)
{
    int size;
    char *bits;
    HBITMAP newbm;

    if (!wgs || !wgs->term_hwnd || wgs->font_width < 1 ||
        wgs->font_height < 1)
        return;

    size = (wgs->font_width + 15) / 16 * 2 * wgs->font_height;
    bits = snewn(size, char);
    memset(bits, 0, size);
    newbm = CreateBitmap(wgs->font_width, wgs->font_height, 1, 1, bits);
    sfree(bits);

    if (!newbm)
        return;

    CreateCaret(wgs->term_hwnd, newbm, wgs->font_width, wgs->font_height);
    if (wgs->caretbm)
        DeleteObject(wgs->caretbm);
    wgs->caretbm = newbm;
    if (GetFocus() == wgs->term_hwnd)
        ShowCaret(wgs->term_hwnd);
}

/*
 * Re-fit the terminal to the font it is currently using: work out how
 * many of the new character cells fit into the window's client area,
 * give that to the terminal, and repaint.
 *
 * The terminal window in this build is a child of the tab frame and is
 * sized by the frame (tab_relayout), not by PuTTY itself, so its
 * geometry does not change when the font does - which means no WM_SIZE
 * arrives, and anything that was waiting for one to recalculate the
 * character grid never runs. Without this the text is drawn at the new
 * size into the grid computed for the old one, and the rows that no
 * longer fit (the cursor line among them) are cut off the bottom of the
 * window until some unrelated resize forces the calculation. So do the
 * calculation WM_SIZE would have done, here and now; rows and columns
 * therefore change with the font, exactly as they do when the frame
 * itself is resized.
 */
static void refit_terminal_to_font(WinGuiSeat *wgs)
{
    RECT cr, wr;

    if (!wgs || !wgs->term || !wgs->term_hwnd)
        return;

    GetClientRect(wgs->term_hwnd, &cr);
    wm_size_resize_term(wgs, MAKELPARAM(cr.right - cr.left,
                                        cr.bottom - cr.top));

    recompute_window_offset(wgs);

    /*
     * Keep the window-furniture measurements in step with the new cell
     * size, so that any later sizing calculation (WM_SIZING, a backend
     * resize request) still works in terms of the new font.
     */
    GetWindowRect(wgs->term_hwnd, &wr);
    wgs->extra_width = wr.right - wr.left - cr.right + cr.left +
        wgs->offset_width*2;
    wgs->extra_height = wr.bottom - wr.top - cr.bottom + cr.top +
        wgs->offset_height*2;

    InvalidateRect(wgs->term_hwnd, NULL, true);
}

/*
 * Rebuild the fonts at a new zoom level and re-fit the terminal to the
 * space it occupies.
 */
static void font_zoom_apply(WinGuiSeat *wgs, int delta)
{
    int zoom;

    if (!wgs || !wgs->term || !wgs->term_hwnd)
        return;

    zoom = wgs->font_zoom + delta;
    if (zoom < FONT_ZOOM_MIN)
        zoom = FONT_ZOOM_MIN;
    if (zoom > FONT_ZOOM_MAX)
        zoom = FONT_ZOOM_MAX;
    if (zoom == wgs->font_zoom)
        return;

    wgs->font_zoom = zoom;

    deinit_fonts(wgs);
    init_fonts(wgs, 0, 0);
    font_caret_rebuild(wgs);
    refit_terminal_to_font(wgs);
}

static void tab_add(WinGuiSeat *wgs)
{

    tab_list = sresize(tab_list, tab_count + 1, WinGuiSeat *);
    tab_list[tab_count] = wgs;
    tab_count++;
    tab_activate(tab_count - 1);

    /*
     * A session opened while we are already full screen has to pick up
     * the full-screen scroll-bar setting rather than its own.
     */
    frame_sync_scrollbars();
}

static void open_new_session_dialog(void)
{
    Conf *c = conf_new();
    /*
     * Load the saved Default Settings as the starting point, the same
     * way the first session at startup does (gui_term_process_cmdline
     * calls do_defaults(NULL, ...)), so that this box shows the same
     * configuration. Loading "Default Settings" also clears the
     * remembered session name, which is what we want here: if the user
     * cancels the box below, or opens it and configures a session by
     * hand, this session's tab won't claim to be something it isn't.
     * If the user does pick or save a session in the box, that records
     * its name for us again.
     */
    do_defaults(NULL, c);
    if (do_config(c)) {
        const char *sessname = settings_loaded_session_name();
        wchar_t *tab_name = tab_name_from_session(sessname);
        prepare_session(c);
        new_session(c, tab_name, sessname);
        sfree(tab_name);
        /* ... and any others the box asked for (a batch open). */
        open_pending_batch_sessions();
    } else {
        conf_free(c);
    }
}

/*
 * Open the saved sessions that the configuration box has queued up, each
 * in its own tab. This is how `Batch open' on a folder of saved sessions
 * ends up starting the whole folder.
 */
static void open_pending_batch_sessions(void)
{
    char *name;

    while (settings_batch_open_pop(&name)) {
        Conf *c = conf_new();
        if (load_settings(name, c)) {
            wchar_t *tab_name = tab_name_from_session(name);
            prepare_session(c);
            new_session(c, tab_name, name);
            sfree(tab_name);
        } else {
            conf_free(c);
        }
        sfree(name);
    }
}

/*
 * Close the tab at `idx'. A session that is still connected is
 * confirmed first when the user has "Warn before closing window"
 * switched on, and always when `always_warn' is set: the Ctrl+Shift+W
 * shortcut passes that, so a stray keystroke cannot silently drop a
 * live connection even for someone who normally has the warning off.
 * The close box on the tab and the terminal's own close box keep
 * honouring the setting.
 */
static void close_tab(int idx, bool always_warn)
{
    if (idx < 0 || idx >= tab_count)
        return;
    WinGuiSeat *w = tab_list[idx];
    if (w->backend && !w->session_closed &&
        (always_warn || conf_get_bool(main_prefs(), CONF_pref_warn_on_close))) {
        /*
         * Warn the same way the terminal window's own close box does,
         * including the backend's note about any downstream
         * connections this upstream is carrying: closing the tab
         * takes those down too.
         */
        char *additional = NULL;
        char *msg;
        if (w->backend->vt->close_warn_text)
            additional = w->backend->vt->close_warn_text(w->backend);
        msg = dupprintf(i18n_or("Are you sure you want to close this "
                                 "session?%s%s"),
                        additional ? "\n" : "",
                        additional ? additional : "");
        int r = message_box_i18n(tab_frame_hwnd, msg, "PuTTY",
                                 MB_ICONWARNING | MB_OKCANCEL | MB_DEFBUTTON1);
        sfree(msg);
        sfree(additional);
        if (r == IDCANCEL)
            return;
    }
    DestroyWindow(w->term_hwnd);
}

/*
 * Fill in a menu with the saved sessions. Sessions whose names contain
 * '/' are grouped into submenus named after the folders, i.e. the
 * session "prod/web-01" appears in the "prod" submenu as "web-01"; the
 * name may have any number of '/'s in it.
 *
 * The ID stored with each session's menu item encodes its index in
 * sesslist, so the command handler can work out which session was
 * picked.
 *
 * A menu is a flat list, but the configuration box shows the sessions
 * as a tree the user can drag into an order of their own, so the menu
 * has to reproduce that order: the two are the same list of sessions,
 * and an item which moves in one of them and not the other is
 * disconcerting. The dragged order is kept in a separate file (see
 * read_sessions_order()); the items are named in it depth first, with a
 * '/' on the end of a folder's name. Items the file doesn't mention - a
 * session saved since the last drag - come after the ones it does, in
 * the alphabetical order sesslist supplied them in, which is where the
 * tree puts them as well.
 */
struct saved_order {
    char **keys;
    int n;
    size_t size;
};

static void saved_order_load(struct saved_order *so)
{
    strbuf *sb;

    so->keys = NULL;
    so->n = so->size = 0;

    sb = read_sessions_order();
    if (!sb)
        return;

    BinarySource src[1];

    BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(sb));
    while (true) {
        const char *entry = get_asciz(src);

        if (get_err(src))
            break;
        if (!*entry)
            continue;
        sgrowarray(so->keys, so->size, so->n);
        so->keys[so->n++] = dupstr(entry);
    }
    strbuf_free(sb);
}

static void saved_order_free(struct saved_order *so)
{
    int i;

    for (i = 0; i < so->n; i++)
        sfree(so->keys[i]);
    sfree(so->keys);
}

/* Where an item with this key (path, '/' on the end of a folder) comes. */
static int saved_order_rank(const struct saved_order *so, const char *key)
{
    int i;

    for (i = 0; i < so->n; i++)
        if (!strcmp(so->keys[i], key))
            return i;
    return INT_MAX;                    /* not mentioned: keep it last */
}

/*
 * Hosts read from ~/.ssh/config for the "+" button's menus. They are
 * not PuTTY saved sessions, so they stay out of sesslist and never
 * appear in the session management panel. Only HostName (or the Host
 * alias itself when HostName is absent), Port and User are taken from
 * the config; every other setting comes from the "Default Settings"
 * session.
 */
struct sshcfg_host {
    char *alias;
    char *hostname;
    char *username;
    int port;
};

struct sshcfg_option {
    char *key;
    char *value;
};

struct sshcfg_block {
    bool global;               /* options before the first Host or Match */
    bool match_block;          /* a Match block: never matches a Host */
    char **patterns;
    int npatterns;
    struct sshcfg_option *opts;
    int nopts;
    size_t optsize;
};

static struct sshcfg_host *g_sshcfg_hosts;
static int g_sshcfg_nhosts;

static void sshcfg_clear_hosts(void)
{
    int i;

    for (i = 0; i < g_sshcfg_nhosts; i++) {
        sfree(g_sshcfg_hosts[i].alias);
        sfree(g_sshcfg_hosts[i].hostname);
        sfree(g_sshcfg_hosts[i].username);
    }
    sfree(g_sshcfg_hosts);
    g_sshcfg_hosts = NULL;
    g_sshcfg_nhosts = 0;
}

static char *sshcfg_config_path(void)
{
    const char *home = getenv("USERPROFILE");

    if (!home || !*home)
        home = getenv("HOME");
    if (!home || !*home)
        return NULL;
    return dupcat(home, "\\.ssh\\config");
}

static const char *sshcfg_skip_ws(const char *p)
{
    while (*p && isspace((unsigned char)*p))
        p++;
    return p;
}

static char *sshcfg_read_keyword(const char **pp)
{
    const char *p = *pp;
    strbuf *sb;

    if (!*p || *p == '#')
        return NULL;
    sb = strbuf_new();
    while (*p && !isspace((unsigned char)*p) && *p != '=' && *p != '#')
        put_byte(sb, *p++);
    *pp = p;
    return strbuf_to_str(sb);
}

static char *sshcfg_read_word(const char **pp)
{
    const char *p = *pp;
    strbuf *sb;
    char quote = 0;

    if (!*p || *p == '#')
        return NULL;

    sb = strbuf_new();
    if (*p == '"' || *p == '\'') {
        quote = *p++;
        while (*p && *p != quote) {
            if (*p == '\\' && p[1])
                p++;
            put_byte(sb, *p++);
        }
        if (*p == quote)
            p++;
    } else {
        while (*p && !isspace((unsigned char)*p) && *p != '#') {
            if (*p == '\\' && p[1])
                p++;
            put_byte(sb, *p++);
        }
    }
    *pp = p;
    return strbuf_to_str(sb);
}

static void sshcfg_free_words(char **words, int n)
{
    int i;

    for (i = 0; i < n; i++)
        sfree(words[i]);
    sfree(words);
}

static void sshcfg_free_blocks(struct sshcfg_block *blocks, int nblocks)
{
    int i, j;

    for (i = 0; i < nblocks; i++) {
        sshcfg_free_words(blocks[i].patterns, blocks[i].npatterns);
        for (j = 0; j < blocks[i].nopts; j++) {
            sfree(blocks[i].opts[j].key);
            sfree(blocks[i].opts[j].value);
        }
        sfree(blocks[i].opts);
    }
    sfree(blocks);
}

static struct sshcfg_block *sshcfg_add_block(struct sshcfg_block **blocks,
                                             size_t *size, int *nblocks)
{
    struct sshcfg_block *b;

    sgrowarray(*blocks, *size, *nblocks);
    b = &(*blocks)[(*nblocks)++];
    memset(b, 0, sizeof(*b));
    return b;
}

static int sshcfg_match_pattern(const char *pat, const char *str)
{
    while (*pat) {
        if (*pat == '*') {
            while (*pat == '*')
                pat++;
            if (!*pat)
                return true;
            while (*str) {
                if (sshcfg_match_pattern(pat, str))
                    return true;
                str++;
            }
            return false;
        } else if (*pat == '?') {
            if (!*str)
                return false;
            pat++;
            str++;
        } else {
            if (!*str ||
                tolower((unsigned char)*pat) !=
                tolower((unsigned char)*str))
                return false;
            pat++;
            str++;
        }
    }
    return !*str;
}

static int sshcfg_block_matches(const struct sshcfg_block *b,
                                const char *alias)
{
    int i;
    bool matched = false;

    if (b->global)
        return true;
    if (b->match_block)
        return false;

    for (i = 0; i < b->npatterns; i++) {
        const char *pat = b->patterns[i];

        if (*pat == '!') {
            if (sshcfg_match_pattern(pat + 1, alias))
                return false;
        } else if (sshcfg_match_pattern(pat, alias)) {
            matched = true;
        }
    }
    return matched;
}

static int sshcfg_parse_port(const char *s)
{
    char *end;
    long v;

    if (!s || !*s)
        return 0;
    v = strtol(s, &end, 10);
    if (*end || v <= 0 || v > 65535)
        return 0;
    return (int)v;
}

static char *sshcfg_expand_hostname(const char *value, const char *alias,
                                    const char *username, int port)
{
    const char *p = value;
    strbuf *sb = strbuf_new();

    while (*p) {
        if (*p != '%' || !p[1]) {
            put_byte(sb, *p++);
            continue;
        }
        p++;
        switch (*p) {
          case 'h':
          case 'n':
            put_data(sb, alias, strlen(alias));
            break;
          case 'r':
            if (username && *username)
                put_data(sb, username, strlen(username));
            break;
          case 'p': {
            char num[16];
            sprintf(num, "%d", port > 0 ? port : 22);
            put_data(sb, num, strlen(num));
            break;
          }
          case '%':
            put_byte(sb, '%');
            break;
          default:
            put_byte(sb, '%');
            put_byte(sb, *p);
            break;
        }
        p++;
    }
    return strbuf_to_str(sb);
}

static void sshcfg_reload_hosts(void)
{
    char *path;
    Filename *fn;
    FILE *fp;
    char *line;
    struct sshcfg_block *blocks = NULL;
    size_t blocksize = 0;
    int nblocks = 0;

    sshcfg_clear_hosts();

    path = sshcfg_config_path();
    if (!path)
        return;
    fn = filename_from_str(path);
    sfree(path);
    fp = f_open(fn, "r", false);
    filename_free(fn);
    if (!fp)
        return;

    while ((line = fgetline(fp)) != NULL) {
        const char *p = sshcfg_skip_ws(line);
        char *keyword;
        char **args = NULL;
        size_t argsize = 0;
        int nargs = 0;

        if (!*p || *p == '#') {
            sfree(line);
            continue;
        }

        keyword = sshcfg_read_keyword(&p);
        if (!keyword) {
            sfree(line);
            continue;
        }

        p = sshcfg_skip_ws(p);
        if (*p == '=') {
            p++;
            p = sshcfg_skip_ws(p);
        }

        while (true) {
            char *word;
            p = sshcfg_skip_ws(p);
            if (!*p || *p == '#')
                break;
            word = sshcfg_read_word(&p);
            if (!word)
                break;
            sgrowarray(args, argsize, nargs);
            args[nargs++] = word;
        }

        if (!stricmp(keyword, "Host")) {
            struct sshcfg_block *b =
                sshcfg_add_block(&blocks, &blocksize, &nblocks);
            b->patterns = args;
            b->npatterns = nargs;
            args = NULL;
            nargs = 0;
        } else if (!stricmp(keyword, "Match")) {
            sshcfg_add_block(&blocks, &blocksize, &nblocks)->match_block =
                true;
        } else if (!stricmp(keyword, "HostName") ||
                   !stricmp(keyword, "User") ||
                   !stricmp(keyword, "Port")) {
            if (nargs > 0) {
                struct sshcfg_block *b;

                if (nblocks == 0) {
                    b = sshcfg_add_block(&blocks, &blocksize, &nblocks);
                    b->global = true;
                } else {
                    b = &blocks[nblocks - 1];
                }
                sgrowarray(b->opts, b->optsize, b->nopts);
                b->opts[b->nopts].key = dupstr(keyword);
                b->opts[b->nopts].value = dupstr(args[0]);
                b->nopts++;
            }
        }

        sshcfg_free_words(args, nargs);
        sfree(keyword);
        sfree(line);
    }
    fclose(fp);

    {
        char **aliases = NULL;
        size_t aliasesize = 0;
        int naliases = 0;
        int i, j;

        for (i = 0; i < nblocks; i++) {
            struct sshcfg_block *b = &blocks[i];

            if (b->global || b->match_block)
                continue;
            for (j = 0; j < b->npatterns; j++) {
                const char *pat = b->patterns[j];
                const char *q;
                bool concrete = (*pat && *pat != '!');
                int k;

                if (concrete) {
                    for (q = pat; *q; q++) {
                        if (*q == '*' || *q == '?') {
                            concrete = false;
                            break;
                        }
                    }
                }
                if (!concrete)
                    continue;
                for (k = 0; k < naliases; k++) {
                    if (!stricmp(aliases[k], pat))
                        break;
                }
                if (k < naliases)
                    continue;
                sgrowarray(aliases, aliasesize, naliases);
                aliases[naliases++] = dupstr(pat);
            }
        }

        if (naliases > 0) {
            g_sshcfg_hosts = snewn(naliases, struct sshcfg_host);
            g_sshcfg_nhosts = 0;

            for (i = 0; i < naliases; i++) {
                const char *alias = aliases[i];
                char *raw_host = NULL, *raw_user = NULL, *raw_port = NULL;
                struct sshcfg_host *h = &g_sshcfg_hosts[g_sshcfg_nhosts];

                for (j = 0; j < nblocks; j++) {
                    struct sshcfg_block *b = &blocks[j];
                    int k;

                    if (!sshcfg_block_matches(b, alias))
                        continue;
                    for (k = 0; k < b->nopts; k++) {
                        const char *key = b->opts[k].key;
                        const char *val = b->opts[k].value;

                        if (!stricmp(key, "HostName") && !raw_host)
                            raw_host = dupstr(val);
                        else if (!stricmp(key, "User") && !raw_user)
                            raw_user = dupstr(val);
                        else if (!stricmp(key, "Port") && !raw_port)
                            raw_port = dupstr(val);
                    }
                }

                h->alias = dupstr(alias);
                h->username = raw_user;
                h->port = raw_port ? sshcfg_parse_port(raw_port) : 0;
                h->hostname = raw_host ?
                    sshcfg_expand_hostname(raw_host, alias, raw_user,
                                           h->port) :
                    dupstr(alias);
                sfree(raw_host);
                sfree(raw_port);
                g_sshcfg_nhosts++;
            }
        }

        for (i = 0; i < naliases; i++)
            sfree(aliases[i]);
        sfree(aliases);
    }

    sshcfg_free_blocks(blocks, nblocks);
}

/*
 * Append the ~/.ssh/config hosts to a menu, below a separator when
 * anything else is already in it.
 */
static void append_sshcfg_menu(HMENU menu, UINT id_base, int max_entries)
{
    int limit, i;

    if (g_sshcfg_nhosts <= 0)
        return;

    if (GetMenuItemCount(menu) > 0)
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);

    limit = g_sshcfg_nhosts;
    if (limit > max_entries)
        limit = max_entries;

    for (i = 0; i < limit; i++) {
        wchar_t *label = dup_mb_to_wc(CP_UTF8, g_sshcfg_hosts[i].alias);

        if (!label)
            continue;
        AppendMenuW(menu, MF_ENABLED, id_base + i * MENU_SAVED_STEP,
                    label);
        sfree(label);
    }
}

/*
 * Build the Conf for a ~/.ssh/config host: the "Default Settings"
 * session supplies everything except the SSH protocol, HostName, Port
 * and User read from the config.
 */
static Conf *sshcfg_conf_for_host(int idx)
{
    struct sshcfg_host *h;
    Conf *conf;

    if (idx < 0 || idx >= g_sshcfg_nhosts)
        return NULL;
    h = &g_sshcfg_hosts[idx];

    conf = conf_new();
    do_defaults(NULL, conf);
    conf_set_int(conf, CONF_protocol, PROT_SSH);
    conf_set_str(conf, CONF_host, h->hostname);
    if (h->username && *h->username)
        conf_set_str(conf, CONF_username, h->username);
    if (h->port > 0)
        conf_set_int(conf, CONF_port, h->port);
    return conf;
}

static wchar_t *sshcfg_tab_name(int idx)
{
    if (idx < 0 || idx >= g_sshcfg_nhosts)
        return NULL;
    return dup_mb_to_wc(CP_UTF8, g_sshcfg_hosts[idx].alias);
}

static void open_sshcfg_host(int idx)
{
    Conf *conf = sshcfg_conf_for_host(idx);

    if (!conf)
        return;
    {
        wchar_t *tab_name = sshcfg_tab_name(idx);

        prepare_session(conf);
        new_session(conf, tab_name, NULL);
        sfree(tab_name);
    }
}

/* One item of the menu at some level of the folder tree. */
struct saved_menu_item {
    char *path;       /* full path, with a '/' on the end of a folder's */
    bool isfolder;
    int index;        /* index in sesslist, for a session */
    int rank;         /* position in the saved order */
};

static void build_saved_menu_level(HMENU menu, UINT id_base,
                                   const char *prefix,
                                   const struct saved_order *so,
                                   int *emitted, int limit)
{
    struct saved_menu_item *items = NULL;
    int nitems = 0;
    size_t size = 0;
    size_t plen = strlen(prefix);
    int i, j;

    /*
     * Work out what sits directly inside this folder: the sessions
     * whose names are `prefix' followed by a name containing no '/',
     * and the folders which the names of the others put in here.
     */
    for (i = 1; i < sesslist.nsessions; i++) {
        const char *name = sesslist.sessions[i];
        const char *rest, *slash;
        size_t clen;
        bool isfolder;
        char *path;

        if (strncmp(name, prefix, plen) != 0)
            continue;
        rest = name + plen;
        if (!*rest)
            continue;

        slash = strchr(rest, '/');
        isfolder = (slash != NULL);
        clen = isfolder ? (size_t)(slash - rest) : strlen(rest);
        path = isfolder ? dupprintf("%s%.*s/", prefix, (int)clen, rest)
                        : dupprintf("%s%.*s", prefix, (int)clen, rest);

        for (j = 0; j < nitems; j++)
            if (!strcmp(items[j].path, path))
                break;
        if (j < nitems) {
            sfree(path);           /* a folder that several sessions share */
            continue;
        }

        sgrowarray(items, size, nitems);
        items[nitems].path = path;
        items[nitems].isfolder = isfolder;
        items[nitems].index = isfolder ? -1 : i;
        items[nitems].rank = saved_order_rank(so, path);
        nitems++;
    }

    /*
     * Put them in the order the tree shows them: the ones named in the
     * saved order, in that order, then the rest as they arrived (which
     * is alphabetical, since sesslist is sorted). Insertion sort, so
     * that the unmentioned items keep that order rather than being
     * shuffled as qsort is free to do.
     */
    for (i = 1; i < nitems; i++) {
        struct saved_menu_item item = items[i];

        for (j = i; j > 0 && items[j - 1].rank > item.rank; j--)
            items[j] = items[j - 1];
        items[j] = item;
    }

    for (i = 0; i < nitems; i++) {
        const char *label = items[i].path + plen;

        if (items[i].isfolder) {
            HMENU sub = CreatePopupMenu();
            char *text;

            build_saved_menu_level(sub, id_base, items[i].path, so,
                                   emitted, limit);
            if (!GetMenuItemCount(sub)) {
                /* Everything in it was past the menu's size limit. */
                DestroyMenu(sub);
                continue;
            }
            text = dupprintf("%.*s", (int)(strlen(label) - 1), label);
            AppendMenu(menu, MF_POPUP | MF_ENABLED, (UINT_PTR)sub, text);
            sfree(text);
        } else if (*emitted < limit) {
            AppendMenu(menu, MF_ENABLED,
                       id_base + (items[i].index - 1) * MENU_SAVED_STEP,
                       label);
            (*emitted)++;
        }
    }

    for (i = 0; i < nitems; i++)
        sfree(items[i].path);
    sfree(items);
}

static void build_savedsess_menu_base(HMENU menu, UINT id_base,
                                      int max_entries, bool show_empty)
{
    struct saved_order so;
    int emitted = 0, limit;

    while (DeleteMenu(menu, 0, MF_BYPOSITION))
        continue;

    if (sesslist.nsessions <= 1) {
        if (show_empty)
            AppendMenu(menu, MF_GRAYED, id_base, "(No sessions)");
        return;
    }

    /*
     * The id space is spaced out by MENU_SAVED_STEP, so only so many
     * sessions fit in the range given by the caller. The first ones in
     * display order are the ones to keep.
     */
    limit = sesslist.nsessions - 1;
    if (limit > max_entries)
        limit = max_entries;

    saved_order_load(&so);
    build_saved_menu_level(menu, id_base, "", &so, &emitted, limit);
    saved_order_free(&so);
}

static void build_savedsess_menu(HMENU menu, bool show_empty)
{
    build_savedsess_menu_base(menu, IDM_SAVED_MIN, MENU_SAVED_MAX,
                              show_empty);
}

static void frame_build_saved_menu(void)
{
    if (!frame_savedsess_menu)
        return;

    get_sesslist(&sesslist, false);
    get_sesslist(&sesslist, true);
    sshcfg_reload_hosts();

    /*
     * build_savedsess_menu() empties the menu and puts the saved sessions
     * in, so the entries added here go in afterwards, in front of them.
     */
    build_savedsess_menu(frame_savedsess_menu, g_sshcfg_nhosts <= 0);

    /*
     * Opening a brand new session heads the list, set off by a line from
     * the sessions that already exist (no line when there are none to
     * set it off from).
     */
    menu_insert(frame_savedsess_menu, 0, MF_BYPOSITION | MF_ENABLED,
                IDM_NEWSESS, "Ne&w Session...");
    if (sesslist.nsessions > 1)
        InsertMenuW(frame_savedsess_menu, 1, MF_BYPOSITION | MF_SEPARATOR,
                    0, NULL);

    append_sshcfg_menu(frame_savedsess_menu, IDM_SSHCFG_MIN,
                       MENU_SSHCFG_MAX);
}

/*
 * Pop up the menu hanging from the bottom left corner of the "+" on the
 * tab strip: "New Session..." at the top, then the saved-session list,
 * as a quick way to open another session without going through the
 * configuration box.
 */
static void frame_popup_saved_menu(HWND owner)
{
    POINT pt;
    UINT cmd;

    frame_build_saved_menu();
    if (!frame_savedsess_menu)
        return;

    {
        WinGuiSeat *w = frame_current_seat();
        if (w)
            show_mouseptr(w, true);    /* the menu needs a pointer */
    }

    if (g_plusrect.right > g_plusrect.left &&
        g_plusrect.bottom > g_plusrect.top) {
        pt.x = g_plusrect.left;
        pt.y = g_plusrect.bottom;
        ClientToScreen(owner, &pt);
    } else {
        GetCursorPos(&pt);
    }

    cmd = frame_track_popup_menu(
        frame_savedsess_menu,
        TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD,
        pt.x, pt.y, owner);
    if (cmd)
        SendMessage(owner, WM_SYSCOMMAND, cmd, 0);
}

/*
 * Pop up the "+" button's right-click menu: "Split Left/Right" and
 * "Split Top/Bottom", each carrying the same saved-session list as the
 * "+" button's left-click menu. Picking a session opens it in a new tab
 * and immediately splits the pane of the session that was active when
 * the menu was opened, putting the new session beside it (to its right,
 * or below it).
 */
static void frame_popup_split_menu(HWND owner)
{
    HMENU menu, sub_lr, sub_tb;
    POINT pt;
    UINT cmd;
    WinGuiSeat *prev_active = frame_current_seat();

    get_sesslist(&sesslist, false);
    get_sesslist(&sesslist, true);
    sshcfg_reload_hosts();

    sub_lr = CreatePopupMenu();
    sub_tb = CreatePopupMenu();
    build_savedsess_menu_base(sub_lr, IDM_SPLITS_LR_MIN, MENU_SPLITS_MAX,
                              g_sshcfg_nhosts <= 0);
    build_savedsess_menu_base(sub_tb, IDM_SPLITS_TB_MIN, MENU_SPLITS_MAX,
                              g_sshcfg_nhosts <= 0);
    append_sshcfg_menu(sub_lr, IDM_SSHCFG_SPLITS_LR_MIN,
                       MENU_SSHCFG_SPLITS_LR_MAX);
    append_sshcfg_menu(sub_tb, IDM_SSHCFG_SPLITS_TB_MIN,
                       MENU_SSHCFG_SPLITS_TB_MAX);

    menu = CreatePopupMenu();
    {
        DWORD split_flags = (tab_active >= 0 && tab_active < tab_count) ?
            MF_ENABLED : MF_GRAYED;

        menu_add(menu, MF_POPUP | split_flags, (UINT_PTR)sub_lr,
                 "Split &Left/Right...");
        menu_add(menu, MF_POPUP | split_flags, (UINT_PTR)sub_tb,
                 "Split &Top/Bottom...");
    }

    if (prev_active)
        show_mouseptr(prev_active, true);   /* the menu needs a pointer */
    GetCursorPos(&pt);
    cmd = frame_track_popup_menu(
        menu,
        TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
        pt.x, pt.y, owner);
    DestroyMenu(menu);                      /* takes the submenus with it */

    if (!cmd)
        return;

    {
        bool horizontal;
        bool from_sshcfg = false;
        int p;

        if (cmd >= IDM_SSHCFG_SPLITS_LR_MIN &&
            cmd < IDM_SSHCFG_SPLITS_TB_MIN) {
            horizontal = false;
            from_sshcfg = true;
            p = (int)((cmd - IDM_SSHCFG_SPLITS_LR_MIN) / MENU_SAVED_STEP);
        } else if (cmd >= IDM_SSHCFG_SPLITS_TB_MIN &&
                   cmd < IDM_SSHCFG_SPLITS_MAX) {
            horizontal = true;
            from_sshcfg = true;
            p = (int)((cmd - IDM_SSHCFG_SPLITS_TB_MIN) / MENU_SAVED_STEP);
        } else if (cmd >= IDM_SPLITS_LR_MIN && cmd < IDM_SPLITS_TB_MIN) {
            horizontal = false;
            p = (int)((cmd - IDM_SPLITS_LR_MIN) / MENU_SAVED_STEP);
        } else if (cmd >= IDM_SPLITS_TB_MIN && cmd < IDM_SPLITS_MAX) {
            horizontal = true;
            p = (int)((cmd - IDM_SPLITS_TB_MIN) / MENU_SAVED_STEP);
        } else {
            return;
        }

        if (from_sshcfg) {
            Conf *c = sshcfg_conf_for_host(p);

            if (c) {
                wchar_t *tab_name = sshcfg_tab_name(p);
                WinGuiSeat *newwgs;

                prepare_session(c);
                newwgs = new_session(c, tab_name, NULL);
                sfree(tab_name);

                if (prev_active && newwgs)
                    split_pane_of(prev_active, newwgs, horizontal);
            }
            return;
        }

        if (p + 1 < sesslist.nsessions) {
            Conf *c = conf_new();
            if (load_settings(sesslist.sessions[p + 1], c)) {
                wchar_t *tab_name = tab_name_from_session(
                    sesslist.sessions[p + 1]);
                WinGuiSeat *newwgs;

                prepare_session(c);
                newwgs = new_session(c, tab_name, sesslist.sessions[p + 1]);
                sfree(tab_name);

                /*
                 * Split the pane of the session that was active when the
                 * menu was opened, with the new session beside it. (When
                 * there was no active session at all, the new one simply
                 * opens as an ordinary tab.)
                 */
                if (prev_active && newwgs)
                    split_pane_of(prev_active, newwgs, horizontal);
            } else {
                conf_free(c);
            }
        }
    }
}

/*
 * Draw a line through the middle of the part of `trtext' that a tab
 * label actually occupies, to mark a tab whose session has ended. The
 * extent is measured with the same flags as the real DrawTextW call, so
 * the line covers exactly the visible characters even when the label
 * has been shortened with an ellipsis.
 */
static void tab_strike_through(HDC hdc, const wchar_t *label,
                               const RECT *trtext)
{
    RECT calc = *trtext;
    HPEN pen, oldpen;
    int y, thickness;

    DrawTextW(hdc, label, -1, &calc,
              DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_CALCRECT);
    if (calc.right > trtext->right)
        calc.right = trtext->right;
    if (calc.right <= trtext->left)
        return;                    /* no visible text to strike out */

    y = (trtext->top + trtext->bottom) / 2;
    thickness = tab_scale(1);
    if (thickness < 1)
        thickness = 1;

    pen = CreatePen(PS_SOLID, thickness, GetTextColor(hdc));
    oldpen = SelectObject(hdc, pen);
    MoveToEx(hdc, trtext->left, y, NULL);
    LineTo(hdc, calc.right, y);
    SelectObject(hdc, oldpen);
    DeleteObject(pen);
}

/*
 * The geometry of the frame - where it sits on the screen and how big it
 * is - is remembered from one run of PuTTY to the next, so that starting
 * the application again reopens the window where the user left it. The
 * frame is the window that owns the position and size of the whole
 * application (the terminal windows are children of it and simply fill
 * it), so this is the geometry worth keeping.
 *
 * The restored rectangle and the maximised state are stored separately,
 * rather than just the current window rectangle, because the restored
 * rectangle of a maximised window is the size it would go back to if it
 * were un-maximised: that is the size to create the window at, and then
 * the flag says whether to maximise it afterwards.
 */
#define FRAME_POS_REG_KEY PUTTY_REG_POS "\\WindowPosition"

static bool load_frame_placement(RECT *rect, bool *maximised)
{
    HKEY rkey;
    DWORD x, y, w, h, maxed = 0;
    bool ok;

    rkey = open_regkey_ro(HKEY_CURRENT_USER, FRAME_POS_REG_KEY);
    if (!rkey)
        return false;

    ok = (get_reg_dword(rkey, "X", &x) &&
          get_reg_dword(rkey, "Y", &y) &&
          get_reg_dword(rkey, "Width", &w) &&
          get_reg_dword(rkey, "Height", &h));
    get_reg_dword(rkey, "Maximised", &maxed);
    close_regkey(rkey);

    /*
     * Refuse anything that obviously is not a window: a geometry left
     * behind by a corrupt value must not stop us starting up.
     */
    if (!ok || w < 200 || h < 100 || w > 32767 || h > 32767)
        return false;

    rect->left = (LONG)x;
    rect->top = (LONG)y;
    rect->right = rect->left + (LONG)w;
    rect->bottom = rect->top + (LONG)h;
    *maximised = (maxed != 0);
    return true;
}

/*
 * Make sure a remembered rectangle is somewhere the user can actually
 * reach it. Monitors get unplugged or rearranged between runs, and a
 * window restored onto one that no longer exists would be invisible, so
 * pull it onto the nearest monitor if too little of it would be visible.
 * A window that is still substantially on screen is left exactly where
 * the user put it, even if it straddles two monitors.
 */
static void clamp_frame_rect(RECT *rect)
{
#if defined(MONITOR_DEFAULTTONEAREST) && !defined(NO_MULTIMON)
    MONITORINFO mi;
    POINT centre;
    RECT vis;
    int w, h, x, y;

    if (!p_MonitorFromPoint || !p_GetMonitorInfoA)
        return;

    centre.x = (rect->left + rect->right) / 2;
    centre.y = (rect->top + rect->bottom) / 2;

    mi.cbSize = sizeof(mi);
    if (!p_GetMonitorInfoA(p_MonitorFromPoint(centre, MONITOR_DEFAULTTONEAREST),
                          &mi))
        return;

    /* Still reachable: enough of it is on the monitor to grab hold of. */
    if (IntersectRect(&vis, rect, &mi.rcWork) &&
        vis.right - vis.left >= 100 && vis.bottom - vis.top >= 40)
        return;

    w = rect->right - rect->left;
    h = rect->bottom - rect->top;
    x = rect->left;
    y = rect->top;

    /*
     * As when PuTTY sizes a window of its own, prefer getting the top
     * left corner in bounds: a window larger than the monitor cannot be
     * made to fit anyway.
     */
    if (x + w > mi.rcWork.right)
        x = mi.rcWork.right - w;
    if (x < mi.rcWork.left)
        x = mi.rcWork.left;
    if (y + h > mi.rcWork.bottom)
        y = mi.rcWork.bottom - h;
    if (y < mi.rcWork.top)
        y = mi.rcWork.top;

    rect->left = x;
    rect->top = y;
    rect->right = x + w;
    rect->bottom = y + h;
#endif
}

/*
 * Create the frame window, at the size guessed from the session's rows
 * and columns unless a geometry was remembered from the last run, in
 * which case that wins.
 */
static HWND frame_create(int width, int height)
{
    static bool class_registered = false;
    RECT saved;
    bool maximised = false;
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;

    if (!class_registered) {
        WNDCLASSW wcf;
        memset(&wcf, 0, sizeof(wcf));
        wcf.style = 0;
        wcf.lpfnWndProc = FrameWndProc;
        wcf.hInstance = hinst;
        wcf.hIcon = LoadIcon(hinst, MAKEINTRESOURCE(IDI_MAINICON));
        wcf.hCursor = LoadCursor(NULL, IDC_ARROW);
        wcf.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wcf.lpszClassName = L"PuTTYTabFrame";
        RegisterClassW(&wcf);
        class_registered = true;
    }

    if (load_frame_placement(&saved, &maximised)) {
        clamp_frame_rect(&saved);
        x = saved.left;
        y = saved.top;
        width = saved.right - saved.left;
        height = saved.bottom - saved.top;
        g_frame_start_maximised = maximised;
    }

    {
        HWND hwnd = CreateWindowExW(0, L"PuTTYTabFrame", L"PuTTY",
                                    WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                    x, y, width, height,
                                    NULL, NULL, hinst, NULL);

        /*
         * Network activity is reported to this frame, not to the active
         * tab's terminal. WSAAsyncSelect ties each socket to whichever
         * window was current when the socket was last (re)armed, so
         * addressing it at a tab window would silently cut off every
         * session that happened to be armed while that tab was current
         * as soon as the tab was closed. The frame outlives all of the
         * sessions, so it is always a safe target.
         */
        if (hwnd)
            winselgui_set_hwnd(hwnd);

        return hwnd;
    }
}

/*
 * Remember the geometry of the frame so that the next run can put the
 * window back where it is now. Called while the frame still exists, from
 * its WM_DESTROY and from cleanup_exit (whichever comes first: the frame
 * is not destroyed at all when the last session closes).
 */
static void save_frame_placement(void)
{
    WINDOWPLACEMENT wp;
    HKEY rkey;

    if (!tab_frame_hwnd || !IsWindow(tab_frame_hwnd))
        return;

    if (g_is_full_screen) {
        /*
         * In full screen the frame covers the whole monitor, which is
         * not a geometry worth remembering; keep the windowed one that
         * was saved on the way in, so that leaving the application from
         * full screen does not make the next run start full-screen
         * sized with no title bar.
         */
        wp = g_saved_placement;
    } else {
        wp.length = sizeof(wp);
        if (!GetWindowPlacement(tab_frame_hwnd, &wp))
            return;
    }

    /* A minimised window still reports its restored rectangle, which is
     * the right thing to come back to. */
    rkey = create_regkey(HKEY_CURRENT_USER, FRAME_POS_REG_KEY);
    if (!rkey)
        return;

    put_reg_dword(rkey, "X", (DWORD)wp.rcNormalPosition.left);
    put_reg_dword(rkey, "Y", (DWORD)wp.rcNormalPosition.top);
    put_reg_dword(rkey, "Width",
                  (DWORD)(wp.rcNormalPosition.right -
                          wp.rcNormalPosition.left));
    put_reg_dword(rkey, "Height",
                  (DWORD)(wp.rcNormalPosition.bottom -
                          wp.rcNormalPosition.top));
    put_reg_dword(rkey, "Maximised", wp.showCmd == SW_SHOWMAXIMIZED);
    close_regkey(rkey);
}

static LRESULT CALLBACK FrameWndProc(HWND hwnd, UINT message,
                                     WPARAM wParam, LPARAM lParam)
{
    /*
     * The frame class is registered with RegisterClassW and the frame
     * window is created with CreateWindowExW, so this window is always a
     * Unicode window and must be given the Unicode default procedure.
     * The bare DefWindowProc macro expands to DefWindowProcA in this
     * build (UNICODE is deliberately not defined), and DefWindowProcA
     * would misinterpret the wide string in WM_SETTEXT as an ANSI string:
     * any caption set via SetWindowTextW was truncated at the first
     * embedded NUL byte, leaving just its first character.
     */
    switch (message) {
      case WM_TIMER:
        if (wParam == MODAL_PUMP_TIMER_ID) {
            frame_modal_pump();
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);

      case WM_MODAL_PUMP:
        g_modal_pump_posted = false;
        frame_modal_pump();
        return 0;

      case WM_ENTERMENULOOP:
        frame_modal_pump_begin();
        return 0;

      case WM_EXITMENULOOP:
        frame_modal_pump_end();
        return 0;

      case WM_CREATE:
        break;

      case WM_CTLCOLORSTATIC:
      case WM_CTLCOLORBTN:
        /*
         * Give the tab strip's checkboxes and static labels a solid
         * panel-coloured background, so moving them during a layout
         * change repaints their whole rectangle and never leaves old
         * text showing through.
         */
        SetBkColor((HDC)wParam, GetSysColor(COLOR_BTNFACE));
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);

      case WM_GETMINMAXINFO: {
        /*
         * Keep the main window large enough to hold a usable terminal
         * and the optional panels: a reasonable minimum width and
         * height, scaled to the frame's monitor DPI.
         */
        MINMAXINFO *mmi = (MINMAXINFO *)lParam;
        int dpi = tab_dpi();

        mmi->ptMinTrackSize.x = MulDiv(FRAME_MIN_W, dpi, 96);
        mmi->ptMinTrackSize.y = MulDiv(FRAME_MIN_H, dpi, 96);
        return 0;
      }

      case WM_NCRBUTTONDOWN: {
        /*
         * Show the title bar's system menu through the same pumped
         * popup menu helper as the tab strip's menus. DefWindowProc's
         * own handling enters a modal loop that holds up the main event
         * loop, freezing session output and file transfers.
         */
        HMENU sm = GetSystemMenu(hwnd, false);
        if (sm) {
            int x = (int)(short)LOWORD(lParam);
            int y = (int)(short)HIWORD(lParam);
            UINT cmd = frame_track_popup_menu(
                sm,
                TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON |
                TPM_RETURNCMD,
                x, y, hwnd);
            if (cmd)
                SendMessage(hwnd, WM_SYSCOMMAND, cmd, 0);
        }
        return 0;
      }

      case WM_NCRBUTTONUP:
        /* Handled on the button-down; swallow the matching release. */
        return 0;

      case WM_NCHITTEST: {
        /*
         * Make the empty part of the tab strip act like the window
         * caption, so the user can drag the whole frame (and its
         * pinned child terminal) from the tab bar. Actual tabs and
         * the "+" button remain clickable (HTCLIENT).
         */
        LRESULT hit = DefWindowProcW(hwnd, message, wParam, lParam);
        if (hit == HTCLIENT) {
            POINT p = { (int)(short)LOWORD(lParam),
                        (int)(short)HIWORD(lParam) };
            RECT fr;
            int side_w;

            ScreenToClient(hwnd, &p);
            GetClientRect(hwnd, &fr);
            /*
             * The left-hand partition's header (and its close button)
             * lives in the same top strip as the tab bar. It is a
             * window of its own, so keep it out of the caption area or
             * its close button would be swallowed as a window drag.
             */
            side_w = frame_side_panel_width(&fr);
            if (side_w > 0 && p.x >= 0 && p.x < side_w)
                return hit;

            if (!g_is_full_screen && p.y >= 0 && p.y < tab_strip_height()) {
                /*
                 * In full screen the empty strip must not act as a
                 * caption, or the user could drag the window off the
                 * monitor with no title bar to drag it back by.
                 */
                bool on_control = PtInRect(&g_plusrect, p);
                for (int i = 0; i < g_tabcount && !on_control; i++)
                    if (PtInRect(&g_tabrects[i], p))
                        on_control = true;
                if (!on_control)
                    return HTCAPTION;
            }
        }
        return hit;
      }

      case WM_ACTIVATE: {
        /*
         * When the window is (re)activated - e.g. the user alt-tabs
         * back into PuTTY - give keyboard input focus to the terminal
         * of the currently active tab, so typing works immediately
         * without having to click a tab first - unless the user was
         * typing in the batch input box and has come back to it.
         */
        if (LOWORD(wParam) == WA_INACTIVE) {
            g_batch_edit_was_focused =
                (g_batch_edit != NULL && GetFocus() == g_batch_edit);
        } else if (LOWORD(wParam) == WA_CLICKACTIVE) {
            /*
             * Activated by a click somewhere in the frame: Windows has
             * already given the keyboard to whatever was clicked, which
             * may be a pane of a split screen rather than the batch
             * input box. Restoring the box here would take the
             * keystrokes away from the pane the user pointed at, so
             * leave the focus exactly where the click put it.
             */
            g_batch_edit_was_focused = false;
        } else if (g_batch_edit_was_focused && g_batch_h > 0 &&
                   g_batch_edit && IsWindow(g_batch_edit)) {
            g_batch_edit_was_focused = false;
            SetFocus(g_batch_edit);
        } else if (tab_active >= 0 &&
                   tab_active < tab_count && tab_list && tab_list[tab_active])
            SetFocus(tab_list[tab_active]->term_hwnd);
        break;
      }

      case WM_SETFOCUS:
        /* If the frame itself somehow receives focus, hand it to the
         * active terminal so keystrokes are not lost. */
        if (tab_active >= 0 && tab_active < tab_count && tab_list &&
            tab_list[tab_active])
            SetFocus(tab_list[tab_active]->term_hwnd);
        break;

      case WM_SIZE:
      case WM_WINDOWPOSCHANGED:
        tab_relayout();
        return DefWindowProcW(hwnd, message, wParam, lParam);

      case WM_NETEVENT:
      case WM_DONE_WITH_SOCKET:
        /*
         * Network activity is reported to this frame rather than to the
         * active tab's terminal window (see frame_create), so that
         * closing a tab cannot cut off the sessions that are left.
         */
        winselgui_response(message, wParam, lParam);
        if (message == WM_NETEVENT && g_modal_pump_depth > 0 &&
            !g_modal_pump_posted) {
            g_modal_pump_posted = true;
            PostMessage(hwnd, WM_MODAL_PUMP, 0, 0);
        }
        return 0;

      case WM_TAB_RELAYOUT:
        /* A tab's caption changed (see frame_set_title): redo the strip
         * layout, which may have to re-wrap onto a different number of
         * rows, and move the terminals if the strip's height changed. */
        g_relayout_pending = false;
        tab_relayout();
        return 0;

      case WM_DPICHANGED: {
        /*
         * The frame is the only top-level window, so it is the only one
         * Windows tells about a DPI change: the terminal children are
         * only sent WM_DPICHANGED_BEFOREPARENT/AFTERPARENT, which we
         * ignore. Pick up the new DPI here and propagate it to every
         * tab, so the terminals keep the same size in logical units
         * (and hence roughly the same number of rows and columns) as
         * the window moves between monitors of different scale.
         */
        RECT *suggested = (RECT *)lParam;

        /*
         * Rebuild the fonts first, while the windows still have their
         * old size. Then, when the frame is resized below, the
         * terminals are re-fitted in one step, using metrics that
         * already match the new monitor, instead of being resized
         * twice with a font that is momentarily the wrong size.
         */
        for (int i = 0; i < tab_count; i++) {
            WinGuiSeat *w = tab_list[i];
            w->dpi_info.cur_dpi.x = LOWORD(wParam);
            w->dpi_info.cur_dpi.y = HIWORD(wParam);
            w->dpi_info.new_wnd_rect = *suggested;
            if (w->term) {
                deinit_fonts(w);
                init_fonts(w, 0, 0);
            }
        }

        frame_update_panel_fonts();

        if (g_is_full_screen) {
            /*
             * In full screen the geometry is ours rather than the window
             * manager's: if we have ended up on a different monitor (the
             * window can be moved there from the system menu), cover
             * that one instead of the suggested rectangle.
             */
            RECT ss;
            get_fullscreen_rect(frame_current_seat(), &ss);
            SetWindowPos(hwnd, HWND_TOP, ss.left, ss.top,
                         ss.right - ss.left, ss.bottom - ss.top,
                         SWP_FRAMECHANGED | SWP_NOACTIVATE);
        } else if (!IsZoomed(hwnd) && !IsIconic(hwnd)) {
            /* Move the frame onto the rectangle Windows suggests; it has
             * been scaled to the new DPI, so the window keeps its logical
             * position and size. Don't do this while maximised or
             * minimised, where the size is not ours to choose. */
            SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }

        tab_relayout();

        /*
         * The frame's client area may end up exactly the same size, in
         * which case the relayout above sends no WM_SIZE to the
         * terminals - but their font metrics have changed, so they
         * still have to be re-fitted to their window. (term_size is a
         * no-op if the terminal ends up the same size, so this is
         * harmless if the WM_SIZE did happen.)
         */
        for (int i = 0; i < tab_count; i++) {
            WinGuiSeat *w = tab_list[i];
            RECT cr;

            if (!w->term || !w->term_hwnd)
                continue;
            GetClientRect(w->term_hwnd, &cr);
            wm_size_resize_term(w, MAKELPARAM(cr.right - cr.left,
                                              cr.bottom - cr.top));
            recompute_window_offset(w);
        }
        return 0;
      }

      case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT fr;
        GetClientRect(hwnd, &fr);
        /*
         * Paint the whole client area, not just the tab strip: the
         * strips of background left between the panes of a split
         * screen are part of this window, and the terminals are clipped
         * out of it (WS_CLIPCHILDREN), so this cannot paint over them.
         */
        FillRect(hdc, &fr, GetSysColorBrush(COLOR_BTNFACE));

        /*
         * The input panels are partitions of the right-hand area only:
         * the file transfer panel and its splitter take the full height
         * on the left of the main window.
         */
        int main_left = frame_side_left(&fr);

        /* Separator above the batch input panel, when it is shown. */
        if (g_batch_h > 0) {
            RECT sep;

            sep.left = main_left;
            sep.top = fr.bottom - g_quick_h - g_batch_h;
            sep.right = fr.right;
            sep.bottom = sep.top + 1;
            FillRect(hdc, &sep, GetSysColorBrush(COLOR_3DSHADOW));
        }

        /* The same above the quick input row, which sits below it. */
        if (g_quick_h > 0) {
            RECT sep;

            sep.left = main_left;
            sep.top = fr.bottom - g_quick_h;
            sep.right = fr.right;
            sep.bottom = sep.top + 1;
            FillRect(hdc, &sep, GetSysColorBrush(COLOR_3DSHADOW));
        }

        /*
         * And between the two quick input rows: the session row sits
         * above the global one, so the split is at the top of the lower
         * (global) row.
         */
        if (g_quick_h > g_quick_glob_h) {
            RECT sep;

            sep.left = main_left;
            sep.top = fr.bottom - g_quick_glob_h;
            sep.right = fr.right;
            sep.bottom = sep.top + 1;
            FillRect(hdc, &sep, GetSysColorBrush(COLOR_3DSHADOW));
        }

        /*
         * Mark the pane belonging to the active session: every pane's
         * terminal window is inset inside its slot, so filling the slot
         * in the highlight colour shows as a border around that one (the
         * terminal itself is clipped out of this window's painting).
         */
        {
            RECT ring;

            if (split_active_pane_outer(&ring))
                FillRect(hdc, &ring, GetSysColorBrush(COLOR_HIGHLIGHT));
        }

        /*
         * While a pane is being dragged over another one to swap their
         * places, mark the pane it would swap with in the same way.
         */
        if (g_pane_drag_active && g_pane_drag_over) {
            RECT ring;

            if (split_pane_slot(g_pane_drag_over, &ring))
                FillRect(hdc, &ring, GetSysColorBrush(COLOR_HIGHLIGHT));
        }

        /*
         * Draw from the rectangles worked out by tab_update_layout (so
         * painting and clicking always agree), in a font scaled to the
         * frame's DPI.
         *
         * The active tab is marked by its background: the system
         * highlight colour, with the matching text colour. Inactive tabs
         * take the strip's own colour, so they merge into it.
         */
        HFONT oldf = SelectObject(hdc, tab_label_font());
        SetBkMode(hdc, TRANSPARENT);

        /*
         * The tab number of every session on screen, painted in the
         * strip left free above its scrollbar (see frame_number_rect).
         * The scrollbar is a window of its own, so this strip costs the
         * terminal no height, and the number sits exactly over the
         * column the scrollbar occupies - each pane can be told apart
         * and matched with the tab carrying the same number, which is
         * the one Ctrl+<digit> switches to.
         */
        for (int i = 0; i < tab_count; i++) {
            WinGuiSeat *w = tab_list[i];
            RECT num;
            wchar_t text[32];
            bool lit;

            /* Only a pane whose scrollbar is on show has the strip. */
            if (!w->vscroll || !IsWindowVisible(w->vscroll) ||
                !frame_number_rect(w, &num))
                continue;

            _snwprintf(text, lenof(text), L"%d", i + 1);
            text[lenof(text) - 1] = L'\0';

            /*
             * A pane painted in the highlight colour - the active one of
             * a split screen, or the one a dragged pane would swap with
             * - takes the highlight's text colour so the number stays
             * readable. A window shown on its own has no ring behind
             * it, so there the strip is the frame's plain background and
             * the number keeps the normal text colour.
             */
            lit = (split_view_active() && i == tab_active) ||
                (g_pane_drag_active && g_pane_drag_over == w);

            SetTextColor(hdc, GetSysColor(lit ? COLOR_HIGHLIGHTTEXT :
                                          COLOR_BTNTEXT));
            DrawTextW(hdc, text, -1, &num,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        int closew = tab_scale(TAB_CLOSE_W);

        for (int i = 0; i < g_tabcount; i++) {
            RECT tr = g_tabrects[i], trtext, cr;
            wchar_t label[1024];
            bool active = (i == tab_active);
            bool closed = tab_list[i]->session_closed;

            if (tr.right <= tr.left || tr.bottom <= tr.top)
                continue;             /* this tab has no room in the strip */

            FillRect(hdc, &tr, GetSysColorBrush(active ?
                                                COLOR_HIGHLIGHT :
                                                COLOR_BTNFACE));
            DrawEdge(hdc, &tr, active ? EDGE_RAISED : EDGE_ETCHED, BF_RECT);
            /*
             * A tab whose session has ended is struck through, so that
             * it stands out whether or not it is the active one (the
             * highlight colours of the active tab leave no room for a
             * different text colour). Inactive dead tabs are drawn in
             * the grey that Windows reserves for unavailable things.
             */
            if (active)
                SetTextColor(hdc, GetSysColor(COLOR_HIGHLIGHTTEXT));
            else if (closed)
                SetTextColor(hdc, GetSysColor(COLOR_GRAYTEXT));
            else
                SetTextColor(hdc, GetSysColor(COLOR_BTNTEXT));

            /* Close box on the right-hand end of the tab */
            cr = tr;
            cr.left = cr.right - closew;
            DrawTextW(hdc, L"x", -1, &cr,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);

            tab_label(i, label, lenof(label));
            trtext = tr;
            trtext.left += tab_scale(4);
            trtext.right = cr.left;
            DrawTextW(hdc, label, -1, &trtext,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            if (closed)
                tab_strike_through(hdc, label, &trtext);
        }

        if (g_plusrect.right > g_plusrect.left &&
            g_plusrect.bottom > g_plusrect.top) {
            SetTextColor(hdc, GetSysColor(COLOR_BTNTEXT));
            DrawEdge(hdc, &g_plusrect, EDGE_RAISED, BF_RECT);
            DrawTextW(hdc, L"+", -1, &g_plusrect,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        /*
         * Mark the tab that is being dragged, so that it is obvious the
         * strip is in the middle of a reorder rather than merely having
         * a tab selected. The tab itself has already moved to follow
         * the pointer (see tab_drag_update).
         */
        if (g_tab_dragging && g_tab_drag_moved &&
            g_tab_drag_idx >= 0 && g_tab_drag_idx < g_tabcount) {
            RECT dr = g_tabrects[g_tab_drag_idx];

            if (dr.right > dr.left && dr.bottom > dr.top) {
                InflateRect(&dr, -1, -1);
                DrawFocusRect(hdc, &dr);
            }
        }

        SelectObject(hdc, oldf);
        batch_panel_paint(hdc);
        quick_panel_paint(hdc);
        side_panel_header_paint(hdc, &fr);
        EndPaint(hwnd, &ps);
        return 0;
      }

      case WM_LBUTTONDOWN: {
        int mx = (int)(short)LOWORD(lParam);
        int my = (int)(short)HIWORD(lParam);

        /* The side panel header's close button hides the panel. */
        if (side_panel_close_hit(mx, my)) {
            if (g_tunnel_visible) {
                g_tunnel_visible = false;
                gui_prefs_set_tunnel_show(false);
                tunnel_panel_layout(frame_current_seat(), NULL);
            } else {
                gui_prefs_set_file_transfer_show(false);
                sftpgui_panel_set_visible(false);
            }
            tab_relayout();
            return 0;
        }

        /*
         * In full screen the frame has no title bar to right-click on,
         * so a left click in the very top left corner of the monitor
         * pops up the frame's system menu - the same menu the caption
         * gives in windowed mode, and so the way to get out of full
         * screen. Unmodified PuTTY has the same behaviour. (This is
         * also why the tab strip is hit-tested afterwards: in full
         * screen the strip occupies that corner, and tab 1 in
         * particular begins there, but the corner pixel itself is in
         * the gap before it.)
         */
        if (g_is_full_screen) {
            POINT pt;
            if (frame_corner_hotspot(&pt)) {
                WinGuiSeat *w = frame_current_seat();
                if (w)
                    show_mouseptr(w, true);  /* the menu needs a pointer */
                SendMessage(hwnd, WM_SYSCOMMAND, SC_MOUSEMENU,
                            MAKELPARAM(pt.x, pt.y));
                return 0;
            }
        }

        if (my < tab_strip_height()) {
            if (PtInRect(&g_plusrect, mpt(mx, my))) {
                /*
                 * The "+" opens the list of saved sessions on a left
                 * click, and the split-by-saved-session menu on a right
                 * click. The menu is held back until the button is
                 * released (see WM_LBUTTONUP); the click is armed here.
                 */
                g_plus_pressed = true;
                SetCapture(hwnd);
                return 0;
            }
            for (int i = 0; i < g_tabcount; i++) {
                if (PtInRect(&g_tabrects[i], mpt(mx, my))) {
                    RECT cr = g_tabrects[i];
                    cr.left = cr.right - tab_scale(TAB_CLOSE_W);
                    if (PtInRect(&cr, mpt(mx, my))) {
                        close_tab(i, false);
                    } else {
                        /*
                         * Clicking the body of a tab both activates it
                         * and arms a possible drag: the tab is activated
                         * straight away (so a plain click behaves as it
                         * always did), and the pointer is captured so
                         * that any movement can be seen by the frame.
                         * Nothing is reordered until the pointer has
                         * moved past the click threshold, though, so
                         * the jitter of a click cannot shuffle tabs.
                         */
                        tab_activate(i);
                        g_tab_dragging = true;
                        g_tab_drag_moved = false;
                        g_tab_drag_idx = i;
                        g_tab_drag_start = mpt(mx, my);
                        SetCapture(hwnd);
                    }
                    return 0;
                }
            }
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
      }

      case WM_MOUSEMOVE: {
        int mx, my, tx, ty;

        if (!g_tab_dragging)
            return DefWindowProcW(hwnd, message, wParam, lParam);

        mx = (int)(short)LOWORD(lParam);
        my = (int)(short)HIWORD(lParam);

        if (!g_tab_drag_moved) {
            /*
             * Wait for the pointer to leave the little rectangle that
             * Windows itself treats as "no drag", so that a click with
             * an unsteady hand does not reorder anything.
             */
            tx = GetSystemMetrics(SM_CXDRAG) / 2;
            ty = GetSystemMetrics(SM_CYDRAG) / 2;
            if (tx < 2)
                tx = 2;
            if (ty < 2)
                ty = 2;
            if (mx - g_tab_drag_start.x > -tx &&
                mx - g_tab_drag_start.x < tx &&
                my - g_tab_drag_start.y > -ty &&
                my - g_tab_drag_start.y < ty)
                return 0;

            g_tab_drag_moved = true;
            InvalidateRect(hwnd, NULL, false);
        }

        tab_drag_update(mx, my);
        return 0;
      }

      case WM_LBUTTONUP:
        if (g_plus_pressed) {
            /*
             * The "+" was pressed. Now that the button is up, open the
             * saved-session menu - unless the pointer has been dragged
             * away from the button, in which case the press was a
             * mistake and nothing should happen.
             */
            bool onplus = PtInRect(&g_plusrect,
                                   mpt((int)(short)LOWORD(lParam),
                                       (int)(short)HIWORD(lParam)));

            g_plus_pressed = false;
            if (GetCapture() == hwnd)
                ReleaseCapture();
            if (onplus)
                frame_popup_saved_menu(hwnd);
            return 0;
        }
        if (g_tab_dragging) {
            /*
             * End of a drag. The tab has already been dropped where the
             * user wanted it (see tab_drag_update), so there is nothing
             * left to do but stop tracking the pointer. A press and
             * release that never moved was just a click, which the
             * WM_LBUTTONDOWN below already acted on.
             */
            g_tab_dragging = false;
            g_tab_drag_moved = false;
            g_tab_drag_idx = -1;
            if (GetCapture() == hwnd)
                ReleaseCapture();
            InvalidateRect(hwnd, NULL, false);
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);

      case WM_RBUTTONDOWN: {
        int mx = (int)(short)LOWORD(lParam);
        int my = (int)(short)HIWORD(lParam);
        POINT pt;
        UINT cmd;

        /*
         * Right-clicking the tab strip pops up the menu of commands
         * that act on one session. The tab under the pointer is
         * selected first, so that those commands apply to the session
         * the user pointed at; a right click on the empty part of the
         * strip acts on whichever tab is already active.
         */
        if (my >= tab_strip_height())
            return DefWindowProcW(hwnd, message, wParam, lParam);

        /*
         * Right-clicking the "+" pops up the split menu: "Split
         * Left/Right" and "Split Top/Bottom", each listing the saved
         * sessions. Picking one opens that session in a new tab and
         * splits the pane of the session that was active, with the new
         * session beside it. (The left click remains the shortcut to
         * the plain list of saved sessions.)
         */
        if (PtInRect(&g_plusrect, mpt(mx, my))) {
            frame_popup_split_menu(hwnd);
            return 0;
        }

        if (tab_active < 0 || !frame_tab_menu)
            return 0;

        {
            int idx = tab_index_at(mx, my);
            if (idx >= 0)
                tab_activate(idx);
        }

        {
            WinGuiSeat *w = frame_current_seat();
            if (w)
                show_mouseptr(w, true);    /* the menu needs a pointer */
        }

        GetCursorPos(&pt);
        cmd = frame_track_popup_menu(
            frame_tab_menu,
            TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
            pt.x, pt.y, hwnd);
        if (cmd)
            SendMessage(hwnd, WM_SYSCOMMAND, cmd, 0);
        return 0;
      }

      case WM_CAPTURECHANGED:
        /*
         * Something else took the mouse away (another window captured
         * it, or a message box opened while a tab is being dragged).
         * The reordering already done stands - the strip shows it -
         * but the drag itself is over, or the frame would keep moving
         * tabs in response to a pointer it no longer owns.
         */
        g_tab_dragging = false;
        g_tab_drag_moved = false;
        g_tab_drag_idx = -1;
        g_plus_pressed = false;
        InvalidateRect(hwnd, NULL, false);
        break;

      case WM_INITMENUPOPUP:
        /*
         * The "+" button's menu is not rebuilt here: frame_popup_saved_menu
         * fills it just before it is shown, and emptying and refilling a
         * popup from inside this notification would come too late - the
         * menu window has already been sized, so the items added now would
         * not fit and the menu would arrive as a sliver with scroll arrows.
         * The branches below only change the state of items that are
         * already there, which does not resize the menu.
         */
        if ((HMENU)wParam == GetSystemMenu(hwnd, false)) {
            /*
             * Windows' own items in this menu (Restore, Move, Size,
             * Close, ...) are localized and carry a mnemonic of their
             * own, and Windows rewrites them whenever the menu is shown,
             * so take the mnemonics off here, each time, just before the
             * menu appears.
             */
            frame_strip_system_menu_mnemonics((HMENU)wParam);
            /* The batch input panel item is a toggle: check it while
             * the panel is on show. The quick input panel is another. */
            CheckMenuItem((HMENU)wParam, IDM_BATCHINPUT, MF_BYCOMMAND |
                          (conf_get_bool(main_prefs(),
                                         CONF_pref_batch_input_show) ?
                           MF_CHECKED : MF_UNCHECKED));
            CheckMenuItem((HMENU)wParam, IDM_QUICKINPUT, MF_BYCOMMAND |
                          (conf_get_bool(main_prefs(),
                                         CONF_pref_quick_input_show) ?
                           MF_CHECKED : MF_UNCHECKED));
            /*
             * The file transfer partition is shared by every session;
             * this menu item toggles whether that main-window partition
             * is on show, like the two input panels.
             */
            EnableMenuItem((HMENU)wParam, IDM_XFER_PANEL,
                           MF_BYCOMMAND | MF_ENABLED);
            CheckMenuItem((HMENU)wParam, IDM_XFER_PANEL,
                          MF_BYCOMMAND |
                          (sftpgui_panel_is_visible() ?
                           MF_CHECKED : MF_UNCHECKED));
            EnableMenuItem((HMENU)wParam, IDM_TUNNEL_PANEL,
                           MF_BYCOMMAND | MF_ENABLED);
            CheckMenuItem((HMENU)wParam, IDM_TUNNEL_PANEL,
                          MF_BYCOMMAND |
                          (g_tunnel_visible ? MF_CHECKED : MF_UNCHECKED));
        } else if ((HMENU)wParam == frame_tab_menu) {
            /*
             * Reconnect makes sense only for a session whose
             * connection has gone down, so enable it just when the
             * active tab is in that state. Duplicate channel needs a
             * live SSH connection to share.
             */
            bool down = (tab_active >= 0 &&
                         !tab_list[tab_active]->backend &&
                         tab_list[tab_active]->session_closed);
            EnableMenuItem((HMENU)wParam, IDM_RECONNECT, MF_BYCOMMAND |
                           (down ? MF_ENABLED : MF_GRAYED));
            /*
             * Duplicate channel needs a live SSH connection that can be
             * shared: either one offering itself for reuse, or a tab
             * that is itself a downstream, whose connection is its
             * upstream's and can be reused from there.
             */
            bool live_ssh = (tab_active >= 0 &&
                             tab_list[tab_active]->backend &&
                             tab_list[tab_active]->backend->vt->protocol ==
                             PROT_SSH);
            bool candup = false;
            if (live_ssh) {
                char *pipename = backend_get_dedicated_share_pipe(
                    tab_list[tab_active]->backend);
                candup = (pipename != NULL ||
                          *conf_get_str(tab_list[tab_active]->conf,
                                        CONF_ssh_share_pipe));
                sfree(pipename);
            }
            EnableMenuItem((HMENU)wParam, IDM_DUPCHANNEL, MF_BYCOMMAND |
                           (candup ? MF_ENABLED : MF_GRAYED));
            /*
             * A split needs another session to put in the new pane, so
             * these are greyed out while there is none: the last tab of
             * all, or every other tab already showing in a pane.
             */
            DWORD split_flags = split_candidate_count() > 0 ?
                MF_ENABLED : MF_GRAYED;

            EnableMenuItem((HMENU)wParam, IDM_SPLIT_LR,
                           MF_BYCOMMAND | split_flags);
            EnableMenuItem((HMENU)wParam, IDM_SPLIT_TB,
                           MF_BYCOMMAND | split_flags);
            /*
             * Cancelling the split screen is offered only for a tab
             * that is on screen as one of its panes: the tab clicked to
             * open this menu has already been made the active one, so
             * this is exactly the split's own tabs.
             */
            EnableMenuItem((HMENU)wParam, IDM_SPLIT_OFF, MF_BYCOMMAND |
                           (split_view_active() ? MF_ENABLED : MF_GRAYED));
        }
        break;

      case WM_COMMAND: {
        /*
         * A click on one of the batch input panel's checkboxes: record
         * whether its tab should receive the text. The checkbox has
         * already toggled itself (BS_AUTOCHECKBOX).
         */
        HWND ctl = (HWND)lParam;
        if (HIWORD(wParam) == BN_CLICKED && ctl) {
            WinGuiSeat *w = (WinGuiSeat *)GetWindowLongPtrW(ctl,
                                                            GWLP_USERDATA);
            if (w && w->batch_check == ctl) {
                w->batch_input_target =
                    SendMessageW(ctl, BM_GETCHECK, 0, 0) == BST_CHECKED;
                batch_panel_update_enabled();
                return 0;
            }
        }

        /*
         * The quick input panel: each row's "Edit..." button, the items
         * with a button of their own, and the drop-down of the rest.
         * Picking an item sends its text to whatever had the keyboard
         * (see quick_input_apply).
         */
        if (ctl) {
            for (int r = 0; r < 2; r++) {
                struct quick_row *row = &g_quick_rows[r];

                if (ctl == row->edit_btn &&
                    HIWORD(wParam) == BN_CLICKED) {
                    open_quick_input_dialog(tab_frame_hwnd, row);
                    return 0;
                }
                for (int i = 0; i < row->shown && i < row->count; i++) {
                    if (ctl == row->btns[i] &&
                        HIWORD(wParam) == BN_CLICKED) {
                        quick_input_apply(row->items[i].text);
                        return 0;
                    }
                }
                if (ctl == row->combo && HIWORD(wParam) == CBN_SELCHANGE) {
                    LRESULT sel = SendMessageW(row->combo,
                                               CB_GETCURSEL, 0, 0);

                    if (sel != CB_ERR) {
                        int idx = (int)SendMessageW(row->combo,
                                                    CB_GETITEMDATA, sel, 0);

                        if (idx >= 0 && idx < row->count)
                            quick_input_apply(row->items[idx].text);
                        /* Forget the choice, so that picking it again
                         * sends it again. */
                        SendMessageW(row->combo, CB_SETCURSEL,
                                     (WPARAM)-1, 0);
                    }
                    return 0;
                }
            }
        }

        return DefWindowProcW(hwnd, message, wParam, lParam);
      }

      case WM_VSCROLL: {
        /*
         * A pane's scrollbar is a window of its own (see
         * pane_scrollbar), so the messages the user makes by clicking it
         * arrive here rather than at the terminal: pass them on to the
         * session that owns it, which handles them exactly as it did
         * when its own window carried the scrollbar.
         */
        HWND sb = (HWND)lParam;

        for (int i = 0; i < tab_count; i++) {
            if (sb && tab_list[i]->vscroll == sb) {
                WinGuiSeat *w = tab_list[i];
                bool was_in_loop = w->in_scrollbar_loop;

                /*
                 * While the user holds this scrollbar, its own tracking
                 * loop is what sends the messages, so our message loop
                 * is not running: mark that, exactly as the terminal
                 * would if the scrollbar were part of its own window, so
                 * that it repaints on every step instead of waiting for
                 * a cooldown timer that cannot fire yet.
                 */
                w->in_scrollbar_loop = true;
                SendMessage(w->term_hwnd, WM_VSCROLL, wParam, 0);
                w->in_scrollbar_loop = was_in_loop;

                /*
                 * A scrollbar must never take the keyboard with it: if
                 * this one somehow ended up with the focus, hand it back
                 * to the pane it belongs to, so typing carries on there.
                 */
                if (GetFocus() == sb)
                    SetFocus(w->term_hwnd);
                break;
            }
        }
        return 0;
      }

      case WM_SYSCOMMAND: {
        UINT sc = wParam & 0xFFF0;

        /*
         * Full screen is a property of the frame, so it is toggled
         * here and not forwarded to a tab. With the title bar gone the
         * Full Screen item (from the frame's system menu or a tab's
         * context menu) is the way in and out; treat a request to
         * restore the window as leaving full screen too.
         */
        if ((wParam & ~0xF) == IDM_FULLSCREEN ||
            (sc == SC_RESTORE && g_is_full_screen)) {
            flip_full_screen(frame_current_seat());
            return 0;
        }

        /*
         * Let the OS handle ALL standard frame system commands. This
         * crucially includes SC_MOVE (so the window can be dragged by
         * its caption or the tab strip) and SC_SIZE (border resize).
         * Our custom menu commands (IDM_*) all live below 0xF000, so
         * anything in the reserved 0xF000-0xF0FF range is the OS's.
         */
        if (sc >= 0xF000)
            return DefWindowProcW(hwnd, message, wParam, lParam);

        /*
         * Splitting the active session's pane: either of these puts the
         * session chosen in the box beside the active one, to its right
         * or below it. The frame's menu is the only place they are
         * offered, so they act on the frame as a whole.
         */
        if ((wParam & ~0xF) == IDM_SPLIT_LR ||
            (wParam & ~0xF) == IDM_SPLIT_TB) {
            open_split_dialog((wParam & ~0xF) == IDM_SPLIT_TB);
            return 0;
        }
        /* "Cancel Split Screen", from the tab strip's context menu. */
        if ((wParam & ~0xF) == IDM_SPLIT_OFF) {
            split_cancel();
            return 0;
        }
        /* Toggle the batch input panel, from the title bar's menu. */
        if ((wParam & ~0xF) == IDM_BATCHINPUT) {
            gui_prefs_set_batch_input_show(
                !conf_get_bool(main_prefs(), CONF_pref_batch_input_show));
            batch_panel_refresh();
            return 0;
        }
        /* Toggle the quick input panel, which sits below it. */
        if ((wParam & ~0xF) == IDM_QUICKINPUT) {
            gui_prefs_set_quick_input_show(
                !conf_get_bool(main_prefs(), CONF_pref_quick_input_show));
            tab_relayout();
            return 0;
        }

        if ((wParam & ~0xF) == IDM_NEWSESS) {
            open_new_session_dialog();
            return 0;
        }
        if ((wParam & ~0xF) == IDM_PREFERENCES) {
            HWND prevfocus = GetFocus();
            /*
             * modal_preferences_box() itself applies any change to the
             * main window; when nothing was changed it must not relayout
             * or repaint the main window at all.
             */
            modal_preferences_box(tab_frame_hwnd);
            /*
             * Closing a modal dialogue leaves the keyboard focus on the
             * frame, which ignores the tab shortcuts, so give it back to
             * the session: a setting changed here has to be usable on
             * the very next keystroke, without first clicking a tab.
             */
            if (prevfocus && IsWindow(prevfocus) &&
                prevfocus != tab_frame_hwnd)
                SetFocus(prevfocus);
            else if (tab_active >= 0 && tab_active < tab_count)
                SetFocus(tab_list[tab_active]->term_hwnd);
            return 0;
        }
        if ((wParam & ~0xF) == IDM_SHOWLOG) {
            showeventlog(tab_frame_hwnd);
            return 0;
        }
        if ((wParam & ~0xF) == IDM_ABOUT) {
            showabout(tab_frame_hwnd);
            return 0;
        }
        if ((wParam & ~0xF) == IDM_DUPSESS) {
            if (tab_active >= 0) {
                Conf *c = conf_copy(tab_list[tab_active]->conf);
                /*
                 * A duplicate always dials its own connection; reusing
                 * the original's connection is what Duplicate channel
                 * is for. Only that action sets the in-memory-only
                 * CONF_ssh_share_pipe, so the duplicate must drop any
                 * value it inherits from a source tab that was itself
                 * started that way.
                 */
                conf_set_str(c, CONF_ssh_share_pipe, "");
                /* A duplicate is the same session as its original, so
                 * its tab is captioned the same way. */
                new_session(c, tab_list[tab_active]->tab_name,
                            tab_list[tab_active]->sessname);
            }
            return 0;
        }
        if ((wParam & ~0xF) == IDM_SAVEDSESS)
            return 0;   /* submenu header */
        if ((wParam & ~0xF) == IDM_DUPCHANNEL) {
            /*
             * Open a new tab reusing an existing SSH connection. This
             * is the only action that ever does: work out which
             * upstream the new launch should attach to, and pass its
             * listening socket name in CONF_ssh_share_pipe, so the new
             * session reuses that connection as a downstream instead of
             * dialling the server again.
             *
             * Normally the upstream is the active session itself, which
             * then publishes a listening socket unique to its own
             * connection. A session that is itself a downstream has no
             * connection of its own to publish - everything it does
             * travels over its upstream's connection - so a duplicate
             * of it attaches to that same upstream, which is the one it
             * was started from and still names in CONF_ssh_share_pipe.
             * Either way the new tab reuses the original connection.
             */
            if (tab_active >= 0 && tab_list[tab_active]->backend &&
                tab_list[tab_active]->backend->vt->protocol == PROT_SSH) {
                WinGuiSeat *src = tab_list[tab_active];
                Conf *c = conf_copy(src->conf);
                const char *inherited = conf_get_str(src->conf,
                                                     CONF_ssh_share_pipe);
                char *pipename = backend_get_dedicated_share_pipe(
                    src->backend);

                if (!pipename && *inherited)
                    pipename = dupstr(inherited);

                conf_set_str(c, CONF_ssh_share_pipe, "");
                if (pipename) {
                    char *msg = dupprintf(
                        "Duplicate channel: targeting dedicated "
                        "listening socket %s", pipename);
                    lp_eventlog(&src->logpolicy, msg);
                    sfree(msg);
                    conf_set_str(c, CONF_ssh_share_pipe, pipename);
                    sfree(pipename);
                } else {
                    lp_eventlog(&src->logpolicy,
                                "Duplicate channel: the active session is "
                                "not offering its connection for reuse, so "
                                "this tab will make a new connection");
                }
                {
                    WinGuiSeat *w = new_session(c, src->tab_name,
                                                src->sessname);

                    /*
                     * If the new tab reuses the connection, number it
                     * as the next child session of the tab whose
                     * connection it reuses. A downstream has no
                     * connection of its own, so duplicating a child
                     * attaches to the same upstream its parent did:
                     * that upstream is its parent for numbering too,
                     * and its caption names that tab, not this one.
                     * Both parts are fixed from here on, so they keep
                     * identifying that child however the tabs are
                     * rearranged afterwards.
                     */
                    if (*conf_get_str(w->conf, CONF_ssh_share_pipe)) {
                        WinGuiSeat *up = src->share_parent
                            ? src->share_parent : src;
                        w->share_parent = up;
                        w->dup_index = next_child_index(up);
                        tab_relayout();
                    }
                }
            }
            return 0;
        }
        if ((wParam & ~0xF) == IDM_XFER_PANEL) {
            /*
             * Toggle the shared file transfer partition. Hiding it
             * keeps every session's transfer connection alive; showing
             * it again just re-displays the active session's page. The
             * choice is remembered in the preferences file.
             */
            bool show = !sftpgui_panel_is_visible();

            if (show) {
                /* The two panels share the same partition. */
                g_tunnel_visible = false;
                gui_prefs_set_tunnel_show(false);
            }
            gui_prefs_set_file_transfer_show(show);
            sftpgui_panel_set_visible(show);
            tab_relayout();
            return 0;
        }
        if ((wParam & ~0xF) == IDM_TUNNEL_PANEL) {
            /*
             * Toggle the tunnel management partition, which reuses the
             * area of the file transfer panel; showing it hides the
             * file transfer panel (and vice versa).
             */
            bool show = !g_tunnel_visible;

            if (show) {
                sftpgui_panel_set_visible(false);
                gui_prefs_set_file_transfer_show(false);
            }
            g_tunnel_visible = show;
            gui_prefs_set_tunnel_show(show);
            tab_relayout();
            return 0;
        }
        if (wParam >= IDM_SSHCFG_MIN && wParam < IDM_SSHCFG_MAX) {
            int p = (int)((wParam - IDM_SSHCFG_MIN) / MENU_SAVED_STEP);
            open_sshcfg_host(p);
            return 0;
        }
        if (wParam >= IDM_SAVED_MIN && wParam < IDM_SAVED_MAX) {
            int p = (int)((wParam - IDM_SAVED_MIN) / MENU_SAVED_STEP);
            if (p + 1 < sesslist.nsessions) {
                Conf *c = conf_new();
                if (load_settings(sesslist.sessions[p + 1], c)) {
                    wchar_t *tab_name = tab_name_from_session(
                        sesslist.sessions[p + 1]);
                    prepare_session(c);
                    new_session(c, tab_name, sesslist.sessions[p + 1]);
                    sfree(tab_name);
                }
                else
                    conf_free(c);
            }
            return 0;
        }
        /* Forward any other custom command to the active tab. */
        if (tab_active >= 0)
            SendMessage(tab_list[tab_active]->term_hwnd,
                        WM_SYSCOMMAND, wParam, lParam);
        return 0;
      }

      case WM_CLOSE:
        if (!conf_get_bool(main_prefs(), CONF_pref_warn_on_close) ||
            message_box_i18n(tab_frame_hwnd,
                             "Close all PuTTY sessions and exit?",
                             "PuTTY",
                             MB_ICONWARNING | MB_OKCANCEL) == IDOK) {
            /*
             * Tear down every session explicitly and deterministically.
             * Destroying each terminal child runs its WM_DESTROY, which
             * frees the backend/terminal and removes it from the tab
             * list, so no session or backend thread is left running when
             * we exit. (Relying on DestroyWindow(frame) to cascade into
             * the children would re-activate other tabs mid-teardown.)
             */
            g_closing_all = true;
            int guard = 0;
            while (tab_count > 0 && guard++ <= MAX_TABS + 8) {
                HWND th = tab_list[0]->term_hwnd;
                if (th && IsWindow(th))
                    DestroyWindow(th);   /* WM_DESTROY -> wgs_cleanup, tab_count-- */
                else
                    break;               /* nothing left we can destroy */
            }
            DestroyWindow(hwnd);
            if (!g_quitting)
                PostQuitMessage(0);      /* safety net: always end the message loop */
        }
        return 0;

      case WM_DESTROY:

        /*
         * Remember the window's geometry for the next run, while the
         * window still exists to be asked. (When the last session is
         * closed rather than the window, the frame is never destroyed
         * and cleanup_exit does this instead.)
         */
        save_frame_placement();
        tab_frame_hwnd = NULL;
        g_batch_edit = NULL;
        g_batch_h = 0;
        g_tunnel_hwnd = NULL;
        g_tunnel_contents_valid = false;
        for (int r = 0; r < 2; r++) {
            g_quick_rows[r].edit_btn = NULL;
            g_quick_rows[r].combo = NULL;
            g_quick_rows[r].btns = NULL;
            g_quick_rows[r].btn_count = 0;
            g_quick_rows[r].shown = 0;
        }
        g_quick_h = 0;

        if (!g_quitting) {
            g_quitting = true;
            PostQuitMessage(0);
        }
        return 0;

      default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
    return 0;
}

/*
 * Menu text goes through the translation table. A translated item is
 * added as a wide string, because the table is UTF-8 and the
 * narrow-character menu API cannot display it.
 */

/*
 * Add a menu item. The label is the translation (or the English text),
 * with any keyboard shortcut taken out of it by i18n_menu_label_w():
 * every menu this application pops up - the title bar's system menu, the
 * tab strip's context menu, the "+" button's menu, and the terminal's own
 * context menus - advertises no shortcuts at all, so a new entry cannot
 * bring one back by accident.
 */
static void menu_add(HMENU menu, UINT flags, UINT_PTR id, const char *text)
{
    wchar_t *wtext = i18n_menu_label_w(text);

    if (!wtext)
        return;

    AppendMenuW(menu, flags, id, wtext);
    sfree(wtext);
}

static void menu_insert(HMENU menu, UINT pos, UINT flags, UINT_PTR id,
                        const char *text)
{
    wchar_t *wtext = i18n_menu_label_w(text);

    if (!wtext)
        return;

    InsertMenuW(menu, pos, flags, id, wtext);
    sfree(wtext);
}

/*
 * Windows puts its own items in the system menu - Restore, Move, Size,
 * Minimize, Maximize, Close - localized and each with a mnemonic, and it
 * rewrites them whenever the menu is shown. Take those mnemonics off as
 * well, so the title bar's menu shows no shortcuts either. The one thing
 * kept is the accelerator hint Windows displays after an item's text (the
 * "Alt+F4" beside Close), which lives after a tab.
 *
 * An item's state (greyed out while the window cannot be moved, say) is
 * carried over, and its command id is left untouched.
 */
static void frame_strip_system_menu_mnemonics(HMENU sm)
{
    wchar_t text[256], before[256], hint[256];
    int n = GetMenuItemCount(sm);

    for (int i = 0; i < n; i++) {
        UINT id = GetMenuItemID(sm, i);
        wchar_t *tab;
        UINT state;
        int len;

        /* Popups and separators carry no command id of their own. */
        if (id == (UINT)-1)
            continue;

        len = GetMenuStringW(sm, i, text, lenof(text) - 1, MF_BYPOSITION);
        if (len <= 0)
            continue;
        if (len > (int)lenof(text) - 1)
            len = (int)lenof(text) - 1;
        text[len] = L'\0';

        /* Whatever follows a tab is the accelerator hint: keep it. */
        hint[0] = L'\0';
        tab = wcschr(text, L'\t');
        if (tab) {
            wcsncpy(hint, tab, lenof(hint) - 1);
            hint[lenof(hint) - 1] = L'\0';
            *tab = L'\0';
        }

        wcsncpy(before, text, lenof(before) - 1);
        before[lenof(before) - 1] = L'\0';
        i18n_label_strip_mnemonics(text);
        if (!wcscmp(before, text))
            continue;                 /* nothing to take off this one */

        if (*hint && wcslen(text) + wcslen(hint) < lenof(text) - 1)
            wcscat(text, hint);

        state = GetMenuState(sm, i, MF_BYPOSITION) &
            (MF_GRAYED | MF_DISABLED | MF_CHECKED | MF_HILITE | MF_DEFAULT);
        ModifyMenuW(sm, i, MF_BYPOSITION | MF_STRING | state, id, text);
    }
}

/*
 * Show a message box whose text and caption come from us (either
 * English or a translation). Both are handled as UTF-8 on the way into
 * the wide-character API; callers must not pass text in the system's
 * local code page (e.g. messages straight from a server) through here.
 */
static int message_box_i18n(HWND hwnd, const char *text, const char *caption,
                            UINT type)
{
    const char *tr_text = i18n_or(text);
    const char *tr_caption = caption ? i18n_or(caption) : NULL;
    wchar_t *wtext = dup_mb_to_wc(CP_UTF8, tr_text);
    wchar_t *wcaption = tr_caption ? dup_mb_to_wc(CP_UTF8, tr_caption) : NULL;
    int r = MessageBoxW(hwnd, wtext, wcaption, type);

    sfree(wtext);
    sfree(wcaption);
    return r;
}

void win_gui_apply_preferences(void)
{
    if (!tab_frame_hwnd || !IsWindow(tab_frame_hwnd))
        return;

    /* Only touch the window's z-order if that particular setting changed;
     * otherwise simply closing the Preferences dialogue would repaint the
     * whole main window. */
    {
        bool top = conf_get_bool(main_prefs(), CONF_pref_always_on_top);

        if (top != g_applied_always_on_top) {
            SetWindowPos(tab_frame_hwnd,
                         top ? HWND_TOPMOST : HWND_NOTOPMOST,
                         0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            g_applied_always_on_top = top;
        }
    }

    /* Reload the shared quick input row only if its Conf field changed. */
    win_quick_input_refresh();
}

static void frame_build_menu(void)
{
    HMENU sm = GetSystemMenu(tab_frame_hwnd, false);
    char *str;

    /*
     * The title bar's system menu keeps only the commands that do not
     * act on one particular session: the event log (which covers every
     * session), full screen, the application-wide preferences, the two
     * input panels, help and About. Opening a session - a new one or a
     * saved one - is done from the "+" button's menu on the tab strip,
     * where the sessions themselves are; the session-specific commands
     * live on the tab strip's context menu, because it is the tab that
     * identifies the session those commands apply to.
     *
     * The saved-session menu is still made here, once, but it belongs to
     * the "+" button's left-click popup (see frame_popup_saved_menu)
     * rather than to this menu. It is a popup menu, not a menu-bar menu:
     * TrackPopupMenu needs CreatePopupMenu, and a CreateMenu handle comes
     * up as an empty sliver.
     */
    frame_savedsess_menu = CreatePopupMenu();
    AppendMenu(sm, MF_SEPARATOR, 0, 0);
    menu_add(sm, MF_ENABLED, IDM_SHOWLOG, "&Event Log");
    AppendMenu(sm, MF_SEPARATOR, 0, 0);
    menu_add(sm, MF_ENABLED, IDM_FULLSCREEN, "&Full Screen");
    AppendMenu(sm, MF_SEPARATOR, 0, 0);
    /*
     * Batch input panel visibility. A toggle rather than a dialogue
     * setting: the check state in this menu shows whether the panel is
     * on show, and the choice is remembered in the preferences file.
     */
    menu_add(sm, MF_ENABLED | MF_CHECKED, IDM_BATCHINPUT,
             "Show &Batch Input Panel");
    menu_add(sm, MF_ENABLED | MF_CHECKED, IDM_QUICKINPUT,
             "Show &Quick Input Panel");
    menu_add(sm, MF_ENABLED | MF_CHECKED, IDM_XFER_PANEL,
             "Show File &Transfer Panel");
    menu_add(sm, MF_ENABLED, IDM_TUNNEL_PANEL,
             "Show &Tunnel Management Panel");
    AppendMenu(sm, MF_SEPARATOR, 0, 0);
    menu_add(sm, MF_ENABLED, IDM_PREFERENCES, "&Preferences...");
    AppendMenu(sm, MF_SEPARATOR, 0, 0);
    if (has_help())
        menu_add(sm, MF_ENABLED, IDM_HELP, "&Help");
    str = dupprintf("&About %s", appname);
    menu_add(sm, MF_ENABLED, IDM_ABOUT, str);
    sfree(str);

    /*
     * Context menu of the tab strip: right-clicking a tab pops this up,
     * after selecting the tab it was invoked over, so all of these act
     * on that session.
     */
    frame_tab_menu = CreatePopupMenu();
    /* Enabled on demand in WM_INITMENUPOPUP: only when the selected
     * session's connection is down. */
    menu_add(frame_tab_menu, MF_GRAYED, IDM_RECONNECT, "Reco&nnect Session");
    menu_add(frame_tab_menu, MF_ENABLED, IDM_DUPSESS, "Duplicate Session");
    /* Enabled on demand in WM_INITMENUPOPUP: only when the selected
     * session is a live SSH connection it can share. */
    menu_add(frame_tab_menu, MF_GRAYED, IDM_DUPCHANNEL, "Duplicate channel");
    /*
     * Split screen. Both items divide the pane of the active session,
     * which is the whole window when nothing is split yet, so a pane of
     * an existing split can itself be split again.
     */
    menu_add(frame_tab_menu, MF_ENABLED, IDM_SPLIT_LR, "Split &Left/Right...");
    menu_add(frame_tab_menu, MF_ENABLED, IDM_SPLIT_TB, "Split &Top/Bottom...");
    /* Enabled on demand in WM_INITMENUPOPUP: only for a tab that is one
     * of the panes of the split screen currently on show. */
    menu_add(frame_tab_menu, MF_GRAYED, IDM_SPLIT_OFF,
             "Cancel &Split Screen");
    AppendMenu(frame_tab_menu, MF_SEPARATOR, 0, 0);
    menu_add(frame_tab_menu, MF_ENABLED, IDM_COPY, "&Copy");
    menu_add(frame_tab_menu, MF_ENABLED, IDM_SELALL, "Select All Text");
    menu_add(frame_tab_menu, MF_ENABLED, IDM_PASTE, "&Paste");
    AppendMenu(frame_tab_menu, MF_SEPARATOR, 0, 0);
    menu_add(frame_tab_menu, MF_ENABLED, IDM_RECONF, "Chan&ge Settings...");
    menu_add(frame_tab_menu, MF_ENABLED, IDM_CLRSB, "C&lear Scrollback");
    menu_add(frame_tab_menu, MF_ENABLED, IDM_RESET, "Rese&t Terminal");

    frame_build_saved_menu();

    /* Restore the remembered visibility of the side panel. The tunnel
     * panel and the file transfer panel share the same partition. */
    g_tunnel_visible = conf_get_bool(main_prefs(), CONF_pref_tunnel_show);
    sftpgui_panel_set_visible(!g_tunnel_visible &&
                              conf_get_bool(main_prefs(),
                                            CONF_pref_file_transfer_show));

    win_gui_apply_preferences();
}

/*
 * Finish setting up a session: create its terminal child window inside
 * the frame, start the backend, and register it as a tab. Used both for
 * the initial session (from WinMain) and for sessions opened in new tabs.
 */
static void new_session_finish(WinGuiSeat *wgs)
{
    int guess_width, guess_height;

    memset(&wgs->ucsdata, 0, sizeof(wgs->ucsdata));

    conf_cache_data(wgs);

    wgs->font_width = 10;
    wgs->font_height = 20;
    wgs->extra_width = 25;
    wgs->extra_height = 28;
    guess_width = wgs->extra_width + wgs->font_width * conf_get_int(
        wgs->conf, CONF_width);
    guess_height = wgs->extra_height + wgs->font_height * conf_get_int(
        wgs->conf, CONF_height);
    {
        RECT r;
        get_fullscreen_rect(wgs, &r);
        if (guess_width > r.right - r.left)
            guess_width = r.right - r.left;
        if (guess_height > r.bottom - r.top)
            guess_height = r.bottom - r.top;
    }

    {
    /*
     * Create the tabbed frame window that hosts all sessions, at the
     * size and position it had when the application was last closed.
     */
    if (!tab_frame_hwnd) {
        tab_frame_hwnd = frame_create(guess_width, guess_height + tab_row_height());
        if (!tab_frame_hwnd)
            modalfatalbox("Unable to create frame window: %s",
                          win_strerror(GetLastError()));
        frame_build_menu();

    }

        /*
         * Deliberately without WS_VSCROLL: the session's scrollbar is a
         * window of its own (see pane_scrollbar), which the frame puts
         * beside the terminal and shortens at the top so that the tab
         * number above it costs the terminal no height.
         */
        int winmode = WS_CHILD;
        int exwinmode = 0;
        /* Tab child windows must be borderless: no caption, border,
         * resize frame or system-menu buttons, so they cannot be dragged
         * or resized independently within the frame. */
        winmode &= ~(WS_CAPTION | WS_BORDER | WS_THICKFRAME |
                     WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU |
                     WS_DLGFRAME);
        wchar_t *uappname = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        wgs->window_name = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        wgs->icon_name = dup_mb_to_wc(DEFAULT_CODEPAGE, appname);
        if (conf_get_bool(wgs->conf, CONF_sunken_edge))
            exwinmode |= WS_EX_CLIENTEDGE;

#ifdef TEST_ANSI_WINDOW
        wgs->term_hwnd = NULL;
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
#else
        unicode_window = true;
        sw_PeekMessage = PeekMessageW;
        sw_DispatchMessage = DispatchMessageW;
        sw_DefWindowProc = DefWindowProcW;
        wgs->term_hwnd = CreateWindowExW(
            exwinmode, terminal_window_class_w(), uappname,
            winmode, 0, 0,
            guess_width, guess_height, tab_frame_hwnd, NULL, hinst, (LPVOID)wgs);
#endif

#if defined LEGACY_WINDOWS || defined TEST_ANSI_WINDOW
        if (!wgs->term_hwnd && GetLastError() == ERROR_CALL_NOT_IMPLEMENTED) {
            unicode_window = false;
            sw_PeekMessage = PeekMessageA;
            sw_DispatchMessage = DispatchMessageA;
            sw_DefWindowProc = DefWindowProcA;
            wgs->term_hwnd = CreateWindowExA(
                exwinmode, terminal_window_class_a(), appname,
                winmode, 0, 0,
                guess_width, guess_height, tab_frame_hwnd, NULL, hinst, (LPVOID)wgs);
        }
#endif

        if (!wgs->term_hwnd) {
            modalfatalbox("Unable to create terminal window: %s",
                          win_strerror(GetLastError()));
        }

        memset(&wgs->dpi_info, 0, sizeof(struct _dpi_info));
        init_dpi_info(wgs);
        sfree(uappname);
    }

    SetWindowLongPtr(wgs->term_hwnd, GWLP_USERDATA, (LONG_PTR)wgs);

    init_fonts(wgs, 0, 0);

    init_palette(wgs);

    wgs->term = term_init(wgs->conf, &wgs->ucsdata, &wgs->termwin);
    setup_clipboards(wgs->term, wgs->conf);
    wgs->logctx = log_init(&wgs->logpolicy, wgs->conf);
    term_provide_logctx(wgs->term, wgs->logctx);
    term_size(wgs->term, conf_get_int(wgs->conf, CONF_height),
              conf_get_int(wgs->conf, CONF_width),
              conf_get_int(wgs->conf, CONF_savelines));

    {
        RECT cr, wr;
        GetWindowRect(wgs->term_hwnd, &wr);
        GetClientRect(wgs->term_hwnd, &cr);
        wgs->offset_width = wgs->offset_height =
            conf_get_int(wgs->conf, CONF_window_border);
        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top + wgs->offset_height*2;
    }

    guess_width = wgs->extra_width + wgs->font_width * wgs->term->cols;
    guess_height = wgs->extra_height + wgs->font_height * wgs->term->rows;

    if (!(GetWindowLongPtr(wgs->term_hwnd, GWL_STYLE) & WS_CHILD)) {
        RECT winr;
        GetWindowRect(wgs->term_hwnd, &winr);

        int x = winr.left;
        int y = winr.top;

        RECT war;
        if (get_workingarea_rect(wgs, &war)) {
            if (x + guess_width > war.right)
                x = war.right - guess_width;
            if (x < war.left)
                x = war.left;
            if (y + guess_height > war.bottom)
                y = war.bottom - guess_height;
            if (y < war.top)
                y = war.top;
        }

        SetWindowPos(wgs->term_hwnd, NULL, x, y, guess_width, guess_height,
                     SWP_NOREDRAW | SWP_NOZORDER);
    }

    {
        char *bits;
        int size = (wgs->font_width + 15) / 16 * 2 * wgs->font_height;
        bits = snewn(size, char);
        memset(bits, 0, size);
        wgs->caretbm = CreateBitmap(wgs->font_width, wgs->font_height,
                                    1, 1, bits);
        sfree(bits);
    }
    CreateCaret(wgs->term_hwnd, wgs->caretbm,
                wgs->font_width, wgs->font_height);

    {
        SCROLLINFO si;

        si.cbSize = sizeof(si);
        si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
        si.nMin = 0;
        si.nMax = wgs->term->rows - 1;
        si.nPage = wgs->term->rows;
        si.nPos = 0;
        SetScrollInfo(wgs->term_hwnd, SB_VERT, &si, false);
    }

    wgs->lastact = MA_NOTHING;
    wgs->lastbtn = MBT_NOTHING;
    wgs->dbltime = GetDoubleClickTime();

    {
        HMENU m;
        int j;
        char *str;

        wgs->popup_menus[SYSMENU].menu = GetSystemMenu(wgs->term_hwnd, false);
        wgs->popup_menus[CTXMENU].menu = CreatePopupMenu();

        for (j = 0; j < lenof(wgs->popup_menus); j++) {
            m = wgs->popup_menus[j].menu;
            menu_add(m, MF_ENABLED, IDM_COPY, "&Copy");
            menu_add(m, MF_ENABLED, IDM_SELALL, "Select All Text");
            menu_add(m, MF_ENABLED, IDM_PASTE, "&Paste");
        }

        wgs->savedsess_menu = CreateMenu();
        get_sesslist(&sesslist, false);   /* free any previous copy */
        get_sesslist(&sesslist, true);
        update_savedsess_menu(wgs);

        for (j = 0; j < lenof(wgs->popup_menus); j++) {
            m = wgs->popup_menus[j].menu;

            AppendMenu(m, MF_SEPARATOR, 0, 0);
            menu_add(m, MF_ENABLED, IDM_SHOWLOG, "&Event Log");
            AppendMenu(m, MF_SEPARATOR, 0, 0);
            menu_add(m, MF_ENABLED, IDM_NEWSESS, "Ne&w Session...");
            menu_add(m, MF_ENABLED, IDM_DUPSESS, "Duplicate Session");
            menu_add(m, MF_POPUP | MF_ENABLED, (UINT_PTR)wgs->savedsess_menu,
                     "Sa&ved Sessions");
            menu_add(m, MF_ENABLED, IDM_RECONF, "Chan&ge Settings...");
            AppendMenu(m, MF_SEPARATOR, 0, 0);
            menu_add(m, MF_ENABLED, IDM_COPYALL, "C&opy All to Clipboard");
            menu_add(m, MF_ENABLED, IDM_CLRSB, "C&lear Scrollback");
            menu_add(m, MF_ENABLED, IDM_RESET, "Rese&t Terminal");
            AppendMenu(m, MF_SEPARATOR, 0, 0);
            menu_add(m, (conf_get_int(wgs->conf, CONF_resize_action)
                         == RESIZE_DISABLED) ? MF_GRAYED : MF_ENABLED,
                     IDM_FULLSCREEN, "&Full Screen");
            AppendMenu(m, MF_SEPARATOR, 0, 0);
            if (has_help())
                menu_add(m, MF_ENABLED, IDM_HELP, "&Help");
            str = dupprintf("&About %s", appname);
            menu_add(m, MF_ENABLED, IDM_ABOUT, str);
            sfree(str);
        }
    }

    if (restricted_acl()) {
        lp_eventlog(&wgs->logpolicy, "Running with restricted process ACL");
    }

    /* Socket notifications go to the frame; see frame_create. */
    bool backend_started = start_backend(wgs);

    set_input_locale(wgs, GetKeyboardLayout(0));

    tab_add(wgs);
    term_set_focus(wgs->term, true);
    UpdateWindow(wgs->term_hwnd);

    gui_terminal_ready(wgs->term_hwnd, &wgs->seat, wgs->backend);

    /*
     * If the connection could not be opened, keep the tab as a dead
     * session so it can be restarted once its settings (or the jump
     * host it goes through) have been fixed. The tabs already open are
     * none of this session's business.
     */
    if (!backend_started)
        close_session(wgs);

    ShowWindow(tab_frame_hwnd, SW_SHOW);
    SetForegroundWindow(tab_frame_hwnd);
}

/*
 * Start a new session in a new tab. `tab_name' is the fixed caption to
 * show on that tab - normally the name of the saved session it was
 * opened from, as returned by tab_name_from_session() - or NULL if the
 * tab should fall back to showing the window title.
 *
 * Returns the session, so that a caller needing to set anything else
 * about it (such as the shared-connection identity of a "Duplicate
 * channel" tab) can do so.
 */
static WinGuiSeat *new_session(Conf *conf, const wchar_t *tab_name,
                               const char *sessname)
{
    WinGuiSeat *wgs = snew(WinGuiSeat);
    memset(wgs, 0, sizeof(*wgs));
    wgs_link(wgs);
    wgs->seat.vt = &win_seat_vt;
    wgs->logpolicy.vt = &win_gui_logpolicy_vt;
    wgs->termwin.vt = &windows_termwin_vt;
    wgs->caret_x = wgs->caret_y = -1;
    wgs->busy_status = BUSY_NOT;
    wgs->font_zoom = FONT_ZOOM_NORMAL;
    wgs->batch_input_target = true;
    wgs->conf = conf;
    if (tab_name && *tab_name)
        wgs->tab_name = dupwcs(tab_name);
    if (sessname && *sessname)
        wgs->sessname = dupstr(sessname);
    new_session_finish(wgs);
    return wgs;
}

char *handle_restrict_acl_cmdline_prefix(char *p)
{
    /*
     * Process the &R prefix on a command line, which is equivalent to
     * -restrict-acl but lexically easier to prepend when another
     * instance of ourself automatically constructs a command line.
     *
     * If successful, restricts the process ACL and advances the input
     * pointer past the prefix. Returns the updated pointer (whether
     * it moved or not).
     */
    while (*p && isspace((unsigned char)*p))
        p++;
    if (*p == '&' && p[1] == 'R' &&
        (!p[2] || p[2] == '@' || p[2] == '&')) {
        /* &R restrict-acl prefix */
        restrict_process_acl();
        p += 2;
    }
    return p;
}

bool handle_special_sessionname_cmdline(char *p, Conf *conf)
{
    /*
     * Process the special form of command line with an initial @
     * followed by the name of a saved session with _no quoting or
     * escaping_. This is a very convenient means of automated
     * saved-session launching, via IDM_SAVEDSESS or Windows 7 jump
     * lists.
     *
     * If successful, the whole command line has been interpreted in
     * this way, so there's nothing left to parse into other arguments.
     */
    if (*p != '@')
        return false;

    ptrlen sessionname = ptrlen_from_asciz(p + 1);
    while (sessionname.len > 0 &&
           isspace(((unsigned char *)sessionname.ptr)[sessionname.len-1]))
        sessionname.len--;

    char *dup = mkstr(sessionname);
    bool loaded = do_defaults(dup, conf);
    sfree(dup);

    return loaded;
}

bool handle_special_filemapping_cmdline(char *p, Conf *conf)
{
    /*
     * Process the special form of command line with an initial &
     * followed by the hex value of a HANDLE for a file mapping object
     * and the size of the data contained in it, which we must
     * interpret as a serialised Conf.
     *
     * If successful, the whole command line has been interpreted in
     * this way, so there's nothing left to parse into other arguments.
     */

    if (*p != '&')
        return false;

    HANDLE filemap;
    unsigned cpsize;
    if (sscanf(p + 1, "%p:%u", &filemap, &cpsize) != 2)
        return false;

    void *cp = MapViewOfFile(filemap, FILE_MAP_READ, 0, 0, cpsize);
    if (!cp)
        return false;

    BinarySource src[1];
    BinarySource_BARE_INIT(src, cp, cpsize);
    if (!conf_deserialise(conf, src))
        modalfatalbox("Serialised configuration data was invalid");
    UnmapViewOfFile(cp);
    CloseHandle(filemap);
    return true;
}

static void setup_clipboards(Terminal *term, Conf *conf)
{
    assert(term->mouse_select_clipboards[0] == CLIP_LOCAL);

    term->n_mouse_select_clipboards = 1;

    if (conf_get_bool(conf, CONF_mouseautocopy)) {
        term->mouse_select_clipboards[
            term->n_mouse_select_clipboards++] = CLIP_SYSTEM;
    }

    switch (conf_get_int(conf, CONF_mousepaste)) {
      case CLIPUI_IMPLICIT:
        term->mouse_paste_clipboard = CLIP_LOCAL;
        break;
      case CLIPUI_EXPLICIT:
        term->mouse_paste_clipboard = CLIP_SYSTEM;
        break;
      default:
        term->mouse_paste_clipboard = CLIP_NULL;
        break;
    }
}

/*
 * Clean up and exit.
 */
void cleanup_exit(int code)
{

    /*
     * Remember the frame's geometry for the next run. This is the exit
     * path taken when the last session closed and ended the application
     * without the frame window itself ever being destroyed (which is
     * where the geometry is normally saved); if the frame has already
     * gone, this does nothing.
     */
    save_frame_placement();

    /*
     * Clean up.
     */
    while (wgslisthead.next != &wgslisthead) {
        WinGuiSeat *wgs = container_of(
            wgslisthead.next, WinGuiSeat, wgslistnode);
        wgs_cleanup(wgs);
    }
    sk_cleanup();

    random_save_seed();
    shutdown_help();

    /* Clean up COM. */
    CoUninitialize();

    exit(code);
}

/*
 * Refresh the saved-session submenu from `sesslist'.
 */
static void update_savedsess_menu(WinGuiSeat *wgs)
{
    /* sesslist.sessions[0] ("Default Settings") is skipped by the
     * builder, which only ever lists sessions from index 1 onwards. */
    build_savedsess_menu(wgs->savedsess_menu, true);
}

/*
 * Update the Special Commands submenu.
 */
static void win_seat_update_specials_menu(Seat *seat)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    HMENU new_menu;
    int i, j;

    if (wgs->backend)
        wgs->specials = backend_get_specials(wgs->backend);
    else
        wgs->specials = NULL;

    if (wgs->specials) {
        /* We can't use Windows to provide a stack for submenus, so
         * here's a lame "stack" that will do for now. */
        HMENU saved_menu = NULL;
        int nesting = 1;
        new_menu = CreatePopupMenu();
        for (i = 0; nesting > 0; i++) {
            assert(IDM_SPECIAL_MIN + 0x10 * i < IDM_SPECIAL_MAX);
            switch (wgs->specials[i].code) {
              case SS_SEP:
                AppendMenu(new_menu, MF_SEPARATOR, 0, 0);
                break;
              case SS_SUBMENU:
                assert(nesting < 2);
                nesting++;
                saved_menu = new_menu; /* XXX lame stacking */
                new_menu = CreatePopupMenu();
                AppendMenu(saved_menu, MF_POPUP | MF_ENABLED,
                           (UINT_PTR) new_menu, wgs->specials[i].name);
                break;
              case SS_EXITMENU:
                nesting--;
                if (nesting) {
                    new_menu = saved_menu; /* XXX lame stacking */
                    saved_menu = NULL;
                }
                break;
              default:
                AppendMenu(new_menu, MF_ENABLED, IDM_SPECIAL_MIN + 0x10 * i,
                           wgs->specials[i].name);
                break;
            }
        }
        /* Squirrel the highest special. */
        wgs->n_specials = i - 1;
    } else {
        new_menu = NULL;
        wgs->n_specials = 0;
    }

    for (j = 0; j < lenof(wgs->popup_menus); j++) {
        if (wgs->specials_menu) {
            /* XXX does this free up all submenus? */
            DeleteMenu(wgs->popup_menus[j].menu, (UINT_PTR)wgs->specials_menu,
                       MF_BYCOMMAND);
            DeleteMenu(wgs->popup_menus[j].menu, IDM_SPECIALSEP, MF_BYCOMMAND);
        }
        if (new_menu) {
            InsertMenu(wgs->popup_menus[j].menu, IDM_SHOWLOG,
                       MF_BYCOMMAND | MF_POPUP | MF_ENABLED,
                       (UINT_PTR) new_menu, "S&pecial Command");
            InsertMenu(wgs->popup_menus[j].menu, IDM_SHOWLOG,
                       MF_BYCOMMAND | MF_SEPARATOR, IDM_SPECIALSEP, 0);
        }
    }
    wgs->specials_menu = new_menu;
}

static void update_mouse_pointer(WinGuiSeat *wgs)
{
    LPTSTR curstype = NULL;
    bool force_visible = false;
    static bool forced_visible = false;
    switch (wgs->busy_status) {
      case BUSY_NOT:
        if (wgs->pointer_indicates_raw_mouse)
            curstype = IDC_ARROW;
        else
            curstype = IDC_IBEAM;
        break;
      case BUSY_WAITING:
        curstype = IDC_APPSTARTING; /* this may be an abuse */
        force_visible = true;
        break;
      case BUSY_CPU:
        curstype = IDC_WAIT;
        force_visible = true;
        break;
      default:
        unreachable("Bad busy_status");
    }
    {
        HCURSOR cursor = LoadCursor(NULL, curstype);
        SetClassLongPtr(wgs->term_hwnd, GCLP_HCURSOR, (LONG_PTR)cursor);
        SetCursor(cursor); /* force redraw of cursor at current posn */
    }
    if (force_visible != forced_visible) {
        /* We want some cursor shapes to be visible always.
         * Along with show_mouseptr(), this manages the ShowCursor()
         * counter such that if we switch back to a non-force_visible
         * cursor, the previous visibility state is restored. */
        ShowCursor(force_visible);
        forced_visible = force_visible;
    }
}

static void win_seat_set_busy_status(Seat *seat, BusyStatus status)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    wgs->busy_status = status;
    update_mouse_pointer(wgs);
}

static void wintw_set_raw_mouse_mode(TermWin *tw, bool activate)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    wgs->send_raw_mouse = activate;
}

static void wintw_set_raw_mouse_mode_pointer(TermWin *tw, bool activate)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    wgs->pointer_indicates_raw_mouse = activate;
    update_mouse_pointer(wgs);
}

/*
 * Print a message box and close the connection.
 */
static void win_seat_connection_fatal(Seat *seat, const char *msg)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    char *label = tab_caption_mb(wgs, DEFAULT_CODEPAGE);
    char *title, *body;

    if (*label) {
        title = dupprintf("%s Fatal Error - %s", appname, label);
        body = dupprintf("%s\n%s", label, msg);
    } else {
        title = dupprintf("%s Fatal Error", appname);
        body = dupstr(msg);
    }
    show_mouseptr(wgs, true);
    MessageBox(wgs->term_hwnd, body, title, MB_ICONERROR | MB_OK);
    sfree(body);
    sfree(title);
    sfree(label);

    if (conf_get_int(main_prefs(), CONF_pref_close_on_exit) == FORCE_ON)
        DestroyWindow(wgs->term_hwnd);  /* close this tab, not the whole app */
    else {
        queue_toplevel_callback(close_session, wgs);
    }
}

/*
 * Print a message box and don't close the connection.
 */
static void win_seat_nonfatal(Seat *seat, const char *msg)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    char *title = dupprintf("%s Error", appname);
    show_mouseptr(wgs, true);
    MessageBox(wgs->term_hwnd, msg, title, MB_ICONERROR | MB_OK);
    sfree(title);
}

static HWND find_window_for_msgbox(void)
{
    if (wgslisthead.next != &wgslisthead) {
        WinGuiSeat *wgs = container_of(
            wgslisthead.next, WinGuiSeat, wgslistnode);
        return wgs->term_hwnd;
    }
    return NULL;
}

/*
 * Report an error at the command-line parsing stage.
 */
void cmdline_error(const char *fmt, ...)
{
    va_list ap;
    char *message, *title;

    va_start(ap, fmt);
    message = dupvprintf(fmt, ap);
    va_end(ap);
    title = dupprintf("%s Command Line Error", appname);
    MessageBox(find_window_for_msgbox(), message, title, MB_ICONERROR | MB_OK);
    sfree(message);
    sfree(title);
    exit(1);
}

static inline rgb rgb_from_colorref(COLORREF cr)
{
    rgb toret;
    toret.r = GetRValue(cr);
    toret.g = GetGValue(cr);
    toret.b = GetBValue(cr);
    return toret;
}

static void wintw_palette_get_overrides(TermWin *tw, Terminal *term)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (conf_get_bool(wgs->conf, CONF_system_colour)) {
        rgb rgb;

        rgb = rgb_from_colorref(GetSysColor(COLOR_WINDOWTEXT));
        term_palette_override(term, OSC4_COLOUR_fg, rgb);
        term_palette_override(term, OSC4_COLOUR_fg_bold, rgb);

        rgb = rgb_from_colorref(GetSysColor(COLOR_WINDOW));
        term_palette_override(term, OSC4_COLOUR_bg, rgb);
        term_palette_override(term, OSC4_COLOUR_bg_bold, rgb);

        rgb = rgb_from_colorref(GetSysColor(COLOR_HIGHLIGHTTEXT));
        term_palette_override(term, OSC4_COLOUR_cursor_fg, rgb);

        rgb = rgb_from_colorref(GetSysColor(COLOR_HIGHLIGHT));
        term_palette_override(term, OSC4_COLOUR_cursor_bg, rgb);
    }
}

/*
 * This is a wrapper to ExtTextOut() to force Windows to display
 * the precise glyphs we give it. Otherwise it would do its own
 * bidi and Arabic shaping, and we would end up uncertain which
 * characters it had put where.
 */
static void exact_textout(HDC hdc, int x, int y, CONST RECT *lprc,
                          unsigned short *lpString, UINT cbCount,
                          CONST INT *lpDx, bool opaque)
{
#if HAVE_GCP_RESULTSW
    GCP_RESULTSW gcpr;
#else
    /*
     * If building against old enough headers that the GCP_RESULTSW
     * type isn't available, we can make do with GCP_RESULTS proper:
     * the differences aren't important to us (the only variable-width
     * string parameter is one we don't use anyway).
     */
    GCP_RESULTS gcpr;
#endif
    char *buffer = snewn(cbCount*2+2, char);
    char *classbuffer = snewn(cbCount, char);
    memset(&gcpr, 0, sizeof(gcpr));
    memset(buffer, 0, cbCount*2+2);
    memset(classbuffer, GCPCLASS_NEUTRAL, cbCount);

    gcpr.lStructSize = sizeof(gcpr);
    gcpr.lpGlyphs = (void *)buffer;
    gcpr.lpClass = (void *)classbuffer;
    gcpr.nGlyphs = cbCount;
    GetCharacterPlacementW(hdc, lpString, cbCount, 0, &gcpr,
                           FLI_MASK | GCP_CLASSIN | GCP_DIACRITIC);

    ExtTextOut(hdc, x, y,
               ETO_GLYPH_INDEX | ETO_CLIPPED | (opaque ? ETO_OPAQUE : 0),
               lprc, buffer, cbCount, lpDx);
}

/*
 * The exact_textout() wrapper, unfortunately, destroys the useful
 * Windows `font linking' behaviour: automatic handling of Unicode
 * code points not supported in this font by falling back to a font
 * which does contain them. Therefore, we adopt a multi-layered
 * approach: for any potentially-bidi text, we use exact_textout(),
 * and for everything else we use a simple ExtTextOut as we did
 * before exact_textout() was introduced.
 */
static void general_textout(
    WinGuiSeat *wgs, HDC hdc, int x, int y, CONST RECT *lprc,
    unsigned short *lpString, UINT cbCount, CONST INT *lpDx, bool opaque)
{
    int i, j, xp, xn;
    int bkmode = 0;
    bool got_bkmode = false;

    xp = xn = x;

    for (i = 0; i < (int)cbCount ;) {
        bool rtl = is_rtl(lpString[i]);

        xn += lpDx[i];

        for (j = i+1; j < (int)cbCount; j++) {
            if (rtl != is_rtl(lpString[j]))
                break;
            xn += lpDx[j];
        }

        /*
         * Now [i,j) indicates a maximal substring of lpString
         * which should be displayed using the same textout
         * function.
         */
        if (rtl) {
            exact_textout(hdc, xp, y, lprc, lpString+i, j-i,
                          wgs->font_varpitch ? NULL : lpDx+i, opaque);
        } else {
            ExtTextOutW(hdc, xp, y, ETO_CLIPPED | (opaque ? ETO_OPAQUE : 0),
                        lprc, lpString+i, j-i,
                        wgs->font_varpitch ? NULL : lpDx+i);
        }

        i = j;
        xp = xn;

        bkmode = GetBkMode(hdc);
        got_bkmode = true;
        SetBkMode(hdc, TRANSPARENT);
        opaque = false;
    }

    if (got_bkmode)
        SetBkMode(hdc, bkmode);
}

static int get_font_width(WinGuiSeat *wgs, HDC hdc, const TEXTMETRIC *tm)
{
    int ret;
    /* Note that the TMPF_FIXED_PITCH bit is defined upside down :-( */
    if (!(tm->tmPitchAndFamily & TMPF_FIXED_PITCH)) {
        ret = tm->tmAveCharWidth;
    } else {
#define FIRST '0'
#define LAST '9'
        ABCFLOAT widths[LAST-FIRST + 1];
        int j;

        wgs->font_varpitch = true;
        wgs->font_dualwidth = true;
        if (GetCharABCWidthsFloat(hdc, FIRST, LAST, widths)) {
            ret = 0;
            for (j = 0; j < lenof(widths); j++) {
                int width = (int)(0.5 + widths[j].abcfA +
                                  widths[j].abcfB + widths[j].abcfC);
                if (ret < width)
                    ret = width;
            }
        } else {
            ret = tm->tmMaxCharWidth;
        }
#undef FIRST
#undef LAST
    }
    return ret;
}

/*
 * Work out the frame's initial pixel size for an empty window (one
 * opened before any session exists), using the configured font rather
 * than the rough guesses. That way the window does not change size or
 * proportions when the first session is opened: the frame created at
 * startup and the frame a session would produce come out the same.
 */
static void frame_default_size(int *width, int *height)
{
    Conf *conf = conf_new();
    FontSpec *font;
    LOGFONT lf;
    HFONT hfont, oldfont;
    HDC hdc;
    TEXTMETRIC tm;
    int cell_w, cell_h;
    int margin_w, margin_h;

    /* Use the same default settings a bare session would start from. */
    do_defaults(NULL, conf);

    font = conf_get_fontspec(conf, CONF_font);
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = font->height > 0 ?
        -MulDiv(font->height, tab_dpi(), 72) : -MulDiv(9, tab_dpi(), 12);
    lf.lfWidth = 0;
    lf.lfCharSet = font->charset;
    lf.lfPitchAndFamily = FIXED_PITCH | FF_DONTCARE;
    strncpy(lf.lfFaceName, font->name, lenof(lf.lfFaceName) - 1);

    hdc = GetDC(NULL);
    hfont = CreateFontIndirect(&lf);
    oldfont = SelectObject(hdc, hfont);
    GetTextMetrics(hdc, &tm);
    cell_h = tm.tmHeight;
    cell_w = tm.tmAveCharWidth;
    SelectObject(hdc, oldfont);
    DeleteObject(hfont);
    ReleaseDC(NULL, hdc);

    if (cell_w < 1)
        cell_w = 8;
    if (cell_h < 1)
        cell_h = 16;

    /* The window furniture around the terminal area, scaled to the
     * current DPI (the values the non-tabbed startup uses at 96 dpi). */
    margin_w = tab_scale(25);
    margin_h = tab_scale(28);

    *width = margin_w + cell_w * conf_get_int(conf, CONF_width);
    *height = margin_h + cell_h * conf_get_int(conf, CONF_height);

    conf_free(conf);
}

static void init_dpi_info(WinGuiSeat *wgs)
{
    if (wgs->dpi_info.cur_dpi.x == 0 || wgs->dpi_info.cur_dpi.y == 0) {
        if (p_GetDpiForMonitor && p_MonitorFromWindow) {
            UINT dpiX, dpiY;
            HMONITOR currentMonitor = p_MonitorFromWindow(
                wgs->term_hwnd, MONITOR_DEFAULTTOPRIMARY);
            if (p_GetDpiForMonitor(currentMonitor, MDT_EFFECTIVE_DPI,
                                   &dpiX, &dpiY) == S_OK) {
                wgs->dpi_info.cur_dpi.x = (int)dpiX;
                wgs->dpi_info.cur_dpi.y = (int)dpiY;
            }
        }

        /* Fall back to system DPI */
        if (wgs->dpi_info.cur_dpi.x == 0 || wgs->dpi_info.cur_dpi.y == 0) {
            HDC hdc = GetDC(wgs->term_hwnd);
            wgs->dpi_info.cur_dpi.x = GetDeviceCaps(hdc, LOGPIXELSX);
            wgs->dpi_info.cur_dpi.y = GetDeviceCaps(hdc, LOGPIXELSY);
            ReleaseDC(wgs->term_hwnd, hdc);
        }
    }
}

/*
 * Initialise all the fonts we will need initially. There may be as many as
 * three or as few as one.  The other (potentially) twenty-one fonts are done
 * if/when they are needed.
 *
 * We also:
 *
 * - check the font width and height, correcting our guesses if
 *   necessary.
 *
 * - verify that the bold font is the same width as the ordinary
 *   one, and engage shadow bolding if not.
 *
 * - verify that the underlined font is the same width as the
 *   ordinary one (manual underlining by means of line drawing can
 *   be done in a pinch).
 *
 * - find a trust sigil icon that will look OK with the chosen font.
 */
static void init_fonts(WinGuiSeat *wgs, int pick_width, int pick_height)
{
    TEXTMETRIC tm;
    OUTLINETEXTMETRIC otm;
    CPINFO cpinfo;
    FontSpec *font;
    int fontsize[3];
    int i;
    int quality;
    HDC hdc;
    int fw_dontcare, fw_bold;

    for (i = 0; i < FONT_MAXNO; i++)
        wgs->fonts[i] = NULL;

    wgs->bold_font_mode =
        conf_get_int(wgs->conf, CONF_bold_style) & BOLD_STYLE_FONT ?
        BOLD_FONT : BOLD_NONE;
    wgs->bold_colours =
        conf_get_int(wgs->conf, CONF_bold_style) & BOLD_STYLE_COLOUR ?
        true : false;
    wgs->und_mode = UND_FONT;

    font = conf_get_fontspec(wgs->conf, CONF_font);
    if (font->isbold) {
        fw_dontcare = FW_BOLD;
        fw_bold = FW_HEAVY;
    } else {
        fw_dontcare = FW_DONTCARE;
        fw_bold = FW_BOLD;
    }

    hdc = GetDC(wgs->term_hwnd);

    if (pick_height)
        wgs->font_height = pick_height;
    else {
        wgs->font_height = font->height;
        if (wgs->font_height > 0) {
            wgs->font_height = -MulDiv(
                wgs->font_height, wgs->dpi_info.cur_dpi.y, 72);
        }
        /*
         * Apply the runtime zoom from Ctrl+= / Ctrl+-. This scales the
         * pixel height we derived above rather than the point size in
         * the configuration, so zooming never modifies the saved
         * session settings, and it composes with the DPI scaling.
         */
        if (wgs->font_height != 0 &&
            wgs->font_zoom != FONT_ZOOM_NORMAL) {
            int h = wgs->font_height < 0 ? -wgs->font_height :
                wgs->font_height;
            h = (h * wgs->font_zoom + FONT_ZOOM_NORMAL/2) / FONT_ZOOM_NORMAL;
            if (h < 1)
                h = 1;
            wgs->font_height = wgs->font_height < 0 ? -h : h;
        }
    }
    wgs->font_width = pick_width;

    quality = conf_get_int(wgs->conf, CONF_font_quality);
#define f(i,c,w,u)                                                      \
    wgs->fonts[i] = CreateFont(                                         \
        wgs->font_height, wgs->font_width, 0, 0, w, false, u, false, c, \
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, FONT_QUALITY(quality), \
        FIXED_PITCH | FF_DONTCARE, font->name)

    f(FONT_NORMAL, font->charset, fw_dontcare, false);

    SelectObject(hdc, wgs->fonts[FONT_NORMAL]);
    GetTextMetrics(hdc, &tm);
    if (GetOutlineTextMetrics(hdc, sizeof(otm), &otm))
        wgs->font_strikethrough_y = tm.tmAscent - otm.otmsStrikeoutPosition;
    else
        wgs->font_strikethrough_y = tm.tmAscent - (tm.tmAscent * 3 / 8);

    GetObject(wgs->fonts[FONT_NORMAL], sizeof(LOGFONT), &wgs->lfont);

    /* Note that the TMPF_FIXED_PITCH bit is defined upside down :-( */
    if (!(tm.tmPitchAndFamily & TMPF_FIXED_PITCH)) {
        wgs->font_varpitch = false;
        wgs->font_dualwidth = (tm.tmAveCharWidth != tm.tmMaxCharWidth);
    } else {
        wgs->font_varpitch = true;
        wgs->font_dualwidth = true;
    }
    if (pick_width == 0 || pick_height == 0) {
        wgs->font_height = tm.tmHeight;
        wgs->font_width = get_font_width(wgs, hdc, &tm);
    }

    {
        CHARSETINFO info;
        DWORD cset = tm.tmCharSet;
        memset(&info, 0xFF, sizeof(info));

        /* !!! Yes the next line is right */
        if (cset == OEM_CHARSET)
            wgs->ucsdata.font_codepage = GetOEMCP();
        else if (TranslateCharsetInfo ((DWORD *)(ULONG_PTR)cset,
                                       &info, TCI_SRCCHARSET))
            wgs->ucsdata.font_codepage = info.ciACP;
        else
            wgs->ucsdata.font_codepage = -1;

        GetCPInfo(wgs->ucsdata.font_codepage, &cpinfo);
        wgs->ucsdata.dbcs_screenfont = (cpinfo.MaxCharSize > 1);
    }

    f(FONT_UNDERLINE, font->charset, fw_dontcare, true);

    /*
     * Some fonts, e.g. 9-pt Courier, draw their underlines
     * outside their character cell. We successfully prevent
     * screen corruption by clipping the text output, but then
     * we lose the underline completely. Here we try to work
     * out whether this is such a font, and if it is, we set a
     * flag that causes underlines to be drawn by hand.
     *
     * Having tried other more sophisticated approaches (such
     * as examining the TEXTMETRIC structure or requesting the
     * height of a string), I think we'll do this the brute
     * force way: we create a small bitmap, draw an underlined
     * space on it, and test to see whether any pixels are
     * foreground-coloured. (Since we expect the underline to
     * go all the way across the character cell, we only search
     * down a single column of the bitmap, half way across.)
     */
    {
        HDC und_dc;
        HBITMAP und_bm, und_oldbm;
        int i;
        bool gotit;
        COLORREF c;

        und_dc = CreateCompatibleDC(hdc);
        und_bm = CreateCompatibleBitmap(
            hdc, wgs->font_width, wgs->font_height);
        und_oldbm = SelectObject(und_dc, und_bm);
        SelectObject(und_dc, wgs->fonts[FONT_UNDERLINE]);
        SetTextAlign(und_dc, TA_TOP | TA_LEFT | TA_NOUPDATECP);
        SetTextColor(und_dc, RGB(255, 255, 255));
        SetBkColor(und_dc, RGB(0, 0, 0));
        SetBkMode(und_dc, OPAQUE);
        ExtTextOut(und_dc, 0, 0, ETO_OPAQUE, NULL, " ", 1, NULL);
        gotit = false;
        for (i = 0; i < wgs->font_height; i++) {
            c = GetPixel(und_dc, wgs->font_width / 2, i);
            if (c != RGB(0, 0, 0))
                gotit = true;
        }
        SelectObject(und_dc, und_oldbm);
        DeleteObject(und_bm);
        DeleteDC(und_dc);
        if (!gotit) {
            wgs->und_mode = UND_LINE;
            DeleteObject(wgs->fonts[FONT_UNDERLINE]);
            wgs->fonts[FONT_UNDERLINE] = 0;
        }
    }

    if (wgs->bold_font_mode == BOLD_FONT) {
        f(FONT_BOLD, font->charset, fw_bold, false);
    }
#undef f

    wgs->descent = tm.tmAscent + 1;
    if (wgs->descent >= wgs->font_height)
        wgs->descent = wgs->font_height - 1;

    for (i = 0; i < 3; i++) {
        if (wgs->fonts[i]) {
            if (SelectObject(hdc, wgs->fonts[i]) && GetTextMetrics(hdc, &tm))
                fontsize[i] = (get_font_width(wgs, hdc, &tm) +
                               256 * tm.tmHeight);
            else
                fontsize[i] = -i;
        } else
            fontsize[i] = -i;
    }

    ReleaseDC(wgs->term_hwnd, hdc);

    if (trust_icon != INVALID_HANDLE_VALUE) {
        DestroyIcon(trust_icon);
    }
    trust_icon = LoadImage(hinst, MAKEINTRESOURCE(IDI_MAINICON),
                           IMAGE_ICON, wgs->font_width*2, wgs->font_height,
                           LR_DEFAULTCOLOR);

    if (fontsize[FONT_UNDERLINE] != fontsize[FONT_NORMAL]) {
        wgs->und_mode = UND_LINE;
        DeleteObject(wgs->fonts[FONT_UNDERLINE]);
        wgs->fonts[FONT_UNDERLINE] = 0;
    }

    if (wgs->bold_font_mode == BOLD_FONT &&
        fontsize[FONT_BOLD] != fontsize[FONT_NORMAL]) {
        wgs->bold_font_mode = BOLD_SHADOW;
        DeleteObject(wgs->fonts[FONT_BOLD]);
        wgs->fonts[FONT_BOLD] = 0;
    }
    wgs->fontflag[0] = true;
    wgs->fontflag[1] = true;
    wgs->fontflag[2] = true;

    init_ucs(wgs->conf, &wgs->ucsdata);
}

static void another_font(WinGuiSeat *wgs, int fontno)
{
    int basefont;
    int fw_dontcare, fw_bold, quality;
    int c, w, x;
    bool u;
    char *s;
    FontSpec *font;

    if (fontno < 0 || fontno >= FONT_MAXNO || wgs->fontflag[fontno])
        return;

    basefont = (fontno & ~(FONT_BOLDUND));
    if (basefont != fontno && !wgs->fontflag[basefont])
        another_font(wgs, basefont);

    font = conf_get_fontspec(wgs->conf, CONF_font);

    if (font->isbold) {
        fw_dontcare = FW_BOLD;
        fw_bold = FW_HEAVY;
    } else {
        fw_dontcare = FW_DONTCARE;
        fw_bold = FW_BOLD;
    }

    c = font->charset;
    w = fw_dontcare;
    u = false;
    s = font->name;
    x = wgs->font_width;

    if (fontno & FONT_WIDE)
        x *= 2;
    if (fontno & FONT_NARROW)
        x = (x+1)/2;
    if (fontno & FONT_OEM)
        c = OEM_CHARSET;
    if (fontno & FONT_BOLD)
        w = fw_bold;
    if (fontno & FONT_UNDERLINE)
        u = true;

    quality = conf_get_int(wgs->conf, CONF_font_quality);

    wgs->fonts[fontno] =
        CreateFont(wgs->font_height * (1 + !!(fontno & FONT_HIGH)), x, 0, 0, w,
                   false, u, false, c, OUT_DEFAULT_PRECIS,
                   CLIP_DEFAULT_PRECIS, FONT_QUALITY(quality),
                   DEFAULT_PITCH | FF_DONTCARE, s);

    wgs->fontflag[fontno] = true;
}

static void deinit_fonts(WinGuiSeat *wgs)
{
    int i;
    for (i = 0; i < FONT_MAXNO; i++) {
        if (wgs->fonts[i])
            DeleteObject(wgs->fonts[i]);
        wgs->fonts[i] = 0;
        wgs->fontflag[i] = false;
    }

    if (trust_icon != INVALID_HANDLE_VALUE) {
        DestroyIcon(trust_icon);
    }
    trust_icon = INVALID_HANDLE_VALUE;
}

static void wintw_request_resize(TermWin *tw, int w, int h)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    const struct BackendVtable *vt;
    int width, height;
    int resize_action = conf_get_int(wgs->conf, CONF_resize_action);
    bool deny_resize = false;

    /* Suppress server-originated resizing attempts if local resizing
     * is disabled entirely, or if it's supposed to change
     * rows/columns but the window is maximised. */
    if (resize_action == RESIZE_DISABLED
        || (resize_action == RESIZE_TERM && IsZoomed(wgs->term_hwnd))) {
        deny_resize = true;
    }

    vt = backend_vt_from_proto(be_default_protocol);
    if (vt && vt->flags & BACKEND_RESIZE_FORBIDDEN)
        deny_resize = true;
    if (h == wgs->term->rows && w == wgs->term->cols) deny_resize = true;

    /* We still need to acknowledge a suppressed resize attempt. */
    if (deny_resize) {
        term_resize_request_completed(wgs->term);
        return;
    }

    /* Sanity checks ... */
    {
        RECT ss;
        if (get_fullscreen_rect(wgs, &ss)) {
            /* Make sure the values aren't too big */
            width = (ss.right - ss.left - wgs->extra_width) / 4;
            height = (ss.bottom - ss.top - wgs->extra_height) / 6;

            if (w > width || h > height) {
                term_resize_request_completed(wgs->term);
                return;
            }
            if (w < 15)
                w = 15;
            if (h < 1)
                h = 1;
        }
    }

    if (resize_action != RESIZE_FONT && !IsZoomed(wgs->term_hwnd)) {
        width = wgs->extra_width + wgs->font_width * w;
        height = wgs->extra_height + wgs->font_height * h;

        SetWindowPos(wgs->term_hwnd, NULL, 0, 0, width, height,
                     SWP_NOACTIVATE | SWP_NOCOPYBITS |
                     SWP_NOMOVE | SWP_NOZORDER);
    } else {
        /*
         * If we're resizing by changing the font, we must tell the
         * terminal the new size immediately, so that reset_window
         * will know what to do.
         */
        term_size(wgs->term, h, w, conf_get_int(wgs->conf, CONF_savelines));
        reset_window(wgs, 0);
    }

    term_resize_request_completed(wgs->term);
    InvalidateRect(wgs->term_hwnd, NULL, true);
}

static void recompute_window_offset(WinGuiSeat *wgs)
{
    RECT cr;
    GetClientRect(wgs->term_hwnd, &cr);

    int win_width  = cr.right - cr.left;
    int win_height = cr.bottom - cr.top;

    int new_offset_width = (win_width-wgs->font_width*wgs->term->cols)/2;
    int new_offset_height = (win_height-wgs->font_height*wgs->term->rows)/2;

    if (wgs->offset_width != new_offset_width ||
        wgs->offset_height != new_offset_height) {
        wgs->offset_width = new_offset_width;
        wgs->offset_height = new_offset_height;
        InvalidateRect(wgs->term_hwnd, NULL, true);
    }
}

static void reset_window(WinGuiSeat *wgs, int reinit)
{
    /*
     * This function decides how to resize or redraw when the
     * user changes something.
     *
     * This function doesn't like to change the terminal size but if the
     * font size is locked that may be it's only soluion.
     */
    int win_width, win_height, resize_action, window_border;
    RECT cr, wr;

    /* Current window sizes ... */
    GetWindowRect(wgs->term_hwnd, &wr);
    GetClientRect(wgs->term_hwnd, &cr);

    win_width  = cr.right - cr.left;
    win_height = cr.bottom - cr.top;

    resize_action = conf_get_int(wgs->conf, CONF_resize_action);
    window_border = conf_get_int(wgs->conf, CONF_window_border);

    if (resize_action == RESIZE_DISABLED)
        reinit = 2;

    /* Are we being forced to reload the fonts ? */
    if (reinit>1) {
        deinit_fonts(wgs);
        init_fonts(wgs, 0, 0);
    }

    /* Oh, looks like we're minimised */
    if (win_width == 0 || win_height == 0)
        return;

    /* Is the window out of position ? */
    if (!reinit) {
        recompute_window_offset(wgs);
    }

    if (IsZoomed(wgs->term_hwnd)) {
        /* We're fullscreen, this means we must not change the size of
         * the window so it's the font size or the terminal itself.
         */

        wgs->extra_width = wr.right - wr.left - cr.right + cr.left;
        wgs->extra_height = wr.bottom - wr.top - cr.bottom + cr.top;

        if (resize_action != RESIZE_TERM) {
            if (wgs->font_width != win_width/wgs->term->cols ||
                wgs->font_height != win_height/wgs->term->rows) {
                int fw = (win_width - 2*window_border) / wgs->term->cols;
                int fh = (win_height - 2*window_border) / wgs->term->rows;
                /* In case that subtraction made the font size go
                 * negative in an edge case, bound it below by 1 */
                if (fw < 1) fw = 1;
                if (fh < 1) fh = 1;
                deinit_fonts(wgs);
                init_fonts(wgs, fw, fh);
                wgs->offset_width =
                    (win_width - wgs->font_width*wgs->term->cols) / 2;
                wgs->offset_height =
                    (win_height - wgs->font_height*wgs->term->rows) / 2;
                InvalidateRect(wgs->term_hwnd, NULL, true);
            }
        } else {
            if (wgs->font_width * wgs->term->cols != win_width ||
                wgs->font_height * wgs->term->rows != win_height) {
                /* Our only choice at this point is to change the
                 * size of the terminal; Oh well.
                 */
                term_size(wgs->term,
                          (win_height - 2*window_border) / wgs->font_height,
                          (win_width - 2*window_border) / wgs->font_width,
                          conf_get_int(wgs->conf, CONF_savelines));
                wgs->offset_width =
                    (win_width - window_border - wgs->font_width*wgs->term->cols) / 2;
                wgs->offset_height =
                    (win_height - window_border - wgs->font_height*wgs->term->rows) / 2;
                InvalidateRect(wgs->term_hwnd, NULL, true);
            }
        }
        return;
    }

    /* Resize window after DPI change */
    if (reinit == 3 && p_GetSystemMetricsForDpi && p_AdjustWindowRectExForDpi) {
        RECT rect;
        rect.left = rect.top = 0;
        rect.right = (wgs->font_width * wgs->term->cols);
        if (conf_get_bool(wgs->conf, CONF_scrollbar))
            rect.right += p_GetSystemMetricsForDpi(SM_CXVSCROLL,
                                                   wgs->dpi_info.cur_dpi.x);
        rect.bottom = (wgs->font_height * wgs->term->rows);
        p_AdjustWindowRectExForDpi(
            &rect, GetWindowLongPtr(wgs->term_hwnd, GWL_STYLE),
            FALSE, GetWindowLongPtr(wgs->term_hwnd, GWL_EXSTYLE),
            wgs->dpi_info.cur_dpi.x);
        rect.right += (window_border * 2);
        rect.bottom += (window_border * 2);
        OffsetRect(&wgs->dpi_info.new_wnd_rect,
                   ((wgs->dpi_info.new_wnd_rect.right -
                     wgs->dpi_info.new_wnd_rect.left) -
                    (rect.right - rect.left)) / 2,
                   ((wgs->dpi_info.new_wnd_rect.bottom -
                     wgs->dpi_info.new_wnd_rect.top) -
                    (rect.bottom - rect.top)) / 2);
        int x = wgs->dpi_info.new_wnd_rect.left;
        int y = wgs->dpi_info.new_wnd_rect.top;
        if (GetWindowLongPtr(wgs->term_hwnd, GWL_STYLE) & WS_CHILD) {
            POINT pt = {x, y};
            ScreenToClient(GetParent(wgs->term_hwnd), &pt);
            x = pt.x;
            y = pt.y;
        }
        SetWindowPos(wgs->term_hwnd, NULL, x, y,
                     rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOZORDER);

        InvalidateRect(wgs->term_hwnd, NULL, true);
        return;
    }

    /* Hmm, a force re-init means we should ignore the current window
     * so we resize to the default font size.
     */
    if (reinit>0) {
        wgs->offset_width = wgs->offset_height = window_border;
        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top + wgs->offset_height*2;

        if (win_width != (wgs->font_width*wgs->term->cols +
                          wgs->offset_width*2) ||
            win_height != (wgs->font_height*wgs->term->rows +
                           wgs->offset_height*2)) {

            /* If this is too large windows will resize it to the maximum
             * allowed window size, we will then be back in here and resize
             * the font or terminal to fit.
             */
            SetWindowPos(wgs->term_hwnd, NULL, 0, 0,
                         wgs->font_width*wgs->term->cols + wgs->extra_width,
                         wgs->font_height*wgs->term->rows + wgs->extra_height,
                         SWP_NOMOVE | SWP_NOZORDER);
        }

        InvalidateRect(wgs->term_hwnd, NULL, true);
        return;
    }

    /* Okay the user doesn't want us to change the font so we try the
     * window. But that may be too big for the screen which forces us
     * to change the terminal.
     */
    if ((resize_action == RESIZE_TERM && reinit<=0) ||
        (resize_action == RESIZE_EITHER && reinit<0) ||
        reinit>0) {
        wgs->offset_width = wgs->offset_height = window_border;
        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top + wgs->offset_height*2;

        if (win_width != (wgs->font_width*wgs->term->cols +
                          wgs->offset_width*2) ||
            win_height != (wgs->font_height*wgs->term->rows +
                           wgs->offset_height*2)) {

            RECT ss;
            int width, height;

            get_fullscreen_rect(wgs, &ss);

            width = (ss.right - ss.left - wgs->extra_width) / wgs->font_width;
            height = (ss.bottom - ss.top - wgs->extra_height)/wgs->font_height;

            /* Grrr too big */
            if ( wgs->term->rows > height || wgs->term->cols > width ) {
                if (resize_action == RESIZE_EITHER) {
                    /* Make the font the biggest we can */
                    if (wgs->term->cols > width)
                        wgs->font_width =
                            (ss.right - ss.left - wgs->extra_width) /
                            wgs->term->cols;
                    if (wgs->term->rows > height)
                        wgs->font_height =
                            (ss.bottom - ss.top - wgs->extra_height) /
                            wgs->term->rows;

                    deinit_fonts(wgs);
                    init_fonts(wgs, wgs->font_width, wgs->font_height);

                    width = (ss.right - ss.left - wgs->extra_width) /
                        wgs->font_width;
                    height = (ss.bottom - ss.top - wgs->extra_height) /
                        wgs->font_height;
                } else {
                    if ( height > wgs->term->rows ) height = wgs->term->rows;
                    if ( width > wgs->term->cols )  width = wgs->term->cols;
                    term_size(wgs->term, height, width,
                              conf_get_int(wgs->conf, CONF_savelines));
                }
            }

            SetWindowPos(wgs->term_hwnd, NULL, 0, 0,
                         wgs->font_width*wgs->term->cols + wgs->extra_width,
                         wgs->font_height*wgs->term->rows + wgs->extra_height,
                         SWP_NOMOVE | SWP_NOZORDER);

            InvalidateRect(wgs->term_hwnd, NULL, true);
        }
        return;
    }

    /* We're allowed to or must change the font but do we want to ?  */

    if (wgs->font_width != (win_width-window_border*2)/wgs->term->cols ||
        wgs->font_height != (win_height-window_border*2)/wgs->term->rows) {

        deinit_fonts(wgs);
        init_fonts(wgs, (win_width-window_border*2)/wgs->term->cols,
                   (win_height-window_border*2)/wgs->term->rows);
        wgs->offset_width = (win_width-wgs->font_width*wgs->term->cols)/2;
        wgs->offset_height = (win_height-wgs->font_height*wgs->term->rows)/2;

        wgs->extra_width =
            wr.right - wr.left - cr.right + cr.left + wgs->offset_width*2;
        wgs->extra_height =
            wr.bottom - wr.top - cr.bottom + cr.top + wgs->offset_height*2;

        InvalidateRect(wgs->term_hwnd, NULL, true);
    }
}

static void set_input_locale(WinGuiSeat *wgs, HKL kl)
{
    char lbuf[20];

    GetLocaleInfo(LOWORD(kl), LOCALE_IDEFAULTANSICODEPAGE,
                  lbuf, sizeof(lbuf));

    wgs->kbd_codepage = atoi(lbuf);
}

static void click(WinGuiSeat *wgs, Mouse_Button b, int x, int y,
                  bool shift, bool ctrl, bool alt)
{
    int thistime = GetMessageTime();

    if (wgs->send_raw_mouse &&
        !(shift && conf_get_bool(wgs->conf, CONF_mouse_override))) {
        wgs->lastbtn = MBT_NOTHING;
        term_mouse(wgs->term, b, translate_button(wgs, b), MA_CLICK,
                   x, y, shift, ctrl, alt);
        return;
    }

    if (wgs->lastbtn == b && thistime - wgs->lasttime < wgs->dbltime) {
        wgs->lastact = (wgs->lastact == MA_CLICK ? MA_2CLK :
                   wgs->lastact == MA_2CLK ? MA_3CLK :
                   wgs->lastact == MA_3CLK ? MA_CLICK : MA_NOTHING);
    } else {
        wgs->lastbtn = b;
        wgs->lastact = MA_CLICK;
    }
    if (wgs->lastact != MA_NOTHING)
        term_mouse(wgs->term, b, translate_button(wgs, b), wgs->lastact,
                   x, y, shift, ctrl, alt);
    wgs->lasttime = thistime;
}

/*
 * Translate a raw mouse button designation (LEFT, MIDDLE, RIGHT)
 * into a cooked one (SELECT, EXTEND, PASTE).
 */
static Mouse_Button translate_button(WinGuiSeat *wgs, Mouse_Button button)
{
    if (button == MBT_LEFT)
        return MBT_SELECT;
    if (button == MBT_MIDDLE)
        return conf_get_int(wgs->conf, CONF_mouse_is_xterm) == MOUSE_XTERM ?
            MBT_PASTE : MBT_EXTEND;
    if (button == MBT_RIGHT)
        return conf_get_int(wgs->conf, CONF_mouse_is_xterm) == MOUSE_XTERM ?
            MBT_EXTEND : MBT_PASTE;
    return 0;                          /* shouldn't happen */
}

static void show_mouseptr(WinGuiSeat *wgs, bool show)
{
    /* NB that the counter in ShowCursor() is also frobbed by
     * update_mouse_pointer() */
    static bool cursor_visible = true;
    if (wgs) {
        if (!conf_get_bool(wgs->conf, CONF_hide_mouseptr))
            show = true; /* hiding mouse pointer disabled in Conf */
    } else {
        /*
         * You can pass wgs==NULL if you want to _show_ the pointer
         * rather than hiding it, because that's never disallowed.
         */
        assert(show);
    }
    if (cursor_visible && !show)
        ShowCursor(false);
    else if (!cursor_visible && show)
        ShowCursor(true);
    cursor_visible = show;
}

static bool is_alt_pressed(void)
{
    BYTE keystate[256];
    int r = GetKeyboardState(keystate);
    if (!r)
        return false;
    if (keystate[VK_MENU] & 0x80)
        return true;
    if (keystate[VK_RMENU] & 0x80)
        return true;
    return false;
}

static void exit_callback(void *vctx)
{
    WinGuiSeat *wgs = (WinGuiSeat *)vctx;
    int exitcode, close_on_exit;

    if (!wgs->session_closed &&
        (exitcode = backend_exitcode(wgs->backend)) >= 0) {
        close_on_exit = conf_get_int(main_prefs(), CONF_pref_close_on_exit);
        /* Abnormal exits will already have set session_closed and taken
         * appropriate action. */
        if (close_on_exit == FORCE_ON ||
            (close_on_exit == AUTO && exitcode != INT_MAX)) {
            /*
             * With the tabbed UI, quitting the message loop here would
             * take down every tab. Destroy only this session's terminal
             * window instead: its WM_DESTROY removes it from the tab
             * strip, and quits the program only if it was the last one.
             */
            DestroyWindow(wgs->term_hwnd);
        } else {
            queue_toplevel_callback(close_session, wgs);
            wgs->session_closed = true;
            /* exitcode == INT_MAX indicates that the connection was closed
             * by a fatal error, so an error box will be coming our way and
             * we should not generate this informational one. */
            if (exitcode != INT_MAX) {
                char *label = tab_caption_mb(wgs, CP_UTF8);
                const char *base =
                    i18n_or("Connection closed by remote host");
                char *text, *caption;

                if (*label) {
                    text = dupprintf("%s\n%s", label, base);
                    caption = dupprintf("%s - %s", appname, label);
                } else {
                    text = dupstr(base);
                    caption = dupstr(appname);
                }
                show_mouseptr(wgs, true);
                message_box_i18n(wgs->term_hwnd, text, caption,
                                 MB_OK | MB_ICONINFORMATION);
                sfree(caption);
                sfree(text);
                sfree(label);
            }
        }
    }
}

static void win_seat_notify_remote_exit(Seat *seat)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    queue_toplevel_callback(exit_callback, wgs);
}

static void conf_cache_data(WinGuiSeat *wgs)
{
    /* Cache some items from conf to speed lookups in very hot code */
    wgs->cursor_type = conf_get_int(wgs->conf, CONF_cursor_type);
    wgs->vtmode = conf_get_int(wgs->conf, CONF_vtmode);
}

static const int clips_system[] = { CLIP_SYSTEM };

static HDC make_hdc(WinGuiSeat *wgs)
{
    HDC hdc;

    if (!wgs->term_hwnd)
        return NULL;

    hdc = GetDC(wgs->term_hwnd);
    if (!hdc)
        return NULL;

    SelectPalette(hdc, wgs->pal, false);
    return hdc;
}

static void free_hdc(WinGuiSeat *wgs, HDC hdc)
{
    assert(wgs->term_hwnd);
    SelectPalette(hdc, GetStockObject(DEFAULT_PALETTE), false);
    ReleaseDC(wgs->term_hwnd, hdc);
}

static void wm_size_resize_term(WinGuiSeat *wgs, LPARAM lParam)
{
    int width = LOWORD(lParam);
    int height = HIWORD(lParam);
    int border_size = conf_get_int(wgs->conf, CONF_window_border);

    int w = (width - border_size*2) / wgs->font_width;
    int h = (height - border_size*2) / wgs->font_height;

    if (w < 1) w = 1;
    if (h < 1) h = 1;

    if (wgs->resizing) {
        /*
         * If we're in the middle of an interactive resize, we don't
         * call term_size. This means that, firstly, the user can drag
         * the size back and forth indecisively without wiping out any
         * actual terminal contents, and secondly, the Terminal
         * doesn't call back->size in turn for each increment of the
         * resizing drag, so we don't spam the server with huge
         * numbers of resize events.
         */
        wgs->need_backend_resize = true;
    } else {
        term_size(wgs->term, h, w,
                  conf_get_int(wgs->conf, CONF_savelines));
    }
    conf_set_int(wgs->conf, CONF_height, h);
    conf_set_int(wgs->conf, CONF_width, w);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT message,
                                WPARAM wParam, LPARAM lParam)
{
    HDC hdc;
    int resize_action;
    WinGuiSeat *wgs = (WinGuiSeat *)GetWindowLongPtr(hwnd, GWLP_USERDATA);

    if (message == WM_NCCREATE) {
        /*
         * The terminal is a child window created while the frame is alive,
         * so Windows dispatches creation-time messages (WM_MOVE, WM_SIZE,
         * WM_PAINT, ...) to this procedure before term_init has run and
         * while GWLP_USERDATA is not yet set. Stash the WinGuiSeat pointer
         * passed as the creation parameter, then let DefWindowProc apply
         * the default handling.
         */
        SetWindowLongPtr(hwnd, GWLP_USERDATA,
                         (LONG_PTR)((CREATESTRUCT *)lParam)->lpCreateParams);
        return DefWindowProc(hwnd, message, wParam, lParam);
    }
    if (!wgs || !wgs->term)
        /*
         * During window creation (before term_init) we must not run the
         * terminal-specific handlers, which dereference wgs->term. Route
         * these early messages to the system default so creation succeeds;
         * afterwards wgs->term is valid and normal handling applies.
         */
        return DefWindowProc(hwnd, message, wParam, lParam);

    /*
     * A pane drag (see pane_drag_check) owns the mouse until the button
     * is released: keep the messages that drive it away from the
     * terminal, so the drag neither selects text nor sends mouse events
     * to the session.
     */
    if (g_pane_drag_active && g_pane_drag_hwnd == hwnd) {
        if (message == WM_MOUSEMOVE) {
            pane_drag_update();
            return 0;
        }
        if (message == WM_LBUTTONUP) {
            pane_drag_end(true);
            if (GetCapture() == hwnd)
                ReleaseCapture();
            return 0;
        }
        if (message == WM_CAPTURECHANGED || message == WM_CANCELMODE) {
            pane_drag_end(false);
            return 0;
        }
        if (message == WM_KEYDOWN && wParam == VK_ESCAPE) {
            pane_drag_end(false);
            if (GetCapture() == hwnd)
                ReleaseCapture();
            return 0;
        }
    }

    switch (message) {
      case WM_CREATE:
        break;
      case WM_WINDOWPOSCHANGING: {
        /*
         * Tab child windows must always stay pinned where the frame
         * wants them: below the tab strip filling the frame's client
         * area, or in their own rectangle while a split screen is on
         * show. Ignore any (programmatic or system) attempt to move or
         * resize them independently of the frame, so they can never
         * drift away from the layout the frame is displaying.
         */
        WINDOWPOS *wp = (WINDOWPOS *)lParam;
        if (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_CHILD) {
            RECT target;

            /* Leave the child as it is while the frame cannot hold it
             * (minimised, or shrunk below the tab strip). */
            if (frame_term_target(wgs, &target)) {
                wp->x = target.left;
                wp->y = target.top;
                wp->cx = target.right - target.left;
                wp->cy = target.bottom - target.top;
                wp->flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
            }
        }
        break;
      }
      case WM_CLOSE: {
        char *title, *msg, *additional = NULL;
        show_mouseptr(wgs, true);
        title = dupprintf(i18n_or("%s Exit Confirmation"), appname);
        if (wgs->backend && wgs->backend->vt->close_warn_text) {
            additional = wgs->backend->vt->close_warn_text(wgs->backend);
        }
        msg = dupprintf(i18n_or("Are you sure you want to close this "
                                "session?%s%s"),
                        additional ? "\n" : "",
                        additional ? additional : "");
        if (wgs->session_closed ||
            !conf_get_bool(main_prefs(), CONF_pref_warn_on_close) ||
            message_box_i18n(hwnd, msg, title,
                             MB_ICONWARNING | MB_OKCANCEL | MB_DEFBUTTON1)
            == IDOK)
            DestroyWindow(hwnd);
        sfree(title);
        sfree(msg);
        sfree(additional);
        return 0;
      }
      case WM_DESTROY:

        show_mouseptr(wgs, true);
        if (g_pane_drag_active && g_pane_drag_hwnd == wgs->term_hwnd)
            pane_drag_end(false);
        {
            int idx = tab_find(wgs);
            if (idx >= 0) {
                for (int i = idx; i < tab_count - 1; i++)
                    tab_list[i] = tab_list[i + 1];
                tab_count--;
                /*
                 * If this session occupied a pane, take that pane out of
                 * the split layout before the surviving tabs are laid
                 * out again: its neighbour takes the space over, and a
                 * split left with nothing but one pane stops being a
                 * split at all.
                 */
                split_remove(wgs);
                /*
                 * Any tab that was reusing this session's connection
                 * has lost it along with the session: the listening
                 * socket it was attached to goes away with the
                 * upstream. It is not a child session of anything any
                 * more, so stop captioning it as one (a reconnect dials
                 * a connection of its own).
                 */
                for (int i = 0; i < tab_count; i++) {
                    if (tab_list[i]->share_parent == wgs) {
                        tab_list[i]->share_parent = NULL;
                        tab_list[i]->dup_index = 0;
                    }
                }
                /*
                 * Removing a tab renumbers the ones after it, so a drag
                 * in progress no longer knows which tab it is dragging.
                 * Abandon it rather than drop some other tab somewhere
                 * unintended. (The release of the capture also clears
                 * the drag state, but do that explicitly too.)
                 */
                if (g_tab_dragging && idx <= g_tab_drag_idx) {
                    g_tab_dragging = false;
                    g_tab_drag_moved = false;
                    g_tab_drag_idx = -1;
                    if (GetCapture() == tab_frame_hwnd)
                        ReleaseCapture();
                }
                if (tab_count > 0) {
                    if (idx == tab_active)
                        tab_active = (idx > 0) ? idx - 1 : 0;
                    else if (idx < tab_active)
                        tab_active--;
                    /* While closing the whole window we are destroying
                     * every child in turn; re-activating another tab here
                     * would poke windows that are about to be destroyed,
                     * so skip it and just clean up. */
                    if (!g_closing_all)
                        tab_activate(tab_active);
                } else {
                    /*
                     * The last tab has gone. Leave the frame - and with
                     * it the program - running: its now empty tab strip
                     * still offers the "+" button (and the frame's
                     * menus) for opening another session. Quitting is
                     * left to closing the frame itself.
                     */
                    tab_active = -1;
                    split_clear_all();
                    if (!g_closing_all) {
                        frame_reset_title();
                        tab_relayout();
                    }
                }

                /*
                 * Keep the cached strip layout in step with the tab list.
                 * tab_activate above refreshes it in full; this covers
                 * the case where there is nothing left to activate (or
                 * where we are tearing everything down), so that a stray
                 * WM_PAINT can never walk a tab list that no longer
                 * describes a live session.
                 */
                if (g_tabcount > tab_count) {
                    g_tabcount = (tab_count < MAX_TABS) ? tab_count : MAX_TABS;
                    if (g_tabcount == 0) {
                        g_plusrect.left = g_plusrect.top = 0;
                        g_plusrect.right = g_plusrect.bottom = 0;
                    }
                }
            }
            if (g_tunnel_wgs == wgs) {
                g_tunnel_wgs = NULL;
                g_tunnel_contents_valid = false;
            }
            wgs_cleanup(wgs);
        }
        return 0;
      case WM_INITMENUPOPUP:
        if ((HMENU)wParam == wgs->savedsess_menu) {
            /* About to pop up Saved Sessions sub-menu.
             * Refresh the session list. */
            get_sesslist(&sesslist, false); /* free */
            get_sesslist(&sesslist, true);
            update_savedsess_menu(wgs);
            return 0;
        }
        break;
      case WM_COMMAND:
      case WM_SYSCOMMAND:
        switch (wParam & ~0xF) {       /* low 4 bits reserved to Windows */
          case SC_VSCROLL:
          case SC_HSCROLL:
            if (message == WM_SYSCOMMAND) {
                /* As per the long comment in WM_VSCROLL handler: give
                 * this message the default handling, which starts a
                 * subsidiary message loop, but set a flag so that
                 * when we're re-entered from that loop, scroll events
                 * within an interactive scrollbar-drag can be handled
                 * differently. */
                wgs->in_scrollbar_loop = true;
                LRESULT result = sw_DefWindowProc(
                    hwnd, message, wParam, lParam);
                wgs->in_scrollbar_loop = false;
                return result;
            }
            break;
          case IDM_SHOWLOG:
            /*
             * Own the event log window by the frame, not by this tab's
             * terminal: the log covers every session, and closing the
             * tab it was opened from would otherwise destroy it (and
             * leave us holding a stale window handle).
             */
            showeventlog(tab_frame_hwnd ? tab_frame_hwnd : hwnd);
            break;
          case IDM_NEWSESS:
            open_new_session_dialog();
            break;
          case IDM_DUPSESS:
            if (wgs->conf) {
                Conf *c = conf_copy(wgs->conf);
                /*
                 * A duplicate always dials its own connection; reusing
                 * the original's connection is what Duplicate channel
                 * is for. Only that action sets the in-memory-only
                 * CONF_ssh_share_pipe, so the duplicate must drop any
                 * value it inherits from a source tab that was itself
                 * started that way.
                 */
                conf_set_str(c, CONF_ssh_share_pipe, "");
                /* A duplicate is the same session as its original, so
                 * its tab is captioned the same way. */
                new_session(c, wgs->tab_name, wgs->sessname);
            }
            break;
          case IDM_SAVEDSESS: {
            unsigned int sessno = ((lParam - IDM_SAVED_MIN)
                                   / MENU_SAVED_STEP) + 1;
            if (sessno < (unsigned)sesslist.nsessions) {
                Conf *c = conf_new();
                if (load_settings(sesslist.sessions[sessno], c)) {
                    wchar_t *tab_name = tab_name_from_session(
                        sesslist.sessions[sessno]);
                    prepare_session(c);
                    new_session(c, tab_name, sesslist.sessions[sessno]);
                    sfree(tab_name);
                }
                else
                    conf_free(c);
            }
            break;
          }
          case IDM_RESTART:
          case IDM_RECONNECT:   /* sent to the active tab by the frame */
            if (!wgs->backend) {
                /*
                 * The connection is gone, so if this tab had been
                 * reusing an upstream's connection, the reconnect below
                 * dials a connection of its own: stop presenting it as
                 * a child session of the original one.
                 */
                tab_drop_shared_identity(wgs);
                lp_eventlog(&wgs->logpolicy, "----- Session restarted -----");
                term_pwron(wgs->term, false);
            
    start_backend(wgs);
            }

            break;
          case IDM_RECONF: {
            Conf *prev_conf;
            int init_lvl = 1;
            bool reconfig_result;

            if (wgs->reconfiguring)
                break;
            else
                wgs->reconfiguring = true;

            term_pre_reconfig(wgs->term, wgs->conf);
            prev_conf = conf_copy(wgs->conf);

            reconfig_result = do_reconfig(
                hwnd, wgs->conf,
                wgs->backend ? backend_cfg_info(wgs->backend) : 0);
            wgs->reconfiguring = false;
            if (!reconfig_result) {
                conf_free(prev_conf);
                break;
            }

            conf_cache_data(wgs);

            resize_action = conf_get_int(wgs->conf, CONF_resize_action);
            {
                /* Disable full-screen if resizing forbidden */
                int i;
                for (i = 0; i < lenof(wgs->popup_menus); i++)
                    EnableMenuItem(wgs->popup_menus[i].menu, IDM_FULLSCREEN,
                                   MF_BYCOMMAND |
                                   (resize_action == RESIZE_DISABLED
                                    ? MF_GRAYED : MF_ENABLED));
                /*
                 * Gracefully leave full screen if the user has just
                 * forbidden resizing: full screen means the frame has
                 * been stretched over the monitor.
                 */
                if (resize_action == RESIZE_DISABLED && is_full_screen(wgs))
                    flip_full_screen(wgs);
            }

            /* Pass new config data to the logging module */
            log_reconfig(wgs->logctx, wgs->conf);

            sfree(wgs->logpal);
            /*
             * Flush the line discipline's edit buffer in the
             * case where local editing has just been disabled.
             */
            if (wgs->ldisc) {
                ldisc_configure(wgs->ldisc, wgs->conf);
                ldisc_echoedit_update(wgs->ldisc);
            }

            if (conf_get_bool(wgs->conf, CONF_system_colour) !=
                conf_get_bool(prev_conf, CONF_system_colour))
                term_notify_palette_changed(wgs->term);

            /* Pass new config data to the terminal */
            term_reconfig(wgs->term, wgs->conf);
            setup_clipboards(wgs->term, wgs->conf);

            /* Reinitialise the colour palette, in case the terminal
             * just read new settings out of Conf */
            if (wgs->pal)
                DeleteObject(wgs->pal);
            wgs->logpal = NULL;
            wgs->pal = NULL;
            init_palette(wgs);

            /* Pass new config data to the back end */
            if (wgs->backend)
                backend_reconfig(wgs->backend, wgs->conf);

            /* The tunnel panel lists the session's configured tunnels. */
            if (g_tunnel_visible)
                tunnel_panel_reload();

            /*
             * Apply may have rewritten this session's quick input items;
             * re-read them into the bottom panel.
             */
            quick_session_row_reload();

            /* Screen size changed ? */
            if (conf_get_int(wgs->conf, CONF_height) !=
                conf_get_int(prev_conf, CONF_height) ||
                conf_get_int(wgs->conf, CONF_width) !=
                conf_get_int(prev_conf, CONF_width) ||
                conf_get_int(wgs->conf, CONF_savelines) !=
                conf_get_int(prev_conf, CONF_savelines) ||
                resize_action == RESIZE_FONT ||
                (resize_action == RESIZE_EITHER && IsZoomed(hwnd)) ||
                resize_action == RESIZE_DISABLED)
                term_size(wgs->term, conf_get_int(wgs->conf, CONF_height),
                          conf_get_int(wgs->conf, CONF_width),
                          conf_get_int(wgs->conf, CONF_savelines));

            /* Enable or disable the scroll bar, etc */
            {
                LONG nflg, flag = GetWindowLongPtr(hwnd, GWL_STYLE);
                LONG nexflag, exflag =
                    GetWindowLongPtr(hwnd, GWL_EXSTYLE);

                nexflag = exflag;
                if (conf_get_bool(wgs->conf, CONF_sunken_edge))
                    nexflag |= WS_EX_CLIENTEDGE;
                else
                    nexflag &= ~(WS_EX_CLIENTEDGE);

                nflg = flag;
                if (conf_get_bool(wgs->conf, is_full_screen(wgs) ?
                                  CONF_scrollbar_in_fullscreen :
                                  CONF_scrollbar))
                    nflg |= WS_VSCROLL;
                else
                    nflg &= ~WS_VSCROLL;

                if (!(nflg & WS_CHILD)) {
                    if (resize_action == RESIZE_DISABLED ||
                        is_full_screen(wgs))
                        nflg &= ~WS_THICKFRAME;
                    else
                        nflg |= WS_THICKFRAME;

                    if (resize_action == RESIZE_DISABLED)
                        nflg &= ~WS_MAXIMIZEBOX;
                    else
                        nflg |= WS_MAXIMIZEBOX;
                }

                if (nflg != flag || nexflag != exflag) {
                    if (nflg != flag)
                        SetWindowLongPtr(hwnd, GWL_STYLE, nflg);
                    if (nexflag != exflag)
                        SetWindowLongPtr(hwnd, GWL_EXSTYLE, nexflag);

                    SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                                 SWP_NOACTIVATE | SWP_NOCOPYBITS |
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                                 SWP_FRAMECHANGED);

                    init_lvl = 2;
                }
            }

            /* Oops */
            if (resize_action == RESIZE_DISABLED && IsZoomed(hwnd)) {
                force_normal(hwnd);
                init_lvl = 2;
            }

            {
                FontSpec *font = conf_get_fontspec(wgs->conf, CONF_font);
                FontSpec *prev_font = conf_get_fontspec(prev_conf,
                                                        CONF_font);

                /*
                 * Only a change that really affects the fonts may force
                 * them to be reloaded. These tests used to be inverted
                 * for the font name and the line codepage (comparing for
                 * equality rather than difference), so every single
                 * Apply - even one that changed nothing at all - threw
                 * the fonts away and rebuilt them, and re-fitted the
                 * window to the character grid as a side effect.
                 */
                if (strcmp(font->name, prev_font->name) ||
                    strcmp(conf_get_str(wgs->conf, CONF_line_codepage),
                           conf_get_str(prev_conf, CONF_line_codepage)) ||
                    font->isbold != prev_font->isbold ||
                    font->height != prev_font->height ||
                    font->charset != prev_font->charset ||
                    conf_get_int(wgs->conf, CONF_font_quality) !=
                    conf_get_int(prev_conf, CONF_font_quality) ||
                    conf_get_int(wgs->conf, CONF_vtmode) !=
                    conf_get_int(prev_conf, CONF_vtmode) ||
                    conf_get_int(wgs->conf, CONF_bold_style) !=
                    conf_get_int(prev_conf, CONF_bold_style) ||
                    conf_get_int(wgs->conf, CONF_window_border) !=
                    conf_get_int(prev_conf, CONF_window_border) ||
                    resize_action == RESIZE_DISABLED ||
                    resize_action == RESIZE_EITHER ||
                    resize_action != conf_get_int(prev_conf,
                                                  CONF_resize_action))
                    init_lvl = 2;

                /*
                 * A font change made in the settings box is an explicit
                 * instruction about how big the text should be, so drop
                 * any Ctrl+= / Ctrl+- zoom and use the new size as it
                 * was entered.
                 */
                if (strcmp(font->name, prev_font->name) ||
                    font->isbold != prev_font->isbold ||
                    font->height != prev_font->height ||
                    font->charset != prev_font->charset ||
                    conf_get_int(wgs->conf, CONF_font_quality) !=
                    conf_get_int(prev_conf, CONF_font_quality))
                    wgs->font_zoom = FONT_ZOOM_NORMAL;
    wgs->batch_input_target = true;
            }

            /*
             * Nothing that affects the layout changed, so leave the
             * window exactly as it is: an Apply that changed nothing
             * must be a no-op on screen, not a re-fit of the terminal.
             */
            if (init_lvl > 1) {
                reset_window(wgs, init_lvl);

                /*
                 * The terminal window is a child of the tab frame, which
                 * owns the geometry of every session, so the resize
                 * above (to the exact character grid, as reset_window
                 * always does) must be undone by handing the window back
                 * to the frame: that restores the terminal to the full
                 * frame area. Without this the session's panel would
                 * come out slightly smaller than the frame every time
                 * settings were applied.
                 */
                tab_relayout();

                /*
                 * Re-fit the terminal to its (possibly new) font here
                 * rather than relying on the WM_SIZE that the resize
                 * above may or may not generate: if the frame hands the
                 * window back at the size it already had, no WM_SIZE
                 * arrives at all and the grid would keep the old font's
                 * dimensions, leaving the bottom rows (and the cursor
                 * line) outside the window after a font change.
                 */
                font_caret_rebuild(wgs);
                refit_terminal_to_font(wgs);
            }

            InvalidateRect(hwnd, NULL, true);

            conf_free(prev_conf);
            break;
          }
          case IDM_COPYALL:
            term_copyall(wgs->term, clips_system, lenof(clips_system));
            break;
          case IDM_SELALL:
            term_selectall(wgs->term);
            break;
          case IDM_COPY:
            term_request_copy(wgs->term, clips_system, lenof(clips_system));
            break;
          case IDM_PASTE:
            term_request_paste(wgs->term, CLIP_SYSTEM);
            break;
          case IDM_CLRSB:
            term_clrsb(wgs->term);
            break;
          case IDM_RESET:
            term_pwron(wgs->term, true);
            if (wgs->ldisc)
                ldisc_echoedit_update(wgs->ldisc);
            break;
          case IDM_ABOUT:
            showabout(hwnd);
            break;
          case IDM_HELP:
            launch_help(hwnd, NULL);
            break;
          case SC_MOUSEMENU:
            /*
             * We get this if the System menu has been activated
             * using the mouse.
             */
            show_mouseptr(wgs, true);
            break;
          case SC_KEYMENU:
            /*
             * We get this if the System menu has been activated
             * using the keyboard. This might happen from within
             * TranslateKey, in which case it really wants to be
             * followed by a `space' character to actually _bring
             * the menu up_ rather than just sitting there in
             * `ready to appear' state.
             */
            show_mouseptr(wgs, true);    /* make sure pointer is visible */
            if (lParam == 0)
                PostMessage(hwnd, WM_CHAR, ' ', 0);
            break;
          case IDM_FULLSCREEN:
            flip_full_screen(wgs);
            break;
          default:
            if (wParam >= IDM_SAVED_MIN && wParam < IDM_SAVED_MAX) {
                SendMessage(hwnd, WM_SYSCOMMAND, IDM_SAVEDSESS, wParam);
            }
            if (wParam >= IDM_SPECIAL_MIN && wParam <= IDM_SPECIAL_MAX) {
                int i = (wParam - IDM_SPECIAL_MIN) / 0x10;
                /*
                 * Ensure we haven't been sent a bogus SYSCOMMAND
                 * which would cause us to reference invalid memory
                 * and crash. Perhaps I'm just too paranoid here.
                 */
                if (i >= wgs->n_specials)
                    break;
                if (wgs->backend)
                    backend_special(wgs->backend, wgs->specials[i].code,
                                    wgs->specials[i].arg);
            }
        }
        break;

#define X_POS(l) ((int)(short)LOWORD(l))
#define Y_POS(l) ((int)(short)HIWORD(l))

#define TO_CHR_X(x) ((((x)<0 ? (x)-wgs->font_width+1 :                  \
                       (x))-wgs->offset_width) / wgs->font_width)
#define TO_CHR_Y(y) ((((y)<0 ? (y)-wgs->font_height+1 :                 \
                       (y))-wgs->offset_height) / wgs->font_height)
      case WM_LBUTTONDOWN:
      case WM_MBUTTONDOWN:
      case WM_RBUTTONDOWN:
      case WM_LBUTTONUP:
      case WM_MBUTTONUP:
      case WM_RBUTTONUP:
        /*
         * Clicking in a pane of a split screen makes that pane's session
         * the active one, so the tab strip and the highlighted pane
         * border follow the pane the user is working in. (The same
         * happens when a pane is given the keyboard focus; doing it here
         * as well covers clicks in a pane that already had it.)
         *
         * A left click must also carry the keyboard into the pane: the
         * batch input box, or the frame itself, may be the window that
         * holds it, and then the text the user types next would go
         * there instead of to the pane just clicked.
         */
        if (message == WM_LBUTTONDOWN) {
            g_batch_edit_was_focused = false;
            SetFocus(hwnd);
        }
        if (message == WM_LBUTTONDOWN || message == WM_MBUTTONDOWN ||
            message == WM_RBUTTONDOWN)
            frame_pane_focused(wgs);
        if (message == WM_RBUTTONDOWN &&
            ((wParam & MK_CONTROL) ||
             (conf_get_int(wgs->conf, CONF_mouse_is_xterm) == MOUSE_WINDOWS))) {
            POINT cursorpos;

            /* Just in case this happened in mid-select */
            term_cancel_selection_drag(wgs->term);

            show_mouseptr(wgs, true);    /* make sure pointer is visible */
            GetCursorPos(&cursorpos);
            frame_track_popup_menu(wgs->popup_menus[CTXMENU].menu,
                                   TPM_LEFTALIGN | TPM_TOPALIGN |
                                   TPM_RIGHTBUTTON,
                                   cursorpos.x, cursorpos.y, hwnd);
            break;
        }
        {
            int button;
            bool press;

            switch (message) {
              case WM_LBUTTONDOWN:
                button = MBT_LEFT;
                wParam |= MK_LBUTTON;
                press = true;
                break;
              case WM_MBUTTONDOWN:
                button = MBT_MIDDLE;
                wParam |= MK_MBUTTON;
                press = true;
                break;
              case WM_RBUTTONDOWN:
                button = MBT_RIGHT;
                wParam |= MK_RBUTTON;
                press = true;
                break;
              case WM_LBUTTONUP:
                button = MBT_LEFT;
                wParam &= ~MK_LBUTTON;
                press = false;
                break;
              case WM_MBUTTONUP:
                button = MBT_MIDDLE;
                wParam &= ~MK_MBUTTON;
                press = false;
                break;
              case WM_RBUTTONUP:
                button = MBT_RIGHT;
                wParam &= ~MK_RBUTTON;
                press = false;
                break;
              default: /* shouldn't happen */
                button = 0;
                press = false;
            }
            show_mouseptr(wgs, true);
            /*
             * Special case: in full-screen mode, if the left
             * button is clicked in the very top left corner of the
             * window, we put up the System menu instead of doing
             * selection.
             */
            {
                bool mouse_on_hotspot = false;
                POINT pt;

                GetCursorPos(&pt);
#ifndef NO_MULTIMON
                if (p_GetMonitorInfoA && p_MonitorFromPoint) {
                    HMONITOR mon;
                    MONITORINFO mi;

                    mon = p_MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);

                    if (mon != NULL) {
                        mi.cbSize = sizeof(MONITORINFO);
                        p_GetMonitorInfoA(mon, &mi);

                        if (mi.rcMonitor.left == pt.x &&
                            mi.rcMonitor.top == pt.y) {
                            mouse_on_hotspot = true;
                        }
                    }
                } else
#endif
                if (pt.x == 0 && pt.y == 0) {
                    mouse_on_hotspot = true;
                }
                if (is_full_screen(wgs) && press &&
                    button == MBT_LEFT && mouse_on_hotspot) {
                    /* In full screen the frame has no title bar, so the
                     * top left corner of the monitor pops up the
                     * frame's system menu. */
                    SendMessage(tab_frame_hwnd, WM_SYSCOMMAND, SC_MOUSEMENU,
                                MAKELPARAM(pt.x, pt.y));
                    return 0;
                }
            }

            if (press) {
                click(wgs, button,
                      TO_CHR_X(X_POS(lParam)), TO_CHR_Y(Y_POS(lParam)),
                      wParam & MK_SHIFT, wParam & MK_CONTROL,
                      is_alt_pressed());
                SetCapture(hwnd);
            } else {
                term_mouse(wgs->term, button, translate_button(wgs, button),
                           MA_RELEASE, TO_CHR_X(X_POS(lParam)),
                           TO_CHR_Y(Y_POS(lParam)), wParam & MK_SHIFT,
                           wParam & MK_CONTROL, is_alt_pressed());
                if (!(wParam & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON)))
                    ReleaseCapture();
            }
        }
        return 0;
      case WM_MOUSEMOVE:
        /*
         * Windows seems to like to occasionally send MOUSEMOVE
         * events even if the mouse hasn't moved. Don't unhide
         * the mouse pointer in this case.
         */
        if (wgs->last_mousemove != WM_MOUSEMOVE ||
            wParam != wgs->last_wm_mousemove_wParam ||
            lParam != wgs->last_wm_mousemove_lParam) {
            show_mouseptr(wgs, true);
            wgs->last_mousemove = WM_MOUSEMOVE;
            wgs->last_wm_mousemove_wParam = wParam;
            wgs->last_wm_mousemove_lParam = lParam;
        }
        /*
         * Add the mouse position and message time to the random
         * number noise.
         */
        noise_ultralight(NOISE_SOURCE_MOUSEPOS, lParam);

        /*
         * A left-button drag that has left the pane it started in and
         * entered another pane of a split screen is a pane move, not a
         * text selection: hand it to the pane drag (which will swap the
         * two panes if the button is released there) instead of feeding
         * it to the terminal.
         */
        if ((wParam & MK_LBUTTON) && GetCapture() == hwnd &&
            split_view_active() && pane_drag_check(wgs))
            return 0;

        if (wParam & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON) &&
            GetCapture() == hwnd) {
            Mouse_Button b;
            if (wParam & MK_LBUTTON)
                b = MBT_LEFT;
            else if (wParam & MK_MBUTTON)
                b = MBT_MIDDLE;
            else
                b = MBT_RIGHT;
            term_mouse(wgs->term, b, translate_button(wgs, b), MA_DRAG,
                       TO_CHR_X(X_POS(lParam)),
                       TO_CHR_Y(Y_POS(lParam)), wParam & MK_SHIFT,
                       wParam & MK_CONTROL, is_alt_pressed());
        } else {
            term_mouse(wgs->term, MBT_NOTHING, MBT_NOTHING, MA_MOVE,
                       TO_CHR_X(X_POS(lParam)),
                       TO_CHR_Y(Y_POS(lParam)), false,
                       false, false);
        }
        return 0;
      case WM_NCMOUSEMOVE:
        if (wgs->last_mousemove != WM_NCMOUSEMOVE ||
            wParam != wgs->last_wm_ncmousemove_wParam ||
            lParam != wgs->last_wm_ncmousemove_lParam) {
            show_mouseptr(wgs, true);
            wgs->last_mousemove = WM_NCMOUSEMOVE;
            wgs->last_wm_ncmousemove_wParam = wParam;
            wgs->last_wm_ncmousemove_lParam = lParam;
        }
        noise_ultralight(NOISE_SOURCE_MOUSEPOS, lParam);
        break;
      case WM_IGNORE_CLIP:
        wgs->ignore_clip = wParam; /* don't panic on DESTROYCLIPBOARD */
        break;
      case WM_DESTROYCLIPBOARD:
        if (!wgs->ignore_clip)
            term_lost_clipboard_ownership(wgs->term, CLIP_SYSTEM);
        wgs->ignore_clip = false;
        return 0;
      case WM_PAINT: {
        PAINTSTRUCT p;

        HideCaret(hwnd);
        hdc = BeginPaint(hwnd, &p);
        if (wgs->pal) {
            SelectPalette(hdc, wgs->pal, true);
            RealizePalette(hdc);
        }

        /*
         * We have to be careful about term_paint(). It will
         * set a bunch of character cells to INVALID and then
         * call do_paint(), which will redraw those cells and
         * _then mark them as done_. This may not be accurate:
         * when painting in WM_PAINT context we are restricted
         * to the rectangle which has just been exposed - so if
         * that only covers _part_ of a character cell and the
         * rest of it was already visible, that remainder will
         * not be redrawn at all. Accordingly, we must not
         * paint any character cell in a WM_PAINT context which
         * already has a pending update due to terminal output.
         * The simplest solution to this - and many, many
         * thanks to Hung-Te Lin for working all this out - is
         * not to do any actual painting at _all_ if there's a
         * pending terminal update: just mark the relevant
         * character cells as INVALID and wait for the
         * scheduled full update to sort it out.
         *
         * I have a suspicion this isn't the _right_ solution.
         * An alternative approach would be to have terminal.c
         * separately track what _should_ be on the terminal
         * screen and what _is_ on the terminal screen, and
         * have two completely different types of redraw (one
         * for full updates, which syncs the former with the
         * terminal itself, and one for WM_PAINT which syncs
         * the latter with the former); yet another possibility
         * would be to have the Windows front end do what the
         * GTK one already does, and maintain a bitmap of the
         * current terminal appearance so that WM_PAINT becomes
         * completely trivial. However, this should do for now.
         */
        assert(!wgs->wintw_hdc);
        wgs->wintw_hdc = hdc;
        term_paint(wgs->term,
                   (p.rcPaint.left-wgs->offset_width)/wgs->font_width,
                   (p.rcPaint.top-wgs->offset_height)/wgs->font_height,
                   (p.rcPaint.right-wgs->offset_width-1)/wgs->font_width,
                   (p.rcPaint.bottom-wgs->offset_height-1)/wgs->font_height,
                   !wgs->term->window_update_pending);
        wgs->wintw_hdc = NULL;

        if (p.fErase ||
            p.rcPaint.left  < wgs->offset_width  ||
            p.rcPaint.top   < wgs->offset_height ||
            p.rcPaint.right >= (wgs->offset_width +
                                wgs->font_width*wgs->term->cols) ||
            p.rcPaint.bottom>= (wgs->offset_height +
                                wgs->font_height*wgs->term->rows)) {
            HBRUSH fillcolour, oldbrush;
            HPEN   edge, oldpen;
            fillcolour = CreateSolidBrush (
                wgs->colours[ATTR_DEFBG>>ATTR_BGSHIFT]);
            oldbrush = SelectObject(hdc, fillcolour);
            edge = CreatePen(PS_SOLID, 0,
                             wgs->colours[ATTR_DEFBG>>ATTR_BGSHIFT]);
            oldpen = SelectObject(hdc, edge);

            /*
             * Jordan Russell reports that this apparently
             * ineffectual IntersectClipRect() call masks a
             * Windows NT/2K bug causing strange display
             * problems when the PuTTY window is taller than
             * the primary monitor. It seems harmless enough...
             */
            IntersectClipRect(hdc,
                              p.rcPaint.left, p.rcPaint.top,
                              p.rcPaint.right, p.rcPaint.bottom);

            ExcludeClipRect(
                hdc, wgs->offset_width, wgs->offset_height,
                wgs->offset_width+wgs->font_width*wgs->term->cols,
                wgs->offset_height+wgs->font_height*wgs->term->rows);

            Rectangle(hdc, p.rcPaint.left, p.rcPaint.top,
                      p.rcPaint.right, p.rcPaint.bottom);

            /* SelectClipRgn(hdc, NULL); */

            SelectObject(hdc, oldbrush);
            DeleteObject(fillcolour);
            SelectObject(hdc, oldpen);
            DeleteObject(edge);
        }
        SelectObject(hdc, GetStockObject(SYSTEM_FONT));
        SelectObject(hdc, GetStockObject(WHITE_PEN));
        EndPaint(hwnd, &p);
        ShowCaret(hwnd);
        return 0;
      }
      case WM_NETEVENT:
      case WM_DONE_WITH_SOCKET:
        winselgui_response(message, wParam, lParam);
        return 0;
      case WM_SETFOCUS:
        /* Remember that typing was going to this session (see
         * g_last_input_hwnd). */
        g_last_input_hwnd = hwnd;
        term_set_focus(wgs->term, true);
        CreateCaret(hwnd, wgs->caretbm, wgs->font_width, wgs->font_height);
        ShowCaret(hwnd);
        flash_window(wgs, 0);               /* stop */
        wgs->compose_state = 0;
        term_update(wgs->term);
        /* Using a pane of a split screen makes that pane's session the
         * active one, so the tab strip and the frame's caption follow
         * the pane the user is typing into. */
        frame_pane_focused(wgs);
        break;
      case WM_KILLFOCUS:
        show_mouseptr(wgs, true);
        term_set_focus(wgs->term, false);
        DestroyCaret();
        wgs->caret_x = wgs->caret_y = -1; /* ensure caret replaced next time */
        term_update(wgs->term);
        break;
      case WM_ENTERSIZEMOVE:
        EnableSizeTip(true);
        wgs->resizing = true;
        wgs->need_backend_resize = false;
        break;
      case WM_EXITSIZEMOVE:
        EnableSizeTip(false);
        wgs->resizing = false;
        if (wgs->need_backend_resize) {
            term_size(wgs->term, conf_get_int(wgs->conf, CONF_height),
                      conf_get_int(wgs->conf, CONF_width),
                      conf_get_int(wgs->conf, CONF_savelines));
            InvalidateRect(hwnd, NULL, true);
        }
        recompute_window_offset(wgs);
        break;
      case WM_SIZING:
        /*
         * This does two jobs:
         * 1) Keep the sizetip uptodate
         * 2) Make sure the window size is _stepped_ in units of the font size.
         */
        resize_action = conf_get_int(wgs->conf, CONF_resize_action);
        if (resize_action == RESIZE_TERM ||
            (resize_action == RESIZE_EITHER && !is_alt_pressed())) {
            int width, height, w, h, ew, eh;
            LPRECT r = (LPRECT) lParam;

            if (!wgs->need_backend_resize && resize_action == RESIZE_EITHER &&
                (conf_get_int(wgs->conf, CONF_height) != wgs->term->rows ||
                 conf_get_int(wgs->conf, CONF_width) != wgs->term->cols)) {
                /*
                 * Great! It seems that both the terminal size and the
                 * font size have been changed and the user is now dragging.
                 *
                 * It will now be difficult to get back to the configured
                 * font size!
                 *
                 * This would be easier but it seems to be too confusing.
                 */
                conf_set_int(wgs->conf, CONF_height, wgs->term->rows);
                conf_set_int(wgs->conf, CONF_width, wgs->term->cols);

                InvalidateRect(hwnd, NULL, true);
                wgs->need_backend_resize = true;
            }

            width = r->right - r->left - wgs->extra_width;
            height = r->bottom - r->top - wgs->extra_height;
            w = (width + wgs->font_width / 2) / wgs->font_width;
            if (w < 1)
                w = 1;
            h = (height + wgs->font_height / 2) / wgs->font_height;
            if (h < 1)
                h = 1;
            UpdateSizeTip(hwnd, w, h);
            ew = width - w * wgs->font_width;
            eh = height - h * wgs->font_height;
            if (ew != 0) {
                if (wParam == WMSZ_LEFT ||
                    wParam == WMSZ_BOTTOMLEFT || wParam == WMSZ_TOPLEFT)
                    r->left += ew;
                else
                    r->right -= ew;
            }
            if (eh != 0) {
                if (wParam == WMSZ_TOP ||
                    wParam == WMSZ_TOPRIGHT || wParam == WMSZ_TOPLEFT)
                    r->top += eh;
                else
                    r->bottom -= eh;
            }
            if (ew || eh)
                return 1;
            else
                return 0;
        } else {
            int width, height, w, h, rv = 0;
            int window_border = conf_get_int(wgs->conf, CONF_window_border);
            int ex_width = wgs->extra_width +
                (window_border - wgs->offset_width) * 2;
            int ex_height = wgs->extra_height +
                (window_border - wgs->offset_height) * 2;
            LPRECT r = (LPRECT) lParam;

            width = r->right - r->left - ex_width;
            height = r->bottom - r->top - ex_height;

            w = (width + wgs->term->cols/2)/wgs->term->cols;
            h = (height + wgs->term->rows/2)/wgs->term->rows;
            if ( r->right != r->left + w*wgs->term->cols + ex_width)
                rv = 1;

            if (wParam == WMSZ_LEFT ||
                wParam == WMSZ_BOTTOMLEFT || wParam == WMSZ_TOPLEFT)
                r->left = r->right - w*wgs->term->cols - ex_width;
            else
                r->right = r->left + w*wgs->term->cols + ex_width;

            if (r->bottom != r->top + h*wgs->term->rows + ex_height)
                rv = 1;

            if (wParam == WMSZ_TOP ||
                wParam == WMSZ_TOPRIGHT || wParam == WMSZ_TOPLEFT)
                r->top = r->bottom - h*wgs->term->rows - ex_height;
            else
                r->bottom = r->top + h*wgs->term->rows + ex_height;

            return rv;
        }
        /* break;  (never reached) */
      case WM_MOVE:
        term_notify_window_pos(wgs->term, LOWORD(lParam), HIWORD(lParam));
        sys_cursor_update(wgs);
        break;
      case WM_SIZE:
        if (!wgs || !wgs->term)
            return DefWindowProc(hwnd, message, wParam, lParam);
        resize_action = conf_get_int(wgs->conf, CONF_resize_action);
        term_notify_minimised(wgs->term, wParam == SIZE_MINIMIZED);
        /*
         * The terminal is a child filling the frame's client area, so a
         * zero-sized client area means the frame is minimised (or has
         * been shrunk below the tab strip), not that the terminal
         * should become a single column wide. Fitting it to a
         * degenerate size would re-wrap the whole screenful of text
         * into one character per line, and the terminal cannot reliably
         * undo that when the real size comes back, so keep the existing
         * geometry and wait for a usable size.
         */
        if (LOWORD(lParam) == 0 || HIWORD(lParam) == 0)
            return 0;
        {
            /*
             * WM_SIZE's lParam tells us the size of the client area.
             * But historic PuTTY practice is that we want to tell the
             * terminal the size of the overall window.
             */
            RECT r;
            GetWindowRect(hwnd, &r);
            term_notify_window_size_pixels(
                wgs->term, r.right - r.left, r.bottom - r.top);
        }
        if (wParam == SIZE_MINIMIZED)
            sw_SetWindowText(hwnd,
                             conf_get_bool(wgs->conf, CONF_win_name_always) ?
                             wgs->window_name : wgs->icon_name);
        if (wParam == SIZE_RESTORED || wParam == SIZE_MAXIMIZED)
            sw_SetWindowText(hwnd, wgs->window_name);

        /*
         * Note that full screen is handled at the frame level (see
         * make_full_screen): this window is a tab child which the frame
         * sizes, so the OS never maximises or restores it, and it will
         * only ever see SIZE_RESTORED here.
         */
        if (resize_action == RESIZE_DISABLED) {
            /* A resize, well it better be a minimize. */
            reset_window(wgs, -1);
        } else {
            if (wParam == SIZE_MAXIMIZED) {
                wgs->was_zoomed = true;
                wgs->prev_rows = wgs->term->rows;
                wgs->prev_cols = wgs->term->cols;
                if (resize_action == RESIZE_TERM)
                    wm_size_resize_term(wgs, lParam);
                reset_window(wgs, 0);
            } else if (wParam == SIZE_RESTORED && wgs->was_zoomed) {
                wgs->was_zoomed = false;
                if (resize_action == RESIZE_TERM) {
                    wm_size_resize_term(wgs, lParam);
                    reset_window(wgs, 2);
                } else if (resize_action != RESIZE_FONT)
                    reset_window(wgs, 2);
                else
                    reset_window(wgs, 0);
            } else if (wParam == SIZE_MINIMIZED) {
                /* do nothing */
            } else if (resize_action == RESIZE_TERM ||
                       (resize_action == RESIZE_EITHER &&
                        !is_alt_pressed())) {
                wm_size_resize_term(wgs, lParam);

                /*
                 * Sometimes, we can get a spontaneous resize event
                 * outside a WM_SIZING interactive drag which wants to
                 * set us to a new specific SIZE_RESTORED size. An
                 * example is what happens if you press Windows+Right
                 * and then Windows+Up: the first operation fits the
                 * window to the right-hand half of the screen, and
                 * the second one changes that for the top right
                 * quadrant. In that situation, if we've responded
                 * here by resizing the terminal, we may still need to
                 * recompute the border around the window and do a
                 * full redraw to clear the new border.
                 */
                if (!wgs->resizing)
                    recompute_window_offset(wgs);
            } else {
                reset_window(wgs, 0);
            }
        }
        sys_cursor_update(wgs);
        return 0;
      case WM_DPICHANGED:
        wgs->dpi_info.cur_dpi.x = LOWORD(wParam);
        wgs->dpi_info.cur_dpi.y = HIWORD(wParam);
        wgs->dpi_info.new_wnd_rect = *(RECT*)(lParam);
        reset_window(wgs, 3);
        return 0;
      case WM_VSCROLL:
        switch (LOWORD(wParam)) {
          case SB_BOTTOM:
            term_scroll(wgs->term, -1, 0);
            break;
          case SB_TOP:
            term_scroll(wgs->term, +1, 0);
            break;
          case SB_LINEDOWN:
            term_scroll(wgs->term, 0, +1);
            break;
          case SB_LINEUP:
            term_scroll(wgs->term, 0, -1);
            break;
          case SB_PAGEDOWN:
            term_scroll(wgs->term, 0, +wgs->term->rows / 2);
            break;
          case SB_PAGEUP:
            term_scroll(wgs->term, 0, -wgs->term->rows / 2);
            break;
          case SB_THUMBPOSITION:
          case SB_THUMBTRACK: {
            /*
             * Use GetScrollInfo instead of HIWORD(wParam) to get
             * 32-bit scroll position. The scrollbar is a window of its
             * own (see pane_scrollbar), so the position is tracked
             * there, and the frame has already forwarded the message
             * here.
             */
            SCROLLINFO si;

            si.cbSize = sizeof(si);
            si.fMask = SIF_TRACKPOS;
            if (!wgs->vscroll ||
                GetScrollInfo(wgs->vscroll, SB_CTL, &si) == 0)
                si.nTrackPos = HIWORD(wParam);
            term_scroll(wgs->term, 1, si.nTrackPos);
            break;
          }
        }

        if (wgs->in_scrollbar_loop) {
            /*
             * Allow window updates to happen during interactive
             * scroll.
             *
             * When the user takes hold of our window's scrollbar and
             * wobbles it interactively back and forth, or presses on
             * one of the arrow buttons at the ends, the first thing
             * that happens is that this window procedure receives
             * WM_SYSCOMMAND / SC_VSCROLL. [1] The default handler for
             * that window message starts a subsidiary message loop,
             * which continues to run until the user lets go of the
             * scrollbar again. All WM_VSCROLL / SB_THUMBTRACK
             * messages are generated by the handlers within that
             * subsidiary message loop.
             *
             * So, during that time, _our_ message loop is not
             * running, which means toplevel callbacks and timers and
             * so forth are not happening, which means that when we
             * redraw the window and set a timer to clear the cooldown
             * flag 20ms later, that timer never fires, and we aren't
             * able to keep redrawing the window.
             *
             * The 'obvious' answer would be to seize that SYSCOMMAND
             * ourselves and inhibit the default handler, so that our
             * message loop carries on running. But that would mean
             * we'd have to reimplement the whole of the scrollbar
             * handler!
             *
             * So instead we apply a bodge: set a static variable that
             * indicates that we're _in_ that sub-loop, and if so,
             * decide it's OK to manually call term_update() proper,
             * bypassing the timer and cooldown and rate-limiting
             * systems completely, whenever we see an SB_THUMBTRACK.
             * This shouldn't cause a rate overload, because we're
             * only doing it once per UI event!
             *
             * [1] Actually, there's an extra oddity where SC_HSCROLL
             * and SC_VSCROLL have their documented values the wrong
             * way round. Many people on the Internet have noticed
             * this, e.g. https://stackoverflow.com/q/55528397
             */
            term_update(wgs->term);
        }
        break;
      case WM_PALETTECHANGED:
        if ((HWND) wParam != hwnd && wgs->pal != NULL) {
            HDC hdc = make_hdc(wgs);
            if (hdc) {
                if (RealizePalette(hdc) > 0)
                    UpdateColors(hdc);
                free_hdc(wgs, hdc);
            }
        }
        break;
      case WM_QUERYNEWPALETTE:
        if (wgs->pal != NULL) {
            HDC hdc = make_hdc(wgs);
            if (hdc) {
                if (RealizePalette(hdc) > 0)
                    UpdateColors(hdc);
                free_hdc(wgs, hdc);
                return true;
            }
        }
        return false;
      case WM_KEYDOWN:
      case WM_SYSKEYDOWN:
      case WM_KEYUP:
      case WM_SYSKEYUP:
        /*
         * Add the scan code and keypress timing to the random
         * number noise.
         */
        noise_ultralight(NOISE_SOURCE_KEY, lParam);

        /*
         * Ctrl+1..Ctrl+9 jump to the tab with that number, and
         * Ctrl+Shift+W closes the active one; Ctrl+= / Ctrl+- zoom the
         * font. Intercepted ahead of TranslateKey so the keystroke
         * never reaches the session at all, whether or not a tab with
         * that number exists.
         */
        if (message == WM_KEYDOWN && tab_switch_key((int)wParam))
            return 0;
        if (message == WM_KEYDOWN && tab_close_key((int)wParam, lParam))
            return 0;
        if (message == WM_KEYDOWN && font_zoom_key(wgs, (int)wParam))
            return 0;

        /*
         * We don't do TranslateMessage since it disassociates the
         * resulting CHAR message from the KEYDOWN that sparked it,
         * which we occasionally don't want. Instead, we process
         * KEYDOWN, and call the Win32 translator functions so that
         * we get the translations under _our_ control.
         */
        {
            unsigned char buf[20];
            int len;

            if (wParam == VK_PROCESSKEY || /* IME PROCESS key */
                wParam == VK_PACKET) {     /* 'this key is a Unicode char' */
                if (message == WM_KEYDOWN) {
                    MSG m;
                    m.hwnd = hwnd;
                    m.message = WM_KEYDOWN;
                    m.wParam = wParam;
                    m.lParam = lParam & 0xdfff;
                    TranslateMessage(&m);
                } else break; /* pass to Windows for default processing */
            } else {
                len = TranslateKey(wgs, message, wParam, lParam, buf);
                if (len == -1)
                    return sw_DefWindowProc(hwnd, message, wParam, lParam);

                if (len != 0) {
                    /*
                     * We need not bother about stdin backlogs
                     * here, because in GUI PuTTY we can't do
                     * anything about it anyway; there's no means
                     * of asking Windows to hold off on KEYDOWN
                     * messages. We _have_ to buffer everything
                     * we're sent.
                     */
                    term_keyinput(wgs->term, -1, buf, len);
                    show_mouseptr(wgs, false);
                }
            }
        }
        return 0;
      case WM_INPUTLANGCHANGE:
        /* wParam == Font number */
        /* lParam == Locale */
        set_input_locale(wgs, (HKL)lParam);
        sys_cursor_update(wgs);
        break;
      case WM_IME_STARTCOMPOSITION: {
        HIMC hImc = ImmGetContext(hwnd);
        ImmSetCompositionFont(hImc, &wgs->lfont);
        ImmReleaseContext(hwnd, hImc);
        break;
      }
      case WM_IME_COMPOSITION: {
        HIMC hIMC;
        int n;
        char *buff;

        if (osPlatformId == VER_PLATFORM_WIN32_WINDOWS ||
            osPlatformId == VER_PLATFORM_WIN32s)
            break; /* no Unicode */

        if ((lParam & GCS_RESULTSTR) == 0) /* Composition unfinished. */
            break; /* fall back to DefWindowProc */

        hIMC = ImmGetContext(hwnd);
        n = ImmGetCompositionStringW(hIMC, GCS_RESULTSTR, NULL, 0);

        if (n > 0) {
            int i;
            buff = snewn(n, char);
            ImmGetCompositionStringW(hIMC, GCS_RESULTSTR, buff, n);
            /*
             * Jaeyoun Chung reports that Korean character
             * input doesn't work correctly if we do a single
             * term_keyinputw covering the whole of buff. So
             * instead we send the characters one by one.
             */
            /* don't divide SURROGATE PAIR */
            if (wgs->ldisc) {
                for (i = 0; i < n; i += 2) {
                    WCHAR hs = *(unsigned short *)(buff+i);
                    if (IS_HIGH_SURROGATE(hs) && i+2 < n) {
                        WCHAR ls = *(unsigned short *)(buff+i+2);
                        if (IS_LOW_SURROGATE(ls)) {
                            term_keyinputw(
                                wgs->term, (unsigned short *)(buff+i), 2);
                            i += 2;
                            continue;
                        }
                    }
                    term_keyinputw(
                        wgs->term, (unsigned short *)(buff+i), 1);
                }
            }
            free(buff);
        }
        ImmReleaseContext(hwnd, hIMC);
        return 1;
      }

      case WM_IME_CHAR:
        if (wParam & 0xFF00) {
            char buf[2];

            buf[1] = wParam;
            buf[0] = wParam >> 8;
            term_keyinput(wgs->term, wgs->kbd_codepage, buf, 2);
        } else {
            char c = (unsigned char) wParam;
            term_seen_key_event(wgs->term);
            term_keyinput(wgs->term, wgs->kbd_codepage, &c, 1);
        }
        return (0);
      case WM_CHAR:
      case WM_SYSCHAR:
        /*
         * Nevertheless, we are prepared to deal with WM_CHAR
         * messages, should they crop up. So if someone wants to
         * post the things to us as part of a macro manoeuvre,
         * we're ready to cope.
         */
        if (unicode_window) {
            wchar_t c = wParam;

            if (IS_HIGH_SURROGATE(c)) {
                wgs->pending_surrogate = c;
            } else if (IS_SURROGATE_PAIR(wgs->pending_surrogate, c)) {
                wchar_t pair[2];
                pair[0] = wgs->pending_surrogate;
                pair[1] = c;
                term_keyinputw(wgs->term, pair, 2);
            } else if (!IS_SURROGATE(c)) {
                term_keyinputw(wgs->term, &c, 1);
            }
        } else {
            char c = (unsigned char)wParam;
            term_seen_key_event(wgs->term);
            if (wgs->ldisc)
                term_keyinput(wgs->term, CP_ACP, &c, 1);
        }
        return 0;
      case WM_SYSCOLORCHANGE:
        if (conf_get_bool(wgs->conf, CONF_system_colour)) {
            /* Refresh palette from system colours. */
            term_notify_palette_changed(wgs->term);
            init_palette(wgs);
            /* Force a repaint of the terminal window. */
            term_invalidate(wgs->term);
        }
        break;
      case WM_GOT_CLIPDATA:
        process_clipdata(wgs, (HGLOBAL)lParam, wParam);
        return 0;
      default:
        if (message == wm_mousewheel || message == WM_MOUSEWHEEL
                                                || message == WM_MOUSEHWHEEL) {
            bool shift_pressed = false, control_pressed = false;

            if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
                wgs->wheel_accumulator += (short)HIWORD(wParam);
                shift_pressed=LOWORD(wParam) & MK_SHIFT;
                control_pressed=LOWORD(wParam) & MK_CONTROL;
            } else {
                BYTE keys[256];
                wgs->wheel_accumulator += (int)wParam;
                if (GetKeyboardState(keys)!=0) {
                    shift_pressed=keys[VK_SHIFT]&0x80;
                    control_pressed=keys[VK_CONTROL]&0x80;
                }
            }

            /* process events when the threshold is reached */
            while (abs(wgs->wheel_accumulator) >= WHEEL_DELTA) {
                int b;

                /* reduce amount for next time */
                if (wgs->wheel_accumulator > 0) {
                    b = message == WM_MOUSEHWHEEL ? MBT_WHEEL_RIGHT : MBT_WHEEL_UP;
                    wgs->wheel_accumulator -= WHEEL_DELTA;
                } else if (wgs->wheel_accumulator < 0) {
                    b =  message == WM_MOUSEHWHEEL ? MBT_WHEEL_LEFT : MBT_WHEEL_DOWN;
                    wgs->wheel_accumulator += WHEEL_DELTA;
                } else
                    break;

                if (wgs->send_raw_mouse &&
                    !(conf_get_bool(wgs->conf, CONF_mouse_override) &&
                      shift_pressed)) {
                    /* Mouse wheel position is in screen coordinates for
                     * some reason */
                    POINT p;
                    p.x = X_POS(lParam); p.y = Y_POS(lParam);
                    if (ScreenToClient(hwnd, &p)) {
                        /* send a mouse-down followed by a mouse up */
                        term_mouse(wgs->term, b, translate_button(wgs, b),
                                   MA_CLICK,
                                   TO_CHR_X(p.x),
                                   TO_CHR_Y(p.y), shift_pressed,
                                   control_pressed, is_alt_pressed());
                    } /* else: not sure when this can fail */
                } else if (message != WM_MOUSEHWHEEL) {
                    /* trigger a scroll */
                    term_scroll(wgs->term, 0,
                                b == MBT_WHEEL_UP ?
                                -wgs->term->rows / 2 : wgs->term->rows / 2);
                }
            }
            return 0;
        }
    }

    /*
     * Any messages we don't process completely above are passed through to
     * DefWindowProc() for default processing.
     */
    return sw_DefWindowProc(hwnd, message, wParam, lParam);
}

/*
 * Move the system caret. (We maintain one, even though it's
 * invisible, for the benefit of blind people: apparently some
 * helper software tracks the system caret, so we should arrange to
 * have one.)
 */
static void wintw_set_cursor_pos(TermWin *tw, int x, int y)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    int cx, cy;

    if (!wgs->term->has_focus) return;

    /*
     * Avoid gratuitously re-updating the cursor position and IMM
     * window if there's no actual change required.
     */
    cx = x * wgs->font_width + wgs->offset_width;
    cy = y * wgs->font_height + wgs->offset_height;
    if (cx == wgs->caret_x && cy == wgs->caret_y)
        return;
    wgs->caret_x = cx;
    wgs->caret_y = cy;

    sys_cursor_update(wgs);
}

static void sys_cursor_update(WinGuiSeat *wgs)
{
    COMPOSITIONFORM cf;
    HIMC hIMC;

    if (!wgs->term->has_focus) return;

    if (wgs->caret_x < 0 || wgs->caret_y < 0)
        return;

    SetCaretPos(wgs->caret_x, wgs->caret_y);

    /* IMM calls on Win98 and beyond only */
    if (osPlatformId == VER_PLATFORM_WIN32s) return; /* 3.11 */

    if (osPlatformId == VER_PLATFORM_WIN32_WINDOWS &&
        osMinorVersion == 0) return; /* 95 */

    /* we should have the IMM functions */
    hIMC = ImmGetContext(wgs->term_hwnd);
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos.x = wgs->caret_x;
    cf.ptCurrentPos.y = wgs->caret_y;
    ImmSetCompositionWindow(hIMC, &cf);

    ImmReleaseContext(wgs->term_hwnd, hIMC);
}

static void draw_horizontal_line_on_text(
    WinGuiSeat *wgs, int y, int lattr, RECT line_box, COLORREF colour)
{
    if (lattr == LATTR_TOP || lattr == LATTR_BOT) {
        y *= 2;
        if (lattr == LATTR_BOT)
            y -= wgs->font_height;
    }

    if (!(0 <= y && y < wgs->font_height))
        return;

    HPEN oldpen = SelectObject(wgs->wintw_hdc, CreatePen(PS_SOLID, 0, colour));
    MoveToEx(wgs->wintw_hdc, line_box.left, line_box.top + y, NULL);
    LineTo(wgs->wintw_hdc, line_box.right, line_box.top + y);
    oldpen = SelectObject(wgs->wintw_hdc, oldpen);
    DeleteObject(oldpen);
}

/*
 * Draw a line of text in the window, at given character
 * coordinates, in given attributes.
 *
 * We are allowed to fiddle with the contents of `text'.
 */
static void do_text_internal(
    WinGuiSeat *wgs, int x, int y, wchar_t *text, int len,
    unsigned long attr, int lattr, truecolour truecolour)
{
    COLORREF fg, bg, t;
    int nfg, nbg, nfont;
    RECT line_box;
    bool force_manual_underline = false;
    int fnt_width, char_width;
    int text_adjust = 0;
    int xoffset = 0;
    int maxlen, remaining;
    bool opaque;
    bool is_cursor = false;
    int *lpDx = NULL;
    size_t lpDx_len = 0;
    bool use_lpDx;
    wchar_t *wbuf = NULL;
    char *cbuf = NULL;
    size_t wbuflen = 0, cbuflen = 0;
    int len2; /* for SURROGATE PAIR */

    lattr &= LATTR_MODE;

    char_width = fnt_width = wgs->font_width * (1 + (lattr != LATTR_NORM));

    if (attr & ATTR_WIDE)
        char_width *= 2;

    /* Only want the left half of double width lines */
    if (lattr != LATTR_NORM && x*2 >= wgs->term->cols)
        return;

    x *= fnt_width;
    y *= wgs->font_height;
    x += wgs->offset_width;
    y += wgs->offset_height;

    if ((attr & ATTR_ACTCURS) &&
        (wgs->cursor_type == CURSOR_BLOCK || wgs->term->big_cursor)) {
        truecolour.fg = truecolour.bg = optionalrgb_none;
        attr &= ~(ATTR_REVERSE|ATTR_BLINK|ATTR_COLOURS|ATTR_DIM);
        /* cursor fg and bg */
        attr |= (260 << ATTR_FGSHIFT) | (261 << ATTR_BGSHIFT);
        is_cursor = true;
    }

    nfont = 0;
    if (wgs->vtmode == VT_POORMAN && lattr != LATTR_NORM) {
        /* Assume a poorman font is borken in other ways too. */
        lattr = LATTR_WIDE;
    } else
        switch (lattr) {
          case LATTR_NORM:
            break;
          case LATTR_WIDE:
            nfont |= FONT_WIDE;
            break;
          default:
            nfont |= FONT_WIDE + FONT_HIGH;
            break;
        }
    if (attr & ATTR_NARROW)
        nfont |= FONT_NARROW;

#ifdef USES_VTLINE_HACK
    /* Special hack for the VT100 linedraw glyphs. */
    if (text[0] >= 0x23BA && text[0] <= 0x23BD) {
        switch ((unsigned char) (text[0])) {
          case 0xBA:
            text_adjust = -2 * wgs->font_height / 5;
            break;
          case 0xBB:
            text_adjust = -1 * wgs->font_height / 5;
            break;
          case 0xBC:
            text_adjust = wgs->font_height / 5;
            break;
          case 0xBD:
            text_adjust = 2 * wgs->font_height / 5;
            break;
        }
        if (lattr == LATTR_TOP || lattr == LATTR_BOT)
            text_adjust *= 2;
        text[0] = wgs->ucsdata.unitab_xterm['q'];
        if (attr & ATTR_UNDER) {
            attr &= ~ATTR_UNDER;
            force_manual_underline = true;
        }
    }
#endif

    /* Anything left as an original character set is unprintable. */
    if (DIRECT_CHAR(text[0]) &&
        (len < 2 || !IS_SURROGATE_PAIR(text[0], text[1]))) {
        int i;
        for (i = 0; i < len; i++)
            text[i] = 0xFFFD;
    }

    /* OEM CP */
    if ((text[0] & CSET_MASK) == CSET_OEMCP)
        nfont |= FONT_OEM;

    nfg = ((attr & ATTR_FGMASK) >> ATTR_FGSHIFT);
    nbg = ((attr & ATTR_BGMASK) >> ATTR_BGSHIFT);
    if (wgs->bold_font_mode == BOLD_FONT && (attr & ATTR_BOLD))
        nfont |= FONT_BOLD;
    if (wgs->und_mode == UND_FONT && (attr & ATTR_UNDER))
        nfont |= FONT_UNDERLINE;
    another_font(wgs, nfont);
    if (!wgs->fonts[nfont]) {
        if (nfont & FONT_UNDERLINE)
            force_manual_underline = true;
        /* Don't do the same for manual bold, it could be bad news. */

        nfont &= ~(FONT_BOLD | FONT_UNDERLINE);
    }
    another_font(wgs, nfont);
    if (!wgs->fonts[nfont])
        nfont = FONT_NORMAL;
    if (attr & ATTR_REVERSE) {
        struct optionalrgb trgb;

        t = nfg;
        nfg = nbg;
        nbg = t;

        trgb = truecolour.fg;
        truecolour.fg = truecolour.bg;
        truecolour.bg = trgb;
    }
    if (wgs->bold_colours && (attr & ATTR_BOLD) && !is_cursor) {
        if (nfg < 16) nfg |= 8;
        else if (nfg >= 256) nfg |= 1;
    }
    if (wgs->bold_colours && (attr & ATTR_BLINK)) {
        if (nbg < 16) nbg |= 8;
        else if (nbg >= 256) nbg |= 1;
    }
    if (!wgs->pal && truecolour.fg.enabled)
        fg = RGB(truecolour.fg.r, truecolour.fg.g, truecolour.fg.b);
    else
        fg = wgs->colours[nfg];

    if (!wgs->pal && truecolour.bg.enabled)
        bg = RGB(truecolour.bg.r, truecolour.bg.g, truecolour.bg.b);
    else
        bg = wgs->colours[nbg];

    if (!wgs->pal && (attr & ATTR_DIM)) {
        fg = RGB(GetRValue(fg) * 2 / 3,
                 GetGValue(fg) * 2 / 3,
                 GetBValue(fg) * 2 / 3);
    }

    SelectObject(wgs->wintw_hdc, wgs->fonts[nfont]);
    SetTextColor(wgs->wintw_hdc, fg);
    SetBkColor(wgs->wintw_hdc, bg);
    if (attr & TATTR_COMBINING)
        SetBkMode(wgs->wintw_hdc, TRANSPARENT);
    else
        SetBkMode(wgs->wintw_hdc, OPAQUE);
    line_box.left = x;
    line_box.top = y;
    line_box.right = x + char_width * len;
    line_box.bottom = y + wgs->font_height;
    /* adjust line_box.right for SURROGATE PAIR & VARIATION SELECTOR */
    {
        int i;
        int rc_width = 0;
        for (i = 0; i < len ; i++) {
            if (i+1 < len && IS_HIGH_VARSEL(text[i], text[i+1])) {
                i++;
            } else if (i+1 < len && IS_SURROGATE_PAIR(text[i], text[i+1])) {
                rc_width += char_width;
                i++;
            } else if (IS_LOW_VARSEL(text[i])) {
                /* do nothing */
            } else {
                rc_width += char_width;
            }
        }
        line_box.right = line_box.left + rc_width;
    }

    /* Only want the left half of double width lines */
    if (line_box.right > wgs->font_width*wgs->term->cols+wgs->offset_width)
        line_box.right = wgs->font_width*wgs->term->cols+wgs->offset_width;

    if (wgs->font_varpitch) {
        /*
         * If we're using a variable-pitch font, we unconditionally
         * draw the glyphs one at a time and centre them in their
         * character cells (which means in particular that we must
         * disable the lpDx mechanism). This gives slightly odd but
         * generally reasonable results.
         */
        xoffset = char_width / 2;
        SetTextAlign(wgs->wintw_hdc, TA_TOP | TA_CENTER | TA_NOUPDATECP);
        use_lpDx = false;
        maxlen = 1;
    } else {
        /*
         * In a fixed-pitch font, we draw the whole string in one go
         * in the normal way.
         */
        xoffset = 0;
        SetTextAlign(wgs->wintw_hdc, TA_TOP | TA_LEFT | TA_NOUPDATECP);
        use_lpDx = true;
        maxlen = len;
    }

    opaque = true;                     /* start by erasing the rectangle */
    for (remaining = len; remaining > 0;
         text += len, remaining -= len, x += char_width * len2) {
        len = (maxlen < remaining ? maxlen : remaining);
        /* don't divide SURROGATE PAIR and VARIATION SELECTOR */
        len2 = len;
        if (maxlen == 1) {
            if (remaining >= 1 && IS_SURROGATE_PAIR(text[0], text[1]))
                len++;
            if (remaining-len >= 1 && IS_LOW_VARSEL(text[len]))
                len++;
            else if (remaining-len >= 2 &&
                     IS_HIGH_VARSEL(text[len], text[len+1]))
                len += 2;
        }

        if (len > lpDx_len)
            sgrowarray(lpDx, lpDx_len, len);

        {
            int i;
            /* only last char has dx width in SURROGATE PAIR and
             * VARIATION sequence */
            for (i = 0; i < len; i++) {
                lpDx[i] = char_width;
                if (i+1 < len && IS_HIGH_VARSEL(text[i], text[i+1])) {
                    if (i > 0) lpDx[i-1] = 0;
                    lpDx[i] = 0;
                    i++;
                    lpDx[i] = char_width;
                } else if (i+1 < len && IS_SURROGATE_PAIR(text[i],text[i+1])) {
                    lpDx[i] = 0;
                    i++;
                    lpDx[i] = char_width;
                } else if (IS_LOW_VARSEL(text[i])) {
                    if (i > 0) lpDx[i-1] = 0;
                    lpDx[i] = char_width;
                }
            }
        }

        /* We're using a private area for direct to font. (512 chars.) */
        if (wgs->ucsdata.dbcs_screenfont &&
            (text[0] & CSET_MASK) == CSET_ACP) {
            /* Ho Hum, dbcs fonts are a PITA! */
            /* To display on W9x I have to convert to UCS */
            int nlen, mptr;

            sgrowarray(wbuf, wbuflen, len);
            for (nlen = mptr = 0; mptr<len; mptr++) {
                wbuf[nlen] = 0xFFFD;
                if (IsDBCSLeadByteEx(wgs->ucsdata.font_codepage,
                                     (BYTE) text[mptr])) {
                    char dbcstext[2];
                    dbcstext[0] = text[mptr] & 0xFF;
                    dbcstext[1] = text[mptr+1] & 0xFF;
                    lpDx[nlen] += char_width;
                    MultiByteToWideChar(
                        wgs->ucsdata.font_codepage, MB_USEGLYPHCHARS,
                        dbcstext, 2, wbuf+nlen, 1);
                    mptr++;
                } else {
                    char dbcstext[1];
                    dbcstext[0] = text[mptr] & 0xFF;
                    MultiByteToWideChar(
                        wgs->ucsdata.font_codepage, MB_USEGLYPHCHARS,
                        dbcstext, 1, wbuf+nlen, 1);
                }
                nlen++;
            }
            if (nlen <= 0)
                goto out;                /* Eeek! */

            ExtTextOutW(
                wgs->wintw_hdc, x + xoffset,
                y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                ETO_CLIPPED | (opaque ? ETO_OPAQUE : 0),
                &line_box, wbuf, nlen, (use_lpDx ? lpDx : NULL));
            if (wgs->bold_font_mode == BOLD_SHADOW && (attr & ATTR_BOLD)) {
                SetBkMode(wgs->wintw_hdc, TRANSPARENT);
                ExtTextOutW(
                    wgs->wintw_hdc, x + xoffset - 1,
                    y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                    ETO_CLIPPED, &line_box, wbuf, nlen,
                    (use_lpDx ? lpDx : NULL));
            }

            lpDx[0] = -1;
        } else if (DIRECT_FONT(text[0])) {
            sgrowarray(cbuf, cbuflen, len);
            for (size_t i = 0; i < len; i++)
                cbuf[i] = text[i] & 0xFF;

            ExtTextOut(
                wgs->wintw_hdc, x + xoffset,
                y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                ETO_CLIPPED | (opaque ? ETO_OPAQUE : 0),
                &line_box, cbuf, len, (use_lpDx ? lpDx : NULL));
            if (wgs->bold_font_mode == BOLD_SHADOW && (attr & ATTR_BOLD)) {
                SetBkMode(wgs->wintw_hdc, TRANSPARENT);

                /* GRR: This draws the character outside its box and
                 * can leave 'droppings' even with the clip box! I
                 * suppose I could loop it one character at a time ...
                 * yuk.
                 *
                 * Or ... I could do a test print with "W", and use +1
                 * or -1 for this shift depending on if the leftmost
                 * column is blank...
                 */
                ExtTextOut(
                    wgs->wintw_hdc, x + xoffset - 1,
                    y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                    ETO_CLIPPED, &line_box, cbuf, len,
                    (use_lpDx ? lpDx : NULL));
            }
        } else {
            /* And 'normal' unicode characters */
            sgrowarray(wbuf, wbuflen, len);
            for (int i = 0; i < len; i++)
                wbuf[i] = text[i];

            /* print Glyphs as they are, without Windows' Shaping*/
            general_textout(
                wgs, wgs->wintw_hdc, x + xoffset,
                y - wgs->font_height * (lattr==LATTR_BOT) + text_adjust,
                &line_box, wbuf, len, lpDx,
                opaque && !(attr & TATTR_COMBINING));

            /* And the shadow bold hack. */
            if (wgs->bold_font_mode == BOLD_SHADOW && (attr & ATTR_BOLD)) {
                SetBkMode(wgs->wintw_hdc, TRANSPARENT);
                ExtTextOutW(
                    wgs->wintw_hdc, x + xoffset - 1,
                    y - wgs->font_height * (lattr == LATTR_BOT) + text_adjust,
                    ETO_CLIPPED, &line_box, wbuf, len,
                    (use_lpDx ? lpDx : NULL));
            }
        }

        /*
         * If we're looping round again, stop erasing the background
         * rectangle.
         */
        SetBkMode(wgs->wintw_hdc, TRANSPARENT);
        opaque = false;
    }

    if (lattr != LATTR_TOP && 
        (force_manual_underline || (wgs->und_mode == UND_LINE &&
                                    (attr & ATTR_UNDER))))
        draw_horizontal_line_on_text(wgs, wgs->descent, lattr, line_box, fg);

    if (attr & ATTR_STRIKE)
        draw_horizontal_line_on_text(wgs, wgs->font_strikethrough_y, lattr,
                                     line_box, fg);

  out:
    sfree(lpDx);
    sfree(wbuf);
    sfree(cbuf);
}

/*
 * Wrapper that handles combining characters.
 */
static void wintw_draw_text(
    TermWin *tw, int x, int y, wchar_t *text, int len,
    unsigned long attr, int lattr, truecolour truecolour)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (attr & TATTR_COMBINING) {
        unsigned long a = 0;
        int len0 = 1;
        /* don't divide SURROGATE PAIR and VARIATION SELECTOR */
        if (len >= 2 && IS_SURROGATE_PAIR(text[0], text[1]))
            len0 = 2;
        if (len-len0 >= 1 && IS_LOW_VARSEL(text[len0])) {
            attr &= ~TATTR_COMBINING;
            do_text_internal(wgs, x, y, text, len0+1, attr, lattr, truecolour);
            text += len0+1;
            len -= len0+1;
            a = TATTR_COMBINING;
        } else if (len-len0 >= 2 && IS_HIGH_VARSEL(text[len0], text[len0+1])) {
            attr &= ~TATTR_COMBINING;
            do_text_internal(wgs, x, y, text, len0+2, attr, lattr, truecolour);
            text += len0+2;
            len -= len0+2;
            a = TATTR_COMBINING;
        } else {
            attr &= ~TATTR_COMBINING;
        }

        while (len--) {
            if (len >= 1 && IS_SURROGATE_PAIR(text[0], text[1])) {
                do_text_internal(wgs, x, y, text, 2, attr | a, lattr,
                                 truecolour);
                len--;
                text++;
            } else
                do_text_internal(wgs, x, y, text, 1, attr | a, lattr,
                                 truecolour);

            text++;
            a = TATTR_COMBINING;
        }
    } else
        do_text_internal(wgs, x, y, text, len, attr, lattr, truecolour);
}

static void wintw_draw_cursor(
    TermWin *tw, int x, int y, wchar_t *text, int len,
    unsigned long attr, int lattr, truecolour truecolour)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    int fnt_width;
    int char_width;
    int ctype = wgs->cursor_type;

    lattr &= LATTR_MODE;

    if ((attr & ATTR_ACTCURS) &&
        (ctype == CURSOR_BLOCK || wgs->term->big_cursor)) {
        if (*text != UCSWIDE) {
            win_draw_text(tw, x, y, text, len, attr, lattr, truecolour);
            return;
        }
        ctype = CURSOR_VERTICAL_LINE;
        attr |= ATTR_RIGHTCURS;
    }

    fnt_width = char_width = wgs->font_width * (1 + (lattr != LATTR_NORM));
    if (attr & ATTR_WIDE)
        char_width *= 2;
    x *= fnt_width;
    y *= wgs->font_height;
    x += wgs->offset_width;
    y += wgs->offset_height;

    if ((attr & ATTR_PASCURS) &&
        (ctype == CURSOR_BLOCK || wgs->term->big_cursor)) {
        POINT pts[5];
        HPEN oldpen;
        pts[0].x = pts[1].x = pts[4].x = x;
        pts[2].x = pts[3].x = x + char_width - 1;
        pts[0].y = pts[3].y = pts[4].y = y;
        pts[1].y = pts[2].y = y + wgs->font_height - 1;
        oldpen = SelectObject(wgs->wintw_hdc,
                              CreatePen(PS_SOLID, 0, wgs->colours[261]));
        Polyline(wgs->wintw_hdc, pts, 5);
        oldpen = SelectObject(wgs->wintw_hdc, oldpen);
        DeleteObject(oldpen);
    } else if ((attr & (ATTR_ACTCURS | ATTR_PASCURS)) &&
               ctype != CURSOR_BLOCK) {
        int startx, starty, dx, dy, length, i;
        if (ctype == CURSOR_UNDERLINE) {
            startx = x;
            starty = y + wgs->descent;
            dx = 1;
            dy = 0;
            length = char_width;
        } else /* ctype == CURSOR_VERTICAL_LINE */ {
            int xadjust = 0;
            if (attr & ATTR_RIGHTCURS)
                xadjust = char_width - 1;
            startx = x + xadjust;
            starty = y;
            dx = 0;
            dy = 1;
            length = wgs->font_height;
        }
        if (attr & ATTR_ACTCURS) {
            HPEN oldpen;
            oldpen =
                SelectObject(wgs->wintw_hdc,
                             CreatePen(PS_SOLID, 0, wgs->colours[261]));
            MoveToEx(wgs->wintw_hdc, startx, starty, NULL);
            LineTo(wgs->wintw_hdc, startx + dx * length, starty + dy * length);
            oldpen = SelectObject(wgs->wintw_hdc, oldpen);
            DeleteObject(oldpen);
        } else {
            for (i = 0; i < length; i++) {
                if (i % 2 == 0) {
                    SetPixel(wgs->wintw_hdc, startx, starty,
                             wgs->colours[261]);
                }
                startx += dx;
                starty += dy;
            }
        }
    }
}

static void wintw_draw_trust_sigil(TermWin *tw, int x, int y)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);

    x *= wgs->font_width;
    y *= wgs->font_height;
    x += wgs->offset_width;
    y += wgs->offset_height;

    DrawIconEx(wgs->wintw_hdc, x, y, trust_icon,
               wgs->font_width * 2, wgs->font_height, 0, NULL, DI_NORMAL);
}

/* This function gets the actual width of a character in the normal font.
 */
static int wintw_char_width(TermWin *tw, int uc)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    int ibuf = 0;

    /* If the font max is the same as the font ave width then this
     * function is a no-op.
     */
    if (!wgs->font_dualwidth) return 1;

    switch (uc & CSET_MASK) {
      case CSET_ASCII:
        uc = wgs->ucsdata.unitab_line[uc & 0xFF];
        break;
      case CSET_LINEDRW:
        uc = wgs->ucsdata.unitab_xterm[uc & 0xFF];
        break;
      case CSET_SCOACS:
        uc = wgs->ucsdata.unitab_scoacs[uc & 0xFF];
        break;
    }
    if (DIRECT_FONT(uc)) {
        if (wgs->ucsdata.dbcs_screenfont) return 1;

        /* Speedup, I know of no font where ascii is the wrong width */
        if ((uc&~CSET_MASK) >= ' ' && (uc&~CSET_MASK)<= '~')
            return 1;

        if ( (uc & CSET_MASK) == CSET_ACP ) {
            SelectObject(wgs->wintw_hdc, wgs->fonts[FONT_NORMAL]);
        } else if ( (uc & CSET_MASK) == CSET_OEMCP ) {
            another_font(wgs, FONT_OEM);
            if (!wgs->fonts[FONT_OEM]) return 0;

            SelectObject(wgs->wintw_hdc, wgs->fonts[FONT_OEM]);
        } else
            return 0;

        if (GetCharWidth32(wgs->wintw_hdc, uc & ~CSET_MASK,
                           uc & ~CSET_MASK, &ibuf) != 1 &&
            GetCharWidth(wgs->wintw_hdc, uc & ~CSET_MASK,
                         uc & ~CSET_MASK, &ibuf) != 1)
            return 0;
    } else {
        /* Speedup, I know of no font where ascii is the wrong width */
        if (uc >= ' ' && uc <= '~') return 1;

        SelectObject(wgs->wintw_hdc, wgs->fonts[FONT_NORMAL]);
        if (GetCharWidth32W(wgs->wintw_hdc, uc, uc, &ibuf) == 1)
            /* Okay that one worked */ ;
        else if (GetCharWidthW(wgs->wintw_hdc, uc, uc, &ibuf) == 1)
            /* This should work on 9x too, but it's "less accurate" */ ;
        else
            return 0;
    }

    ibuf += wgs->font_width / 2 -1;
    ibuf /= wgs->font_width;

    return ibuf;
}

DECL_WINDOWS_FUNCTION(static, BOOL, FlashWindowEx, (PFLASHWINFO));
DECL_WINDOWS_FUNCTION(static, BOOL, ToUnicodeEx,
                      (UINT, UINT, const BYTE *, LPWSTR, int, UINT, HKL));
DECL_WINDOWS_FUNCTION(static, BOOL, PlaySoundW, (LPCWSTR, HMODULE, DWORD));
DECL_WINDOWS_FUNCTION(static, BOOL, PlaySoundA, (LPCSTR, HMODULE, DWORD));

static void init_winfuncs(void)
{
    HMODULE user32_module = load_system32_dll("user32.dll");
    HMODULE winmm_module = load_system32_dll("winmm.dll");
    HMODULE shcore_module = load_system32_dll("shcore.dll");
    GET_WINDOWS_FUNCTION(user32_module, FlashWindowEx);
    GET_WINDOWS_FUNCTION(user32_module, ToUnicodeEx);
    GET_WINDOWS_FUNCTION(winmm_module, PlaySoundW);
    GET_WINDOWS_FUNCTION(winmm_module, PlaySoundA);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, GetMonitorInfoA);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, MonitorFromPoint);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, MonitorFromWindow);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(shcore_module, GetDpiForMonitor);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, GetDpiForWindow);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, GetSystemMetricsForDpi);
    GET_WINDOWS_FUNCTION_NO_TYPECHECK(user32_module, AdjustWindowRectExForDpi);
}

/*
 * Translate a WM_(SYS)?KEY(UP|DOWN) message into a string of ASCII
 * codes. Returns number of bytes used, zero to drop the message,
 * -1 to forward the message to Windows, or another negative number
 * to indicate a NUL-terminated "special" string.
 */
static int TranslateKey(WinGuiSeat *wgs, UINT message, WPARAM wParam,
                        LPARAM lParam, unsigned char *output)
{
    BYTE keystate[256];
    int scan, shift_state;
    bool left_alt = false, key_down;
    int r, i;
    unsigned char *p = output;
    int funky_type = conf_get_int(wgs->conf, CONF_funky_type);
    bool no_applic_k = conf_get_bool(wgs->conf, CONF_no_applic_k);
    bool ctrlaltkeys = conf_get_bool(wgs->conf, CONF_ctrlaltkeys);
    bool nethack_keypad = conf_get_bool(wgs->conf, CONF_nethack_keypad);
    char keypad_key = '\0';

    HKL kbd_layout = GetKeyboardLayout(0);

    r = GetKeyboardState(keystate);
    if (!r)
        memset(keystate, 0, sizeof(keystate));
    else {
#if 0
#define SHOW_TOASCII_RESULT
        {                              /* Tell us all about key events */
            static BYTE oldstate[256];
            static int first = 1;
            static int scan;
            int ch;
            if (first)
                memcpy(oldstate, keystate, sizeof(oldstate));
            first = 0;

            if ((HIWORD(lParam) & (KF_UP | KF_REPEAT)) == KF_REPEAT) {
                debug("+");
            } else if ((HIWORD(lParam) & KF_UP)
                       && scan == (HIWORD(lParam) & 0xFF)) {
                debug(". U");
            } else {
                debug(".\n");
                if (wParam >= VK_F1 && wParam <= VK_F20)
                    debug("K_F%d", wParam + 1 - VK_F1);
                else
                    switch (wParam) {
                      case VK_SHIFT:
                        debug("SHIFT");
                        break;
                      case VK_CONTROL:
                        debug("CTRL");
                        break;
                      case VK_MENU:
                        debug("ALT");
                        break;
                      default:
                        debug("VK_%02x", wParam);
                    }
                if (message == WM_SYSKEYDOWN || message == WM_SYSKEYUP)
                    debug("*");
                debug(", S%02x", scan = (HIWORD(lParam) & 0xFF));

                ch = MapVirtualKeyEx(wParam, 2, kbd_layout);
                if (ch >= ' ' && ch <= '~')
                    debug(", '%c'", ch);
                else if (ch)
                    debug(", $%02x", ch);

                if ((keystate[VK_SHIFT] & 0x80) != 0)
                    debug(", S");
                if ((keystate[VK_CONTROL] & 0x80) != 0)
                    debug(", C");
                if ((HIWORD(lParam) & KF_EXTENDED))
                    debug(", E");
                if ((HIWORD(lParam) & KF_UP))
                    debug(", U");
            }

            if ((HIWORD(lParam) & (KF_UP | KF_REPEAT)) == KF_REPEAT);
            else if ((HIWORD(lParam) & KF_UP))
                oldstate[wParam & 0xFF] ^= 0x80;
            else
                oldstate[wParam & 0xFF] ^= 0x81;

            for (ch = 0; ch < 256; ch++)
                if (oldstate[ch] != keystate[ch])
                    debug(", M%02x=%02x", ch, keystate[ch]);

            memcpy(oldstate, keystate, sizeof(oldstate));
        }
#endif

        if (wParam == VK_MENU && (HIWORD(lParam) & KF_EXTENDED)) {
            keystate[VK_RMENU] = keystate[VK_MENU];
        }


        /* Nastiness with NUMLock - Shift-NUMLock is left alone though */
        if ((funky_type == FUNKY_VT400 ||
             (funky_type <= FUNKY_LINUX && wgs->term->app_keypad_keys &&
              !no_applic_k))
            && wParam == VK_NUMLOCK && !(keystate[VK_SHIFT] & 0x80)) {

            wParam = VK_EXECUTE;

            /* UnToggle NUMLock */
            if ((HIWORD(lParam) & (KF_UP | KF_REPEAT)) == 0)
                keystate[VK_NUMLOCK] ^= 1;
        }

        /* And write back the 'adjusted' state */
        SetKeyboardState(keystate);
    }

    /* Disable Auto repeat if required */
    if (wgs->term->repeat_off &&
        (HIWORD(lParam) & (KF_UP | KF_REPEAT)) == KF_REPEAT)
        return 0;

    if ((HIWORD(lParam) & KF_ALTDOWN) && (keystate[VK_RMENU] & 0x80) == 0)
        left_alt = true;

    key_down = ((HIWORD(lParam) & KF_UP) == 0);

    /* Make sure Ctrl-ALT is not the same as AltGr for ToAscii unless told. */
    if (left_alt && (keystate[VK_CONTROL] & 0x80)) {
        if (ctrlaltkeys)
            keystate[VK_MENU] = 0;
        else {
            keystate[VK_RMENU] = 0x80;
            left_alt = false;
        }
    }

    scan = (HIWORD(lParam) & (KF_UP | KF_EXTENDED | 0xFF));
    shift_state = ((keystate[VK_SHIFT] & 0x80) != 0)
        + ((keystate[VK_CONTROL] & 0x80) != 0) * 2;

    /* Note if AltGr was pressed and if it was used as a compose key */
    if (!wgs->compose_state) {
        wgs->compose_keycode = 0x100;
        if (conf_get_bool(wgs->conf, CONF_compose_key)) {
            if (wParam == VK_MENU && (HIWORD(lParam) & KF_EXTENDED))
                wgs->compose_keycode = wParam;
        }
        if (wParam == VK_APPS)
            wgs->compose_keycode = wParam;
    }

    if (wParam == wgs->compose_keycode) {
        if (wgs->compose_state == 0 &&
            (HIWORD(lParam) & (KF_UP | KF_REPEAT)) == 0)
            wgs->compose_state = 1;
        else if (wgs->compose_state == 1 && (HIWORD(lParam) & KF_UP))
            wgs->compose_state = 2;
        else
            wgs->compose_state = 0;
    } else if (wgs->compose_state == 1 && wParam != VK_CONTROL)
        wgs->compose_state = 0;

    if (wgs->compose_state > 1 && left_alt)
        wgs->compose_state = 0;

    /* Sanitize the number pad if not using a PC NumPad */
    if (left_alt || (wgs->term->app_keypad_keys && !no_applic_k
                     && funky_type != FUNKY_XTERM) ||
        funky_type == FUNKY_VT400 || nethack_keypad || wgs->compose_state) {
        if ((HIWORD(lParam) & KF_EXTENDED) == 0) {
            int nParam = 0;
            switch (wParam) {
              case VK_INSERT:
                nParam = VK_NUMPAD0;
                break;
              case VK_END:
                nParam = VK_NUMPAD1;
                break;
              case VK_DOWN:
                nParam = VK_NUMPAD2;
                break;
              case VK_NEXT:
                nParam = VK_NUMPAD3;
                break;
              case VK_LEFT:
                nParam = VK_NUMPAD4;
                break;
              case VK_CLEAR:
                nParam = VK_NUMPAD5;
                break;
              case VK_RIGHT:
                nParam = VK_NUMPAD6;
                break;
              case VK_HOME:
                nParam = VK_NUMPAD7;
                break;
              case VK_UP:
                nParam = VK_NUMPAD8;
                break;
              case VK_PRIOR:
                nParam = VK_NUMPAD9;
                break;
              case VK_DELETE:
                nParam = VK_DECIMAL;
                break;
            }
            if (nParam) {
                if (keystate[VK_NUMLOCK] & 1)
                    shift_state |= 1;
                wParam = nParam;
            }
        }
    }

    /* If a key is pressed and AltGr is not active */
    if (key_down && (keystate[VK_RMENU] & 0x80) == 0 && !wgs->compose_state) {
        /* Okay, prepare for most alts then ... */
        if (left_alt)
            *p++ = '\033';

        /* Lets see if it's a pattern we know all about ... */
        if (wParam == VK_PRIOR && shift_state == 1) {
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_PAGEUP, 0);
            return 0;
        }
        if (wParam == VK_PRIOR && shift_state == 3) { /* ctrl-shift-pageup */
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_TOP, 0);
            return 0;
        }
        if (wParam == VK_NEXT && shift_state == 3) { /* ctrl-shift-pagedown */
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_BOTTOM, 0);
            return 0;
        }

        if (wParam == VK_PRIOR && shift_state == 2) {
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_LINEUP, 0);
            return 0;
        }
        if (wParam == VK_NEXT && shift_state == 1) {
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_PAGEDOWN, 0);
            return 0;
        }
        if (wParam == VK_NEXT && shift_state == 2) {
            SendMessage(wgs->term_hwnd, WM_VSCROLL, SB_LINEDOWN, 0);
            return 0;
        }
        if ((wParam == VK_PRIOR || wParam == VK_NEXT) && shift_state == 3) {
            term_scroll_to_selection(wgs->term, (wParam == VK_PRIOR ? 0 : 1));
            return 0;
        }
        if (wParam == VK_INSERT && shift_state == 2) {
            switch (conf_get_int(wgs->conf, CONF_ctrlshiftins)) {
              case CLIPUI_IMPLICIT:
                break;          /* no need to re-copy to CLIP_LOCAL */
              case CLIPUI_EXPLICIT:
                term_request_copy(wgs->term, clips_system,
                                  lenof(clips_system));
                break;
              default:
                break;
            }
            return 0;
        }
        if (wParam == VK_INSERT && shift_state == 1) {
            switch (conf_get_int(wgs->conf, CONF_ctrlshiftins)) {
              case CLIPUI_IMPLICIT:
                term_request_paste(wgs->term, CLIP_LOCAL);
                break;
              case CLIPUI_EXPLICIT:
                term_request_paste(wgs->term, CLIP_SYSTEM);
                break;
              default:
                break;
            }
            return 0;
        }
        if (wParam == 'C' && shift_state == 3) {
            switch (conf_get_int(wgs->conf, CONF_ctrlshiftcv)) {
              case CLIPUI_IMPLICIT:
                break;          /* no need to re-copy to CLIP_LOCAL */
              case CLIPUI_EXPLICIT:
                term_request_copy(wgs->term, clips_system,
                                  lenof(clips_system));
                break;
              default:
                break;
            }
            return 0;
        }
        if (wParam == 'V' && shift_state == 3) {
            switch (conf_get_int(wgs->conf, CONF_ctrlshiftcv)) {
              case CLIPUI_IMPLICIT:
                term_request_paste(wgs->term, CLIP_LOCAL);
                break;
              case CLIPUI_EXPLICIT:
                term_request_paste(wgs->term, CLIP_SYSTEM);
                break;
              default:
                break;
            }
            return 0;
        }
        if (left_alt && wParam == VK_F4 &&
            conf_get_bool(main_prefs(), CONF_pref_alt_f4)) {
            return -1;
        }
        if (left_alt && wParam == VK_SPACE &&
            conf_get_bool(main_prefs(), CONF_pref_alt_space)) {
            SendMessage(wgs->term_hwnd, WM_SYSCOMMAND, SC_KEYMENU, 0);
            return -1;
        }
        if (left_alt && wParam == VK_RETURN &&
            conf_get_bool(main_prefs(),
                          CONF_pref_fullscreen_on_alt_enter) &&
            (conf_get_int(wgs->conf, CONF_resize_action) != RESIZE_DISABLED)) {
            if ((HIWORD(lParam) & (KF_UP | KF_REPEAT)) != KF_REPEAT)
                flip_full_screen(wgs);
            return -1;
        }
        /* Control-Numlock for app-keypad mode switch */
        if (wParam == VK_PAUSE && shift_state == 2) {
            wgs->term->app_keypad_keys = !wgs->term->app_keypad_keys;
            return 0;
        }

        if (wParam == VK_BACK && shift_state == 0) {    /* Backspace */
            *p++ = (conf_get_bool(wgs->conf, CONF_bksp_is_delete) ?
                    0x7F : 0x08);
            *p++ = 0;
            return -2;
        }
        if (wParam == VK_BACK && shift_state == 1) {    /* Shift Backspace */
            /* We do the opposite of what is configured */
            *p++ = (conf_get_bool(wgs->conf, CONF_bksp_is_delete) ?
                    0x08 : 0x7F);
            *p++ = 0;
            return -2;
        }
        if (wParam == VK_TAB && shift_state == 1) {     /* Shift tab */
            *p++ = 0x1B;
            *p++ = '[';
            *p++ = 'Z';
            return p - output;
        }
        if (wParam == VK_SPACE && shift_state == 2) {   /* Ctrl-Space */
            *p++ = 0;
            return p - output;
        }
        if (wParam == VK_SPACE && shift_state == 3) {   /* Ctrl-Shift-Space */
            *p++ = 160;
            return p - output;
        }
        if (wParam == VK_CANCEL && shift_state == 2) {  /* Ctrl-Break */
            if (wgs->backend)
                backend_special(wgs->backend, SS_BRK, 0);
            return 0;
        }
        if (wParam == VK_PAUSE) {      /* Break/Pause */
            *p++ = 26;
            *p++ = 0;
            return -2;
        }
        /*
         * (Control-2 to Control-8 used to be translated to the control
         * characters NUL, ESC, FS, GS, RS, US and DEL here. Ctrl+digit
         * is now claimed by the tab switcher in WndProc instead, so
         * that mapping would be unreachable and has been dropped.)
         */
        if (shift_state == 2 && (wParam == 0xBD || wParam == 0xBF)) {
            *p++ = 0x1F;
            return p - output;
        }
        if (shift_state == 2 && (wParam == 0xDF || wParam == 0xDC)) {
            *p++ = 0x1C;
            return p - output;
        }
        if (shift_state == 3 && wParam == 0xDE) {
            *p++ = 0x1E;               /* Ctrl-~ == Ctrl-^ in xterm at least */
            return p - output;
        }

        switch (wParam) {
            bool consumed_alt;

          case VK_NUMPAD0: keypad_key = '0'; goto numeric_keypad;
          case VK_NUMPAD1: keypad_key = '1'; goto numeric_keypad;
          case VK_NUMPAD2: keypad_key = '2'; goto numeric_keypad;
          case VK_NUMPAD3: keypad_key = '3'; goto numeric_keypad;
          case VK_NUMPAD4: keypad_key = '4'; goto numeric_keypad;
          case VK_NUMPAD5: keypad_key = '5'; goto numeric_keypad;
          case VK_NUMPAD6: keypad_key = '6'; goto numeric_keypad;
          case VK_NUMPAD7: keypad_key = '7'; goto numeric_keypad;
          case VK_NUMPAD8: keypad_key = '8'; goto numeric_keypad;
          case VK_NUMPAD9: keypad_key = '9'; goto numeric_keypad;
          case VK_DECIMAL: keypad_key = '.'; goto numeric_keypad;
          case VK_ADD: keypad_key = '+'; goto numeric_keypad;
          case VK_SUBTRACT: keypad_key = '-'; goto numeric_keypad;
          case VK_MULTIPLY: keypad_key = '*'; goto numeric_keypad;
          case VK_DIVIDE: keypad_key = '/'; goto numeric_keypad;
          case VK_EXECUTE: keypad_key = 'G'; goto numeric_keypad;
            /* also the case for VK_RETURN below can sometimes come here */
          numeric_keypad:
            /* Left Alt overrides all numeric keypad usage to act as
             * numeric character code input */
            if (left_alt) {
                if (keypad_key >= '0' && keypad_key <= '9')
                    wgs->alt_numberpad_accumulator =
                        wgs->alt_numberpad_accumulator * 10 + keypad_key - '0';
                else
                    wgs->alt_numberpad_accumulator = 0;
                break;
            }

            {
                int nchars = format_numeric_keypad_key(
                    (char *)p, wgs->term, keypad_key,
                    shift_state & 1, shift_state & 2);
                if (!nchars) {
                    /*
                     * If we didn't get an escape sequence out of the
                     * numeric keypad key, then that must be because
                     * we're in Num Lock mode without application
                     * keypad enabled. In that situation we leave this
                     * keypress to the ToUnicode/ToAsciiEx handler
                     * below, which will translate it according to the
                     * appropriate keypad layout (e.g. so that what a
                     * Brit thinks of as keypad '.' can become ',' in
                     * the German layout).
                     *
                     * An exception is the keypad Return key: if we
                     * didn't get an escape sequence for that, we
                     * treat it like ordinary Return, taking into
                     * account Telnet special new line codes and
                     * config options.
                     */
                    if (keypad_key == '\r')
                        goto ordinary_return_key;
                    break;
                }

                p += nchars;
                return p - output;
            }

            int fkey_number;
          case VK_F1: fkey_number = 1; goto numbered_function_key;
          case VK_F2: fkey_number = 2; goto numbered_function_key;
          case VK_F3: fkey_number = 3; goto numbered_function_key;
          case VK_F4: fkey_number = 4; goto numbered_function_key;
          case VK_F5: fkey_number = 5; goto numbered_function_key;
          case VK_F6: fkey_number = 6; goto numbered_function_key;
          case VK_F7: fkey_number = 7; goto numbered_function_key;
          case VK_F8: fkey_number = 8; goto numbered_function_key;
          case VK_F9: fkey_number = 9; goto numbered_function_key;
          case VK_F10: fkey_number = 10; goto numbered_function_key;
          case VK_F11: fkey_number = 11; goto numbered_function_key;
          case VK_F12: fkey_number = 12; goto numbered_function_key;
          case VK_F13: fkey_number = 13; goto numbered_function_key;
          case VK_F14: fkey_number = 14; goto numbered_function_key;
          case VK_F15: fkey_number = 15; goto numbered_function_key;
          case VK_F16: fkey_number = 16; goto numbered_function_key;
          case VK_F17: fkey_number = 17; goto numbered_function_key;
          case VK_F18: fkey_number = 18; goto numbered_function_key;
          case VK_F19: fkey_number = 19; goto numbered_function_key;
          case VK_F20: fkey_number = 20; goto numbered_function_key;
          numbered_function_key:
            consumed_alt = false;
            p += format_function_key((char *)p, wgs->term, fkey_number,
                                     shift_state & 1, shift_state & 2,
                                     left_alt, &consumed_alt);
            if (consumed_alt) {
                /* supersedes the usual prefixing of Esc */
                p -= 1;
                memmove(output, output + 1, p - output);
            }
            return p - output;

            SmallKeypadKey sk_key;
          case VK_HOME: sk_key = SKK_HOME; goto small_keypad_key;
          case VK_END: sk_key = SKK_END; goto small_keypad_key;
          case VK_INSERT: sk_key = SKK_INSERT; goto small_keypad_key;
          case VK_DELETE: sk_key = SKK_DELETE; goto small_keypad_key;
          case VK_PRIOR: sk_key = SKK_PGUP; goto small_keypad_key;
          case VK_NEXT: sk_key = SKK_PGDN; goto small_keypad_key;
          small_keypad_key:
            /* These keys don't generate terminal input with Ctrl */
            if (shift_state & 2)
                break;

            consumed_alt = false;
            p += format_small_keypad_key((char *)p, wgs->term, sk_key,
                                         shift_state & 1, shift_state & 2,
                                         left_alt, &consumed_alt);
            if (consumed_alt) {
                /* supersedes the usual prefixing of Esc */
                p -= 1;
                memmove(output, output + 1, p - output);
            }
            return p - output;

            char xkey;
          case VK_UP: xkey = 'A'; goto arrow_key;
          case VK_DOWN: xkey = 'B'; goto arrow_key;
          case VK_RIGHT: xkey = 'C'; goto arrow_key;
          case VK_LEFT: xkey = 'D'; goto arrow_key;
          case VK_CLEAR: xkey = 'G'; goto arrow_key; /* close enough */
          arrow_key:
            consumed_alt = false;
            p += format_arrow_key((char *)p, wgs->term, xkey, shift_state & 1,
                                  shift_state & 2, left_alt, &consumed_alt);
            if (consumed_alt) {
                /* supersedes the usual prefixing of Esc */
                p -= 1;
                memmove(output, output + 1, p - output);
            }
            return p - output;

          case VK_RETURN:
            if (HIWORD(lParam) & KF_EXTENDED) {
                keypad_key = '\r';
                goto numeric_keypad;
            }
          ordinary_return_key:
            if (shift_state == 0 && wgs->term->cr_lf_return) {
                *p++ = '\r';
                *p++ = '\n';
                return p - output;
            } else {
                *p++ = 0x0D;
                *p++ = 0;
                return -2;
            }
        }
    }

    /* Okay we've done everything interesting; let windows deal with
     * the boring stuff */
    {
        bool capsOn = false;

        /* helg: clear CAPS LOCK state if caps lock switches to cyrillic */
        if (keystate[VK_CAPITAL] != 0 &&
            conf_get_bool(wgs->conf, CONF_xlat_capslockcyr)) {
            capsOn = !left_alt;
            keystate[VK_CAPITAL] = 0;
        }

        wchar_t keys_unicode[3];

        /* XXX how do we know what the max size of the keys array should
         * be is? There's indication on MS' website of an Inquire/InquireEx
         * functioning returning a KBINFO structure which tells us. */
        if (osPlatformId == VER_PLATFORM_WIN32_NT && p_ToUnicodeEx) {
            r = p_ToUnicodeEx(wParam, scan, keystate, keys_unicode,
                              lenof(keys_unicode), 0, kbd_layout);
        } else {
            /* XXX 'keys' parameter is declared in MSDN documentation as
             * 'LPWORD lpChar'.
             * The experience of a French user indicates that on
             * Win98, WORD[] should be passed in, but on Win2K, it should
             * be BYTE[]. German WinXP and my Win2K with "US International"
             * driver corroborate this.
             * Experimentally I've conditionalised the behaviour on the
             * Win9x/NT split, but I suspect it's worse than that.
             * See wishlist item `win-dead-keys' for more horrible detail
             * and speculations. */
            int i;
            WORD keys[3];
            BYTE keysb[3];
            r = ToAsciiEx(wParam, scan, keystate, keys, 0, kbd_layout);
            if (r > 0) {
                for (i = 0; i < r; i++) {
                    keysb[i] = (BYTE)keys[i];
                }
                MultiByteToWideChar(CP_ACP, 0, (LPCSTR)keysb, r,
                                    keys_unicode, lenof(keys_unicode));
            }
        }
#ifdef SHOW_TOASCII_RESULT
        if (r == 1 && !key_down) {
            if (wgs->alt_numberpad_accumulator) {
                if (in_utf(term) || ucsdata.dbcs_screenfont)
                    debug(", (U+%04x)", wgs->alt_numberpad_accumulator);
                else
                    debug(", LCH(%d)", wgs->alt_numberpad_accumulator);
            } else {
                debug(", ACH(%d)", keys_unicode[0]);
            }
        } else if (r > 0) {
            int r1;
            debug(", ASC(");
            for (r1 = 0; r1 < r; r1++) {
                debug("%s%d", r1 ? "," : "", keys_unicode[r1]);
            }
            debug(")");
        }
#endif
        if (r > 0) {
            WCHAR keybuf;

            p = output;
            for (i = 0; i < r; i++) {
                wchar_t wch = keys_unicode[i];

                if (wgs->compose_state == 2 && wch >= ' ' && wch < 0x80) {
                    wgs->compose_char = wch;
                    wgs->compose_state++;
                    continue;
                }
                if (wgs->compose_state == 3 && wch >= ' ' && wch < 0x80) {
                    int nc;
                    wgs->compose_state = 0;

                    if ((nc = check_compose(wgs->compose_char, wch)) == -1) {
                        MessageBeep(MB_ICONHAND);
                        return 0;
                    }
                    keybuf = nc;
                    term_keyinputw(wgs->term, &keybuf, 1);
                    continue;
                }

                wgs->compose_state = 0;

                if (!key_down) {
                    if (wgs->alt_numberpad_accumulator) {
                        if (in_utf(wgs->term) ||
                            wgs->ucsdata.dbcs_screenfont) {
                            keybuf = wgs->alt_numberpad_accumulator;
                            term_keyinputw(wgs->term, &keybuf, 1);
                        } else {
                            char ch = (char) wgs->alt_numberpad_accumulator;
                            /*
                             * We need not bother about stdin
                             * backlogs here, because in GUI PuTTY
                             * we can't do anything about it
                             * anyway; there's no means of asking
                             * Windows to hold off on KEYDOWN
                             * messages. We _have_ to buffer
                             * everything we're sent.
                             */
                            term_keyinput(wgs->term, -1, &ch, 1);
                        }
                        wgs->alt_numberpad_accumulator = 0;
                    } else {
                        term_keyinputw(wgs->term, &wch, 1);
                    }
                } else {
                    if (capsOn && wch < 0x80) {
                        WCHAR cbuf[2];
                        cbuf[0] = 27;
                        cbuf[1] = xlat_uskbd2cyrllic(wch);
                        term_keyinputw(
                            wgs->term, cbuf+!left_alt, 1+!!left_alt);
                    } else {
                        WCHAR cbuf[2];
                        cbuf[0] = '\033';
                        cbuf[1] = wch;
                        term_keyinputw(
                            wgs->term, cbuf +!left_alt, 1+!!left_alt);
                    }
                }
                show_mouseptr(wgs, false);
            }

            return p - output;
        }
    }

    /*
     * ALT alone may or may not want to bring up the System menu.
     * If it's not meant to, we return 0 on presses or releases of
     * ALT, to show that we've swallowed the keystroke. Otherwise
     * we return -1, which means Windows will give the keystroke
     * its default handling (i.e. bring up the System menu).
     */
    if (wParam == VK_MENU && !conf_get_bool(main_prefs(), CONF_pref_alt_only))
        return 0;

    return -1;
}

static void wintw_set_title(TermWin *tw, const char *title, int codepage)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    wchar_t *new_window_name = dup_mb_to_wc(codepage, title);
    if (!wcscmp(new_window_name, wgs->window_name)) {
        sfree(new_window_name);
        return;
    }
    sfree(wgs->window_name);
    wgs->window_name = new_window_name;
    if (conf_get_bool(wgs->conf, CONF_win_name_always) ||
        !IsIconic(tab_frame_hwnd))
        frame_set_title(wgs);
}

static void wintw_set_icon_title(TermWin *tw, const char *title, int codepage)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    wchar_t *new_icon_name = dup_mb_to_wc(codepage, title);
    if (!wcscmp(new_icon_name, wgs->icon_name)) {
        sfree(new_icon_name);
        return;
    }
    sfree(wgs->icon_name);
    wgs->icon_name = new_icon_name;
    if (!conf_get_bool(wgs->conf, CONF_win_name_always) &&
        IsIconic(tab_frame_hwnd))
        frame_set_title(wgs);
}

static void wintw_set_scrollbar(TermWin *tw, int total, int start, int page)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    HWND sb;
    SCROLLINFO si;

    /*
     * The scrollbar belongs to a window of its own rather than to the
     * terminal, so that the frame can shorten it at the top for the tab
     * number (see pane_scrollbar). Make sure it exists before setting
     * its range, or the first update after the session starts would be
     * lost.
     */
    if (!pane_scrollbar_shown(wgs))
        return;
    sb = pane_scrollbar(wgs);
    if (!sb)
        return;

    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL | SIF_DISABLENOSCROLL;
    si.nMin = 0;
    si.nMax = total - 1;
    si.nPage = page;
    si.nPos = start;
    SetScrollInfo(sb, SB_CTL, &si, true);
}

static bool wintw_setup_draw_ctx(TermWin *tw)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    assert(!wgs->wintw_hdc);
    wgs->wintw_hdc = make_hdc(wgs);
    return wgs->wintw_hdc != NULL;
}

static void wintw_free_draw_ctx(TermWin *tw)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    assert(wgs->wintw_hdc);
    free_hdc(wgs, wgs->wintw_hdc);
    wgs->wintw_hdc = NULL;
}

/*
 * Set up the colour palette.
 */
static void init_palette(WinGuiSeat *wgs)
{
    wgs->pal = NULL;
    wgs->logpal = snew_plus(
        LOGPALETTE, (OSC4_NCOLOURS - 1) * sizeof(PALETTEENTRY));
    wgs->logpal->palVersion = 0x300;
    wgs->logpal->palNumEntries = OSC4_NCOLOURS;
    for (unsigned i = 0; i < OSC4_NCOLOURS; i++)
        wgs->logpal->palPalEntry[i].peFlags = PC_NOCOLLAPSE;
}

static void wintw_palette_set(TermWin *tw, unsigned start,
                              unsigned ncolours, const rgb *colours_in)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    assert(start <= OSC4_NCOLOURS);
    assert(ncolours <= OSC4_NCOLOURS - start);

    for (unsigned i = 0; i < ncolours; i++) {
        const rgb *in = &colours_in[i];
        PALETTEENTRY *out = &wgs->logpal->palPalEntry[i + start];
        out->peRed = in->r;
        out->peGreen = in->g;
        out->peBlue = in->b;
        wgs->colours[i + start] =
            RGB(in->r, in->g, in->b) ^ wgs->colorref_modifier;
    }

    bool got_new_palette = false;

    if (!wgs->tried_pal && conf_get_bool(wgs->conf, CONF_try_palette)) {
        HDC hdc = GetDC(wgs->term_hwnd);
        if (GetDeviceCaps(hdc, RASTERCAPS) & RC_PALETTE) {
            wgs->pal = CreatePalette(wgs->logpal);
            if (wgs->pal) {
                SelectPalette(hdc, wgs->pal, false);
                RealizePalette(hdc);
                SelectPalette(hdc, GetStockObject(DEFAULT_PALETTE), false);

                /* Convert all RGB() values in colours[] into PALETTERGB(),
                 * and ensure we stick to that later */
                wgs->colorref_modifier = PALETTERGB(0, 0, 0) ^ RGB(0, 0, 0);
                for (unsigned i = 0; i < OSC4_NCOLOURS; i++)
                    wgs->colours[i] ^= wgs->colorref_modifier;

                /* Inhibit the SetPaletteEntries call below */
                got_new_palette = true;
            }
        }
        ReleaseDC(wgs->term_hwnd, hdc);
        wgs->tried_pal = true;
    }

    if (wgs->pal && !got_new_palette) {
        /* We already had a palette, so replace the changed colours in the
         * existing one. */
        SetPaletteEntries(wgs->pal, start, ncolours,
                          wgs->logpal->palPalEntry + start);

        HDC hdc = make_hdc(wgs);
        UnrealizeObject(wgs->pal);
        RealizePalette(hdc);
        free_hdc(wgs, hdc);
    }

    if (start <= OSC4_COLOUR_bg && OSC4_COLOUR_bg < start + ncolours) {
        /* If Default Background changes, we need to ensure any space between
         * the text area and the window border is redrawn. */
        InvalidateRect(wgs->term_hwnd, NULL, true);
    }
}

void write_aclip(HWND hwnd, int clipboard, char *data, int len)
{
    HGLOBAL clipdata;
    void *lock;

    if (clipboard != CLIP_SYSTEM)
        return;

    clipdata = GlobalAlloc(GMEM_DDESHARE | GMEM_MOVEABLE, len + 1);
    if (!clipdata)
        return;
    lock = GlobalLock(clipdata);
    if (!lock)
        return;
    memcpy(lock, data, len);
    ((unsigned char *) lock)[len] = 0;
    GlobalUnlock(clipdata);

    if (OpenClipboard(hwnd)) {
        EmptyClipboard();
        SetClipboardData(CF_TEXT, clipdata);
        CloseClipboard();
    } else
        GlobalFree(clipdata);
}

typedef struct _rgbindex {
    int index;
    COLORREF ref;
} rgbindex;

int cmpCOLORREF(void *va, void *vb)
{
    COLORREF a = ((rgbindex *)va)->ref;
    COLORREF b = ((rgbindex *)vb)->ref;
    return (a < b) ? -1 : (a > b) ? +1 : 0;
}

/*
 * Note: unlike write_aclip() this will not append a nul.
 */
static void wintw_clip_write(
    TermWin *tw, int clipboard, wchar_t *data, int *attr,
    truecolour *truecolour, int len, bool must_deselect)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    HGLOBAL clipdata, clipdata2, clipdata3;
    int len2;
    void *lock, *lock2, *lock3;

    if (clipboard != CLIP_SYSTEM)
        return;

    len2 = WideCharToMultiByte(CP_ACP, 0, data, len, 0, 0, NULL, NULL);

    clipdata = GlobalAlloc(GMEM_DDESHARE | GMEM_MOVEABLE,
                           len * sizeof(wchar_t));
    clipdata2 = GlobalAlloc(GMEM_DDESHARE | GMEM_MOVEABLE, len2);

    if (!clipdata || !clipdata2) {
        if (clipdata)
            GlobalFree(clipdata);
        if (clipdata2)
            GlobalFree(clipdata2);
        return;
    }
    if (!(lock = GlobalLock(clipdata))) {
        GlobalFree(clipdata);
        GlobalFree(clipdata2);
        return;
    }
    if (!(lock2 = GlobalLock(clipdata2))) {
        GlobalUnlock(clipdata);
        GlobalFree(clipdata);
        GlobalFree(clipdata2);
        return;
    }

    memcpy(lock, data, len * sizeof(wchar_t));
    WideCharToMultiByte(CP_ACP, 0, data, len, lock2, len2, NULL, NULL);

    if (conf_get_bool(wgs->conf, CONF_rtf_paste)) {
        wchar_t unitab[256];
        strbuf *rtf = strbuf_new();
        unsigned char *tdata = (unsigned char *)lock2;
        wchar_t *udata = (wchar_t *)lock;
        int uindex = 0, tindex = 0;
        int multilen, blen, alen, i;
        char before[16], after[4];
        int fgcolour,  lastfgcolour  = -1;
        int bgcolour,  lastbgcolour  = -1;
        COLORREF fg,   lastfg = -1;
        COLORREF bg,   lastbg = -1;
        int attrBold,  lastAttrBold  = 0;
        int attrUnder, lastAttrUnder = 0;
        int palette[OSC4_NCOLOURS];
        int numcolours;
        tree234 *rgbtree = NULL;
        FontSpec *font = conf_get_fontspec(wgs->conf, CONF_font);

        get_unitab(CP_ACP, unitab, 0);

        put_fmt(
            rtf, "{\\rtf1\\ansi\\deff0{\\fonttbl\\f0\\fmodern %s;}\\f0\\fs%d",
            font->name, font->height*2);

        /*
         * Add colour palette
         * {\colortbl ;\red255\green0\blue0;\red0\green0\blue128;}
         */

        /*
         * First - Determine all colours in use
         *    o  Foregound and background colours share the same palette
         */
        if (attr) {
            memset(palette, 0, sizeof(palette));
            for (i = 0; i < (len-1); i++) {
                fgcolour = ((attr[i] & ATTR_FGMASK) >> ATTR_FGSHIFT);
                bgcolour = ((attr[i] & ATTR_BGMASK) >> ATTR_BGSHIFT);

                if (attr[i] & ATTR_REVERSE) {
                    int tmpcolour = fgcolour;   /* Swap foreground and background */
                    fgcolour = bgcolour;
                    bgcolour = tmpcolour;
                }

                if (wgs->bold_colours && (attr[i] & ATTR_BOLD)) {
                    if (fgcolour  <   8)        /* ANSI colours */
                        fgcolour +=   8;
                    else if (fgcolour >= 256)   /* Default colours */
                        fgcolour ++;
                }

                if ((attr[i] & ATTR_BLINK)) {
                    if (bgcolour  <   8)        /* ANSI colours */
                        bgcolour +=   8;
                    else if (bgcolour >= 256)   /* Default colours */
                        bgcolour ++;
                }

                palette[fgcolour]++;
                palette[bgcolour]++;
            }

            if (truecolour) {
                rgbtree = newtree234(cmpCOLORREF);
                for (i = 0; i < (len-1); i++) {
                    if (truecolour[i].fg.enabled) {
                        rgbindex *rgbp = snew(rgbindex);
                        rgbp->ref = RGB(truecolour[i].fg.r,
                                        truecolour[i].fg.g,
                                        truecolour[i].fg.b);
                        if (add234(rgbtree, rgbp) != rgbp)
                            sfree(rgbp);
                    }
                    if (truecolour[i].bg.enabled) {
                        rgbindex *rgbp = snew(rgbindex);
                        rgbp->ref = RGB(truecolour[i].bg.r,
                                        truecolour[i].bg.g,
                                        truecolour[i].bg.b);
                        if (add234(rgbtree, rgbp) != rgbp)
                            sfree(rgbp);
                    }
                }
            }

            /*
             * Next - Create a reduced palette
             */
            numcolours = 0;
            for (i = 0; i < OSC4_NCOLOURS; i++) {
                if (palette[i] != 0)
                    palette[i]  = ++numcolours;
            }

            if (rgbtree) {
                rgbindex *rgbp;
                for (i = 0; (rgbp = index234(rgbtree, i)) != NULL; i++)
                    rgbp->index = ++numcolours;
            }

            /*
             * Finally - Write the colour table
             */
            put_datapl(rtf, PTRLEN_LITERAL("{\\colortbl ;"));

            for (i = 0; i < OSC4_NCOLOURS; i++) {
                if (palette[i] != 0) {
                    const PALETTEENTRY *pe = &wgs->logpal->palPalEntry[i];
                    put_fmt(rtf, "\\red%d\\green%d\\blue%d;",
                            pe->peRed, pe->peGreen, pe->peBlue);
                }
            }
            if (rgbtree) {
                rgbindex *rgbp;
                for (i = 0; (rgbp = index234(rgbtree, i)) != NULL; i++)
                    put_fmt(rtf, "\\red%d\\green%d\\blue%d;",
                            GetRValue(rgbp->ref), GetGValue(rgbp->ref),
                            GetBValue(rgbp->ref));
            }
            put_datapl(rtf, PTRLEN_LITERAL("}"));
        }

        /*
         * We want to construct a piece of RTF that specifies the
         * same Unicode text. To do this we will read back in
         * parallel from the Unicode data in `udata' and the
         * non-Unicode data in `tdata'. For each character in
         * `tdata' which becomes the right thing in `udata' when
         * looked up in `unitab', we just copy straight over from
         * tdata. For each one that doesn't, we must WCToMB it
         * individually and produce a \u escape sequence.
         *
         * It would probably be more robust to just bite the bullet
         * and WCToMB each individual Unicode character one by one,
         * then MBToWC each one back to see if it was an accurate
         * translation; but that strikes me as a horrifying number
         * of Windows API calls so I want to see if this faster way
         * will work. If it screws up badly we can always revert to
         * the simple and slow way.
         */
        while (tindex < len2 && uindex < len &&
               tdata[tindex] && udata[uindex]) {
            if (tindex + 1 < len2 &&
                tdata[tindex] == '\r' &&
                tdata[tindex+1] == '\n') {
                tindex++;
                uindex++;
            }

            /*
             * Set text attributes
             */
            if (attr) {
                /*
                 * Determine foreground and background colours
                 */
                if (truecolour && truecolour[tindex].fg.enabled) {
                    fgcolour = -1;
                    fg = RGB(truecolour[tindex].fg.r,
                             truecolour[tindex].fg.g,
                             truecolour[tindex].fg.b);
                } else {
                    fgcolour = ((attr[tindex] & ATTR_FGMASK) >> ATTR_FGSHIFT);
                    fg = -1;
                }

                if (truecolour && truecolour[tindex].bg.enabled) {
                    bgcolour = -1;
                    bg = RGB(truecolour[tindex].bg.r,
                             truecolour[tindex].bg.g,
                             truecolour[tindex].bg.b);
                } else {
                    bgcolour = ((attr[tindex] & ATTR_BGMASK) >> ATTR_BGSHIFT);
                    bg = -1;
                }

                if (attr[tindex] & ATTR_REVERSE) {
                    int tmpcolour = fgcolour;       /* Swap foreground and background */
                    fgcolour = bgcolour;
                    bgcolour = tmpcolour;

                    COLORREF tmpref = fg;
                    fg = bg;
                    bg = tmpref;
                }

                if (wgs->bold_colours && (attr[tindex] & ATTR_BOLD) &&
                    (fgcolour >= 0)) {
                    if (fgcolour  <   8)            /* ANSI colours */
                        fgcolour +=   8;
                    else if (fgcolour >= 256)       /* Default colours */
                        fgcolour ++;
                }

                if ((attr[tindex] & ATTR_BLINK) && (bgcolour >= 0)) {
                    if (bgcolour  <   8)            /* ANSI colours */
                        bgcolour +=   8;
                    else if (bgcolour >= 256)       /* Default colours */
                        bgcolour ++;
                }

                /*
                 * Collect other attributes
                 */
                if (wgs->bold_font_mode != BOLD_NONE)
                    attrBold  = attr[tindex] & ATTR_BOLD;
                else
                    attrBold  = 0;

                attrUnder = attr[tindex] & ATTR_UNDER;

                /*
                 * Reverse video
                 *   o  If video isn't reversed, ignore colour attributes for default foregound
                 *      or background.
                 *   o  Special case where bolded text is displayed using the default foregound
                 *      and background colours - force to bolded RTF.
                 */
                if (!(attr[tindex] & ATTR_REVERSE)) {
                    if (bgcolour >= 256)            /* Default color */
                        bgcolour  = -1;             /* No coloring */

                    if (fgcolour >= 256) {          /* Default colour */
                        if (wgs->bold_colours && (fgcolour & 1) &&
                            bgcolour == -1)
                            attrBold = ATTR_BOLD;   /* Emphasize text with bold attribute */

                        fgcolour  = -1;             /* No coloring */
                    }
                }

                /*
                 * Write RTF text attributes
                 */
                if ((lastfgcolour != fgcolour) || (lastfg != fg)) {
                    lastfgcolour  = fgcolour;
                    lastfg        = fg;
                    if (fg == -1) {
                        put_fmt(rtf, "\\cf%d ",
                                (fgcolour >= 0) ? palette[fgcolour] : 0);
                    } else {
                        rgbindex rgb, *rgbp;
                        rgb.ref = fg;
                        if ((rgbp = find234(rgbtree, &rgb, NULL)) != NULL)
                            put_fmt(rtf, "\\cf%d ", rgbp->index);
                    }
                }

                if ((lastbgcolour != bgcolour) || (lastbg != bg)) {
                    lastbgcolour  = bgcolour;
                    lastbg        = bg;
                    if (bg == -1)
                        put_fmt(rtf, "\\highlight%d ",
                                (bgcolour >= 0) ? palette[bgcolour] : 0);
                    else {
                        rgbindex rgb, *rgbp;
                        rgb.ref = bg;
                        if ((rgbp = find234(rgbtree, &rgb, NULL)) != NULL)
                            put_fmt(rtf, "\\highlight%d ", rgbp->index);
                    }
                }

                if (lastAttrBold != attrBold) {
                    lastAttrBold  = attrBold;
                    put_datapl(rtf, attrBold ?
                               PTRLEN_LITERAL("\\b ") :
                               PTRLEN_LITERAL("\\b0 "));
                }

                if (lastAttrUnder != attrUnder) {
                    lastAttrUnder  = attrUnder;
                    put_datapl(rtf, attrUnder ?
                               PTRLEN_LITERAL("\\ul ") :
                               PTRLEN_LITERAL("\\ulnone "));
                }
            }

            if (unitab[tdata[tindex]] == udata[uindex]) {
                multilen = 1;
                before[0] = '\0';
                after[0] = '\0';
                blen = alen = 0;
            } else {
                multilen = WideCharToMultiByte(CP_ACP, 0, unitab+uindex, 1,
                                               NULL, 0, NULL, NULL);
                if (multilen != 1) {
                    blen = sprintf(before, "{\\uc%d\\u%d", (int)multilen,
                                   (int)udata[uindex]);
                    alen = 1; strcpy(after, "}");
                } else {
                    blen = sprintf(before, "\\u%d", (int)udata[uindex]);
                    alen = 0; after[0] = '\0';
                }
            }
            assert(tindex + multilen <= len2);

            put_data(rtf, before, blen);
            for (i = 0; i < multilen; i++) {
                if (tdata[tindex+i] == '\\' ||
                    tdata[tindex+i] == '{' ||
                    tdata[tindex+i] == '}') {
                    put_byte(rtf, '\\');
                    put_byte(rtf, tdata[tindex+i]);
                } else if (tdata[tindex+i] == 0x0D || tdata[tindex+i] == 0x0A) {
                    put_datapl(rtf, PTRLEN_LITERAL("\\par\r\n"));
                } else if (tdata[tindex+i] > 0x7E || tdata[tindex+i] < 0x20) {
                    put_fmt(rtf, "\\'%02x", tdata[tindex+i]);
                } else {
                    put_byte(rtf, tdata[tindex+i]);
                }
            }
            put_data(rtf, after, alen);

            tindex += multilen;
            uindex++;
        }

        put_datapl(rtf, PTRLEN_LITERAL("}\0\0")); /* Terminate RTF stream */

        clipdata3 = GlobalAlloc(GMEM_DDESHARE | GMEM_MOVEABLE, rtf->len);
        if (clipdata3 && (lock3 = GlobalLock(clipdata3)) != NULL) {
            memcpy(lock3, rtf->u, rtf->len);
            GlobalUnlock(clipdata3);
        }
        strbuf_free(rtf);

        if (rgbtree) {
            rgbindex *rgbp;
            while ((rgbp = delpos234(rgbtree, 0)) != NULL)
                sfree(rgbp);
            freetree234(rgbtree);
        }
    } else
        clipdata3 = NULL;

    GlobalUnlock(clipdata);
    GlobalUnlock(clipdata2);

    if (!must_deselect)
        SendMessage(wgs->term_hwnd, WM_IGNORE_CLIP, true, 0);

    if (OpenClipboard(wgs->term_hwnd)) {
        EmptyClipboard();
        SetClipboardData(CF_UNICODETEXT, clipdata);
        SetClipboardData(CF_TEXT, clipdata2);
        if (clipdata3)
            SetClipboardData(RegisterClipboardFormat(CF_RTF), clipdata3);
        CloseClipboard();
    } else {
        GlobalFree(clipdata);
        GlobalFree(clipdata2);
    }

    if (!must_deselect)
        SendMessage(wgs->term_hwnd, WM_IGNORE_CLIP, false, 0);
}

static DWORD WINAPI clipboard_read_threadfunc(void *param)
{
    HWND hwnd = (HWND)param;
    HGLOBAL clipdata;

    if (OpenClipboard(NULL)) {
        if ((clipdata = GetClipboardData(CF_UNICODETEXT))) {
            SendMessage(hwnd, WM_GOT_CLIPDATA,
                        (WPARAM)true, (LPARAM)clipdata);
        } else if ((clipdata = GetClipboardData(CF_TEXT))) {
            SendMessage(hwnd, WM_GOT_CLIPDATA,
                        (WPARAM)false, (LPARAM)clipdata);
        }
        CloseClipboard();
    }

    return 0;
}

static void process_clipdata(WinGuiSeat *wgs, HGLOBAL clipdata, bool unicode)
{
    wchar_t *clipboard_contents = NULL;
    size_t clipboard_length = 0;

    if (unicode) {
        wchar_t *p = GlobalLock(clipdata);
        wchar_t *p2;

        if (p) {
            /* Unwilling to rely on Windows having wcslen() */
            for (p2 = p; *p2; p2++);
            clipboard_length = p2 - p;
            clipboard_contents = snewn(clipboard_length + 1, wchar_t);
            memcpy(clipboard_contents, p, clipboard_length * sizeof(wchar_t));
            clipboard_contents[clipboard_length] = L'\0';
            term_do_paste(wgs->term, clipboard_contents, clipboard_length);
        }
    } else {
        char *s = GlobalLock(clipdata);
        int i;

        if (s) {
            i = MultiByteToWideChar(CP_ACP, 0, s, strlen(s) + 1, 0, 0);
            clipboard_contents = snewn(i, wchar_t);
            MultiByteToWideChar(CP_ACP, 0, s, strlen(s) + 1,
                                clipboard_contents, i);
            clipboard_length = i - 1;
            clipboard_contents[clipboard_length] = L'\0';
            term_do_paste(wgs->term, clipboard_contents, clipboard_length);
        }
    }

    sfree(clipboard_contents);
}

static void wintw_clip_request_paste(TermWin *tw, int clipboard)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    assert(clipboard == CLIP_SYSTEM);

    /*
     * I always thought pasting was synchronous in Windows; the
     * clipboard access functions certainly _look_ synchronous,
     * unlike the X ones. But in fact it seems that in some
     * situations the contents of the clipboard might not be
     * immediately available, and the clipboard-reading functions
     * may block. This leads to trouble if the application
     * delivering the clipboard data has to get hold of it by -
     * for example - talking over a network connection which is
     * forwarded through this very PuTTY.
     *
     * Hence, we spawn a subthread to read the clipboard, and do
     * our paste when it's finished. The thread will send a
     * message back to our main window when it terminates, and
     * that tells us it's OK to paste.
     */
    DWORD in_threadid; /* required for Win9x */
    HANDLE hThread = CreateThread(NULL, 0, clipboard_read_threadfunc,
                                  wgs->term_hwnd, 0, &in_threadid);
    if (hThread)
        CloseHandle(hThread);          /* we don't need the thread handle */
}

/*
 * Print a modal (Really Bad) message box and perform a fatal exit.
 */
void modalfatalbox(const char *fmt, ...)
{
    va_list ap;
    char *message, *title;

    va_start(ap, fmt);
    message = dupvprintf(fmt, ap);
    va_end(ap);
    show_mouseptr(NULL, true);
    title = dupprintf("%s Fatal Error", appname);
    MessageBox(find_window_for_msgbox(), message, title,
               MB_SYSTEMMODAL | MB_ICONERROR | MB_OK);
    sfree(message);
    sfree(title);
    cleanup_exit(1);
}

/*
 * Print a message box and don't close the connection.
 */
void nonfatal(const char *fmt, ...)
{
    va_list ap;
    char *message, *title;

    va_start(ap, fmt);
    message = dupvprintf(fmt, ap);
    va_end(ap);
    show_mouseptr(NULL, true);
    title = dupprintf("%s Error", appname);
    MessageBox(find_window_for_msgbox(), message, title, MB_ICONERROR | MB_OK);
    sfree(message);
    sfree(title);
}

static bool flash_window_ex(WinGuiSeat *wgs, DWORD dwFlags,
                            UINT uCount, DWORD dwTimeout)
{
    if (p_FlashWindowEx) {
        FLASHWINFO fi;
        fi.cbSize = sizeof(fi);
        fi.hwnd = wgs->term_hwnd;
        fi.dwFlags = dwFlags;
        fi.uCount = uCount;
        fi.dwTimeout = dwTimeout;
        return (*p_FlashWindowEx)(&fi);
    }
    else
        return false; /* shrug */
}

/*
 * Timer for platforms where we must maintain window flashing manually
 * (e.g., Win95).
 */
static void flash_window_timer(void *vctx, unsigned long now)
{
    WinGuiSeat *wgs = (WinGuiSeat *)vctx;
    if (wgs->flashing && now == wgs->next_flash) {
        flash_window(wgs, 1);
    }
}

/*
 * Manage window caption / taskbar flashing, if enabled.
 * 0 = stop, 1 = maintain, 2 = start
 */
static void flash_window(WinGuiSeat *wgs, int mode)
{
    int beep_ind = conf_get_int(wgs->conf, CONF_beep_ind);
    if ((mode == 0) || (beep_ind == B_IND_DISABLED)) {
        /* stop */
        if (wgs->flashing) {
            wgs->flashing = false;
            if (p_FlashWindowEx)
                flash_window_ex(wgs, FLASHW_STOP, 0, 0);
            else
                FlashWindow(wgs->term_hwnd, false);
        }

    } else if (mode == 2) {
        /* start */
        if (!wgs->flashing) {
            wgs->flashing = true;
            if (p_FlashWindowEx) {
                /* For so-called "steady" mode, we use uCount=2, which
                 * seems to be the traditional number of flashes used
                 * by user notifications (e.g., by Explorer).
                 * uCount=0 appears to enable continuous flashing, per
                 * "flashing" mode, although I haven't seen this
                 * documented. */
                flash_window_ex(wgs, FLASHW_ALL | FLASHW_TIMER,
                                (beep_ind == B_IND_FLASH ? 0 : 2),
                                0 /* system cursor blink rate */);
                /* No need to schedule timer */
            } else {
                FlashWindow(wgs->term_hwnd, true);
                wgs->next_flash = schedule_timer(450, flash_window_timer, wgs);
            }
        }

    } else if ((mode == 1) && (beep_ind == B_IND_FLASH)) {
        /* maintain */
        if (wgs->flashing && !p_FlashWindowEx) {
            FlashWindow(wgs->term_hwnd, true);    /* toggle */
            wgs->next_flash = schedule_timer(450, flash_window_timer, wgs);
        }
    }
}

/*
 * Beep.
 */
static void wintw_bell(TermWin *tw, int mode)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (mode == BELL_DEFAULT) {
        /*
         * For MessageBeep style bells, we want to be careful of
         * timing, because they don't have the nice property of
         * PlaySound bells that each one cancels the previous
         * active one. So we limit the rate to one per 50ms or so.
         */
        long beepdiff;

        beepdiff = GetTickCount() - wgs->last_beep_time;
        if (beepdiff >= 0 && beepdiff < 50)
            return;
        MessageBeep(MB_OK);
        /*
         * The above MessageBeep call takes time, so we record the
         * time _after_ it finishes rather than before it starts.
         */
        wgs->last_beep_time = GetTickCount();
    } else if (mode == BELL_WAVEFILE) {
        Filename *bell_wavefile = conf_get_filename(
            wgs->conf, CONF_bell_wavefile);
        bool success = (
            p_PlaySoundW ? p_PlaySoundW(bell_wavefile->wpath, NULL,
                                        SND_ASYNC | SND_FILENAME) :
            p_PlaySoundA ? p_PlaySoundA(bell_wavefile->cpath, NULL,
                                        SND_ASYNC | SND_FILENAME) : false);
        if (!success) {
            char *buf, *otherbuf;
            show_mouseptr(wgs, true);
            buf = dupprintf(
                "Unable to play sound file\n%s\nUsing default sound instead",
                bell_wavefile->utf8path);
            otherbuf = dupprintf("%s Sound Error", appname);
            message_box(wgs->term_hwnd, buf, otherbuf,
                        MB_OK | MB_ICONEXCLAMATION, true, 0);
            sfree(buf);
            sfree(otherbuf);
            conf_set_int(wgs->conf, CONF_beep, BELL_DEFAULT);
        }
    } else if (mode == BELL_PCSPEAKER) {
        long beepdiff;

        beepdiff = GetTickCount() - wgs->last_beep_time;
        if (beepdiff >= 0 && beepdiff < 50)
            return;

        /*
         * We must beep in different ways depending on whether this
         * is a 95-series or NT-series OS.
         */
        if (osPlatformId == VER_PLATFORM_WIN32_NT)
            Beep(800, 100);
        else
            MessageBeep(-1);
        wgs->last_beep_time = GetTickCount();
    }
    /* Otherwise, either visual bell or disabled; do nothing here */
    if (!wgs->term->has_focus) {
        flash_window(wgs, 2);               /* start */
    }
}

/*
 * Minimise or restore the window in response to a server-side
 * request.
 */
static void wintw_set_minimised(TermWin *tw, bool minimised)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (IsIconic(wgs->term_hwnd)) {
        if (!minimised)
            ShowWindow(wgs->term_hwnd, SW_RESTORE);
    } else {
        if (minimised)
            ShowWindow(wgs->term_hwnd, SW_MINIMIZE);
    }
}

/*
 * Move the window in response to a server-side request.
 */
static void wintw_move(TermWin *tw, int x, int y)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    int resize_action = conf_get_int(wgs->conf, CONF_resize_action);
    if (resize_action == RESIZE_DISABLED ||
        resize_action == RESIZE_FONT ||
        IsZoomed(wgs->term_hwnd))
        return;

    SetWindowPos(wgs->term_hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

/*
 * Move the window to the top or bottom of the z-order in response
 * to a server-side request.
 */
static void wintw_set_zorder(TermWin *tw, bool top)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (conf_get_bool(main_prefs(), CONF_pref_always_on_top))
        return;                        /* ignore */
    SetWindowPos(wgs->term_hwnd, top ? HWND_TOP : HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE);
}

/*
 * Refresh the window in response to a server-side request.
 */
static void wintw_refresh(TermWin *tw)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    InvalidateRect(wgs->term_hwnd, NULL, true);
}

/*
 * Maximise or restore the window in response to a server-side
 * request.
 */
static void wintw_set_maximised(TermWin *tw, bool maximised)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (IsZoomed(wgs->term_hwnd)) {
        if (!maximised)
            ShowWindow(wgs->term_hwnd, SW_RESTORE);
    } else {
        if (maximised)
            ShowWindow(wgs->term_hwnd, SW_MAXIMIZE);
    }
}

/*
 * See if we're in full-screen mode. Full screen is a property of the
 * frame (the terminal windows are children of it and fill it), so every
 * tab is in or out of full screen together.
 */
static bool is_full_screen(WinGuiSeat *wgs)
{
    return g_is_full_screen;
}

/* Get a MONITORINFO structure for the nearest available monitor, if the
 * multimon API is available and returns success. Shared subroutine between
 * get_fullscreen_rect() and get_workingarea_rect(). */
static bool get_monitor_info(WinGuiSeat *wgs, MONITORINFO *mi)
{
#if defined(MONITOR_DEFAULTTONEAREST) && !defined(NO_MULTIMON)
    if (p_GetMonitorInfoA && p_MonitorFromWindow) {
        HMONITOR mon;
        /*
         * Once the frame exists it is the window that is actually
         * placed on a monitor, so use it in preference to the terminal
         * child (which is sized to the frame's client area).
         */
        HWND hwnd = tab_frame_hwnd ? tab_frame_hwnd :
            (wgs ? wgs->term_hwnd : NULL);
        mon = p_MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        mi->cbSize = sizeof(*mi);
        p_GetMonitorInfoA(mon, mi);
        return true;
    }
#endif
    return false;
}


/*
 * Is the mouse pointer in the top left hand pixel of the monitor the
 * frame is on?
 *
 * This is the hotspot that brings up the frame's system menu when the
 * frame has no title bar, i.e. in full screen: unmodified PuTTY offers
 * the same corner for the same purpose, so that the menu - and with it
 * a way back out of full screen - is still reachable without any
 * window furniture. The test is for the monitor's corner pixel rather
 * than a small box, so that it cannot steal clicks from the first tab,
 * which in full screen also starts at the top left of the screen.
 *
 * The cursor position is returned in *pt, which the caller passes on to
 * the system menu so that it pops up under the mouse.
 */
static bool frame_corner_hotspot(POINT *pt)
{
    MONITORINFO mi;

    GetCursorPos(pt);

    if (get_monitor_info(frame_current_seat(), &mi))
        return mi.rcMonitor.left == pt->x && mi.rcMonitor.top == pt->y;

    /* No multi-monitor support: the only corner there is is (0,0). */
    return pt->x == 0 && pt->y == 0;
}

/* Get the rect/size of a full-screen window on the nearest available
 * monitor in multimon systems; default to something sensible if only
 * one monitor is present. */
static bool get_fullscreen_rect(WinGuiSeat *wgs, RECT *ss)
{
#if defined(MONITOR_DEFAULTTONEAREST) && !defined(NO_MULTIMON)
    MONITORINFO mi;
    if (get_monitor_info(wgs, &mi)) {
        /* structure copy */
        *ss = mi.rcMonitor;
        return true;
    }
#endif
/* could also use code like this:
        ss->left = ss->top = 0;
        ss->right = GetSystemMetrics(SM_CXSCREEN);
        ss->bottom = GetSystemMetrics(SM_CYSCREEN);
*/
    return GetClientRect(GetDesktopWindow(), ss);
}


/* Similar to get_fullscreen_rect, but retrieves the working area of the
 * monitor (minus the taskbar) instead of its full extent. */
static bool get_workingarea_rect(WinGuiSeat *wgs, RECT *ss)
{
#if defined(MONITOR_DEFAULTTONEAREST) && !defined(NO_MULTIMON)
    MONITORINFO mi;
    if (get_monitor_info(wgs, &mi)) {
        /* structure copy */
        *ss = mi.rcWork;
        return true;
    }
#endif
    /* Fallback is the same as get_monitor_rect, which is good _enough_:
     * if the window overlaps the taskbar, that's not too bad a failure. */
    return GetClientRect(GetDesktopWindow(), ss);
}


/*
 * The seat whose configuration a frame-level operation should read: the
 * active tab's, falling back to the first one.
 */
static WinGuiSeat *frame_current_seat(void)
{
    if (!tab_list)
        return NULL;
    if (tab_active >= 0 && tab_active < tab_count)
        return tab_list[tab_active];
    if (tab_count > 0)
        return tab_list[0];
    return NULL;
}

/*
 * Tick or untick the Full Screen item in the frame's system menu and in
 * every tab's system and context menus.
 */
static void frame_check_fullscreen_item(bool checked)
{
    HMENU sm;
    DWORD flags = checked ? MF_CHECKED : MF_UNCHECKED;
    int i, j;

    if (tab_frame_hwnd) {
        sm = GetSystemMenu(tab_frame_hwnd, false);
        if (sm)
            CheckMenuItem(sm, IDM_FULLSCREEN, flags);
    }

    for (i = 0; i < tab_count; i++)
        for (j = 0; j < lenof(tab_list[i]->popup_menus); j++)
            if (tab_list[i]->popup_menus[j].menu)
                CheckMenuItem(tab_list[i]->popup_menus[j].menu,
                              IDM_FULLSCREEN, flags);
}

/*
 * (Re)apply the scroll-bar setting to every session. Each session's
 * scrollbar is a window of its own (see pane_scrollbar), so whether it
 * is on show - and whether the terminal has to give up the column it
 * occupies - is part of the frame's layout. Going full screen switches
 * the sessions over to the "scrollbar in fullscreen" option, so this has
 * to be redone whenever that mode changes.
 */
static void frame_sync_scrollbars(void)
{
    tab_relayout();
}

/*
 * Go full screen: take the frame's window furniture off and stretch it
 * over the whole monitor, taskbar and all, leaving the terminals to fill
 * what is left. The frame's old style and placement are remembered so
 * that clear_full_screen can restore them.
 */
static void make_full_screen(WinGuiSeat *wgs)
{
    DWORD style;
    RECT ss;

    if (g_is_full_screen)
        return;

    /* Remember how the frame was before any of this. */
    g_saved_frame_style = GetWindowLongPtr(tab_frame_hwnd, GWL_STYLE);
    g_saved_placement.length = sizeof(g_saved_placement);
    GetWindowPlacement(tab_frame_hwnd, &g_saved_placement);
    g_is_full_screen = true;

    /*
     * Remove the window furniture. WS_MAXIMIZEBOX goes too, so that the
     * system menu cannot offer to "maximise" a window that is already
     * using the whole screen.
     */
    style = g_saved_frame_style &
        ~(WS_CAPTION | WS_BORDER | WS_THICKFRAME | WS_MAXIMIZEBOX);
    SetWindowLongPtr(tab_frame_hwnd, GWL_STYLE, style);

    /*
     * A maximised window ignores explicit sizes, so drop out of the
     * maximised state first. The saved placement records that it was
     * maximised, so leaving full screen puts it back that way.
     */
    if (IsZoomed(tab_frame_hwnd))
        ShowWindow(tab_frame_hwnd, SW_RESTORE);

    /* Cover the monitor itself, not just the working area. */
    get_fullscreen_rect(wgs, &ss);
    SetWindowPos(tab_frame_hwnd, HWND_TOP, ss.left, ss.top,
                 ss.right - ss.left, ss.bottom - ss.top,
                 SWP_FRAMECHANGED | SWP_NOACTIVATE);

    frame_sync_scrollbars();
    tab_relayout();
    frame_check_fullscreen_item(true);
}

/*
 * Clear the full-screen attributes, putting the frame back where and
 * how it was.
 */
static void clear_full_screen(WinGuiSeat *wgs)
{
    if (!g_is_full_screen)
        return;

    g_is_full_screen = false;

    /* Reinstate the window furniture. */
    SetWindowLongPtr(tab_frame_hwnd, GWL_STYLE, g_saved_frame_style);
    SetWindowPos(tab_frame_hwnd, NULL, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);

    /* And put it back where it was, maximised or not as before. */
    SetWindowPlacement(tab_frame_hwnd, &g_saved_placement);

    frame_sync_scrollbars();
    tab_relayout();
    frame_check_fullscreen_item(false);
}

/*
 * Toggle full-screen mode.
 */
static void flip_full_screen(WinGuiSeat *wgs)
{
    if (g_is_full_screen)
        clear_full_screen(wgs);
    else
        make_full_screen(wgs);
}

static size_t win_seat_output(Seat *seat, SeatOutputType type,
                              const void *data, size_t len)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    return term_data(wgs->term, data, len);
}

static void wintw_unthrottle(TermWin *tw, size_t bufsize)
{
    WinGuiSeat *wgs = container_of(tw, WinGuiSeat, termwin);
    if (wgs->backend)
        backend_unthrottle(wgs->backend, bufsize);
}

static bool win_seat_eof(Seat *seat)
{
    return true;   /* do respond to incoming EOF with outgoing */
}

/*
 * If the session settings contain a password (the Password box in
 * Connection/Data), use it to answer the server's password prompt, so
 * that the user doesn't have to be asked for it. This is the same idea
 * as the -pw command-line option, except that the password comes from
 * the saved session.
 *
 * We only do this once per connection: if the configured password is
 * out of date and the server rejects it, the user gets the normal
 * interactive prompt rather than being stuck in a loop.
 */
static SeatPromptResult win_seat_configured_password(WinGuiSeat *wgs,
                                                     prompts_t *p)
{
    const char *password, *use;
    char *decrypted = NULL;
    bool ok = true;

    if (wgs->tried_configured_password || !wgs->conf)
        return SPR_INCOMPLETE;

    password = conf_get_str(wgs->conf, CONF_password);
    if (!*password)
        return SPR_INCOMPLETE;

    /*
     * Only answer a prompt we can recognise as a request for a
     * password: a single question, not echoed, and destined for the
     * server. (This is the same test that the -pw option uses.)
     */
    if (p->n_prompts != 1 || p->prompts[0]->echo || !p->to_server)
        return SPR_INCOMPLETE;

    /*
     * The stored password is normally encrypted with the local secret
     * key; decrypt it now, at the moment we actually need it to log
     * in. If we can't (e.g. the session file came from another
     * machine, so we don't have its key), don't try to connect with
     * nonsense: fall back to the interactive password prompt.
     */
    use = password;
    if (local_secret_is_encrypted(password)) {
        decrypted = local_secret_decrypt(password);
        if (!decrypted)
            ok = false;
        else
            use = decrypted;
    }

    if (ok) {
        wgs->tried_configured_password = true;
        prompt_set_result(p->prompts[0], use);
    }

    if (decrypted)
        burnstr(decrypted);

    return ok ? SPR_OK : SPR_INCOMPLETE;
}

static SeatPromptResult win_seat_get_userpass_input(Seat *seat, prompts_t *p)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    SeatPromptResult spr;
    spr = cmdline_get_passwd_input(p, &wgs->cmdline_get_passwd_state, true);
    if (spr.kind == SPRK_INCOMPLETE)
        spr = win_seat_configured_password(wgs, p);
    if (spr.kind == SPRK_INCOMPLETE)
        spr = term_get_userpass_input(wgs->term, p);
    return spr;
}

static void win_seat_set_trust_status(Seat *seat, bool trusted)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    term_set_trust_status(wgs->term, trusted);
}

static bool win_seat_can_set_trust_status(Seat *seat)
{
    return true;
}

static bool win_seat_get_cursor_position(Seat *seat, int *x, int *y)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    term_get_cursor_position(wgs->term, x, y);
    return true;
}

static bool win_seat_get_window_pixel_size(Seat *seat, int *x, int *y)
{
    WinGuiSeat *wgs = container_of(seat, WinGuiSeat, seat);
    RECT r;
    GetWindowRect(wgs->term_hwnd, &r);
    *x = r.right - r.left;
    *y = r.bottom - r.top;
    return true;
}
