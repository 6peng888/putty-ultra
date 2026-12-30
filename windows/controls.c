/*
 * controls.c: routines to self-manage the controls in a dialog
 * box.
 */

/*
 * Possible TODO in new cross-platform config box stuff:
 *
 *  - When lining up two controls alongside each other, I wonder if
 *    we could conveniently arrange to centre them vertically?
 *    Particularly ugly in the current setup is the `Add new
 *    forwarded port:' static next to the rather taller `Remove'
 *    button.
 */

#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <wchar.h>
#include <wctype.h>

#include "putty.h"
#include "misc.h"
#include "dialog.h"
#include "i18n.h"
#include "storage.h"

#include <commctrl.h>

#define GAPBETWEEN 3
#define GAPWITHIN 1
#define GAPXBOX 7
#define GAPYBOX 4
#define DLGWIDTH 168
#define STATICHEIGHT 8
#define TITLEHEIGHT 12
#define CHECKBOXHEIGHT 8
#define RADIOHEIGHT 8
#define EDITHEIGHT 12
#define LISTHEIGHT 11
#define LISTINCREMENT 8
#define COMBOHEIGHT 12
#define PUSHBTNHEIGHT 14
#define PROGBARHEIGHT 14
/*
 * A tree view needs a bit more room per line than a list box, because
 * tree items are taller than list box lines.
 */
#define TREEHEIGHT 12
#define TREEINCREMENT 11

DECL_WINDOWS_FUNCTION(static, void, InitCommonControls, (void));
DECL_WINDOWS_FUNCTION(static, BOOL, MakeDragList, (HWND));
DECL_WINDOWS_FUNCTION(static, int, LBItemFromPt, (HWND, POINT, BOOL));
DECL_WINDOWS_FUNCTION(static, void, DrawInsert, (HWND, HWND, int));

void init_common_controls(void)
{
    HMODULE comctl32_module = load_system32_dll("comctl32.dll");
    GET_WINDOWS_FUNCTION(comctl32_module, InitCommonControls);
    GET_WINDOWS_FUNCTION(comctl32_module, MakeDragList);
    GET_WINDOWS_FUNCTION(comctl32_module, LBItemFromPt);
    GET_WINDOWS_FUNCTION(comctl32_module, DrawInsert);
    p_InitCommonControls();
}

void ctlposinit(struct ctlpos *cp, HWND hwnd,
                int leftborder, int rightborder, int topborder)
{
    RECT r, r2;
    cp->hwnd = hwnd;
    cp->font = SendMessage(hwnd, WM_GETFONT, 0, 0);
    cp->ypos = topborder;
    GetClientRect(hwnd, &r);
    r2.left = r2.top = 0;
    r2.right = 4;
    r2.bottom = 8;
    MapDialogRect(hwnd, &r2);
    cp->dlu4inpix = r2.right;
    cp->width = (r.right * 4) / (r2.right) - 2 * GAPBETWEEN;
    cp->xoff = leftborder;
    cp->width -= leftborder + rightborder;
}

/*
 * Work out the wide-character form of a piece of control text.
 *
 * Returns NULL if the text is plain (untranslated) and can stay on the
 * existing ANSI path. Returns a malloc'ed wide string if either
 *   - the text is a translation-table key, or
 *   - the text already contains non-ASCII bytes, in which case it is
 *     taken to be UTF-8 (control texts are labels, never user data in
 *     the system code page; those go through the list/edit APIs).
 */
static wchar_t *ui_text_w(const char *text)
{
    const char *p;

    if (!text)
        return NULL;

    wchar_t *wtext = i18n_lookup_w(text);
    if (wtext)
        return wtext;

    for (p = text; *p; p++)
        if ((unsigned char)*p >= 0x80)
            return dup_mb_to_wc(CP_UTF8, text);

    return NULL;
}

HWND doctl(struct ctlpos *cp, RECT r, const char *wclass, int wstyle,
           int exstyle, const char *wtext, int wid)
{
    HWND ctl;
    /*
     * Note nonstandard use of RECT. This is deliberate: by
     * transforming the width and height directly we arrange to
     * have all supposedly same-sized controls really same-sized.
     */

    r.left += cp->xoff;
    MapDialogRect(cp->hwnd, &r);

    /*
     * We can pass in cp->hwnd == NULL, to indicate a dry run
     * without creating any actual controls.
     */
    if (cp->hwnd) {
        /*
         * Every child control's text goes through here, which makes
         * this the one place that needs to know about translation.
         * Text with a translation is passed as a wide string (the
         * table is UTF-8); everything else keeps the existing ANSI
         * path, because plenty of control texts are not UI strings at
         * all (session names, paths and the like, in the system's
         * local code page).
         */
        wchar_t *wtext_w = ui_text_w(wtext);
        if (wtext_w) {
            wchar_t *wclass_w = dup_mb_to_wc(CP_UTF8, wclass);
            ctl = CreateWindowExW(exstyle, wclass_w, wtext_w, wstyle,
                                  r.left, r.top, r.right, r.bottom,
                                  cp->hwnd, (HMENU)(ULONG_PTR)wid, hinst,
                                  NULL);
            sfree(wclass_w);
            sfree(wtext_w);
        } else {
            ctl = CreateWindowEx(exstyle, wclass, wtext, wstyle,
                                 r.left, r.top, r.right, r.bottom,
                                 cp->hwnd, (HMENU)(ULONG_PTR)wid, hinst,
                                 NULL);
        }
        SendMessage(ctl, WM_SETFONT, cp->font, MAKELPARAM(true, 0));

        if (!strcmp(wclass, "LISTBOX")) {
            /*
             * Bizarre Windows bug: the list box calculates its
             * number of lines based on the font it has at creation
             * time, but sending it WM_SETFONT doesn't cause it to
             * recalculate. So now, _after_ we've sent it
             * WM_SETFONT, we explicitly resize it (to the same
             * size it was already!) to force it to reconsider.
             */
            SetWindowPos(ctl, NULL, 0, 0, r.right, r.bottom,
                         SWP_NOACTIVATE | SWP_NOCOPYBITS |
                         SWP_NOMOVE | SWP_NOZORDER);
        }
    } else
        ctl = NULL;
    return ctl;
}

/*
 * Set the text of an existing child control, translating it through
 * the i18n table if it has an entry there.
 */
static void set_dlg_item_text_tr(HWND hwnd, int id, const char *text)
{
    wchar_t *wtext = ui_text_w(text);
    if (wtext) {
        SetDlgItemTextW(hwnd, id, wtext);
        sfree(wtext);
    } else {
        SetDlgItemText(hwnd, id, text ? text : "");
    }
}

/*
 * A title bar across the top of a sub-dialog.
 */
void bartitle(struct ctlpos *cp, const char *name, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.right = cp->width;
    r.top = cp->ypos;
    r.bottom = STATICHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, name, id);
}

/*
 * Begin a grouping box, with or without a group title.
 */
void beginbox(struct ctlpos *cp, const char *name, int idbox)
{
    cp->boxystart = cp->ypos;
    if (!name)
        cp->boxystart -= STATICHEIGHT / 2;
    if (name)
        cp->ypos += STATICHEIGHT;
    cp->ypos += GAPYBOX;
    cp->width -= 2 * GAPXBOX;
    cp->xoff += GAPXBOX;
    cp->boxid = idbox;
    cp->boxtext = name;
}

/*
 * End a grouping box.
 */
void endbox(struct ctlpos *cp)
{
    RECT r;
    cp->xoff -= GAPXBOX;
    cp->width += 2 * GAPXBOX;
    cp->ypos += GAPYBOX - GAPBETWEEN;
    r.left = GAPBETWEEN;
    r.right = cp->width;
    r.top = cp->boxystart;
    r.bottom = cp->ypos - cp->boxystart;
    doctl(cp, r, "BUTTON", BS_GROUPBOX | WS_CHILD | WS_VISIBLE, 0,
          cp->boxtext ? cp->boxtext : "", cp->boxid);
    cp->ypos += GAPYBOX;
}

/*
 * A static line, followed by a full-width edit box.
 */
void editboxfw(struct ctlpos *cp, bool password, bool readonly,
               const char *text, int staticid, int editid)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.right = cp->width;

    if (text) {
        r.top = cp->ypos;
        r.bottom = STATICHEIGHT;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, text, staticid);
        cp->ypos += STATICHEIGHT + GAPWITHIN;
    }
    r.top = cp->ypos;
    r.bottom = EDITHEIGHT;
    doctl(cp, r, "EDIT",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
          (password ? ES_PASSWORD : 0) |
          (readonly ? ES_READONLY : 0),
          WS_EX_CLIENTEDGE, "", editid);
    cp->ypos += EDITHEIGHT + GAPBETWEEN;
}

/*
 * A static line, followed by a full-width combo box.
 */
void combobox(struct ctlpos *cp, const char *text, int staticid, int listid)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.right = cp->width;

    if (text) {
        r.top = cp->ypos;
        r.bottom = STATICHEIGHT;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, text, staticid);
        cp->ypos += STATICHEIGHT + GAPWITHIN;
    }
    r.top = cp->ypos;
    r.bottom = COMBOHEIGHT * 10;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          CBS_DROPDOWN | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", listid);
    cp->ypos += COMBOHEIGHT + GAPBETWEEN;
}

struct radio { const char *text; int id; };

static void radioline_common(struct ctlpos *cp, const char *text, int id,
                             int nacross, struct radio *buttons, int nbuttons)
{
    RECT r;
    int group;
    int i;
    int j;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    if (text) {
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, text, id);
    } else {
        r.right = r.bottom = 0;
    }

    group = WS_GROUP;
    i = 0;
    for (j = 0; j < nbuttons; j++) {
        const char *btext = buttons[j].text;
        int bid = buttons[j].id;

        if (i == nacross) {
            cp->ypos += r.bottom + (nacross > 1 ? GAPBETWEEN : GAPWITHIN);
            i = 0;
        }
        r.left = GAPBETWEEN + i * (cp->width + GAPBETWEEN) / nacross;
        if (j < nbuttons-1)
            r.right =
                (i + 1) * (cp->width + GAPBETWEEN) / nacross - r.left;
        else
            r.right = cp->width - r.left;
        r.top = cp->ypos;
        r.bottom = RADIOHEIGHT;
        doctl(cp, r, "BUTTON",
              BS_NOTIFY | BS_AUTORADIOBUTTON | WS_CHILD |
              WS_VISIBLE | WS_TABSTOP | group, 0, btext, bid);
        group = 0;
        i++;
    }
    cp->ypos += r.bottom + GAPBETWEEN;
}

/*
 * A set of radio buttons on the same line, with a static above
 * them. `nacross' dictates how many parts the line is divided into
 * (you might want this not to equal the number of buttons if you
 * needed to line up some 2s and some 3s to look good in the same
 * panel).
 *
 * There's a bit of a hack in here to ensure that if nacross
 * exceeds the actual number of buttons, the rightmost button
 * really does get all the space right to the edge of the line, so
 * you can do things like
 *
 * (*) Button1  (*) Button2  (*) ButtonWithReallyLongTitle
 */
void radioline(struct ctlpos *cp, const char *text, int id, int nacross, ...)
{
    va_list ap;
    struct radio *buttons;
    int i, nbuttons;

    va_start(ap, nacross);
    nbuttons = 0;
    while (1) {
        const char *btext = va_arg(ap, const char *);
        if (!btext)
            break;
        (void) va_arg(ap, int); /* id */
        nbuttons++;
    }
    va_end(ap);
    buttons = snewn(nbuttons, struct radio);
    va_start(ap, nacross);
    for (i = 0; i < nbuttons; i++) {
        buttons[i].text = va_arg(ap, const char *);
        buttons[i].id = va_arg(ap, int);
    }
    va_end(ap);
    radioline_common(cp, text, id, nacross, buttons, nbuttons);
    sfree(buttons);
}

/*
 * A set of radio buttons on the same line, without a static above
 * them. Otherwise just like radioline.
 */
void bareradioline(struct ctlpos *cp, int nacross, ...)
{
    va_list ap;
    struct radio *buttons;
    int i, nbuttons;

    va_start(ap, nacross);
    nbuttons = 0;
    while (1) {
        const char *btext = va_arg(ap, const char *);
        if (!btext)
            break;
        (void) va_arg(ap, int); /* id */
        nbuttons++;
    }
    va_end(ap);
    buttons = snewn(nbuttons, struct radio);
    va_start(ap, nacross);
    for (i = 0; i < nbuttons; i++) {
        buttons[i].text = va_arg(ap, const char *);
        buttons[i].id = va_arg(ap, int);
    }
    va_end(ap);
    radioline_common(cp, NULL, 0, nacross, buttons, nbuttons);
    sfree(buttons);
}

/*
 * A set of radio buttons on multiple lines, with a static above
 * them.
 */
void radiobig(struct ctlpos *cp, const char *text, int id, ...)
{
    va_list ap;
    struct radio *buttons;
    int i, nbuttons;

    va_start(ap, id);
    nbuttons = 0;
    while (1) {
        const char *btext = va_arg(ap, const char *);
        if (!btext)
            break;
        (void) va_arg(ap, int); /* id */
        nbuttons++;
    }
    va_end(ap);
    buttons = snewn(nbuttons, struct radio);
    va_start(ap, id);
    for (i = 0; i < nbuttons; i++) {
        buttons[i].text = va_arg(ap, const char *);
        buttons[i].id = va_arg(ap, int);
    }
    va_end(ap);
    radioline_common(cp, text, id, 1, buttons, nbuttons);
    sfree(buttons);
}

/*
 * A single standalone checkbox.
 */
void checkbox(struct ctlpos *cp, const char *text, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = CHECKBOXHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | BS_AUTOCHECKBOX | WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0,
          text, id);
}

/*
 * Wrap a piece of text for a static text control. Returns the
 * wrapped text (a malloc'ed string containing \ns), and also
 * returns the number of lines required.
 */
char *staticwrap(struct ctlpos *cp, HWND hwnd, const char *text, int *lines)
{
    HDC hdc = GetDC(hwnd);
    int width, nlines, j;
    INT *pwidths, nfit;
    SIZE size;
    RECT r;
    HFONT oldfont, newfont;
    /*
     * The text may be UTF-8 (e.g. a translation-table entry for a
     * non-ASCII UI language). Measuring it a byte at a time with the
     * ANSI API would both miscount the characters and, when the string
     * is not representable in the system code page at all, risk
     * breaking a multi-byte character in half. So do the wrapping in
     * wide characters and convert back at the end.
     */
    wchar_t *wtext = dup_mb_to_wc(CP_UTF8, text);
    const wchar_t *wp = wtext;

    strbuf *sb = strbuf_new();
    pwidths = snewn(1+wcslen(wtext), INT);

    /*
     * Work out the width the text will need to fit in, by doing
     * the same adjustment that the `statictext' function itself
     * will perform.
     */
    SetMapMode(hdc, MM_TEXT);          /* ensure logical units == pixels */
    r.left = r.top = r.bottom = 0;
    r.right = cp->width;
    MapDialogRect(hwnd, &r);
    width = r.right;

    nlines = 1;

    /*
     * We must select the correct font into the HDC before calling
     * GetTextExtent*, or silly things will happen.
     */
    newfont = (HFONT)SendMessage(hwnd, WM_GETFONT, 0, 0);
    oldfont = SelectObject(hdc, newfont);

    while (*wp) {
        if (!GetTextExtentExPointW(hdc, wp, wcslen(wp), width,
                                   &nfit, pwidths, &size) ||
            (size_t)nfit >= wcslen(wp)) {
            /*
             * Either GetTextExtentExPointW returned failure, or the
             * whole of the rest of the text fits on this line.
             * Either way, we stop wrapping, copy the remainder of
             * the input string unchanged to the output, and leave.
             */
            char *rest = dup_wc_to_mb(CP_UTF8, wp, "?");
            put_datapl(sb, ptrlen_from_asciz(rest));
            sfree(rest);
            break;
        }

        /*
         * Now we search backwards along the string from `nfit',
         * looking for a space at which to break the line. If we
         * don't find one at all, that's fine - we'll just break
         * the line at `nfit'.
         */
        for (j = nfit; j > 0; j--) {
            if (iswspace(wp[j])) {
                nfit = j;
                break;
            }
        }
        /* Guarantee forward progress even if nothing fitted. */
        if (nfit <= 0)
            nfit = 1;

        {
            wchar_t *chunk = snewn(nfit + 1, wchar_t);
            char *chunk_mb;

            memcpy(chunk, wp, nfit * sizeof(wchar_t));
            chunk[nfit] = L'\0';
            chunk_mb = dup_wc_to_mb(CP_UTF8, chunk, "?");
            put_datapl(sb, ptrlen_from_asciz(chunk_mb));
            sfree(chunk_mb);
            sfree(chunk);
        }
        put_byte(sb, '\n');

        wp += nfit;
        while (*wp && iswspace(*wp))
            wp++;

        nlines++;
    }

    SelectObject(hdc, oldfont);
    ReleaseDC(cp->hwnd, hdc);

    if (lines) *lines = nlines;

    sfree(pwidths);
    sfree(wtext);

    return strbuf_to_str(sb);
}

/*
 * A single standalone static text control.
 */
void statictext(struct ctlpos *cp, const char *text, int lines, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = STATICHEIGHT * lines;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "STATIC",
          WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
          0, text, id);
}

/*
 * An owner-drawn static text control for a panel title.
 */
void paneltitle(struct ctlpos *cp, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = TITLEHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW,
          0, NULL, id);
}

/*
 * A button on the right hand side, with a static to its left.
 */
void staticbtn(struct ctlpos *cp, const char *stext, int sid,
               const char *btext, int bid)
{
    const int height = (PUSHBTNHEIGHT > STATICHEIGHT ?
                        PUSHBTNHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    rpos = GAPBETWEEN + 3 * (cp->width + GAPBETWEEN) / 4;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext, bid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * A simple push button.
 */
void button(struct ctlpos *cp, const char *btext, int bid, bool defbtn)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = PUSHBTNHEIGHT;

    /* Q67655: the _dialog box_ must know which button is default
     * as well as the button itself knowing */
    if (defbtn && cp->hwnd)
        SendMessage(cp->hwnd, DM_SETDEFID, bid, 0);

    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP |
          (defbtn ? BS_DEFPUSHBUTTON : 0) | BS_PUSHBUTTON,
          0, btext, bid);

    cp->ypos += PUSHBTNHEIGHT + GAPBETWEEN;
}

/*
 * Like staticbtn, but two buttons.
 */
void static2btn(struct ctlpos *cp, const char *stext, int sid,
                const char *btext1, int bid1, const char *btext2, int bid2)
{
    const int height = (PUSHBTNHEIGHT > STATICHEIGHT ?
                        PUSHBTNHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid1, rwid2, rpos1, rpos2;

    rpos1 = GAPBETWEEN + (cp->width + GAPBETWEEN) / 2;
    rpos2 = GAPBETWEEN + 3 * (cp->width + GAPBETWEEN) / 4;
    lwid = rpos1 - 2 * GAPBETWEEN;
    rwid1 = rpos2 - rpos1 - GAPBETWEEN;
    rwid2 = cp->width + GAPBETWEEN - rpos2;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos1;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid1;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext1, bid1);

    r.left = rpos2;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid2;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext2, bid2);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * Like staticbtn, but three buttons.
 */
void static3btn(struct ctlpos *cp, const char *stext, int sid,
                const char *btext1, int bid1, const char *btext2, int bid2,
                const char *btext3, int bid3)
{
    const int height = (PUSHBTNHEIGHT > STATICHEIGHT ?
                        PUSHBTNHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid1, rwid2, rwid3, rpos1, rpos2, rpos3;

    rpos1 = GAPBETWEEN + (cp->width + GAPBETWEEN) / 4;
    rpos2 = GAPBETWEEN + 2 * (cp->width + GAPBETWEEN) / 4;
    rpos3 = GAPBETWEEN + 3 * (cp->width + GAPBETWEEN) / 4;
    lwid = rpos1 - 2 * GAPBETWEEN;
    rwid1 = rpos2 - rpos1 - GAPBETWEEN;
    rwid2 = rpos3 - rpos2 - GAPBETWEEN;
    rwid3 = cp->width + GAPBETWEEN - rpos3;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos1;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid1;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext1, bid1);

    r.left = rpos2;
    r.right = rwid2;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext2, bid2);

    r.left = rpos3;
    r.right = rwid3;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext3, bid3);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * An edit control on the right hand side, with a static to its left.
 */
static void staticedit_internal(struct ctlpos *cp, const char *stext,
                                int sid, int eid, int percentedit,
                                int style)
{
    const int height = (EDITHEIGHT > STATICHEIGHT ?
                        EDITHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    rpos =
        GAPBETWEEN + (100 - percentedit) * (cp->width + GAPBETWEEN) / 100;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - EDITHEIGHT) / 2;
    r.right = rwid;
    r.bottom = EDITHEIGHT;
    doctl(cp, r, "EDIT",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | style,
          WS_EX_CLIENTEDGE, "", eid);

    cp->ypos += height + GAPBETWEEN;
}

void staticedit(struct ctlpos *cp, const char *stext,
                int sid, int eid, int percentedit)
{
    staticedit_internal(cp, stext, sid, eid, percentedit, 0);
}

void staticpassedit(struct ctlpos *cp, const char *stext,
                    int sid, int eid, int percentedit)
{
    staticedit_internal(cp, stext, sid, eid, percentedit, ES_PASSWORD);
}

/*
 * A drop-down list box on the right hand side, with a static to
 * its left.
 */
void staticddl(struct ctlpos *cp, const char *stext,
               int sid, int lid, int percentlist)
{
    const int height = (COMBOHEIGHT > STATICHEIGHT ?
                        COMBOHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    rpos =
        GAPBETWEEN + (100 - percentlist) * (cp->width + GAPBETWEEN) / 100;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - EDITHEIGHT) / 2;
    r.right = rwid;
    r.bottom = COMBOHEIGHT*4;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          CBS_DROPDOWNLIST | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", lid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * A combo box on the right hand side, with a static to its left.
 */
void staticcombo(struct ctlpos *cp, const char *stext,
                 int sid, int lid, int percentlist)
{
    const int height = (COMBOHEIGHT > STATICHEIGHT ?
                        COMBOHEIGHT : STATICHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    rpos =
        GAPBETWEEN + (100 - percentlist) * (cp->width + GAPBETWEEN) / 100;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - EDITHEIGHT) / 2;
    r.right = rwid;
    r.bottom = COMBOHEIGHT*10;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          CBS_DROPDOWN | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", lid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * A static, with a full-width drop-down list box below it.
 */
void staticddlbig(struct ctlpos *cp, const char *stext,
                  int sid, int lid)
{
    RECT r;

    if (stext) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
        cp->ypos += STATICHEIGHT;
    }

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = COMBOHEIGHT*4;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          CBS_DROPDOWNLIST | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", lid);
    cp->ypos += COMBOHEIGHT + GAPBETWEEN;
}

/*
 * A big multiline edit control with a static labelling it.
 */
void bigeditctrl(struct ctlpos *cp, const char *stext,
                 int sid, int eid, int lines)
{
    RECT r;

    if (stext) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
    }

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = EDITHEIGHT + (lines - 1) * STATICHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "EDIT",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE,
          WS_EX_CLIENTEDGE, "", eid);
}

/*
 * A list box with a static labelling it.
 */
void listbox(struct ctlpos *cp, const char *stext,
             int sid, int lid, int lines, bool multi)
{
    RECT r;

    if (stext != NULL) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
    }

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = LISTHEIGHT + (lines - 1) * LISTINCREMENT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, "LISTBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
          LBS_NOTIFY | LBS_HASSTRINGS | LBS_USETABSTOPS |
          (multi ? LBS_MULTIPLESEL : 0),
          WS_EX_CLIENTEDGE, "", lid);
}

/*
 * ======================================================================
 * Tree view, used in place of a list box when the portable dialog layer
 * asks for one (ctrl->listbox.tree).
 *
 * This lets us display a folder hierarchy for things whose names
 * contain '/', which is how saved sessions are organised. The text
 * given to dlg_listbox_add() is the whole name, e.g. "prod/web-01";
 * the index by which the portable layer refers to an item is stored in
 * that item's lParam. Folder items have lParam -1, which is not a valid
 * index, so to the portable layer a selected folder looks exactly like
 * nothing being selected at all.
 * ======================================================================
 */

#define TV_FOLDER_PARAM (-1)

#if _WIN32_IE >= 0x0400 && defined NONAMELESSUNION
#define TREEINSITEM DUMMYUNIONNAME.item
#else
#define TREEINSITEM item
#endif

static int tree_index_of_item(HWND tv, HTREEITEM item)
{
    TVITEM tvi;

    if (!item)
        return -1;

    memset(&tvi, 0, sizeof(tvi));
    tvi.hItem = item;
    tvi.mask = TVIF_PARAM;
    if (!TreeView_GetItem(tv, &tvi))
        return -1;

    return (int)tvi.lParam;
}

/* Find the item with a given index, anywhere in the tree. */
static HTREEITEM tree_item_by_index(HWND tv, HTREEITEM parent, int index)
{
    HTREEITEM item = TreeView_GetChild(tv, parent);

    while (item) {
        HTREEITEM sub;

        if (tree_index_of_item(tv, item) == index)
            return item;

        sub = tree_item_by_index(tv, item, index);
        if (sub)
            return sub;

        item = TreeView_GetNextSibling(tv, item);
    }

    return NULL;
}

/* Count the session (i.e. non-folder) items in a subtree. */
static int tree_count_items(HWND tv, HTREEITEM parent)
{
    int count = 0;
    HTREEITEM item = TreeView_GetChild(tv, parent);

    while (item) {
        if (tree_index_of_item(tv, item) >= 0)
            count++;
        count += tree_count_items(tv, item);
        item = TreeView_GetNextSibling(tv, item);
    }

    return count;
}

static HTREEITEM tree_insert_item(HWND tv, HTREEITEM parent,
                                  const char *text, size_t len, int index,
                                  HTREEITEM after)
{
    char *name = snewn(len + 1, char);
    TVINSERTSTRUCT ins;
    HTREEITEM item;

    memcpy(name, text, len);
    name[len] = '\0';

    memset(&ins, 0, sizeof(ins));
    ins.hParent = parent;
    ins.hInsertAfter = after;
    ins.TREEINSITEM.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
    ins.TREEINSITEM.pszText = name;
    ins.TREEINSITEM.lParam = index;
    ins.TREEINSITEM.cChildren = (index == TV_FOLDER_PARAM);

    item = TreeView_InsertItem(tv, &ins);
    sfree(name);
    return item;
}

static HTREEITEM tree_find_child_by_name(HWND tv, HTREEITEM parent,
                                         const char *name, size_t len)
{
    char *buf = snewn(len + 2, char);
    HTREEITEM item = TreeView_GetChild(tv, parent);

    while (item) {
        TVITEM tvi;

        memset(&tvi, 0, sizeof(tvi));
        tvi.hItem = item;
        tvi.mask = TVIF_TEXT | TVIF_PARAM;
        tvi.pszText = buf;
        tvi.cchTextMax = len + 2;

        /*
         * The buffer is one character longer than the name we're
         * looking for, so a longer name can't be mistaken for a match:
         * it will come back truncated but non-terminated early, and
         * the strlen test will reject it.
         */
        if (TreeView_GetItem(tv, &tvi) &&
            (int)tvi.lParam == TV_FOLDER_PARAM &&
            strlen(buf) == len && !memcmp(buf, name, len)) {
            sfree(buf);
            return item;
        }

        item = TreeView_GetNextSibling(tv, item);
    }

    sfree(buf);
    return NULL;
}

/*
 * Fetch the text of a tree item, growing the buffer until it all fits.
 */
static char *tree_item_text(HWND tv, HTREEITEM item)
{
    size_t size = 128;

    while (size <= 65536) {
        char *text = snewn(size, char);
        TVITEM tvi;

        memset(&tvi, 0, sizeof(tvi));
        tvi.hItem = item;
        tvi.mask = TVIF_TEXT;
        tvi.pszText = text;
        tvi.cchTextMax = (int)size;

        if (!TreeView_GetItem(tv, &tvi)) {
            sfree(text);
            return NULL;
        }
        if (strlen(text) < size - 1)
            return text;               /* not truncated, so it's all there */
        sfree(text);
        size *= 2;
    }

    return NULL;
}

/*
 * Build the '/'-separated path of an item, in the form it has in a
 * session name (so a folder "tools" inside "dev" gives "dev/tools").
 */
static char *tree_item_path(HWND tv, HTREEITEM item)
{
    HTREEITEM *chain = NULL;
    size_t nchain = 0, i;
    HTREEITEM it = item;
    strbuf *path;
    char *result = NULL;

    /* Collect the chain of ancestors, starting at this item. */
    while (it) {
        chain = sresize(chain, nchain + 1, HTREEITEM);
        chain[nchain++] = it;
        it = TreeView_GetParent(tv, it);
    }

    path = strbuf_new();
    for (i = nchain; i-- > 0 ;) {
        char *text = tree_item_text(tv, chain[i]);
        if (!text) {
            strbuf_free(path);
            goto done;
        }
        if (path->len)
            put_byte(path, '/');
        put_data(path, text, strlen(text));
        sfree(text);
    }
    result = strbuf_to_str(path);

  done:
    sfree(chain);
    return result;
}

/*
 * Which folders the user has opened. The portable dialog layer rebuilds
 * the whole contents of a list box whenever it refreshes, and throws
 * the control away altogether when the user switches to another
 * configuration panel, so without remembering this the folders would
 * snap shut at every opportunity. The list is also kept in a file
 * alongside the sessions, so it survives from one run of PuTTY to the
 * next.
 *
 * Each entry is a folder path exactly as it appears in a session name,
 * e.g. "dev" or "dev/tools".
 */
static strbuf *expanded_folders = NULL;
static bool expanded_folders_loaded = false;

/*
 * True while the contents of a tree are being rebuilt. Expand and
 * collapse notifications that arrive during a rebuild are the effect of
 * what we're doing, not something the user asked for, so they are
 * ignored.
 */
static bool tree_rebuilding = false;

/* The list of expanded folders, read from disk on first use. */
static strbuf *get_expanded_folders(void)
{
    if (!expanded_folders_loaded) {
        expanded_folders_loaded = true;
        expanded_folders = read_expanded_folders();
        if (!expanded_folders)
            expanded_folders = strbuf_new();
    }
    return expanded_folders;
}

static bool folder_is_expanded(const char *path)
{
    BinarySource src[1];
    const char *entry;

    BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(get_expanded_folders()));
    while (true) {
        entry = get_asciz(src);
        if (get_err(src))
            break;
        if (*entry && !strcmp(entry, path))
            return true;
    }

    return false;
}

/* Note that a folder is now open (or shut), and save the new list. */
static void set_folder_expanded(const char *path, bool expanded)
{
    strbuf *newlist = strbuf_new();
    BinarySource src[1];
    const char *entry;
    bool found = false, changed = false;

    BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(get_expanded_folders()));
    while (true) {
        entry = get_asciz(src);
        if (get_err(src))
            break;
        if (!*entry)                   /* ignore empty entries */
            continue;
        if (!strcmp(entry, path)) {
            found = true;
            if (!expanded) {
                changed = true;
                continue;              /* drop it from the list */
            }
        }
        put_asciz(newlist, entry);
    }

    if (expanded && !found) {
        put_asciz(newlist, path);
        changed = true;
    }

    if (!changed) {
        strbuf_free(newlist);          /* nothing to record */
        return;
    }

    strbuf_free(expanded_folders);
    expanded_folders = newlist;

    write_expanded_folders(newlist);
}

/*
 * Open every folder which the user had open before. This has to be done
 * after the whole tree has been populated, because a folder can only be
 * expanded once it has children to show.
 */
static void tree_restore_expanded_folders(HWND tv, HTREEITEM parent)
{
    HTREEITEM item = TreeView_GetChild(tv, parent);

    while (item) {
        char *path = tree_item_path(tv, item);
        if (path) {
            if (folder_is_expanded(path))
                TreeView_Expand(tv, item, TVE_EXPAND);
            sfree(path);
        }
        tree_restore_expanded_folders(tv, item);
        item = TreeView_GetNextSibling(tv, item);
    }
}

/*
 * ======================================================================
 * The order the user has dragged the items of the tree into.
 *
 * Sessions and folders arrive in alphabetical order, but the user can
 * drag them into whatever order they like, and can drag a session (or a
 * whole folder) into a different folder. The order isn't part of the
 * sessions themselves, so it is kept in a separate file next to them
 * (see read_sessions_order()): the items are named in the order they
 * are shown, depth first, so that a folder is followed by everything
 * inside it. A folder's name has a '/' on the end, which a session's
 * can't, so that the two can be told apart.
 *
 * An item which isn't in the list at all - a session saved since the
 * last drag, say - sorts after all the items which are, and keeps the
 * alphabetical order the portable layer supplied it in.
 * ======================================================================
 */

struct order_list {
    char **entries;
    int n;
    size_t size;
};

static bool order_list_loaded = false;
static struct order_list saved_order[1];

static struct order_list *order_list_new(void)
{
    struct order_list *l = snew(struct order_list);
    l->entries = NULL;
    l->n = l->size = 0;
    return l;
}

static void order_list_free(struct order_list *l)
{
    int i;

    if (!l)
        return;
    for (i = 0; i < l->n; i++)
        sfree(l->entries[i]);
    sfree(l->entries);
    sfree(l);
}

static void order_list_append(struct order_list *l, const char *entry)
{
    sgrowarray(l->entries, l->size, l->n);
    l->entries[l->n++] = dupstr(entry);
}

static int order_list_find(struct order_list *l, const char *entry)
{
    int i;

    for (i = 0; i < l->n; i++)
        if (!strcmp(l->entries[i], entry))
            return i;
    return -1;
}

/* Forget the first `count' entries, from position `start' onwards. */
static void order_list_delete(struct order_list *l, int start, int count)
{
    int i;

    for (i = start; i < start + count; i++)
        sfree(l->entries[i]);
    memmove(l->entries + start, l->entries + start + count,
            (l->n - start - count) * sizeof(char *));
    l->n -= count;
}

/* Put the entries of `ins' in at position `at', and empty `ins'. */
static void order_list_insert(struct order_list *l, int at,
                              struct order_list *ins)
{
    int i;

    for (i = l->n; i < l->n + ins->n; i++)
        sgrowarray(l->entries, l->size, i);
    memmove(l->entries + at + ins->n, l->entries + at,
            (l->n - at) * sizeof(char *));
    for (i = 0; i < ins->n; i++)
        l->entries[at + i] = ins->entries[i];
    l->n += ins->n;
    ins->n = 0;                        /* the strings now belong to `l' */
}

/* The order the items are currently shown in, read from disk on first use. */
static struct order_list *get_saved_order(void)
{
    if (!order_list_loaded) {
        strbuf *sb;

        order_list_loaded = true;
        sb = read_sessions_order();
        if (sb) {
            BinarySource src[1];
            BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(sb));
            while (true) {
                const char *entry = get_asciz(src);
                if (get_err(src))
                    break;
                if (*entry)
                    order_list_append(saved_order, entry);
            }
            strbuf_free(sb);
        }
    }
    return saved_order;
}

/* Record a new order, and use it from now on. */
static void set_saved_order(struct order_list *l)
{
    strbuf *sb = strbuf_new();
    int i;

    for (i = 0; i < l->n; i++)
        put_asciz(sb, l->entries[i]);

    write_sessions_order(sb);
    strbuf_free(sb);

    order_list_delete(saved_order, 0, saved_order->n);
    for (i = 0; i < l->n; i++)
        order_list_append(saved_order, l->entries[i]);
    order_list_loaded = true;
}

/*
 * The key by which the stored order refers to an item: its path, with a
 * '/' on the end if it is a folder rather than a session.
 */
static char *tree_order_path(HWND tv, HTREEITEM item)
{
    char *path = tree_item_path(tv, item);

    if (path && tree_index_of_item(tv, item) < 0)
        path = dupcat(path, "/");

    return path;
}

/* Where an item with this key comes in the stored order. */
static int order_rank(const char *key)
{
    int i = order_list_find(get_saved_order(), key);

    return i < 0 ? INT_MAX : i;
}

/* Collect the items of a tree, in the order they are shown. */
static void tree_collect_order(HWND tv, HTREEITEM parent,
                               struct order_list *l)
{
    HTREEITEM item;

    for (item = TreeView_GetChild(tv, parent); item;
         item = TreeView_GetNextSibling(tv, item)) {
        char *key = tree_order_path(tv, item);
        if (key) {
            order_list_append(l, key);
            sfree(key);
        }
        tree_collect_order(tv, item, l);
    }
}

/*
 * Insert an item into the tree in the position the stored order gives
 * it: after the last sibling which comes before it, and before the
 * first one which comes after.
 */
static HTREEITEM tree_insert_ordered(HWND tv, HTREEITEM parent,
                                     const char *text, size_t len, int index)
{
    char *name = snewn(len + 1, char);
    char *parentpath = (parent == TVI_ROOT ? NULL
                        : tree_item_path(tv, parent));
    char *path, *key;
    HTREEITEM item, ret, after = TVI_LAST;
    int myrank;

    memcpy(name, text, len);
    name[len] = '\0';

    path = (parentpath && *parentpath) ? dupcat(parentpath, "/", name)
        : dupstr(name);
    key = (index == TV_FOLDER_PARAM) ? dupcat(path, "/") : dupstr(path);
    myrank = order_rank(key);

    for (item = TreeView_GetChild(tv, parent); item;
         item = TreeView_GetNextSibling(tv, item)) {
        char *sibkey = tree_order_path(tv, item);
        bool comes_later = (sibkey && order_rank(sibkey) > myrank);
        sfree(sibkey);
        if (comes_later) {
            HTREEITEM prev = TreeView_GetPrevSibling(tv, item);
            after = prev ? prev : TVI_FIRST;
            break;
        }
    }

    ret = tree_insert_item(tv, parent, name, len, index, after);

    sfree(key);
    sfree(path);
    sfree(parentpath);
    sfree(name);
    return ret;
}

/* Add a name to the tree, creating any folders it names on the way. */
static void tree_add_item(HWND tv, const char *name, int index)
{
    HTREEITEM parent = TVI_ROOT;
    const char *p = name;

    while (1) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);

        if (!slash) {
            tree_insert_ordered(tv, parent, p, len, index);
            return;
        }

        if (len > 0) {
            HTREEITEM folder = tree_find_child_by_name(tv, parent, p, len);
            if (!folder)
                folder = tree_insert_ordered(tv, parent, p, len,
                                             TV_FOLDER_PARAM);
            parent = folder;
        }

        p = slash + 1;
    }
}

/*
 * A tree view with a static labelling it.
 */
void treebox(struct ctlpos *cp, const char *stext,
             int sid, int lid, int lines)
{
    RECT r;

    if (stext != NULL) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
    }

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = TREEHEIGHT + (lines - 1) * TREEINCREMENT;
    cp->ypos += r.bottom + GAPBETWEEN;
    doctl(cp, r, WC_TREEVIEW,
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_HSCROLL |
          TVS_HASLINES | TVS_LINESATROOT | TVS_HASBUTTONS |
          TVS_SHOWSELALWAYS,
          WS_EX_CLIENTEDGE, "", lid);
}

/*
 * ======================================================================
 * Dragging the items of a tree list box around.
 *
 * A session can be dragged up or down among the items it is already
 * alongside, which changes the order they are shown in, or dropped on a
 * folder - or between the items of another folder, or in the empty
 * space below the tree - which moves it into that folder. Folders can
 * be dragged in the same way, taking everything inside them along.
 *
 * While the drag is in progress, the place the item would land is shown
 * either as an insertion line between two items, or by highlighting the
 * folder it would go into.
 *
 * Changing the order is only a matter of recording it, so it is done
 * entirely here. Moving something into a different folder changes what
 * is stored, so it is reported to the portable layer as an EVENT_RENAME
 * - which is what it is, the item simply gets a new name with a
 * different folder path in front of it. Either way the portable layer
 * then rebuilds the tree, which comes back in the new order.
 * ======================================================================
 */

struct treebox_drag {
    bool active;
    HWND tv;
    dlgcontrol *ctrl;
    struct dlgparam *dp;
    HTREEITEM item;                    /* the item being dragged */
    HTREEITEM hilite;                  /* folder it would be dropped into */
    HTREEITEM mark;                    /* item the insertion line is on */
    bool mark_after;                   /* ... is it above or below it? */
};

static struct treebox_drag tree_drag;

/*
 * The path of the item which should end up selected when the tree is
 * next rebuilt, or NULL. Dragging an item leaves it selected, but a
 * rebuild starts with nothing selected, so this is used to put the
 * selection back afterwards.
 */
static char *tree_pending_select = NULL;

/* Take away whatever the drag is currently showing as its drop target. */
static void tree_drag_clear_feedback(void)
{
    if (tree_drag.hilite) {
        TreeView_SetItemState(tree_drag.tv, tree_drag.hilite,
                              0, TVIS_DROPHILITED);
        tree_drag.hilite = NULL;
    }
    if (tree_drag.mark) {
        TreeView_SetInsertMark(tree_drag.tv, NULL, false);
        tree_drag.mark = NULL;
        tree_drag.mark_after = false;
    }
}

static void tree_drag_stop(void)
{
    struct dlgparam *dp = tree_drag.dp;

    tree_drag_clear_feedback();
    tree_drag.active = false;
    tree_drag.item = NULL;
    tree_drag.tv = NULL;
    tree_drag.ctrl = NULL;
    tree_drag.dp = NULL;

    if (dp && GetCapture() == dp->hwnd)
        ReleaseCapture();
}

static void treebox_begin_drag(struct dlgparam *dp, dlgcontrol *ctrl,
                               HWND tv, HTREEITEM item)
{
    if (tree_drag.active) {
        if (tree_drag.dp == dp)
            return;                    /* already busy with another drag */
        /*
         * A drag left over from a dialog box which has since gone away
         * (because the box was closed mid-drag, say).
         */
        tree_drag_stop();
    }

    if (!item)
        return;

    tree_drag.active = true;
    tree_drag.tv = tv;
    tree_drag.ctrl = ctrl;
    tree_drag.dp = dp;
    tree_drag.item = item;
    tree_drag.hilite = NULL;
    tree_drag.mark = NULL;
    tree_drag.mark_after = false;

    /*
     * The item being dragged has to be the selected one, because a move
     * into another folder is reported as a rename of the selected item.
     */
    TreeView_SelectItem(tv, item);
    SetCapture(dp->hwnd);
}

/* Is `anc' the item `item', or one of its ancestors? */
static bool tree_item_is_ancestor(HWND tv, HTREEITEM anc, HTREEITEM item)
{
    for (; item; item = TreeView_GetParent(tv, item))
        if (item == anc)
            return true;
    return false;
}

/* Find the item whose path is `path', anywhere in the tree. */
static HTREEITEM tree_find_item_by_path(HWND tv, HTREEITEM parent,
                                        const char *path)
{
    HTREEITEM item;

    for (item = TreeView_GetChild(tv, parent); item;
         item = TreeView_GetNextSibling(tv, item)) {
        HTREEITEM sub;
        char *ipath = tree_item_path(tv, item);
        bool match = (ipath && !strcmp(ipath, path));

        sfree(ipath);
        if (match)
            return item;
        sub = tree_find_item_by_path(tv, item, path);
        if (sub)
            return sub;
    }

    return NULL;
}

/* The last item in a parent's list of children, or NULL if it is empty. */
static HTREEITEM tree_last_child(HWND tv, HTREEITEM parent)
{
    HTREEITEM item = TreeView_GetChild(tv, parent), next;

    while (item && (next = TreeView_GetNextSibling(tv, item)) != NULL)
        item = next;

    return item;
}

/*
 * Work out where a drop at `pt' (in the tree view's coordinates) would
 * put the item being dragged. Returns false if it can't be dropped
 * there at all. On success, `*newparent' is the item whose list of
 * children it would join (TVI_ROOT for the top level) and `*before' is
 * the item it would be placed in front of, or NULL to mean "after
 * everything else in that list".
 *
 * The middle of a folder means `into this folder'; above or below an
 * item means `next to it'; and the empty space below the items means
 * `at the end of the list'.
 */
static bool tree_drop_place(HWND tv, HTREEITEM item, POINT pt,
                            HTREEITEM *newparent, HTREEITEM *before)
{
    HTREEITEM target = NULL;
    TVHITTESTINFO ht;
    RECT cr;

    *newparent = TVI_ROOT;
    *before = NULL;

    /*
     * A release somewhere else entirely - over another control, say -
     * means the drag was abandoned.
     */
    GetClientRect(tv, &cr);
    if (pt.x < cr.left || pt.x >= cr.right ||
        pt.y < cr.top || pt.y >= cr.bottom)
        return false;

    ht.pt = pt;
    ht.flags = 0;
    if (TreeView_HitTest(tv, &ht) &&
        (ht.flags & (TVHT_ONITEM | TVHT_ONITEMRIGHT)))
        target = ht.hItem;

    /* Dropping an item on itself would do nothing, so don't offer it. */
    if (target == item)
        return false;

    if (target) {
        RECT r;

        if (TreeView_GetItemRect(tv, target, &r, true)) {
            if (tree_index_of_item(tv, target) < 0 &&
                pt.y >= r.top + (r.bottom - r.top) / 4 &&
                pt.y < r.bottom - (r.bottom - r.top) / 4) {
                /* Into the folder. */
                *newparent = target;
            } else {
                /* Next to the item, in whichever folder it lives in. */
                *newparent = TreeView_GetParent(tv, target);
                if (!*newparent)
                    *newparent = TVI_ROOT;
                *before = (pt.y < (r.top + r.bottom) / 2)
                    ? target : TreeView_GetNextSibling(tv, target);
            }
        }
    }

    /* An item can't be put inside itself. */
    if (*newparent != TVI_ROOT && tree_item_is_ancestor(tv, item, *newparent))
        return false;

    return true;
}

/*
 * Show where the item would land if it were dropped now: an insertion
 * mark line between two items, or a highlight on a folder it would go
 * into. Nothing at all means the drop would be refused.
 */
static void tree_drag_update_feedback(POINT pt)
{
    HWND tv = tree_drag.tv;
    HTREEITEM newparent, before, hilite = NULL, mark = NULL;
    bool mark_after = false;

    if (tree_drop_place(tv, tree_drag.item, pt, &newparent, &before)) {
        if (before) {
            mark = before;
            mark_after = false;        /* the line goes above it */
        } else if (newparent != TVI_ROOT) {
            hilite = newparent;        /* into this folder */
        } else {
            mark = tree_last_child(tv, TVI_ROOT);
            mark_after = true;         /* the line goes below it */
        }
    }

    if (hilite == tree_drag.hilite && mark == tree_drag.mark &&
        mark_after == tree_drag.mark_after)
        return;                        /* nothing has changed */

    tree_drag_clear_feedback();

    if (hilite) {
        tree_drag.hilite = hilite;
        TreeView_SetItemState(tv, hilite,
                              TVIS_DROPHILITED, TVIS_DROPHILITED);
    } else if (mark) {
        tree_drag.mark = mark;
        tree_drag.mark_after = mark_after;
        TreeView_SetInsertMark(tv, mark, mark_after);
    }
}

/*
 * Work out where the item on the end of the mouse would be dropped, and
 * then either record the new order or ask for the item to be moved.
 * `pt' is in the tree view's coordinates.
 */
static void treebox_drag_drop(struct dlgparam *dp, POINT pt)
{
    HWND tv = tree_drag.tv;
    HTREEITEM item = tree_drag.item;
    dlgcontrol *ctrl = tree_drag.ctrl;
    HTREEITEM newparent = TVI_ROOT, before = NULL;
    HTREEITEM sib;
    struct order_list *orig = NULL, *neworder = NULL, *block = NULL;
    char *oldpath = NULL, *newpath = NULL, *leaf = NULL;
    char *oldparentpath = NULL, *newparentpath = NULL;
    char *key = NULL, *prefix = NULL;
    bool is_folder, parent_changed, unchanged;
    int start = -1, end, at, i;

    /* Where would this drop put the item - or can't it go there at all? */
    if (!tree_drop_place(tv, item, pt, &newparent, &before))
        goto out;

    oldpath = tree_item_path(tv, item);
    if (!oldpath)
        goto out;
    is_folder = (tree_index_of_item(tv, item) < 0);

    /* The name of the item, and the name it would have in its new home. */
    {
        const char *slash = strrchr(oldpath, '/');

        if (slash) {
            oldparentpath = dupprintf("%.*s", (int)(slash - oldpath), oldpath);
            leaf = dupstr(slash + 1);
        } else {
            leaf = dupstr(oldpath);
        }
    }
    newparentpath = (newparent == TVI_ROOT ? NULL
                     : tree_item_path(tv, newparent));
    newpath = (newparentpath && *newparentpath)
        ? dupcat(newparentpath, "/", leaf) : dupstr(leaf);

    /* There can't be two things of the same name in one folder. */
    for (sib = TreeView_GetChild(tv, newparent); sib;
         sib = TreeView_GetNextSibling(tv, sib)) {
        char *text = tree_item_text(tv, sib);
        bool clash = (sib != item && text && !stricmp(text, leaf));

        sfree(text);
        if (clash)
            goto out;
    }

    /*
     * Work out the order the items would be shown in, by taking the
     * current one and moving the item (with everything inside it) to
     * where it was dropped.
     */
    orig = order_list_new();
    tree_collect_order(tv, TVI_ROOT, orig);

    neworder = order_list_new();
    tree_collect_order(tv, TVI_ROOT, neworder);

    key = is_folder ? dupcat(oldpath, "/") : dupstr(oldpath);
    start = order_list_find(neworder, key);
    if (start < 0)
        goto out;
    prefix = dupcat(oldpath, "/");
    end = start + 1;
    while (end < neworder->n &&
           !strncmp(neworder->entries[end], prefix, strlen(prefix)))
        end++;

    block = order_list_new();
    for (i = start; i < end; i++) {
        if (strcmp(oldpath, newpath)) {
            char *moved = dupcat(newpath,
                                 neworder->entries[i] + strlen(oldpath));
            order_list_append(block, moved);
            sfree(moved);
        } else {
            order_list_append(block, neworder->entries[i]);
        }
    }
    order_list_delete(neworder, start, end - start);

    if (before) {
        char *bkey = tree_order_path(tv, before);
        at = order_list_find(neworder, bkey);
        sfree(bkey);
        if (at < 0)
            at = neworder->n;
    } else if (newparent == TVI_ROOT) {
        at = neworder->n;
    } else {
        /* After the last of the new parent folder's other contents. */
        char *pp = dupcat(newparentpath, "/");
        size_t plen = strlen(pp);

        at = neworder->n;
        for (i = 0; i < neworder->n; i++)
            if (!strncmp(neworder->entries[i], pp, plen))
                at = i + 1;
        sfree(pp);
    }

    order_list_insert(neworder, at, block);

    /* If nothing actually moved, there is nothing to do. */
    unchanged = (orig->n == neworder->n);
    for (i = 0; unchanged && i < orig->n; i++)
        if (strcmp(orig->entries[i], neworder->entries[i]))
            unchanged = false;

    if (unchanged)
        goto out;

    parent_changed =
        ((oldparentpath == NULL) != (newparentpath == NULL)) ||
        (oldparentpath && newparentpath &&
         strcmp(oldparentpath, newparentpath));

    /* Record the order, and rebuild the tree in it. */
    set_saved_order(neworder);
    sfree(tree_pending_select);
    tree_pending_select = dupstr(newpath);

    if (parent_changed) {
        /*
         * A move into another folder: the item's name has changed, so the
         * portable layer has to move the stored session (or folder).
         */
        if (is_folder) {
            dp->tree_folder = dupstr(oldpath);
            if (folder_is_expanded(oldpath))
                set_folder_expanded(newpath, true);
        }
        if (newparentpath)
            set_folder_expanded(newparentpath, true);   /* show where it went */
        dp->tree_newname = dupstr(newpath);
    }

    tree_drag_stop();

    if (parent_changed) {
        ctrl->handler(ctrl, dp, dp->data, EVENT_RENAME);
        sfree(dp->tree_newname);
        dp->tree_newname = NULL;
        sfree(dp->tree_folder);
        dp->tree_folder = NULL;
    } else {
        ctrl->handler(ctrl, dp, dp->data, EVENT_REORDER);
    }

    /*
     * If the tree wasn't rebuilt after all (because the move was
     * refused, say), the selection we were going to restore no longer
     * means anything, so throw it away.
     */
    if (tree_pending_select) {
        sfree(tree_pending_select);
        tree_pending_select = NULL;
    }

  out:
    order_list_free(orig);
    order_list_free(neworder);
    order_list_free(block);
    sfree(oldpath);
    sfree(newpath);
    sfree(leaf);
    sfree(oldparentpath);
    sfree(newparentpath);
    sfree(key);
    sfree(prefix);
}

/*
 * Handle a mouse message which belongs to a drag in progress. The mouse
 * is captured by the dialog box, so these arrive as dialog messages
 * rather than as tree view notifications.
 */
static bool treebox_drag_mouse(struct dlgparam *dp, UINT msg,
                               WPARAM wParam, LPARAM lParam)
{
    POINT pt;

    if (!tree_drag.active || tree_drag.dp != dp)
        return false;

    if (msg == WM_CAPTURECHANGED) {
        /* Something else grabbed the mouse, so the drag is over. */
        tree_drag_stop();
        return true;
    }

    pt.x = (short)LOWORD(lParam);
    pt.y = (short)HIWORD(lParam);
    MapWindowPoints(dp->hwnd, tree_drag.tv, &pt, 1);

    if (msg == WM_LBUTTONUP) {
        tree_drag_clear_feedback();
        treebox_drag_drop(dp, pt);     /* this ends the drag if it moved */
        if (tree_drag.active)
            tree_drag_stop();          /* otherwise the drop was refused */
        return true;
    }

    if (msg != WM_MOUSEMOVE)
        return false;

    tree_drag_update_feedback(pt);

    return true;
}

/*
 * A tab-control substitute when a real tab control is unavailable.
 */
void ersatztab(struct ctlpos *cp, const char *stext, int sid, int lid,
               int s2id)
{
    const int height = (COMBOHEIGHT > STATICHEIGHT ?
                        COMBOHEIGHT : STATICHEIGHT);
    RECT r;
    int bigwid, lwid, rwid, rpos;
    static const int BIGGAP = 15;
    static const int MEDGAP = 3;

    bigwid = cp->width + 2 * GAPBETWEEN - 2 * BIGGAP;
    cp->ypos += MEDGAP;
    rpos = BIGGAP + (bigwid + BIGGAP) / 2;
    lwid = rpos - 2 * BIGGAP;
    rwid = bigwid + BIGGAP - rpos;

    r.left = BIGGAP;
    r.top = cp->ypos + (height - STATICHEIGHT) / 2;
    r.right = lwid;
    r.bottom = STATICHEIGHT;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    r.left = rpos;
    r.top = cp->ypos + (height - COMBOHEIGHT) / 2;
    r.right = rwid;
    r.bottom = COMBOHEIGHT * 10;
    doctl(cp, r, "COMBOBOX",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP |
          CBS_DROPDOWNLIST | CBS_HASSTRINGS, WS_EX_CLIENTEDGE, "", lid);

    cp->ypos += height + MEDGAP + GAPBETWEEN;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = 2;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE | SS_ETCHEDHORZ,
          0, "", s2id);
}

/*
 * A static line, followed by an edit control on the left hand side
 * and a button on the right.
 */
void editbutton(struct ctlpos *cp, const char *stext, int sid,
                int eid, const char *btext, int bid)
{
    const int height = (EDITHEIGHT > PUSHBTNHEIGHT ?
                        EDITHEIGHT : PUSHBTNHEIGHT);
    RECT r;
    int lwid, rwid, rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = STATICHEIGHT;
    cp->ypos += r.bottom + GAPWITHIN;
    doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);

    rpos = GAPBETWEEN + 3 * (cp->width + GAPBETWEEN) / 4;
    lwid = rpos - 2 * GAPBETWEEN;
    rwid = cp->width + GAPBETWEEN - rpos;

    r.left = GAPBETWEEN;
    r.top = cp->ypos + (height - EDITHEIGHT) / 2;
    r.right = lwid;
    r.bottom = EDITHEIGHT;
    doctl(cp, r, "EDIT",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
          WS_EX_CLIENTEDGE, "", eid);

    r.left = rpos;
    r.top = cp->ypos + (height - PUSHBTNHEIGHT) / 2;
    r.right = rwid;
    r.bottom = PUSHBTNHEIGHT;
    doctl(cp, r, "BUTTON",
          BS_NOTIFY | WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, btext, bid);

    cp->ypos += height + GAPBETWEEN;
}

/*
 * A special control for manipulating an ordered preference list
 * (eg. for cipher selection).
 * XXX: this is a rough hack and could be improved.
 */
void prefslist(struct prefslist *hdl, struct ctlpos *cp, int lines,
               const char *stext, int sid, int listid, int upbid, int dnbid)
{
    const static int percents[] = { 5, 75, 20 };
    const static int nobtn_percents[] = { 0, 100, 0 };
    RECT r;
    int xpos, percent = 0, i;
    int listheight = LISTHEIGHT + (lines - 1) * LISTINCREMENT;
    const int BTNSHEIGHT = 2*PUSHBTNHEIGHT + GAPBETWEEN;
    int totalheight, buttonpos;

    /* Squirrel away IDs. */
    hdl->listid = listid;
    hdl->upbid  = upbid;
    hdl->dnbid  = dnbid;

    /* The static label. */
    if (stext != NULL) {
        r.left = GAPBETWEEN;
        r.top = cp->ypos;
        r.right = cp->width;
        r.bottom = STATICHEIGHT;
        cp->ypos += r.bottom + GAPWITHIN;
        doctl(cp, r, "STATIC", WS_CHILD | WS_VISIBLE, 0, stext, sid);
    }

    if (listheight > BTNSHEIGHT) {
        totalheight = listheight;
        buttonpos = (listheight - BTNSHEIGHT) / 2;
    } else {
        totalheight = BTNSHEIGHT;
        buttonpos = 0;
    }

    for (i=0; i<3; i++) {
        int left, wid;
        const int *pc = hdl->nobuttons ? nobtn_percents : percents;
        xpos = (cp->width + GAPBETWEEN) * percent / 100;
        left = xpos + GAPBETWEEN;
        percent += pc[i];
        xpos = (cp->width + GAPBETWEEN) * percent / 100;
        wid = xpos - left;

        switch (i) {
          case 1: {
            /* The drag list box. */
            r.left = left; r.right = wid;
            r.top = cp->ypos; r.bottom = listheight;
            HWND ctl = doctl(cp, r, "LISTBOX",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                             WS_VSCROLL | LBS_NOTIFY | LBS_HASSTRINGS |
                             LBS_USETABSTOPS,
                             WS_EX_CLIENTEDGE,
                             "", listid);
            p_MakeDragList(ctl);
            break;
          }

          case 2:
            /* The "Up" and "Down" buttons (or small arrows), unless the
             * list is reordered by dragging alone. */
            /* XXX worry about accelerators if we have more than one
             * prefslist on a panel */
            if (hdl->nobuttons)
                break;

            r.left = left; r.right = wid;
            r.top = cp->ypos + buttonpos; r.bottom = PUSHBTNHEIGHT;
            doctl(cp, r, "BUTTON",
                  BS_NOTIFY | WS_CHILD | WS_VISIBLE |
                  WS_TABSTOP | BS_PUSHBUTTON,
                  0, "&Up", upbid);

            r.left = left; r.right = wid;
            r.top = cp->ypos + buttonpos + PUSHBTNHEIGHT + GAPBETWEEN;
            r.bottom = PUSHBTNHEIGHT;
            doctl(cp, r, "BUTTON",
                  BS_NOTIFY | WS_CHILD | WS_VISIBLE |
                  WS_TABSTOP | BS_PUSHBUTTON,
                  0, "&Down", dnbid);

            break;

        }
    }

    cp->ypos += totalheight + GAPBETWEEN;

}

/*
 * Helper function for prefslist: move item in list box.
 */
static void pl_moveitem(HWND hwnd, int listid, int src, int dst)
{
    int tlen, val;
    char *txt;
    /* Get the item's data. */
    tlen = SendDlgItemMessage (hwnd, listid, LB_GETTEXTLEN, src, 0);
    txt = snewn(tlen+1, char);
    SendDlgItemMessage (hwnd, listid, LB_GETTEXT, src, (LPARAM) txt);
    val = SendDlgItemMessage (hwnd, listid, LB_GETITEMDATA, src, 0);
    /* Deselect old location. */
    SendDlgItemMessage (hwnd, listid, LB_SETSEL, false, src);
    /* Delete it at the old location. */
    SendDlgItemMessage (hwnd, listid, LB_DELETESTRING, src, 0);
    /* Insert it at new location. */
    SendDlgItemMessage (hwnd, listid, LB_INSERTSTRING, dst,
                        (LPARAM) txt);
    SendDlgItemMessage (hwnd, listid, LB_SETITEMDATA, dst,
                        (LPARAM) val);
    /* Set selection. */
    SendDlgItemMessage (hwnd, listid, LB_SETCURSEL, dst, 0);
    sfree (txt);
}

int pl_itemfrompt(HWND hwnd, POINT cursor, bool scroll)
{
    int ret;
    POINT uppoint, downpoint;
    int updist, downdist, upitem, downitem, i;

    /*
     * Ghastly hackery to try to figure out not which
     * _item_, but which _gap between items_, the user
     * is pointing at. We do this by first working out
     * which list item is under the cursor, and then
     * working out how far the cursor would have to
     * move up or down before the answer was different.
     * Then we put the insertion point _above_ the
     * current item if the upper edge is closer than
     * the lower edge, or _below_ it if vice versa.
     */
    ret = p_LBItemFromPt(hwnd, cursor, scroll);
    if (ret == -1)
        return ret;
    ret = p_LBItemFromPt(hwnd, cursor, false);
    updist = downdist = 0;
    for (i = 1; i < 4096 && (!updist || !downdist); i++) {
        uppoint = downpoint = cursor;
        uppoint.y -= i;
        downpoint.y += i;
        upitem = p_LBItemFromPt(hwnd, uppoint, false);
        downitem = p_LBItemFromPt(hwnd, downpoint, false);
        if (!updist && upitem != ret)
            updist = i;
        if (!downdist && downitem != ret)
            downdist = i;
    }
    if (downdist < updist)
        ret++;
    return ret;
}

/*
 * Handler for prefslist above.
 *
 * Return value has bit 0 set if the dialog box procedure needs to
 * return true from handling this message; it has bit 1 set if a
 * change may have been made in the contents of the list.
 */
int handle_prefslist(struct prefslist *hdl,
                     int *array, int maxmemb,
                     bool is_dlmsg, HWND hwnd,
                     WPARAM wParam, LPARAM lParam)
{
    int i;
    int ret = 0;

    if (is_dlmsg) {

        if ((int)wParam == hdl->listid) {
            DRAGLISTINFO *dlm = (DRAGLISTINFO *)lParam;
            int dest = 0;              /* initialise to placate gcc */
            switch (dlm->uNotification) {
              case DL_BEGINDRAG:
                /* Add a dummy item to make pl_itemfrompt() work
                 * better.
                 * FIXME: this causes scrollbar glitches if the count of
                 *        listbox contains >= its height. */
                hdl->dummyitem =
                    SendDlgItemMessage(hwnd, hdl->listid,
                                       LB_ADDSTRING, 0, (LPARAM) "");

                hdl->srcitem = p_LBItemFromPt(dlm->hWnd, dlm->ptCursor, true);
                hdl->dragging = false;
                /* XXX hack Q183115 */
                SetWindowLongPtr(hwnd, DWLP_MSGRESULT, true);
                ret |= 1; break;
              case DL_CANCELDRAG:
                p_DrawInsert(hwnd, dlm->hWnd, -1);     /* Clear arrow */
                SendDlgItemMessage(hwnd, hdl->listid,
                                   LB_DELETESTRING, hdl->dummyitem, 0);
                hdl->dragging = false;
                ret |= 1; break;
              case DL_DRAGGING:
                hdl->dragging = true;
                dest = pl_itemfrompt(dlm->hWnd, dlm->ptCursor, true);
                if (dest > hdl->dummyitem) dest = hdl->dummyitem;
                p_DrawInsert (hwnd, dlm->hWnd, dest);
                if (dest >= 0)
                    SetWindowLongPtr(hwnd, DWLP_MSGRESULT, DL_MOVECURSOR);
                else
                    SetWindowLongPtr(hwnd, DWLP_MSGRESULT, DL_STOPCURSOR);
                ret |= 1; break;
              case DL_DROPPED:
                if (hdl->dragging) {
                    dest = pl_itemfrompt(dlm->hWnd, dlm->ptCursor, true);
                    if (dest > hdl->dummyitem) dest = hdl->dummyitem;
                    p_DrawInsert (hwnd, dlm->hWnd, -1);
                }
                SendDlgItemMessage(hwnd, hdl->listid,
                                   LB_DELETESTRING, hdl->dummyitem, 0);
                if (hdl->dragging) {
                    hdl->dragging = false;
                    if (dest >= 0) {
                        /* Correct for "missing" item. */
                        if (dest > hdl->srcitem) dest--;
                        pl_moveitem(hwnd, hdl->listid, hdl->srcitem, dest);
                    }
                    ret |= 2;
                }
                ret |= 1; break;
            }
        }

    } else {

        if (((LOWORD(wParam) == hdl->upbid) ||
             (LOWORD(wParam) == hdl->dnbid)) &&
            ((HIWORD(wParam) == BN_CLICKED) ||
             (HIWORD(wParam) == BN_DOUBLECLICKED))) {
            /* Move an item up or down the list. */
            /* Get the current selection, if any. */
            int selection = SendDlgItemMessage (hwnd, hdl->listid, LB_GETCURSEL, 0, 0);
            if (selection == LB_ERR) {
                MessageBeep(0);
            } else {
                int nitems;
                /* Get the total number of items. */
                nitems = SendDlgItemMessage (hwnd, hdl->listid, LB_GETCOUNT, 0, 0);
                /* Should we do anything? */
                if (LOWORD(wParam) == hdl->upbid && (selection > 0))
                    pl_moveitem(hwnd, hdl->listid, selection, selection - 1);
                else if (LOWORD(wParam) == hdl->dnbid && (selection < nitems - 1))
                    pl_moveitem(hwnd, hdl->listid, selection, selection + 1);
                ret |= 2;
            }

        }

    }

    if (array) {
        /* Update array to match the list box. */
        for (i=0; i < maxmemb; i++)
            array[i] = SendDlgItemMessage (hwnd, hdl->listid, LB_GETITEMDATA,
                                           i, 0);
    }

    return ret;
}

/*
 * A progress bar (from Common Controls). We like our progress bars
 * to be smooth and unbroken, without those ugly divisions; some
 * older compilers may not support that, but that's life.
 */
void progressbar(struct ctlpos *cp, int id)
{
    RECT r;

    r.left = GAPBETWEEN;
    r.top = cp->ypos;
    r.right = cp->width;
    r.bottom = PROGBARHEIGHT;
    cp->ypos += r.bottom + GAPBETWEEN;

    doctl(cp, r, PROGRESS_CLASS, WS_CHILD | WS_VISIBLE
#ifdef PBS_SMOOTH
          | PBS_SMOOTH
#endif
          , WS_EX_CLIENTEDGE, "", id);
}

/* ----------------------------------------------------------------------
 * Platform-specific side of portable dialog-box mechanism.
 */

/*
 * This function takes a string, escapes all the ampersands, and
 * places a single (unescaped) ampersand in front of the first
 * occurrence of the given shortcut character (which may be
 * NO_SHORTCUT).
 *
 * Return value is a malloc'ed copy of the processed version of the
 * string.
 */
static char *shortcut_escape(const char *text, char shortcut)
{
    if (!text)
        return NULL;                   /* sfree won't choke on this */

    strbuf *sb = strbuf_new();
    shortcut = tolower((unsigned char)shortcut);

    const char *p = text;
    while (*p) {
        if (shortcut != NO_SHORTCUT &&
            tolower((unsigned char)*p) == shortcut) {
            put_byte(sb, '&');
            shortcut = NO_SHORTCUT;    /* stop it happening twice */
        } else if (*p == '&') {
            put_byte(sb, '&');
        }
        put_byte(sb, *p++);
    }
    return strbuf_to_str(sb);
}

/*
 * Work out the text to display for a control labelled `label' whose
 * accelerator is `shortcut'.
 *
 * If the label has a translation, the translation is used verbatim:
 * it is already UTF-8, and the translator is responsible for putting a
 * single '&' in front of whichever character should be the accelerator
 * (or none at all). Otherwise the English text is passed through
 * shortcut_escape as usual.
 *
 * Returns a malloc'ed string.
 */
static char *control_text(const char *label, char shortcut)
{
    const char *translated = i18n_lookup(label);
    if (translated)
        return dupstr(translated);
    return shortcut_escape(label, shortcut);
}

void winctrl_add_shortcuts(struct dlgparam *dp, struct winctrl *c)
{
    int i;
    for (i = 0; i < lenof(c->shortcuts); i++)
        if (c->shortcuts[i] != NO_SHORTCUT) {
            unsigned char s = tolower((unsigned char)c->shortcuts[i]);
            assert(!dp->shortcuts[s]);
            dp->shortcuts[s] = true;
        }
}

void winctrl_rem_shortcuts(struct dlgparam *dp, struct winctrl *c)
{
    int i;
    for (i = 0; i < lenof(c->shortcuts); i++)
        if (c->shortcuts[i] != NO_SHORTCUT) {
            unsigned char s = tolower((unsigned char)c->shortcuts[i]);
            assert(dp->shortcuts[s]);
            dp->shortcuts[s] = false;
        }
}

static int winctrl_cmp_byctrl(void *av, void *bv)
{
    struct winctrl *a = (struct winctrl *)av;
    struct winctrl *b = (struct winctrl *)bv;
    if (a->ctrl < b->ctrl)
        return -1;
    else if (a->ctrl > b->ctrl)
        return +1;
    else
        return 0;
}
static int winctrl_cmp_byid(void *av, void *bv)
{
    struct winctrl *a = (struct winctrl *)av;
    struct winctrl *b = (struct winctrl *)bv;
    if (a->base_id < b->base_id)
        return -1;
    else if (a->base_id > b->base_id)
        return +1;
    else
        return 0;
}
static int winctrl_cmp_byctrl_find(void *av, void *bv)
{
    dlgcontrol *a = (dlgcontrol *)av;
    struct winctrl *b = (struct winctrl *)bv;
    if (a < b->ctrl)
        return -1;
    else if (a > b->ctrl)
        return +1;
    else
        return 0;
}
static int winctrl_cmp_byid_find(void *av, void *bv)
{
    int *a = (int *)av;
    struct winctrl *b = (struct winctrl *)bv;
    if (*a < b->base_id)
        return -1;
    else if (*a >= b->base_id + b->num_ids)
        return +1;
    else
        return 0;
}

void winctrl_init(struct winctrls *wc)
{
    wc->byctrl = newtree234(winctrl_cmp_byctrl);
    wc->byid = newtree234(winctrl_cmp_byid);
}
void winctrl_cleanup(struct winctrls *wc)
{
    struct winctrl *c;

    while ((c = index234(wc->byid, 0)) != NULL) {
        winctrl_remove(wc, c);
        sfree(c->data);
        sfree(c);
    }

    freetree234(wc->byctrl);
    freetree234(wc->byid);
    wc->byctrl = wc->byid = NULL;
}

void winctrl_add(struct winctrls *wc, struct winctrl *c)
{
    struct winctrl *ret;
    if (c->ctrl) {
        ret = add234(wc->byctrl, c);
        assert(ret == c);
    }
    ret = add234(wc->byid, c);
    assert(ret == c);
}

void winctrl_remove(struct winctrls *wc, struct winctrl *c)
{
    struct winctrl *ret;
    ret = del234(wc->byctrl, c);
    ret = del234(wc->byid, c);
    assert(ret == c);
}

struct winctrl *winctrl_findbyctrl(struct winctrls *wc, dlgcontrol *ctrl)
{
    return find234(wc->byctrl, ctrl, winctrl_cmp_byctrl_find);
}

struct winctrl *winctrl_findbyid(struct winctrls *wc, int id)
{
    return find234(wc->byid, &id, winctrl_cmp_byid_find);
}

struct winctrl *winctrl_findbyindex(struct winctrls *wc, int index)
{
    return index234(wc->byid, index);
}

static void move_windows(HWND hwnd, int base_id, int num_ids, LONG dy)
{
    if (!dy)
        return;
    for (int i = 0; i < num_ids; i++) {
        HWND win = GetDlgItem(hwnd, base_id + i);

        RECT rect;
        if (!GetWindowRect(win, &rect))
            continue;

        POINT p;
        p.x = rect.left;
        p.y = rect.top + dy;
        if (!ScreenToClient(hwnd, &p))
            continue;

        SetWindowPos(win, NULL, p.x, p.y, 0, 0,
                     SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOZORDER);
    }
}

void winctrl_layout(struct dlgparam *dp, struct winctrls *wc,
                    struct ctlpos *cp, struct controlset *s, int *id)
{
    struct ctlpos columns[16];
    int ncols, colstart, colspan;

    struct ctlpos tabdelays[16];
    dlgcontrol *tabdelayed[16];
    int ntabdelays;

    struct ctlpos pos;

    char shortcuts[MAX_SHORTCUTS_PER_CTRL];
    int nshortcuts;
    char *escaped;
    int i, actual_base_id, base_id, num_ids, align_id_relative;
    void *data;

    base_id = *id;

    ctrlset_normalise_aligns(s);

    /* Start a containing box, if we have a boxname. */
    if (s->boxname && *s->boxname) {
        struct winctrl *c = snew(struct winctrl);
        c->ctrl = NULL;
        c->base_id = c->align_id = base_id;
        c->num_ids = 1;
        c->data = NULL;
        memset(c->shortcuts, NO_SHORTCUT, lenof(c->shortcuts));
        winctrl_add(wc, c);
        beginbox(cp, s->boxtitle, base_id);
        base_id++;
    }

    /* Draw a title, if we have one. */
    if (!s->boxname && s->boxtitle) {
        struct winctrl *c = snew(struct winctrl);
        c->ctrl = NULL;
        c->base_id = c->align_id = base_id;
        c->num_ids = 1;
        c->data = dupstr(s->boxtitle);
        memset(c->shortcuts, NO_SHORTCUT, lenof(c->shortcuts));
        winctrl_add(wc, c);
        paneltitle(cp, base_id);
        base_id++;
    }

    /* Initially we have just one column. */
    ncols = 1;
    columns[0] = *cp;                  /* structure copy */

    /* And initially, there are no pending tab-delayed controls. */
    ntabdelays = 0;

    /* Loop over each control in the controlset. */
    for (i = 0; i < s->ncontrols; i++) {
        dlgcontrol *ctrl = s->ctrls[i];

        /*
         * Generic processing that pertains to all control types.
         * At the end of this if statement, we'll have produced
         * `ctrl' (a pointer to the control we have to create, or
         * think about creating, in this iteration of the loop),
         * `pos' (a suitable ctlpos with which to position it), and
         * `c' (a winctrl structure to receive details of the
         * dialog IDs). Or we'll have done a `continue', if it was
         * CTRL_COLUMNS and doesn't require any control creation at
         * all.
         */
        if (ctrl->type == CTRL_COLUMNS) {
            assert((ctrl->columns.ncols == 1) ^ (ncols == 1));

            if (ncols == 1) {
                /*
                 * We're splitting into multiple columns.
                 */
                int lpercent, rpercent, lx, rx, i;

                ncols = ctrl->columns.ncols;
                assert(ncols <= lenof(columns));
                for (i = 1; i < ncols; i++)
                    columns[i] = columns[0];   /* structure copy */

                lpercent = 0;
                for (i = 0; i < ncols; i++) {
                    rpercent = lpercent + ctrl->columns.percentages[i];
                    lx = columns[i].xoff + lpercent *
                        (columns[i].width + GAPBETWEEN) / 100;
                    rx = columns[i].xoff + rpercent *
                        (columns[i].width + GAPBETWEEN) / 100;
                    columns[i].xoff = lx;
                    columns[i].width = rx - lx - GAPBETWEEN;
                    lpercent = rpercent;
                }
            } else {
                /*
                 * We're recombining the various columns into one.
                 */
                int maxy = columns[0].ypos;
                int i;
                for (i = 1; i < ncols; i++)
                    if (maxy < columns[i].ypos)
                        maxy = columns[i].ypos;
                ncols = 1;
                columns[0] = *cp;      /* structure copy */
                columns[0].ypos = maxy;
            }

            continue;
        } else if (ctrl->type == CTRL_TABDELAY) {
            int i;

            assert(!ctrl->delay_taborder);
            ctrl = ctrl->tabdelay.ctrl;

            for (i = 0; i < ntabdelays; i++)
                if (tabdelayed[i] == ctrl)
                    break;
            assert(i < ntabdelays);    /* we have to have found it */

            pos = tabdelays[i];        /* structure copy */

            colstart = colspan = -1;   /* indicate this was tab-delayed */

        } else {
            /*
             * If it wasn't one of those, it's a genuine control;
             * so we'll have to compute a position for it now, by
             * checking its column span.
             */
            int col;

            colstart = COLUMN_START(ctrl->column);
            colspan = COLUMN_SPAN(ctrl->column);

            pos = columns[colstart];   /* structure copy */
            pos.width = columns[colstart+colspan-1].width +
                (columns[colstart+colspan-1].xoff - columns[colstart].xoff);

            for (col = colstart; col < colstart+colspan; col++)
                if (pos.ypos < columns[col].ypos)
                    pos.ypos = columns[col].ypos;

            /*
             * If this control is to be tabdelayed, add it to the
             * tabdelay list, and unset pos.hwnd to inhibit actual
             * control creation.
             */
            if (ctrl->delay_taborder) {
                assert(ntabdelays < lenof(tabdelays));
                tabdelays[ntabdelays] = pos;   /* structure copy */
                tabdelayed[ntabdelays] = ctrl;
                ntabdelays++;
                pos.hwnd = NULL;
            }
        }

        /* Most controls don't need anything in c->data. */
        data = NULL;

        /* And they all start off with no shortcuts registered. */
        memset(shortcuts, NO_SHORTCUT, lenof(shortcuts));
        nshortcuts = 0;

        /* Almost all controls start at base_id. */
        actual_base_id = base_id;

        /* For vertical alignment purposes, the most relevant control
         * in a group is usually the last one. But that can be
         * overridden occasionally. */
        align_id_relative = -1;

        /*
         * Now we're ready to actually create the control, by
         * switching on its type.
         */
        switch (ctrl->type) {
          case CTRL_TEXT:
            if (ctrl->text.wrap) {
                char *wrapped, *escaped;
                int lines;
                num_ids = 1;
                wrapped = staticwrap(&pos, cp->hwnd,
                                     i18n_or(ctrl->label), &lines);
                escaped = shortcut_escape(wrapped, NO_SHORTCUT);
                statictext(&pos, escaped, lines, base_id);
                sfree(escaped);
                sfree(wrapped);
            } else {
                num_ids = 1;
                editboxfw(&pos, false, true, NULL, 0, base_id);
                set_dlg_item_text_tr(pos.hwnd, base_id, ctrl->label);
                MakeDlgItemBorderless(pos.hwnd, base_id);
            }
            break;
          case CTRL_EDITBOX:
            if (ctrl->editbox.multiline) {
                /*
                 * A multi-line text area: an optional caption on its
                 * own line, then a box `height' lines tall.
                 */
                int lines = ctrl->editbox.height;
                int edh = EDITHEIGHT + (lines - 1) * STATICHEIGHT;
                const char *mlabel = ctrl->label ?
                    i18n_or(ctrl->label) : NULL;
                RECT mr;

                num_ids = 2;           /* static, edit */
                if (mlabel) {
                    mr.left = GAPBETWEEN;
                    mr.top = pos.ypos;
                    mr.right = cp->width;
                    mr.bottom = STATICHEIGHT;
                    doctl(&pos, mr, "STATIC", WS_CHILD | WS_VISIBLE,
                          0, mlabel, base_id);
                    pos.ypos += STATICHEIGHT + GAPWITHIN;
                }
                mr.left = GAPBETWEEN;
                mr.top = pos.ypos;
                mr.right = cp->width;
                mr.bottom = edh;
                doctl(&pos, mr, "EDIT",
                      WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                      ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN,
                      WS_EX_CLIENTEDGE, "", base_id+1);
                pos.ypos += edh + GAPBETWEEN;
                break;
            }
            num_ids = 2;               /* static, edit */
            escaped = control_text(ctrl->label, ctrl->editbox.shortcut);
            shortcuts[nshortcuts++] = ctrl->editbox.shortcut;
            if (ctrl->editbox.percentwidth == 100) {
                if (ctrl->editbox.has_list)
                    combobox(&pos, escaped,
                             base_id, base_id+1);
                else
                    editboxfw(&pos, ctrl->editbox.password, false, escaped,
                              base_id, base_id+1);
            } else {
                if (ctrl->editbox.has_list) {
                    staticcombo(&pos, escaped, base_id, base_id+1,
                                ctrl->editbox.percentwidth);
                } else {
                    (ctrl->editbox.password ? staticpassedit : staticedit)
                        (&pos, escaped, base_id, base_id+1,
                         ctrl->editbox.percentwidth);
                }
            }
            sfree(escaped);
            break;
          case CTRL_RADIO: {
            num_ids = ctrl->radio.nbuttons + 1;   /* label as well */
            struct radio *buttons;
            int i;

            escaped = control_text(ctrl->label, ctrl->radio.shortcut);
            shortcuts[nshortcuts++] = ctrl->radio.shortcut;

            buttons = snewn(ctrl->radio.nbuttons, struct radio);

            for (i = 0; i < ctrl->radio.nbuttons; i++) {
                buttons[i].text =
                    control_text(ctrl->radio.buttons[i],
                                 (char)(ctrl->radio.shortcuts ?
                                        ctrl->radio.shortcuts[i] :
                                        NO_SHORTCUT));
                buttons[i].id = base_id + 1 + i;
                if (ctrl->radio.shortcuts) {
                    assert(nshortcuts < MAX_SHORTCUTS_PER_CTRL);
                    shortcuts[nshortcuts++] = ctrl->radio.shortcuts[i];
                }
            }

            radioline_common(&pos, escaped, base_id,
                             ctrl->radio.ncolumns,
                             buttons, ctrl->radio.nbuttons);

            for (i = 0; i < ctrl->radio.nbuttons; i++) {
                sfree((char *)buttons[i].text);
            }
            sfree(buttons);
            sfree(escaped);
            break;
          }
          case CTRL_CHECKBOX:
            num_ids = 1;
            escaped = control_text(ctrl->label, ctrl->checkbox.shortcut);
            shortcuts[nshortcuts++] = ctrl->checkbox.shortcut;
            checkbox(&pos, escaped, base_id);
            sfree(escaped);
            break;
          case CTRL_BUTTON:
            escaped = control_text(ctrl->label, ctrl->button.shortcut);
            shortcuts[nshortcuts++] = ctrl->button.shortcut;
            if (ctrl->button.iscancel)
                actual_base_id = IDCANCEL;
            num_ids = 1;
            button(&pos, escaped, actual_base_id, ctrl->button.isdefault);
            sfree(escaped);
            break;
          case CTRL_LISTBOX:
            num_ids = 2;
            escaped = control_text(ctrl->label, ctrl->listbox.shortcut);
            shortcuts[nshortcuts++] = ctrl->listbox.shortcut;
            if (ctrl->listbox.draglist) {
                data = snew(struct prefslist);
                num_ids = 4;
                ((struct prefslist *)data)->nobuttons =
                    ctrl->listbox.nobuttons;
                prefslist(data, &pos, ctrl->listbox.height, escaped,
                          base_id, base_id+1, base_id+2, base_id+3);
                if (!ctrl->listbox.nobuttons) {
                    shortcuts[nshortcuts++] = 'u';   /* Up */
                    shortcuts[nshortcuts++] = 'd';   /* Down */
                }
            } else if (ctrl->listbox.height == 0) {
                /* Drop-down list. */
                if (ctrl->listbox.percentwidth == 100) {
                    staticddlbig(&pos, escaped,
                                 base_id, base_id+1);
                } else {
                    staticddl(&pos, escaped, base_id,
                              base_id+1, ctrl->listbox.percentwidth);
                }
            } else if (ctrl->listbox.tree) {
                /* Ordinary list, shown as a folder hierarchy. */
                treebox(&pos, escaped, base_id, base_id+1,
                        ctrl->listbox.height);
            } else {
                /* Ordinary list. */
                listbox(&pos, escaped, base_id, base_id+1,
                        ctrl->listbox.height, ctrl->listbox.multisel);
            }
            if (ctrl->listbox.ncols) {
                /*
                 * This method of getting the box width is a bit of
                 * a hack; we'd do better to try to retrieve the
                 * actual width in dialog units from doctl() just
                 * before MapDialogRect. But that's going to be no
                 * fun, and this should be good enough accuracy.
                 */
                int width = cp->width * ctrl->listbox.percentwidth;
                int *tabarray;
                int i, percent;

                tabarray = snewn(ctrl->listbox.ncols-1, int);
                percent = 0;
                for (i = 0; i < ctrl->listbox.ncols-1; i++) {
                    percent += ctrl->listbox.percentages[i];
                    tabarray[i] = width * percent / 10000;
                }
                SendDlgItemMessage(cp->hwnd, base_id+1, LB_SETTABSTOPS,
                                   ctrl->listbox.ncols-1, (LPARAM)tabarray);
                sfree(tabarray);
            }
            sfree(escaped);
            break;
          case CTRL_FILESELECT:
            escaped = control_text(ctrl->label, ctrl->fileselect.shortcut);
            shortcuts[nshortcuts++] = ctrl->fileselect.shortcut;
            num_ids = 3;
            if (!ctrl->fileselect.just_button) {
                editbutton(&pos, escaped, base_id, base_id+1,
                           "Browse...", base_id+2);
            } else {
                button(&pos, escaped, base_id+2, false);
            }
            sfree(escaped);
            break;
          case CTRL_FONTSELECT:
            num_ids = 3;
            escaped = control_text(ctrl->label, ctrl->fontselect.shortcut);
            shortcuts[nshortcuts++] = ctrl->fontselect.shortcut;
            statictext(&pos, escaped, 1, base_id);
            staticbtn(&pos, "", base_id+1, "Change...", base_id+2);
            data = fontspec_new_default();
            sfree(escaped);
            break;
          default:
            unreachable("bad control type in winctrl_layout");
        }

        /* Translate the original align_id_relative of -1 into n-1 */
        if (align_id_relative < 0)
            align_id_relative += num_ids;

        /*
         * Create a `struct winctrl' for this control, and advance
         * the dialog ID counter, if it's actually been created
         * (and isn't tabdelayed).
         */
        if (pos.hwnd) {
            struct winctrl *c = snew(struct winctrl);

            c->ctrl = ctrl;
            c->base_id = actual_base_id;
            c->align_id = c->base_id + align_id_relative;
            c->num_ids = num_ids;
            c->data = data;
            memcpy(c->shortcuts, shortcuts, sizeof(shortcuts));
            winctrl_add(wc, c);
            winctrl_add_shortcuts(dp, c);
            if (actual_base_id == base_id)
                base_id += num_ids;

            if (ctrl->align_next_to) {
                /*
                 * Implement align_next_to by looking at the y extents
                 * of the two controls now that both are created, and
                 * moving one or the other downwards so that they're
                 * centred on a common horizontal line.
                 */
                LONG mid2 = 0;
                for (dlgcontrol *thisctrl = ctrl; thisctrl;
                     thisctrl = thisctrl->align_next_to) {
                    struct winctrl *thisc = winctrl_findbyctrl(wc, thisctrl);
                    assert(thisc);

                    HWND win = GetDlgItem(pos.hwnd, thisc->align_id);
                    assert(win);

                    RECT rect;
                    if (!GetWindowRect(win, &rect))
                        continue;
                    if (mid2 < rect.top + rect.bottom)
                        mid2 = rect.top + rect.bottom;
                }

                for (dlgcontrol *thisctrl = ctrl; thisctrl;
                     thisctrl = thisctrl->align_next_to) {
                    struct winctrl *thisc = winctrl_findbyctrl(wc, thisctrl);
                    assert(thisc);

                    HWND win = GetDlgItem(pos.hwnd, thisc->align_id);
                    assert(win);

                    RECT rect;
                    if (!GetWindowRect(win, &rect))
                        continue;

                    LONG dy = (mid2 - (rect.top + rect.bottom)) / 2;
                    move_windows(pos.hwnd, thisc->base_id, thisc->num_ids, dy);
                }
            }
        } else {
            sfree(data);
        }

        if (colstart >= 0) {
            /*
             * Update the ypos in all columns crossed by this
             * control.
             */
            int i;
            for (i = colstart; i < colstart+colspan; i++)
                columns[i].ypos = pos.ypos;
        }
    }

    /*
     * We've now finished laying out the controls; so now update
     * the ctlpos and control ID that were passed in, terminate
     * any containing box, and return.
     */
    for (i = 0; i < ncols; i++)
        if (cp->ypos < columns[i].ypos)
            cp->ypos = columns[i].ypos;
    *id = base_id;

    if (s->boxname && *s->boxname)
        endbox(cp);
}

static void winctrl_set_focus(dlgcontrol *ctrl, struct dlgparam *dp,
                              bool has_focus)
{
    if (has_focus) {
        if (dp->focused)
            dp->lastfocused = dp->focused;
        dp->focused = ctrl;
    } else if (!has_focus && dp->focused == ctrl) {
        dp->lastfocused = dp->focused;
        dp->focused = NULL;
    }
}

dlgcontrol *dlg_last_focused(dlgcontrol *ctrl, dlgparam *dp)
{
    return dp->focused == ctrl ? dp->lastfocused : dp->focused;
}

/*
 * The dialog-box procedure calls this function to handle Windows
 * messages on a control we manage.
 */
bool winctrl_handle_command(struct dlgparam *dp, UINT msg,
                            WPARAM wParam, LPARAM lParam)
{
    struct winctrl *c;
    dlgcontrol *ctrl;
    int i, id;
    bool ret;
    static UINT draglistmsg = WM_NULL;

    /*
     * While the user is dragging an item around in a tree list box, the
     * dialog box holds the mouse capture, so the mouse messages for the
     * drag arrive here rather than at the tree itself.
     */
    if (tree_drag.active &&
        (msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP ||
         msg == WM_CAPTURECHANGED))
        return treebox_drag_mouse(dp, msg, wParam, lParam);

    /*
     * Filter out pointless window messages. Our interest is in
     * WM_COMMAND and the drag list message, and nothing else.
     */
    if (draglistmsg == WM_NULL)
        draglistmsg = RegisterWindowMessage (DRAGLISTMSGSTRING);

    if (msg != draglistmsg && msg != WM_COMMAND && msg != WM_DRAWITEM)
        return false;

    /*
     * Look up the control ID in our data.
     */
    c = NULL;
    for (i = 0; i < dp->nctrltrees; i++) {
        c = winctrl_findbyid(dp->controltrees[i], LOWORD(wParam));
        if (c)
            break;
    }
    if (!c)
        return false;                  /* we have nothing to do */

    if (msg == WM_DRAWITEM) {
        /*
         * Owner-draw request for a panel title.
         */
        LPDRAWITEMSTRUCT di = (LPDRAWITEMSTRUCT) lParam;
        HDC hdc = di->hDC;
        RECT r = di->rcItem;
        SIZE s;

        SetMapMode(hdc, MM_TEXT);      /* ensure logical units == pixels */

        /*
         * The panel title is drawn by hand, so it needs its own
         * translation and wide-character drawing (a translated title
         * is UTF-8, which the ANSI text calls cannot render).
         */
        const char *title = (const char *)c->data;
        wchar_t *title_w = ui_text_w(title);
        if (title_w) {
            GetTextExtentPoint32W(hdc, title_w, wcslen(title_w), &s);
            DrawEdge(hdc, &r, EDGE_ETCHED, BF_ADJUST | BF_RECT);
            TextOutW(hdc,
                     r.left + (r.right-r.left-s.cx)/2,
                     r.top + (r.bottom-r.top-s.cy)/2,
                     title_w, wcslen(title_w));
            sfree(title_w);
        } else {
            GetTextExtentPoint32(hdc, title, strlen(title), &s);
            DrawEdge(hdc, &r, EDGE_ETCHED, BF_ADJUST | BF_RECT);
            TextOut(hdc,
                    r.left + (r.right-r.left-s.cx)/2,
                    r.top + (r.bottom-r.top-s.cy)/2,
                    title, strlen(title));
        }

        return true;
    }

    ctrl = c->ctrl;
    id = LOWORD(wParam) - c->base_id;

    if (!ctrl || !ctrl->handler)
        return false;                  /* nothing we can do here */

    /*
     * From here on we do not issue `return' statements until the
     * very end of the dialog box: any event handler is entitled to
     * ask for a colour selector, so we _must_ always allow control
     * to reach the end of this switch statement so that the
     * subsequent code can test dp->coloursel_wanted().
     */
    ret = false;
    dp->coloursel_wanted = false;

    /*
     * Now switch on the control type and the message.
     */
    switch (ctrl->type) {
      case CTRL_EDITBOX:
        if (msg == WM_COMMAND && !ctrl->editbox.has_list &&
            (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == EN_SETFOCUS);
        if (msg == WM_COMMAND && ctrl->editbox.has_list &&
            (HIWORD(wParam)==CBN_SETFOCUS || HIWORD(wParam)==CBN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == CBN_SETFOCUS);

        if (msg == WM_COMMAND && !ctrl->editbox.has_list &&
            HIWORD(wParam) == EN_CHANGE)
            ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
        if (msg == WM_COMMAND &&
            ctrl->editbox.has_list) {
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                int index, len;
                char *text;

                index = SendDlgItemMessage(dp->hwnd, c->base_id+1,
                                           CB_GETCURSEL, 0, 0);
                len = SendDlgItemMessage(dp->hwnd, c->base_id+1,
                                         CB_GETLBTEXTLEN, index, 0);
                text = snewn(len+1, char);
                SendDlgItemMessage(dp->hwnd, c->base_id+1, CB_GETLBTEXT,
                                   index, (LPARAM)text);
                SetDlgItemText(dp->hwnd, c->base_id+1, text);
                sfree(text);
                ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
            } else if (HIWORD(wParam) == CBN_EDITCHANGE) {
                ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
            } else if (HIWORD(wParam) == CBN_KILLFOCUS) {
                ctrl->handler(ctrl, dp, dp->data, EVENT_REFRESH);
            }

        }
        break;
      case CTRL_RADIO:
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        /*
         * We sometimes get spurious BN_CLICKED messages for the
         * radio button that is just about to _lose_ selection, if
         * we're switching using the arrow keys. Therefore we
         * double-check that the button in wParam is actually
         * checked before generating an event.
         */
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_CLICKED ||
             HIWORD(wParam) == BN_DOUBLECLICKED) &&
            IsDlgButtonChecked(dp->hwnd, LOWORD(wParam))) {
            ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
        }
        break;
      case CTRL_CHECKBOX:
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_CLICKED ||
             HIWORD(wParam) == BN_DOUBLECLICKED)) {
            ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
        }
        break;
      case CTRL_BUTTON:
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (msg == WM_COMMAND &&
            (HIWORD(wParam) == BN_CLICKED ||
             HIWORD(wParam) == BN_DOUBLECLICKED)) {
            ctrl->handler(ctrl, dp, dp->data, EVENT_ACTION);
        }
        break;
      case CTRL_LISTBOX:
        if (msg == WM_COMMAND && ctrl->listbox.height != 0 &&
            (HIWORD(wParam)==LBN_SETFOCUS || HIWORD(wParam)==LBN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == LBN_SETFOCUS);
        if (msg == WM_COMMAND && ctrl->listbox.height == 0 &&
            (HIWORD(wParam)==CBN_SETFOCUS || HIWORD(wParam)==CBN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == CBN_SETFOCUS);
        if (msg == WM_COMMAND && id >= 2 &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (ctrl->listbox.draglist) {
            int pret;
            pret = handle_prefslist(c->data, NULL, 0, (msg != WM_COMMAND),
                                    dp->hwnd, wParam, lParam);
            if (msg == WM_COMMAND && HIWORD(wParam) == LBN_SELCHANGE)
                ctrl->handler(ctrl, dp, dp->data, EVENT_SELCHANGE);
            if (pret & 2)
                ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
            ret = pret & 1;
        } else {
            if (msg == WM_COMMAND && HIWORD(wParam) == LBN_DBLCLK) {
                SetCapture(dp->hwnd);
                ctrl->handler(ctrl, dp, dp->data, EVENT_ACTION);
            } else if (msg == WM_COMMAND && HIWORD(wParam) == LBN_SELCHANGE) {
                ctrl->handler(ctrl, dp, dp->data, EVENT_SELCHANGE);
            }
        }
        break;
      case CTRL_FILESELECT:
        if (msg == WM_COMMAND && id == 1 &&
            (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == EN_SETFOCUS);
        if (msg == WM_COMMAND && id == 2 &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (msg == WM_COMMAND && id == 1 && HIWORD(wParam) == EN_CHANGE)
            ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
        if (id == 2 &&
            (msg == WM_COMMAND &&
             (HIWORD(wParam) == BN_CLICKED ||
              HIWORD(wParam) == BN_DOUBLECLICKED))) {
            Filename *fn_prev = NULL;
            if (!ctrl->fileselect.just_button) {
                wchar_t *text = GetDlgItemTextW_alloc(dp->hwnd, c->base_id+1);
                if (*text)
                    fn_prev = filename_from_wstr(text);
                sfree(text);
            }

            Filename *fn = request_file(
                dp->hwnd, ctrl->fileselect.title, fn_prev,
                ctrl->fileselect.for_writing, NULL, false,
                ctrl->fileselect.filter);
            if (fn_prev)
                filename_free(fn_prev);

            if (fn) {
                if (!ctrl->fileselect.just_button) {
                    SetDlgItemTextW(dp->hwnd, c->base_id + 1,
                                    filename_to_wstr(fn));
                    ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
                } else {
                    assert(!c->data);
                    c->data = fn;
                    ctrl->handler(ctrl, dp, dp->data, EVENT_ACTION);
                    c->data = NULL;
                }
                filename_free(fn);
            }
        }
        break;
      case CTRL_FONTSELECT:
        if (msg == WM_COMMAND && id == 2 &&
            (HIWORD(wParam) == BN_SETFOCUS || HIWORD(wParam) == BN_KILLFOCUS))
            winctrl_set_focus(ctrl, dp, HIWORD(wParam) == BN_SETFOCUS);
        if (id == 2 &&
            (msg == WM_COMMAND &&
             (HIWORD(wParam) == BN_CLICKED ||
              HIWORD(wParam) == BN_DOUBLECLICKED))) {
            CHOOSEFONT cf;
            LOGFONT lf;
            HDC hdc;
            FontSpec *fs = (FontSpec *)c->data;

            hdc = GetDC(0);
            lf.lfHeight = -MulDiv(fs->height,
                                  GetDeviceCaps(hdc, LOGPIXELSY), 72);
            ReleaseDC(0, hdc);
            lf.lfWidth = lf.lfEscapement = lf.lfOrientation = 0;
            lf.lfItalic = lf.lfUnderline = lf.lfStrikeOut = 0;
            lf.lfWeight = (fs->isbold ? FW_BOLD : 0);
            lf.lfCharSet = fs->charset;
            lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
            lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
            lf.lfQuality = DEFAULT_QUALITY;
            lf.lfPitchAndFamily = FIXED_PITCH | FF_DONTCARE;
            strncpy(lf.lfFaceName, fs->name,
                    sizeof(lf.lfFaceName) - 1);
            lf.lfFaceName[sizeof(lf.lfFaceName) - 1] = '\0';

            cf.lStructSize = sizeof(cf);
            cf.hwndOwner = dp->hwnd;
            cf.lpLogFont = &lf;
            cf.Flags = (dp->fixed_pitch_fonts ? CF_FIXEDPITCHONLY : 0) |
                CF_FORCEFONTEXIST | CF_INITTOLOGFONTSTRUCT | CF_SCREENFONTS;

            if (ChooseFont(&cf)) {
                fs = fontspec_new(lf.lfFaceName, (lf.lfWeight == FW_BOLD),
                                  cf.iPointSize / 10, lf.lfCharSet);
                dlg_fontsel_set(ctrl, dp, fs);
                fontspec_free(fs);

                ctrl->handler(ctrl, dp, dp->data, EVENT_VALCHANGE);
            }
        }
        break;
    }

    /*
     * If the above event handler has asked for a colour selector,
     * now is the time to generate one.
     */
    if (dp->coloursel_wanted) {
        static CHOOSECOLOR cc;
        static DWORD custom[16] = { 0 };    /* zero initialisers */
        cc.lStructSize = sizeof(cc);
        cc.hwndOwner = dp->hwnd;
        cc.hInstance = (HWND) hinst;
        cc.lpCustColors = custom;
        cc.rgbResult = RGB(dp->coloursel_result.r,
                           dp->coloursel_result.g,
                           dp->coloursel_result.b);
        cc.Flags = CC_FULLOPEN | CC_RGBINIT;
        if (ChooseColor(&cc)) {
            dp->coloursel_result.r =
                (unsigned char) (cc.rgbResult & 0xFF);
            dp->coloursel_result.g =
                (unsigned char) (cc.rgbResult >> 8) & 0xFF;
            dp->coloursel_result.b =
                (unsigned char) (cc.rgbResult >> 16) & 0xFF;
            dp->coloursel_result.ok = true;
        } else
            dp->coloursel_result.ok = false;
        ctrl->handler(ctrl, dp, dp->data, EVENT_CALLBACK);
    }

    return ret;
}

/*
 * ======================================================================
 * Renaming the item of a tree list box in place.
 *
 * Choosing `Rename' in the context menu puts an edit box over the
 * item's label, in the same way that renaming a file works in Explorer.
 * Enter, or clicking somewhere else in the dialog, commits the new
 * name; Escape abandons it. A committed name is passed to the control's
 * handler as an EVENT_RENAME, with the full new name (folder path
 * included) in dp->tree_newname. If a folder was renamed, the folder's
 * old path is in dp->tree_folder, as for an EVENT_OPEN_FOLDER.
 * ======================================================================
 */

struct rename_edit {
    HWND edit;                   /* the edit box overlaying the label */
    WNDPROC oldproc;             /* the edit box's previous window proc */
    struct dlgparam *dp;
    dlgcontrol *ctrl;
    HTREEITEM item;
    bool done;                   /* commit or cancel has already happened */
};

/* The text typed into the rename box, trimmed, or NULL if it's empty. */
static char *rename_edit_text(HWND edit)
{
    int len = GetWindowTextLengthW(edit);
    wchar_t *wtext;
    char *text, *start;
    size_t taillen;

    if (len <= 0)
        return NULL;

    wtext = snewn(len + 1, wchar_t);
    GetWindowTextW(edit, wtext, len + 1);
    text = dup_wc_to_mb(DEFAULT_CODEPAGE, wtext, "?");
    sfree(wtext);

    /* A session name can neither start nor end with a space. */
    start = text;
    while (*start == ' ')
        start++;
    taillen = strlen(start);
    while (taillen > 0 && start[taillen-1] == ' ')
        taillen--;

    if (taillen == 0) {
        sfree(text);
        return NULL;
    }

    memmove(text, start, taillen);
    text[taillen] = '\0';
    return text;
}

/*
 * The name that a session or folder with the '/'-separated path
 * `oldpath' would have if its last component became `leaf'. So
 * "prod/web-01" becomes "prod/<leaf>", and "prod" becomes "<leaf>".
 */
static char *rename_new_name(const char *oldpath, const char *leaf)
{
    const char *slash = strrchr(oldpath, '/');
    strbuf *sb;
    char *ret;

    if (!slash)
        return dupstr(leaf);

    sb = strbuf_new();
    put_data(sb, oldpath, slash - oldpath);
    put_byte(sb, '/');
    put_dataz(sb, leaf);
    ret = strbuf_to_str(sb);
    return ret;
}

static void rename_edit_finish(struct rename_edit *re, bool commit)
{
    HWND edit = re->edit;
    HWND tv = GetParent(edit);
    struct dlgparam *dp = re->dp;
    dlgcontrol *ctrl = re->ctrl;
    HTREEITEM item = re->item;
    bool is_folder = tree_index_of_item(tv, item) < 0;
    bool hadfocus = (GetFocus() == edit);
    char *leaf = NULL, *oldname = NULL, *newname = NULL;

    if (re->done)
        return;
    re->done = true;

    if (commit) {
        leaf = rename_edit_text(edit);
        if (leaf) {
            oldname = tree_item_path(tv, item);
            if (oldname)
                newname = rename_new_name(oldname, leaf);
            sfree(leaf);
        }
    }

    /*
     * Put the edit box's own window procedure back before destroying
     * it, so that the destruction messages don't come back here and
     * the state block can be freed.
     */
    SetWindowLongPtr(edit, GWLP_WNDPROC, (LONG_PTR)re->oldproc);
    sfree(re);
    DestroyWindow(edit);

    if (hadfocus && IsWindow(tv))
        SetFocus(tv);

    if (!newname) {
        /* Cancelled, nothing typed, or no name could be worked out. */
        sfree(oldname);
        return;
    }

    if (!IsWindow(tv)) {
        /* The dialog went away under us; there's nothing to rename. */
        sfree(oldname);
        sfree(newname);
        return;
    }

    /*
     * Make sure the portable layer sees the item being renamed as the
     * selected one. A click which moved the focus away has probably
     * selected something else in the tree already, and the rename must
     * apply to the item the user asked to rename.
     */
    TreeView_SelectItem(tv, item);

    sfree(dp->tree_newname);
    dp->tree_newname = newname;
    if (is_folder) {
        /*
         * For a folder, the old path has to be reported too, since the
         * selection can't stand for it (folders have no listbox index).
         */
        sfree(dp->tree_folder);
        dp->tree_folder = oldname;
        oldname = NULL;

        /*
         * If the folder was open, it should stay open under its new
         * name when the tree is rebuilt below. (If the rename turns out
         * to be refused, this simply records a path that doesn't exist,
         * which does no harm.)
         */
        if (folder_is_expanded(dp->tree_folder))
            set_folder_expanded(newname, true);
    }
    ctrl->handler(ctrl, dp, dp->data, EVENT_RENAME);
    sfree(dp->tree_newname);
    dp->tree_newname = NULL;
    sfree(dp->tree_folder);
    dp->tree_folder = NULL;
    sfree(oldname);
}

static LRESULT CALLBACK rename_edit_proc(HWND hwnd, UINT msg,
                                         WPARAM wParam, LPARAM lParam)
{
    struct rename_edit *re = (struct rename_edit *)GetWindowLongPtr(
        hwnd, GWLP_USERDATA);
    WNDPROC oldproc;

    if (!re)
        return DefWindowProc(hwnd, msg, wParam, lParam);

    oldproc = re->oldproc;

    switch (msg) {
      case WM_GETDLGCODE:
        /*
         * Claim Enter and Escape for ourselves: here they mean `commit'
         * and `cancel', not `press the default button' and `close the
         * dialog'. Everything else is left to the edit box, so that
         * typing, the arrow keys and Tab all work normally.
         */
        if (lParam) {
            MSG *m = (MSG *)lParam;
            if (m->message == WM_KEYDOWN &&
                (m->wParam == VK_RETURN || m->wParam == VK_ESCAPE))
                return DLGC_WANTMESSAGE;
        }
        break;

      case WM_KEYDOWN:
        if (wParam == VK_RETURN || wParam == VK_ESCAPE) {
            rename_edit_finish(re, wParam == VK_RETURN);
            return 0;
        }
        break;

      case WM_CHAR:
        /* Swallow the characters of the keys handled above. */
        if (wParam == '\r' || wParam == '\n' || wParam == 27)
            return 0;
        break;

      case WM_KILLFOCUS:
        /*
         * Clicking elsewhere commits the new name, as when renaming a
         * file in Explorer - unless the dialog is closing, in which
         * case there is nothing to commit it to.
         */
        rename_edit_finish(re, !re->dp->ended);
        return 0;

      case WM_NCDESTROY:
        /*
         * The edit box is being destroyed by someone else (probably
         * because the dialog is going away), so just tidy up.
         */
        SetWindowLongPtr(hwnd, GWLP_USERDATA, 0);
        sfree(re);
        return CallWindowProc(oldproc, hwnd, msg, wParam, lParam);
    }

    return CallWindowProc(oldproc, hwnd, msg, wParam, lParam);
}

/* Put an edit box over the label of `item', and let the user type. */
static void treebox_rename_item(struct dlgparam *dp, dlgcontrol *ctrl,
                                HWND tv, HTREEITEM item)
{
    struct rename_edit *re;
    RECT r;
    char *text;
    wchar_t *wtext;
    HWND edit;
    HFONT font;
    int width;

    if (!TreeView_GetItemRect(tv, item, &r, TRUE))
        return;

    text = tree_item_text(tv, item);
    if (!text)
        return;
    wtext = dup_mb_to_wc(DEFAULT_CODEPAGE, text);
    sfree(text);
    if (!wtext)
        return;

    /* A little extra room, so that a short label doesn't cramp typing. */
    width = r.right - r.left + 20;

    edit = CreateWindowEx(0, "EDIT", NULL,
                          WS_CHILD | ES_AUTOHSCROLL | ES_LEFT,
                          r.left, r.top, width, r.bottom - r.top,
                          tv, NULL, hinst, NULL);
    if (!edit) {
        sfree(wtext);
        return;
    }

    font = (HFONT)SendMessage(tv, WM_GETFONT, 0, 0);
    if (font)
        SendMessage(edit, WM_SETFONT, (WPARAM)font, MAKELPARAM(true, 0));
    SetWindowTextW(edit, wtext);
    sfree(wtext);

    re = snew(struct rename_edit);
    re->edit = edit;
    re->dp = dp;
    re->ctrl = ctrl;
    re->item = item;
    re->done = false;
    SetWindowLongPtr(edit, GWLP_USERDATA, (LONG_PTR)re);
    re->oldproc = (WNDPROC)SetWindowLongPtr(
        edit, GWLP_WNDPROC, (LONG_PTR)rename_edit_proc);

    ShowWindow(edit, SW_SHOW);
    SetFocus(edit);
    SendMessage(edit, EM_SETSEL, 0, -1);
}

/*
 * ======================================================================
 * Right-click menu for the items of a tree list box.
 *
 * The items of a tree list box are saved sessions and the folders they
 * live in, so the commands are the things one wants to do with them:
 * `Open' starts the session (exactly as double-clicking it does),
 * `Rename' changes a session's name, or a folder's (passed to the
 * handler as an EVENT_RENAME, with the new name in dp->tree_newname and
 * the old folder path, if any, in dp->tree_folder), and `Batch open'
 * asks for every session in a folder to be started at once (an
 * EVENT_OPEN_FOLDER, with the folder's path in dp->tree_folder).
 * ======================================================================
 */

#define TREEMENU_CMD_OPEN 1
#define TREEMENU_CMD_RENAME 2

/*
 * Add an item to the tree's context menu. The label goes through
 * i18n_menu_label_w(), which also takes any keyboard shortcut out of it:
 * the menus this application pops up never advertise one.
 */
static void treemenu_add(HMENU menu, UINT id, const char *text)
{
    wchar_t *wtext = i18n_menu_label_w(text);

    if (!wtext)
        return;

    AppendMenuW(menu, MF_ENABLED, id, wtext);
    sfree(wtext);
}

/*
 * Handle a right-click in the tree `tv', which belongs to dialog
 * control `ctrl'. Returns true if the dialog should consider the
 * message dealt with.
 */
static bool treebox_context_menu(struct dlgparam *dp, dlgcontrol *ctrl,
                                 HWND tv)
{
    TVHITTESTINFO ht;
    POINT pt;
    HMENU menu;
    int cmd, index;
    bool is_folder;

    /*
     * Find out which item the user clicked on. A right-click on the
     * empty space below the tree has no meaning.
     */
    GetCursorPos(&pt);
    ht.pt = pt;
    ScreenToClient(tv, &ht.pt);
    ht.flags = 0;
    if (!TreeView_HitTest(tv, &ht) ||
        !(ht.flags & (TVHT_ONITEM | TVHT_ONITEMRIGHT)))
        return false;

    /*
     * Select the item under the cursor without letting that look like
     * the user clicking a session (which would load it before the
     * menu has even appeared).
     */
    {
        bool was_rebuilding = tree_rebuilding;
        tree_rebuilding = true;
        TreeView_SelectItem(tv, ht.hItem);
        tree_rebuilding = was_rebuilding;
    }
    index = tree_index_of_item(tv, ht.hItem);
    is_folder = index < 0;

    menu = CreatePopupMenu();
    if (!menu)
        return false;
    if (is_folder) {
        treemenu_add(menu, TREEMENU_CMD_OPEN, "&Batch Open");
        treemenu_add(menu, TREEMENU_CMD_RENAME, "&Rename");
    } else {
        treemenu_add(menu, TREEMENU_CMD_OPEN, "&Open");
        /*
         * Item 0 is the synthetic `Default Settings' entry, which
         * doesn't stand for a stored session, so there is nothing to
         * rename.
         */
        if (index > 0)
            treemenu_add(menu, TREEMENU_CMD_RENAME, "&Rename");
    }
    cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                         pt.x, pt.y, 0, dp->hwnd, NULL);
    DestroyMenu(menu);

    if (cmd == TREEMENU_CMD_RENAME) {
        treebox_rename_item(dp, ctrl, tv, ht.hItem);
        return true;
    }

    if (cmd != TREEMENU_CMD_OPEN)
        return false;

    if (!is_folder) {
        /*
         * Opening a session is the same as double-clicking it: the
         * handler works it out from the tree's selection.
         */
        ctrl->handler(ctrl, dp, dp->data, EVENT_ACTION);
        return true;
    }

    {
        char *path = tree_item_path(tv, ht.hItem);
        if (!path)
            return false;
        sfree(dp->tree_folder);
        dp->tree_folder = path;
        ctrl->handler(ctrl, dp, dp->data, EVENT_OPEN_FOLDER);
        sfree(dp->tree_folder);
        dp->tree_folder = NULL;
        return true;
    }
}

/*
 * The dialog-box procedure calls this function to let us handle the
 * notifications (WM_NOTIFY) sent by those of our controls which use
 * them, which currently means the tree view that saved sessions are
 * displayed in.
 */
bool winctrl_handle_notify(struct dlgparam *dp, WPARAM wParam, LPARAM lParam)
{
    NMHDR *nh = (NMHDR *)lParam;
    struct winctrl *c;
    dlgcontrol *ctrl;
    HTREEITEM item;
    int i;

    if (!nh)
        return false;

    c = NULL;
    for (i = 0; i < dp->nctrltrees; i++) {
        c = winctrl_findbyid(dp->controltrees[i], (int)LOWORD(wParam));
        if (c)
            break;
    }
    if (!c)
        return false;

    /* Make sure it really came from the control we think it did. */
    if (nh->hwndFrom != GetDlgItem(dp->hwnd, c->base_id+1))
        return false;

    ctrl = c->ctrl;
    if (!ctrl || !ctrl->handler)
        return false;
    if (ctrl->type != CTRL_LISTBOX || !ctrl->listbox.tree)
        return false;

    switch (nh->code) {
      case NM_SETFOCUS:
        winctrl_set_focus(ctrl, dp, true);
        break;

      case NM_KILLFOCUS:
        winctrl_set_focus(ctrl, dp, false);
        break;

      case NM_DBLCLK:
        /*
         * Double-clicking a session loads it, exactly as in a list
         * box. Double-clicking a folder is left to the tree view
         * itself, which expands or collapses it.
         */
        item = TreeView_GetSelection(nh->hwndFrom);
        if (tree_index_of_item(nh->hwndFrom, item) >= 0) {
            SetCapture(dp->hwnd);
            ctrl->handler(ctrl, dp, dp->data, EVENT_ACTION);
            return true;
        }
        break;

      case TVN_SELCHANGEDA:
      case TVN_SELCHANGEDW:
        /*
         * Changes caused by our own rebuilding or programmatic
         * selection (e.g. while the user types a session name) are
         * not clicks on a session, so don't report them.
         */
        if (!tree_rebuilding) {
            /*
             * Clicking a session loads it and refreshes the settings
             * controls. Lock drawing on the dialog while that runs,
             * then let only the controls whose contents actually
             * changed repaint: the dialog background and the static
             * labels are never invalidated, so they do not flicker.
             */
            LockWindowUpdate(dp->hwnd);
            ctrl->handler(ctrl, dp, dp->data, EVENT_SELCHANGE);
            LockWindowUpdate(NULL);
        }
        break;

      case TVN_BEGINDRAGA:
      case TVN_BEGINDRAGW: {
        /*
         * The user has started to drag an item. Take the mouse capture
         * and keep track of where it goes; see treebox_drag_drop(),
         * which works out what to do with it when it is released.
         */
        NMTREEVIEW *nmtv = (NMTREEVIEW *)lParam;

        treebox_begin_drag(dp, ctrl, nh->hwndFrom, nmtv->itemNew.hItem);
        return true;
      }

      case NM_RCLICK:
        /*
         * Right-clicking an item offers a context menu: `Open' for a
         * session, `Batch open' for a folder.
         */
        return treebox_context_menu(dp, ctrl, nh->hwndFrom);

      case TVN_ITEMEXPANDEDA:
      case TVN_ITEMEXPANDEDW: {
        /*
         * A folder has been opened or shut: remember that, so that it
         * stays that way when the list is rebuilt.
         */
        NMTREEVIEW *nmtv = (NMTREEVIEW *)lParam;

        if (tree_rebuilding)
            break;             /* our own doing, not the user's */

        if (tree_index_of_item(nh->hwndFrom, nmtv->itemNew.hItem) < 0) {
            char *path = tree_item_path(nh->hwndFrom, nmtv->itemNew.hItem);
            if (path) {
                set_folder_expanded(path, nmtv->action == TVE_EXPAND);
                sfree(path);
            }
        }
        break;
      }
    }

    return false;
}

/*
 * This function can be called to produce context help on a
 * control. Returns true if it has actually launched some help.
 */
bool winctrl_context_help(struct dlgparam *dp, HWND hwnd, int id)
{
    int i;
    struct winctrl *c;

    /*
     * Look up the control ID in our data.
     */
    c = NULL;
    for (i = 0; i < dp->nctrltrees; i++) {
        c = winctrl_findbyid(dp->controltrees[i], id);
        if (c)
            break;
    }
    if (!c)
        return false;                  /* we have nothing to do */

    /*
     * This is the Windows front end, so we're allowed to assume
     * `helpctx' is a context string.
     */
    if (!c->ctrl || !c->ctrl->helpctx)
        return false;            /* no help available for this ctrl */

    launch_help(hwnd, c->ctrl->helpctx);
    return true;
}

/*
 * Now the various functions that the platform-independent
 * mechanism can call to access the dialog box entries.
 */

static struct winctrl *dlg_findbyctrl(struct dlgparam *dp, dlgcontrol *ctrl)
{
    int i;

    for (i = 0; i < dp->nctrltrees; i++) {
        struct winctrl *c = winctrl_findbyctrl(dp->controltrees[i], ctrl);
        if (c)
            return c;
    }
    return NULL;
}

bool dlg_is_visible(dlgcontrol *ctrl, dlgparam *dp)
{
    /*
     * In this implementation of the dialog box, we physically
     * uncreate controls that aren't in a visible panel of the config
     * box. So we can tell if a control is visible just by checking if
     * it _exists_.
     */
    return dlg_findbyctrl(dp, ctrl) != NULL;
}

void dlg_radiobutton_set(dlgcontrol *ctrl, dlgparam *dp, int whichbutton)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_RADIO);
    CheckRadioButton(dp->hwnd,
                     c->base_id + 1,
                     c->base_id + c->ctrl->radio.nbuttons,
                     c->base_id + 1 + whichbutton);
}

int dlg_radiobutton_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int i;
    assert(c && c->ctrl->type == CTRL_RADIO);
    for (i = 0; i < c->ctrl->radio.nbuttons; i++)
        if (IsDlgButtonChecked(dp->hwnd, c->base_id + 1 + i))
            return i;
    unreachable("no radio button was checked");
}

void dlg_checkbox_set(dlgcontrol *ctrl, dlgparam *dp, bool checked)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_CHECKBOX);
    CheckDlgButton(dp->hwnd, c->base_id, checked);
}

bool dlg_checkbox_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_CHECKBOX);
    return 0 != IsDlgButtonChecked(dp->hwnd, c->base_id);
}

void dlg_control_enable(dlgcontrol *ctrl, dlgparam *dp, bool enabled)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int i, first = 0, n = 1;

    /*
     * Controls on panels that aren't currently shown don't exist, so
     * there is nothing to grey out; their handler is refreshed when
     * the panel is next created, and can set the state then.
     */
    if (!c)
        return;

    switch (c->ctrl->type) {
      case CTRL_RADIO:
        /*
         * A group of radio buttons occupies the ids base_id+1 ..
         * base_id+nbuttons; a single checkbox is just base_id.
         */
        first = 1;
        n = c->ctrl->radio.nbuttons;
        break;
      case CTRL_CHECKBOX:
        break;
      default:
        return;
    }

    for (i = 0; i < n; i++)
        EnableWindow(GetDlgItem(dp->hwnd, c->base_id + first + i),
                     enabled);
}

void dlg_editbox_set(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);
    SetDlgItemText(dp->hwnd, c->base_id+1, text);
}

void dlg_editbox_set_utf8(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);
    wchar_t *wtext = dup_mb_to_wc(CP_UTF8, text);
    SetDlgItemTextW(dp->hwnd, c->base_id+1, wtext);
    sfree(wtext);
}

char *dlg_editbox_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);
    return GetDlgItemText_alloc(dp->hwnd, c->base_id+1);
}

char *dlg_editbox_get_utf8(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);
    wchar_t *wtext = GetDlgItemTextW_alloc(dp->hwnd, c->base_id+1);
    char *text = dup_wc_to_mb(CP_UTF8, wtext, "");
    sfree(wtext);
    return text;
}

void dlg_editbox_select_range(dlgcontrol *ctrl, dlgparam *dp,
                              size_t start, size_t len)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_EDITBOX);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, EM_SETSEL, start, start+len);
}

/* The `listbox' functions can also apply to combo boxes. */

/* True if this list box is implemented as a tree view. */
static bool listbox_is_tree(struct winctrl *c)
{
    return c->ctrl->type == CTRL_LISTBOX && c->ctrl->listbox.tree;
}

void dlg_listbox_clear(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)));
    if (listbox_is_tree(c)) {
        tree_rebuilding = true;
        TreeView_DeleteAllItems(GetDlgItem(dp->hwnd, c->base_id+1));
        return;
    }
    msg = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
           LB_RESETCONTENT : CB_RESETCONTENT);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, 0, 0);
}

void dlg_listbox_del(dlgcontrol *ctrl, dlgparam *dp, int index)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)));
    if (listbox_is_tree(c)) {
        HWND tv = GetDlgItem(dp->hwnd, c->base_id+1);
        HTREEITEM item = tree_item_by_index(tv, TVI_ROOT, index);
        if (item)
            TreeView_DeleteItem(tv, item);
        return;
    }
    msg = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
           LB_DELETESTRING : CB_DELETESTRING);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, index, 0);
}

/*
 * Add an item of text to a list box or combo box, translating it if
 * the table has an entry. Items are display-only: the config code
 * reads selections back by index or by numeric id, never by text, so
 * translating the display text is safe.
 */
static LRESULT send_item_text(HWND hwnd, int id, int msg, const char *text)
{
    wchar_t *wtext = ui_text_w(text);
    if (wtext) {
        LRESULT r = SendDlgItemMessageW(hwnd, id, msg, 0, (LPARAM)wtext);
        sfree(wtext);
        return r;
    }
    return SendDlgItemMessage(hwnd, id, msg, 0, (LPARAM)text);
}

void dlg_listbox_add(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)));
    if (listbox_is_tree(c)) {
        HWND tv = GetDlgItem(dp->hwnd, c->base_id+1);
        tree_add_item(tv, text, tree_count_items(tv, TVI_ROOT));
        return;
    }
    msg = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
           LB_ADDSTRING : CB_ADDSTRING);
    send_item_text(dp->hwnd, c->base_id+1, msg, text);
}

/*
 * Each listbox entry may have a numeric id associated with it.
 * Note that some front ends only permit a string to be stored at
 * each position, which means that _if_ you put two identical
 * strings in any listbox then you MUST not assign them different
 * IDs and expect to get meaningful results back.
 */
void dlg_listbox_addwithid(dlgcontrol *ctrl, dlgparam *dp,
                           char const *text, int id)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg, msg2, index;
    assert(c &&
           (c->ctrl->type == CTRL_LISTBOX ||
            (c->ctrl->type == CTRL_EDITBOX &&
             c->ctrl->editbox.has_list)));
    if (listbox_is_tree(c)) {
        tree_add_item(GetDlgItem(dp->hwnd, c->base_id+1), text, id);
        return;
    }
    msg = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
           LB_ADDSTRING : CB_ADDSTRING);
    msg2 = (c->ctrl->type==CTRL_LISTBOX && c->ctrl->listbox.height!=0 ?
            LB_SETITEMDATA : CB_SETITEMDATA);
    index = (int)send_item_text(dp->hwnd, c->base_id+1, msg, text);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, msg2, index, (LPARAM)id);
}

int dlg_listbox_getid(dlgcontrol *ctrl, dlgparam *dp, int index)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c && c->ctrl->type == CTRL_LISTBOX);
    if (listbox_is_tree(c)) {
        HWND tv = GetDlgItem(dp->hwnd, c->base_id+1);
        HTREEITEM item = tree_item_by_index(tv, TVI_ROOT, index);
        return item ? tree_index_of_item(tv, item) : -1;
    }
    msg = (c->ctrl->listbox.height != 0 ? LB_GETITEMDATA : CB_GETITEMDATA);
    return
        SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, index, 0);
}

/* dlg_listbox_index returns <0 if no single element is selected. */
int dlg_listbox_index(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg, ret;
    assert(c && c->ctrl->type == CTRL_LISTBOX);
    if (listbox_is_tree(c)) {
        HWND tv = GetDlgItem(dp->hwnd, c->base_id+1);
        return tree_index_of_item(tv, TreeView_GetSelection(tv));
    }
    if (c->ctrl->listbox.multisel) {
        assert(c->ctrl->listbox.height != 0); /* not combo box */
        ret = SendDlgItemMessage(dp->hwnd, c->base_id+1, LB_GETSELCOUNT, 0, 0);
        if (ret == LB_ERR || ret > 1)
            return -1;
    }
    msg = (c->ctrl->listbox.height != 0 ? LB_GETCURSEL : CB_GETCURSEL);
    ret = SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, 0, 0);
    if (ret == LB_ERR)
        return -1;
    else
        return ret;
}

const char *dlg_listbox_get_folder(dlgcontrol *ctrl, dlgparam *dp)
{
    (void)ctrl;
    return dp->tree_folder;
}

const char *dlg_listbox_get_rename(dlgcontrol *ctrl, dlgparam *dp)
{
    (void)ctrl;
    return dp->tree_newname;
}

bool dlg_listbox_issel(dlgcontrol *ctrl, dlgparam *dp, int index)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_LISTBOX &&
           c->ctrl->listbox.multisel &&
           c->ctrl->listbox.height != 0);
    return
        SendDlgItemMessage(dp->hwnd, c->base_id+1, LB_GETSEL, index, 0);
}

void dlg_listbox_select(dlgcontrol *ctrl, dlgparam *dp, int index)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int msg;
    assert(c && c->ctrl->type == CTRL_LISTBOX &&
           !c->ctrl->listbox.multisel);
    if (listbox_is_tree(c)) {
        HWND tv = GetDlgItem(dp->hwnd, c->base_id+1);
        HTREEITEM item = tree_item_by_index(tv, TVI_ROOT, index);
        if (item) {
            /*
             * Selecting an item makes the tree reveal it, which can
             * open folders that were shut. That's useful when the user
             * is typing a session name, but it isn't the user opening
             * the folder themselves, so don't add it to the list of
             * folders we remember as open.
             */
            bool was_rebuilding = tree_rebuilding;
            tree_rebuilding = true;
            TreeView_SelectItem(tv, item);
            tree_rebuilding = was_rebuilding;
        }
        return;
    }
    msg = (c->ctrl->listbox.height != 0 ? LB_SETCURSEL : CB_SETCURSEL);
    SendDlgItemMessage(dp->hwnd, c->base_id+1, msg, index, 0);
}

void dlg_text_set(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_TEXT);
    set_dlg_item_text_tr(dp->hwnd, c->base_id, text);
}

void dlg_label_change(dlgcontrol *ctrl, dlgparam *dp, char const *text)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    char *escaped = NULL;
    int id = -1;

    assert(c);
    switch (c->ctrl->type) {
      case CTRL_EDITBOX:
        escaped = control_text(text, c->ctrl->editbox.shortcut);
        id = c->base_id;
        break;
      case CTRL_RADIO:
        escaped = control_text(text, c->ctrl->radio.shortcut);
        id = c->base_id;
        break;
      case CTRL_CHECKBOX:
        escaped = control_text(text, ctrl->checkbox.shortcut);
        id = c->base_id;
        break;
      case CTRL_BUTTON:
        escaped = control_text(text, ctrl->button.shortcut);
        id = c->base_id;
        break;
      case CTRL_LISTBOX:
        escaped = control_text(text, ctrl->listbox.shortcut);
        id = c->base_id;
        break;
      case CTRL_FILESELECT:
        escaped = control_text(text, ctrl->fileselect.shortcut);
        if (ctrl->fileselect.just_button)
            id = c->base_id + 2;       /* the button */
        else
            id = c->base_id;           /* the label */
        break;
      case CTRL_FONTSELECT:
        escaped = control_text(text, ctrl->fontselect.shortcut);
        id = c->base_id;
        break;
      default:
        unreachable("bad control type in label_change");
    }
    if (escaped) {
        /* Translated labels need the wide-character path. */
        set_dlg_item_text_tr(dp->hwnd, id, escaped);
        sfree(escaped);
    }
}

void dlg_filesel_set(dlgcontrol *ctrl, dlgparam *dp, Filename *fn)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c);
    assert(c->ctrl->type == CTRL_FILESELECT);
    assert(!c->ctrl->fileselect.just_button);
    SetDlgItemTextW(dp->hwnd, c->base_id+1, fn->wpath);
}

Filename *dlg_filesel_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c);
    assert(c->ctrl->type == CTRL_FILESELECT);
    if (!c->ctrl->fileselect.just_button) {
        wchar_t *tmp = GetDlgItemTextW_alloc(dp->hwnd, c->base_id+1);
        Filename *ret = filename_from_wstr(tmp);
        sfree(tmp);
        return ret;
    } else {
        return filename_copy(c->data);
    }
}

void dlg_fontsel_set(dlgcontrol *ctrl, dlgparam *dp, FontSpec *fs)
{
    char *buf, *boldstr;
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_FONTSELECT);

    fontspec_free((FontSpec *)c->data);
    c->data = fontspec_copy(fs);

    boldstr = (fs->isbold ? "bold, " : "");
    if (fs->height == 0)
        buf = dupprintf("Font: %s, %sdefault height", fs->name, boldstr);
    else
        buf = dupprintf("Font: %s, %s%d-%s", fs->name, boldstr,
                        (fs->height < 0 ? -fs->height : fs->height),
                        (fs->height < 0 ? "pixel" : "point"));
    SetDlgItemText(dp->hwnd, c->base_id+1, buf);
    sfree(buf);

    dlg_auto_set_fixed_pitch_flag(dp);
}

FontSpec *dlg_fontsel_get(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    assert(c && c->ctrl->type == CTRL_FONTSELECT);
    return fontspec_copy((FontSpec *)c->data);
}

/*
 * Bracketing a large set of updates in these two functions will
 * cause the front end (if possible) to delay updating the screen
 * until it's all complete, thus avoiding flicker.
 */
void dlg_update_start(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    if (c && c->ctrl->type == CTRL_LISTBOX) {
        if (c->ctrl->listbox.tree)
            tree_rebuilding = true;
        SendDlgItemMessage(dp->hwnd, c->base_id+1, WM_SETREDRAW, false, 0);
    }
}

void dlg_update_done(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    if (c && c->ctrl->type == CTRL_LISTBOX) {
        HWND hw = GetDlgItem(dp->hwnd, c->base_id+1);
        SendMessage(hw, WM_SETREDRAW, true, 0);
        if (c->ctrl->listbox.tree) {
            /*
             * The tree has been rebuilt from scratch, so put back any
             * folders the user had open.
             */
            tree_rebuilding = false;
            tree_restore_expanded_folders(hw, TVI_ROOT);

            /*
             * Likewise whatever was being dragged when the rebuild was
             * asked for, which is where the user expects to be now.
             */
            if (tree_pending_select) {
                HTREEITEM item = tree_find_item_by_path(
                    hw, TVI_ROOT, tree_pending_select);
                sfree(tree_pending_select);
                tree_pending_select = NULL;
                if (item) {
                    TreeView_SelectItem(hw, item);
                    TreeView_EnsureVisible(hw, item);
                }
            }
        }
        InvalidateRect(hw, NULL, true);
    }
}

void dlg_set_focus(dlgcontrol *ctrl, dlgparam *dp)
{
    struct winctrl *c = dlg_findbyctrl(dp, ctrl);
    int id;
    HWND ctl;
    if (!c)
        return;
    switch (ctrl->type) {
      case CTRL_EDITBOX: id = c->base_id + 1; break;
      case CTRL_RADIO:
        for (id = c->base_id + ctrl->radio.nbuttons; id > 1; id--)
            if (IsDlgButtonChecked(dp->hwnd, id))
                break;
        /*
         * In the theoretically-unlikely case that no button was
         * selected, id should come out of this as 1, which is a
         * reasonable enough choice.
         */
        break;
      case CTRL_CHECKBOX: id = c->base_id; break;
      case CTRL_BUTTON: id = c->base_id; break;
      case CTRL_LISTBOX: id = c->base_id + 1; break;
      case CTRL_FILESELECT: id = c->base_id + 1; break;
      case CTRL_FONTSELECT: id = c->base_id + 2; break;
      default: id = c->base_id; break;
    }
    ctl = GetDlgItem(dp->hwnd, id);
    SetFocus(ctl);
}

/*
 * During event processing, you might well want to give an error
 * indication to the user. dlg_beep() is a quick and easy generic
 * error; dlg_error() puts up a message-box or equivalent.
 */
void dlg_beep(dlgparam *dp)
{
    MessageBeep(0);
}

void dlg_error_msg(dlgparam *dp, const char *msg)
{
    MessageBox(dp->hwnd, msg,
               dp->errtitle ? dp->errtitle : NULL,
               MB_OK | MB_ICONERROR);
}

bool dlg_confirm_msg(dlgparam *dp, const char *title, const char *msg)
{
    const char *tr_msg = i18n_or(msg);
    const char *tr_title = title ? i18n_or(title) : NULL;
    wchar_t *wmsg = dup_mb_to_wc(CP_UTF8, tr_msg);
    wchar_t *wtitle = tr_title ? dup_mb_to_wc(CP_UTF8, tr_title) : NULL;
    int r = MessageBoxW(dp->hwnd, wmsg, wtitle,
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);

    sfree(wmsg);
    sfree(wtitle);
    return r == IDYES;
}

/*
 * This function signals to the front end that the dialog's
 * processing is completed, and passes an integer value (typically
 * a success status).
 */
void dlg_end(dlgparam *dp, int value)
{
    dp->ended = true;
    dp->endresult = value;
}

void dlg_refresh(dlgcontrol *ctrl, dlgparam *dp)
{
    int i, j;
    struct winctrl *c;

    if (!ctrl) {
        /*
         * Send EVENT_REFRESH to absolutely everything.
         */
        for (j = 0; j < dp->nctrltrees; j++) {
            for (i = 0;
                 (c = winctrl_findbyindex(dp->controltrees[j], i)) != NULL;
                 i++) {
                if (c->ctrl && c->ctrl->handler != NULL)
                    c->ctrl->handler(c->ctrl, dp,
                                     dp->data, EVENT_REFRESH);
            }
        }
    } else {
        /*
         * Send EVENT_REFRESH to a specific control.
         */
        if (ctrl->handler != NULL)
            ctrl->handler(ctrl, dp, dp->data, EVENT_REFRESH);
    }
}

void dlg_coloursel_start(dlgcontrol *ctrl, dlgparam *dp, int r, int g, int b)
{
    dp->coloursel_wanted = true;
    dp->coloursel_result.r = r;
    dp->coloursel_result.g = g;
    dp->coloursel_result.b = b;
}

bool dlg_coloursel_results(dlgcontrol *ctrl, dlgparam *dp,
                           int *r, int *g, int *b)
{
    if (dp->coloursel_result.ok) {
        *r = dp->coloursel_result.r;
        *g = dp->coloursel_result.g;
        *b = dp->coloursel_result.b;
        return true;
    } else
        return false;
}

void dlg_auto_set_fixed_pitch_flag(dlgparam *dp)
{
    Conf *conf = (Conf *)dp->data;
    FontSpec *fs;
    int quality;
    HFONT hfont;
    HDC hdc;
    TEXTMETRIC tm;
    bool is_var;

    /*
     * Attempt to load the current font, and see if it's
     * variable-pitch. If so, start off the fixed-pitch flag for the
     * dialog box as false.
     *
     * We assume here that any client of the dlg_* mechanism which is
     * using font selectors at all is also using a normal 'Conf *'
     * as dp->data.
     */

    quality = conf_get_int(conf, CONF_font_quality);
    fs = conf_get_fontspec(conf, CONF_font);

    hfont = CreateFont(0, 0, 0, 0, FW_DONTCARE, false, false, false,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, FONT_QUALITY(quality),
                       FIXED_PITCH | FF_DONTCARE, fs->name);
    hdc = GetDC(NULL);
    if (hdc && SelectObject(hdc, hfont) && GetTextMetrics(hdc, &tm)) {
        /* Note that the TMPF_FIXED_PITCH bit is defined upside down :-( */
        is_var = (tm.tmPitchAndFamily & TMPF_FIXED_PITCH);
    } else {
        is_var = false;                /* assume it's basically normal */
    }
    if (hdc)
        ReleaseDC(NULL, hdc);
    if (hfont)
        DeleteObject(hfont);

    if (is_var)
        dp->fixed_pitch_fonts = false;
}

bool dlg_get_fixed_pitch_flag(dlgparam *dp)
{
    return dp->fixed_pitch_fonts;
}

void dlg_set_fixed_pitch_flag(dlgparam *dp, bool flag)
{
    dp->fixed_pitch_fonts = flag;
}

void dp_init(struct dlgparam *dp)
{
    dp->nctrltrees = 0;
    dp->data = NULL;
    dp->ended = false;
    dp->focused = dp->lastfocused = NULL;
    memset(dp->shortcuts, 0, sizeof(dp->shortcuts));
    dp->hwnd = NULL;
    dp->wintitle = dp->errtitle = NULL;
    dp->fixed_pitch_fonts = true;
    dp->tree_folder = NULL;
    dp->tree_newname = NULL;
}

void dp_add_tree(struct dlgparam *dp, struct winctrls *wc)
{
    assert(dp->nctrltrees < lenof(dp->controltrees));
    dp->controltrees[dp->nctrltrees++] = wc;
}

void dp_cleanup(struct dlgparam *dp)
{
    sfree(dp->wintitle);
    sfree(dp->errtitle);
    sfree(dp->tree_folder);
    sfree(dp->tree_newname);
}
