/*
 * Main state structure for an instance of the Windows PuTTY front
 * end, containing all the PuTTY objects and all the Windows API
 * resources like the window handle.
 */

typedef struct WinGuiSeat WinGuiSeat;

struct PopupMenu {
    HMENU menu;
};
enum { SYSMENU, CTXMENU };             /* indices into popup_menus field */

#define FONT_NORMAL 0
#define FONT_BOLD 1
#define FONT_UNDERLINE 2
#define FONT_BOLDUND 3
#define FONT_WIDE       0x04
#define FONT_HIGH       0x08
#define FONT_NARROW     0x10

#define FONT_OEM        0x20
#define FONT_OEMBOLD    0x21
#define FONT_OEMUND     0x22
#define FONT_OEMBOLDUND 0x23

#define FONT_MAXNO      0x40
#define FONT_SHIFT      5

enum BoldMode {
    BOLD_NONE, BOLD_SHADOW, BOLD_FONT
};
enum UnderlineMode {
    UND_LINE, UND_FONT
};

struct _dpi_info {
    POINT cur_dpi;
    RECT new_wnd_rect;
};

/*
 * Against the future possibility of having more than one of these
 * in a process (and the current possibility of having zero), we
 * keep a linked list of all live WinGuiSeats, so that cleanups
 * can be done to any that exist.
 */
struct WinGuiSeatListNode {
    struct WinGuiSeatListNode *next, *prev;
};
extern struct WinGuiSeatListNode wgslisthead; /* static end pointer */

struct WinGuiSeat {
    struct WinGuiSeatListNode wgslistnode;

    Seat seat;
    TermWin termwin;
    LogPolicy logpolicy;

    HWND term_hwnd;
    HWND frame_hwnd;            /* the tabbed frame window hosting this tab */

    int extra_width, extra_height;
    int font_width, font_height;
    /*
     * Runtime font zoom, in percent of the configured font size
     * (100 = the font size from the configuration). Changed by
     * Ctrl+= / Ctrl+- in the terminal window and applied by
     * init_fonts when it builds the font from the configuration
     * rather than from the window size.
     */
    int font_zoom;
    bool font_dualwidth, font_varpitch;
    int offset_width, offset_height;
    bool was_zoomed;
    int prev_rows, prev_cols; // FIXME I don't think these are even used

    HBITMAP caretbm;
    int caret_x, caret_y;

    int kbd_codepage;

    Ldisc *ldisc;
    Backend *backend;

    cmdline_get_passwd_input_state cmdline_get_passwd_state;
    bool tried_configured_password;    /* already used CONF_password once */

    struct unicode_data ucsdata;
    bool session_closed;
    bool reconfiguring;

    const SessionSpecial *specials;
    HMENU specials_menu;
    int n_specials;

    struct PopupMenu popup_menus[2];
    HMENU savedsess_menu;

    Conf *conf;
    LogContext *logctx;
    Terminal *term;

    int cursor_type;
    int vtmode;

    HFONT fonts[FONT_MAXNO];
    LOGFONT lfont;
    bool fontflag[FONT_MAXNO];
    enum BoldMode bold_font_mode;

    bool bold_colours;
    enum UnderlineMode und_mode;
    int descent, font_strikethrough_y;

    COLORREF colours[OSC4_NCOLOURS];
    HPALETTE pal;
    LPLOGPALETTE logpal;
    bool tried_pal;
    COLORREF colorref_modifier;

    struct _dpi_info dpi_info;

    int dbltime, lasttime, lastact;
    Mouse_Button lastbtn;

    bool send_raw_mouse;
    int wheel_accumulator;

    bool pointer_indicates_raw_mouse;

    BusyStatus busy_status;

    wchar_t *window_name, *icon_name;

    /*
     * The fixed caption shown on this session's tab: the name of the
     * saved session it was started from, with any folder prefix
     * removed, or NULL if it wasn't started from a saved session (in
     * which case the tab shows the window title instead).
     */
    wchar_t *tab_name;

    /*
     * The full name of the saved session this one was started from, with
     * its folder prefix intact, or NULL: the file-transfer window keys
     * its path bookmarks on it. A duplicate of the session keeps the
     * same name, since it is the same session as far as bookmarks go.
     */
    char *sessname;

    /*
     * Nonzero if this session was started by "Duplicate channel", i.e.
     * it reuses an existing SSH connection instead of dialling its own:
     * `share_parent' is the tab whose connection this one reuses (a
     * tab that is itself a child names the same upstream its parent
     * did, never the parent), and `dup_index' is this child session's
     * ordinal among that tab's children. Both are fixed when the tab is
     * created and shown in its caption as "[parent:child]", the parent
     * part following that tab's current number; they are cleared when
     * the session stops being a child at all.
     */
    struct WinGuiSeat *share_parent;
    int dup_index;

    int alt_numberpad_accumulator;
    int compose_state;
    int compose_char;
    WPARAM compose_keycode;

    HDC wintw_hdc;

    bool resizing;
    bool need_backend_resize;

    long next_flash;
    bool flashing;

    long last_beep_time;

    bool ignore_clip;
    bool in_scrollbar_loop;
    UINT last_mousemove;
    WPARAM last_wm_mousemove_wParam, last_wm_ncmousemove_wParam;
    LPARAM last_wm_mousemove_lParam, last_wm_ncmousemove_lParam;
    wchar_t pending_surrogate;

    /*
     * Batch input: whether this tab is one of the tabs currently
     * selected to receive text from the batch input panel, and the
     * checkbox beside it in that panel (created on demand, NULL while
     * the panel has not been shown).
     */
    bool batch_input_target;
    HWND batch_check;

    /*
     * The session's scrollbar, as a window of its own rather than the
     * terminal window's non-client scroll bar, so that the frame can
     * leave a strip above it for the tab number without taking any
     * height from the terminal. Created on demand; NULL until then.
     * See pane_scrollbar() in window.c.
     */
    HWND vscroll;
};

extern const LogPolicyVtable win_gui_logpolicy_vt; /* in dialog.c */

static inline void wgs_link(WinGuiSeat *wgs)
{
    wgs->wgslistnode.prev = wgslisthead.prev;
    wgs->wgslistnode.next = &wgslisthead;
    wgs->wgslistnode.prev->next = &wgs->wgslistnode;
    wgs->wgslistnode.next->prev = &wgs->wgslistnode;
}

static inline void wgs_unlink(WinGuiSeat *wgs)
{
    wgs->wgslistnode.prev->next = wgs->wgslistnode.next;
    wgs->wgslistnode.next->prev = wgs->wgslistnode.prev;
}
