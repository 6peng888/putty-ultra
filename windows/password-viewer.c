/*
 * password-viewer.c: GUI editor for the credentials saved in PuTTY
 * sessions.
 *
 * The window shows the same sorted list of saved sessions as the main
 * configuration box, and lets the user view or change the UserName and
 * Password settings of the selected session. Only those two lines in
 * the session file are rewritten; everything else is preserved.
 *
 * The password is displayed in plain text (masked until the "Show
 * password" box is ticked), so this tool is intended for the user's own
 * machine, not for shared or screen-recorded use.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <wchar.h>
#include <limits.h>

#include "putty.h"
#include "storage.h"
#include "i18n.h"

#include <commctrl.h>
#include <shlobj.h>

#define PWCLASS L"PuTTYSessionPasswords"

#if _WIN32_IE >= 0x0400 && defined NONAMELESSUNION
#define TREEINSITEM DUMMYUNIONNAME.item
#else
#define TREEINSITEM item
#endif

enum {
    IDC_SESSIONTREE = 1000,
    IDC_USERNAME,
    IDC_PASSWORD,
    IDC_SHOWPASS,
    IDC_SAVE,
    IDC_CLOSE,
    IDC_STATUS
};

struct tree_item_data {
    bool is_folder;
    char *name;                        /* component name in the tree */
    char *path;                        /* full '/'-separated path */
    int session_index;                 /* valid if !is_folder */
};

static HINSTANCE inst;
static HWND mainwnd;
static HWND tree, useredit, passedit, showcheck;
static HWND savebutton, closebutton, statuslabel;
static HFONT guifont;
static int dpi = 96;

static char **sessions;
static int nsessions;
static char *current_session;
static HTREEITEM current_item;
static wchar_t *loaded_user, *loaded_pass;
static bool loading;
static bool building_tree, suppress_selchange;
static bool show_password;

static struct tree_item_data **tree_items;
static size_t tree_items_size;
static int n_tree_items;

static char **order_keys;
static int n_order_keys;

/*
 * Minimal error reporting for storage.c. These run in the GUI thread,
 * so a message box is the right thing.
 */
static void show_error_v(const char *title, const char *fmt, va_list ap)
{
    char *msg = dupvprintf(fmt, ap);
    wchar_t *wmsg = dup_mb_to_wc(CP_ACP, msg);
    wchar_t *wtitle = dup_mb_to_wc(CP_UTF8, i18n_or(title));

    MessageBoxW(mainwnd, wmsg, wtitle, MB_ICONERROR | MB_OK);

    sfree(wmsg);
    sfree(wtitle);
    sfree(msg);
}

void nonfatal(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    show_error_v("Error", fmt, ap);
    va_end(ap);
}

void modalfatalbox(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    show_error_v("Fatal error", fmt, ap);
    va_end(ap);
    exit(1);
}

static int S(int v)
{
    return MulDiv(v, dpi, 96);
}

static wchar_t *tr_w(const char *english)
{
    return dup_mb_to_wc(CP_UTF8, i18n_or(english));
}

/*
 * Translate a format string containing one `%s' and substitute a wide
 * argument. Done by hand because the i18n table trims spaces from keys,
 * so a format like "Editing: %s" is more robust than a trailing space.
 */
static wchar_t *tr_format_1(const char *english, const wchar_t *arg)
{
    wchar_t *fmt = tr_w(english);
    const wchar_t *mark = wcsstr(fmt, L"%s");
    wchar_t *out;
    size_t prelen, arglen, postlen;

    if (!mark)
        return fmt;

    prelen = mark - fmt;
    arglen = wcslen(arg);
    postlen = wcslen(mark + 2);

    out = snewn(prelen + arglen + postlen + 1, wchar_t);
    memcpy(out, fmt, prelen * sizeof(wchar_t));
    memcpy(out + prelen, arg, arglen * sizeof(wchar_t));
    memcpy(out + prelen + arglen, mark + 2,
           (postlen + 1) * sizeof(wchar_t));

    sfree(fmt);
    return out;
}

static wchar_t *ansi_to_w(const char *s)
{
    return dup_mb_to_wc(CP_ACP, s ? s : "");
}

static char *w_to_ansi(const wchar_t *s)
{
    return dup_wc_to_mb(CP_ACP, s, "?");
}

static wchar_t *get_edit_text(HWND h)
{
    int len = GetWindowTextLengthW(h);
    wchar_t *buf = snewn(len + 1, wchar_t);

    GetWindowTextW(h, buf, len + 1);
    return buf;
}

static int get_dpi(void)
{
    HDC hdc = GetDC(NULL);
    int d = GetDeviceCaps(hdc, LOGPIXELSX);

    ReleaseDC(NULL, hdc);
    return d > 0 ? d : 96;
}

static HFONT make_font(void)
{
    NONCLIENTMETRICSW ncm;

    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
        return CreateFontIndirectW(&ncm.lfMessageFont);

    return (HFONT)GetStockObject(DEFAULT_GUI_FONT);
}

/*
 * Find %APPDATA% the same way storage.c does, so the key file is found
 * even when the environment variable is missing.
 */
static char *appdata_dir(void)
{
    char path[MAX_PATH];
    DWORD len = GetEnvironmentVariableA("APPDATA", path, lenof(path));

    if (len > 0 && len < lenof(path))
        return dupstr(path);

    if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_APPDATA, NULL,
                                   SHGFP_TYPE_CURRENT, path)))
        return dupstr(path);

    return NULL;
}

/*
 * Check that a local secret key file is present and looks usable,
 * before asking local_secret_decrypt() to load it. That function would
 * generate a fresh key file if none existed, which a read-only viewer
 * must not do.
 */
static bool secret_key_available(void)
{
    char *dir = appdata_dir();
    char *path;
    FILE *fp;
    bool ok = false;

    if (!dir)
        return false;

    path = dupcat(dir, "\\PuTTY\\local_secret.key");
    sfree(dir);

    fp = fopen(path, "rb");
    sfree(path);
    if (fp) {
        fseek(fp, 0, SEEK_END);
        ok = (ftell(fp) == 32);
        fclose(fp);
    }

    return ok;
}

static HWND create_child(const wchar_t *cls, const wchar_t *text,
                         DWORD style, DWORD exstyle,
                         int x, int y, int w, int h, int id)
{
    HWND child = CreateWindowExW(
        exstyle, cls, text, WS_CHILD | WS_VISIBLE | style,
        S(x), S(y), S(w), S(h),
        mainwnd, (HMENU)(INT_PTR)id, inst, NULL);

    SendMessageW(child, WM_SETFONT, (WPARAM)guifont, MAKELPARAM(TRUE, 0));
    return child;
}

static HWND create_child_tr(const wchar_t *cls, const char *english,
                            DWORD style, DWORD exstyle,
                            int x, int y, int w, int h, int id)
{
    wchar_t *text = english ? tr_w(english) : NULL;
    HWND child = create_child(cls, text ? text : L"", style, exstyle,
                              x, y, w, h, id);

    sfree(text);
    return child;
}

/* ----------------------------------------------------------------------
 * The saved-session list.
 */

static int session_cmp(const void *av, const void *bv)
{
    const char *a = *(const char *const *)av;
    const char *b = *(const char *const *)bv;

    /* Match the main configuration box's ordering. */
    if (!strcmp(a, "Default Settings"))
        return -1;
    if (!strcmp(b, "Default Settings"))
        return +1;
    return strcmp(a, b);
}

static void free_sessions(void)
{
    int i;

    for (i = 0; i < nsessions; i++)
        sfree(sessions[i]);
    sfree(sessions);
    sessions = NULL;
    nsessions = 0;
}

static void load_session_list(void)
{
    settings_e *e = enum_settings_start();
    strbuf *sb = strbuf_new();
    size_t size = 0;

    free_sessions();

    /* "Default Settings" is always offered, just as in the main UI. */
    sgrowarray(sessions, size, nsessions);
    sessions[nsessions++] = dupstr("Default Settings");

    if (e) {
        while (enum_settings_next(e, sb)) {
            if (!strcmp(sb->s, "Default Settings")) {
                strbuf_clear(sb);
                continue;
            }
            sgrowarray(sessions, size, nsessions);
            sessions[nsessions++] = dupstr(sb->s);
            strbuf_clear(sb);
        }
        enum_settings_finish(e);
    }

    strbuf_free(sb);

    qsort(sessions, nsessions, sizeof(*sessions), session_cmp);
}

/* ----------------------------------------------------------------------
 * The saved-session tree.
 *
 * This mirrors the main configuration box: sessions whose names contain
 * '/' are arranged into folders, in the order recorded in the main
 * program's .sessions-order file, and folders are expanded according to
 * its .sessions-expanded file.
 */

static void free_order(void)
{
    int i;

    for (i = 0; i < n_order_keys; i++)
        sfree(order_keys[i]);
    sfree(order_keys);
    order_keys = NULL;
    n_order_keys = 0;
}

static void load_order(void)
{
    strbuf *sb = read_sessions_order();

    free_order();

    if (sb) {
        BinarySource src[1];
        size_t size = 0;

        BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(sb));
        while (true) {
            const char *entry = get_asciz(src);

            if (get_err(src))
                break;
            if (*entry) {
                sgrowarray(order_keys, size, n_order_keys);
                order_keys[n_order_keys++] = dupstr(entry);
            }
        }
        strbuf_free(sb);
    }
}

static int order_rank(const char *key)
{
    int i;

    for (i = 0; i < n_order_keys; i++)
        if (!strcmp(order_keys[i], key))
            return i;
    return INT_MAX;
}

static bool folder_is_expanded(const char *path)
{
    strbuf *sb = read_expanded_folders();
    bool found = false;

    if (sb) {
        BinarySource src[1];

        BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(sb));
        while (true) {
            const char *entry = get_asciz(src);

            if (get_err(src))
                break;
            if (*entry && !strcmp(entry, path)) {
                found = true;
                break;
            }
        }
        strbuf_free(sb);
    }

    return found;
}

static void set_folder_expanded(const char *path, bool expanded)
{
    strbuf *old = read_expanded_folders();
    strbuf *newlist = strbuf_new();
    bool found = false, changed = false;

    if (old) {
        BinarySource src[1];

        BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(old));
        while (true) {
            const char *entry = get_asciz(src);

            if (get_err(src))
                break;
            if (!*entry)               /* ignore empty entries */
                continue;
            if (!strcmp(entry, path)) {
                found = true;
                if (!expanded) {
                    changed = true;
                    continue;       /* drop it from the list */
                }
            }
            put_asciz(newlist, entry);
        }
        strbuf_free(old);
    }

    if (expanded && !found) {
        put_asciz(newlist, path);
        changed = true;
    }

    if (changed)
        write_expanded_folders(newlist);

    strbuf_free(newlist);
}

static void free_tree_items(void)
{
    int i;

    for (i = 0; i < n_tree_items; i++) {
        sfree(tree_items[i]->name);
        sfree(tree_items[i]->path);
        sfree(tree_items[i]);
    }
    sfree(tree_items);
    tree_items = NULL;
    tree_items_size = 0;
    n_tree_items = 0;
}

static struct tree_item_data *tree_item_data(HTREEITEM item)
{
    TVITEMA tvi;

    if (!item)
        return NULL;

    memset(&tvi, 0, sizeof(tvi));
    tvi.mask = TVIF_PARAM;
    tvi.hItem = item;
    if (!SendMessageA(tree, TVM_GETITEMA, 0, (LPARAM)&tvi))
        return NULL;

    return (struct tree_item_data *)tvi.lParam;
}

static HTREEITEM find_folder_child(HTREEITEM parent, const char *name)
{
    HTREEITEM item;

    for (item = TreeView_GetChild(tree, parent); item;
         item = TreeView_GetNextSibling(tree, item)) {
        struct tree_item_data *d = tree_item_data(item);

        if (d && d->is_folder && !strcmp(d->name, name))
            return item;
    }

    return NULL;
}

static HTREEITEM insert_tree_item(HTREEITEM parent, const char *name,
                                  const char *path, int session_index,
                                  bool is_folder)
{
    struct tree_item_data *d = snew(struct tree_item_data);
    char *key;
    int rank;
    HTREEITEM after = TVI_LAST, item;
    TVINSERTSTRUCTA ins;

    d->is_folder = is_folder;
    d->name = dupstr(name);
    d->path = dupstr(path);
    d->session_index = session_index;

    sgrowarray(tree_items, tree_items_size, n_tree_items);
    tree_items[n_tree_items++] = d;

    key = is_folder ? dupcat(path, "/") : dupstr(path);
    rank = order_rank(key);
    sfree(key);

    for (item = TreeView_GetChild(tree, parent); item;
         item = TreeView_GetNextSibling(tree, item)) {
        struct tree_item_data *sd = tree_item_data(item);
        char *skey;
        int srank;

        if (!sd)
            continue;

        skey = sd->is_folder ? dupcat(sd->path, "/") : dupstr(sd->path);
        srank = order_rank(skey);
        sfree(skey);

        if (srank > rank) {
            after = TreeView_GetPrevSibling(tree, item);
            if (!after)
                after = TVI_FIRST;
            break;
        }
    }

    memset(&ins, 0, sizeof(ins));
    ins.hParent = parent;
    ins.hInsertAfter = after;
    ins.TREEINSITEM.mask = TVIF_TEXT | TVIF_PARAM;
    ins.TREEINSITEM.pszText = (char *)name;
    ins.TREEINSITEM.lParam = (LPARAM)d;

    return (HTREEITEM)SendMessageA(tree, TVM_INSERTITEMA, 0, (LPARAM)&ins);
}

static void restore_expanded_folders(HTREEITEM parent)
{
    HTREEITEM item;

    for (item = TreeView_GetChild(tree, parent); item;
         item = TreeView_GetNextSibling(tree, item)) {
        struct tree_item_data *d = tree_item_data(item);

        if (d && d->is_folder && folder_is_expanded(d->path))
            TreeView_Expand(tree, item, TVE_EXPAND);
        restore_expanded_folders(item);
    }
}

static void build_tree(void)
{
    int i;

    building_tree = true;

    SendMessageA(tree, TVM_DELETEITEM, 0, (LPARAM)TVI_ROOT);
    free_tree_items();
    load_order();

    for (i = 0; i < nsessions; i++) {
        const char *name = sessions[i];
        const char *p = name;
        HTREEITEM parent = TVI_ROOT;

        while (true) {
            const char *slash = strchr(p, '/');
            size_t len = slash ? (size_t)(slash - p) : strlen(p);
            char *component = snewn(len + 1, char);

            memcpy(component, p, len);
            component[len] = '\0';

            if (!slash) {
                if (len > 0)
                    insert_tree_item(parent, component, name, i, false);
                sfree(component);
                break;
            }

            if (len > 0) {
                HTREEITEM folder = find_folder_child(parent, component);

                if (!folder) {
                    size_t plen = slash - name;
                    char *path = snewn(plen + 1, char);

                    memcpy(path, name, plen);
                    path[plen] = '\0';
                    folder = insert_tree_item(parent, component, path,
                                              -1, true);
                    sfree(path);
                }
                parent = folder;
            }

            sfree(component);
            p = slash + 1;
        }
    }

    restore_expanded_folders(TVI_ROOT);

    building_tree = false;
}

/* ----------------------------------------------------------------------
 * Editing state.
 */

static void set_password_masked(bool masked)
{
    SendMessageW(passedit, EM_SETPASSWORDCHAR,
                 masked ? (WPARAM)L'\u25CF' : 0, 0);
    InvalidateRect(passedit, NULL, TRUE);
}

/*
 * Owner-drawn "Show password" check box. A normal themed check box
 * paints its own face-coloured background, which shows up as a grey
 * bar on the group box's white background.
 */
static void draw_show_checkbox(const DRAWITEMSTRUCT *dis)
{
    HDC dc = dis->hDC;
    RECT r = dis->rcItem;
    RECT box, textrect, focus;
    wchar_t *text;
    UINT flags = DFCS_BUTTONCHECK;
    SIZE size;
    HFONT oldfont;
    int oldmode;
    COLORREF oldcolor;

    FillRect(dc, &r, GetSysColorBrush(COLOR_WINDOW));

    box.left = r.left + S(2);
    box.top = r.top + (r.bottom - r.top - S(13)) / 2;
    box.right = box.left + S(13);
    box.bottom = box.top + S(13);

    if (show_password)
        flags |= DFCS_CHECKED;
    if (dis->itemState & ODS_DISABLED)
        flags |= DFCS_INACTIVE;

    DrawFrameControl(dc, &box, DFC_BUTTON, flags);

    text = tr_w("Show password");
    oldfont = (HFONT)SelectObject(dc, guifont);
    oldmode = SetBkMode(dc, TRANSPARENT);
    oldcolor = SetTextColor(dc, GetSysColor(
        (dis->itemState & ODS_DISABLED) ? COLOR_GRAYTEXT : COLOR_BTNTEXT));

    GetTextExtentPoint32W(dc, text, (int)wcslen(text), &size);

    textrect = r;
    textrect.left = box.right + S(4);
    DrawTextW(dc, text, -1, &textrect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    if (dis->itemState & ODS_FOCUS) {
        focus.left = box.left;
        focus.top = r.top + S(2);
        focus.right = box.right + S(4) + size.cx;
        focus.bottom = r.bottom - S(2);
        DrawFocusRect(dc, &focus);
    }

    SetTextColor(dc, oldcolor);
    SetBkMode(dc, oldmode);
    SelectObject(dc, oldfont);
    sfree(text);
}

static void set_fields_enabled(bool enabled)
{
    EnableWindow(useredit, enabled);
    EnableWindow(passedit, enabled);
    EnableWindow(showcheck, enabled);
    EnableWindow(savebutton, FALSE);
}

static void set_status_text(const wchar_t *text)
{
    SetWindowTextW(statuslabel, text);
    /*
     * The status label's text changes, so force a full repaint of its
     * background; otherwise the old text can remain underneath the new
     * one.
     */
    InvalidateRect(statuslabel, NULL, TRUE);
}

static void set_status(const char *english)
{
    wchar_t *w = tr_w(english);

    set_status_text(w);
    sfree(w);
}

static void set_status_editing(const char *name)
{
    wchar_t *wname = ansi_to_w(name);
    wchar_t *text = tr_format_1("Editing: %s", wname);

    set_status_text(text);

    sfree(text);
    sfree(wname);
}

static void free_current(void)
{
    sfree(current_session);
    current_session = NULL;
    sfree(loaded_user);
    loaded_user = NULL;
    burnwcs(loaded_pass);
    loaded_pass = NULL;
}

static bool is_dirty(void)
{
    wchar_t *user, *pass;
    bool dirty;

    if (!current_session)
        return false;

    user = get_edit_text(useredit);
    pass = get_edit_text(passedit);

    dirty = wcscmp(user, loaded_user ? loaded_user : L"") != 0 ||
        wcscmp(pass, loaded_pass ? loaded_pass : L"") != 0;

    sfree(user);
    burnwcs(pass);
    return dirty;
}

static void update_dirty_state(void)
{
    if (is_dirty()) {
        set_status("Unsaved changes.");
        EnableWindow(savebutton, TRUE);
    } else {
        if (current_session)
            set_status_editing(current_session);
        EnableWindow(savebutton, FALSE);
    }
}

static void load_session(int index, HTREEITEM item)
{
    const char *name;
    settings_r *r;
    char *user, *stored_pass;
    wchar_t *w;
    bool decrypt_ok = true;

    if (index < 0 || index >= nsessions)
        return;

    name = sessions[index];

    free_current();
    loading = true;

    r = open_settings_r(name);
    user = read_setting_s(r, "UserName");
    stored_pass = read_setting_s(r, "Password");
    close_settings_r(r);

    w = ansi_to_w(user);
    SetWindowTextW(useredit, w);
    sfree(w);

    if (stored_pass && *stored_pass &&
        local_secret_is_encrypted(stored_pass)) {
        char *plain = NULL;

        if (secret_key_available())
            plain = local_secret_decrypt(stored_pass);

        if (plain) {
            w = ansi_to_w(plain);
            burnstr(plain);
        } else {
            /* Leave the stored value visible (masked) and warn, so
             * that saving without editing it does not change it. */
            decrypt_ok = false;
            w = ansi_to_w(stored_pass);
        }
    } else {
        w = ansi_to_w(stored_pass);
    }
    SetWindowTextW(passedit, w);
    burnwcs(w);

    loaded_user = get_edit_text(useredit);
    loaded_pass = get_edit_text(passedit);
    current_session = dupstr(name);
    current_item = item;

    loading = false;

    show_password = false;
    InvalidateRect(showcheck, NULL, TRUE);
    set_password_masked(true);
    set_fields_enabled(true);

    if (decrypt_ok)
        set_status_editing(name);
    else
        set_status("Cannot decrypt this password. It is shown as stored; "
                   "saving without editing it will leave it unchanged.");

    sfree(user);
    sfree(stored_pass);
}

static void clear_current(void)
{
    free_current();
    current_item = NULL;

    loading = true;
    SetWindowTextW(useredit, L"");
    SetWindowTextW(passedit, L"");
    loading = false;

    show_password = false;
    InvalidateRect(showcheck, NULL, TRUE);
    set_password_masked(true);
    set_fields_enabled(false);
}

static bool confirm_discard(void)
{
    wchar_t *question, *caption;
    int result;

    if (!is_dirty())
        return true;

    question = tr_w("Discard unsaved changes?");
    caption = tr_w("PuTTY Session Passwords");
    result = MessageBoxW(mainwnd, question, caption,
                         MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);

    sfree(question);
    sfree(caption);
    return result == IDYES;
}

static void on_tree_selchanged(NMTREEVIEW *nm)
{
    struct tree_item_data *d;

    if (building_tree || suppress_selchange)
        return;

    d = tree_item_data(nm->itemNew.hItem);
    if (!d)
        return;

    if (!confirm_discard()) {
        suppress_selchange = true;
        TreeView_SelectItem(tree, nm->itemOld.hItem);
        suppress_selchange = false;
        return;
    }

    if (d->is_folder) {
        clear_current();
        set_status("Select a saved session on the left.");
        return;
    }

    load_session(d->session_index, nm->itemNew.hItem);
}

static void on_tree_expanded(NMTREEVIEW *nm)
{
    struct tree_item_data *d;

    if (building_tree)
        return;

    d = tree_item_data(nm->itemNew.hItem);
    if (d && d->is_folder)
        set_folder_expanded(d->path, (nm->action & TVE_EXPAND) != 0);
}

static void do_save(void)
{
    wchar_t *user_w, *pass_w;
    const char *keys[2], *values[2];
    char *user_ansi = NULL, *pass_ansi = NULL;
    char *err;
    bool user_changed, pass_changed;
    int n = 0;

    if (!current_session)
        return;

    user_w = get_edit_text(useredit);
    pass_w = get_edit_text(passedit);

    user_changed = wcscmp(user_w, loaded_user ? loaded_user : L"") != 0;
    pass_changed = wcscmp(pass_w, loaded_pass ? loaded_pass : L"") != 0;

    if (user_changed) {
        user_ansi = w_to_ansi(user_w);
        keys[n] = "UserName";
        values[n] = user_ansi;
        n++;
    }
    if (pass_changed) {
        pass_ansi = w_to_ansi(pass_w);
        keys[n] = "Password";
        values[n] = pass_ansi;
        n++;
    }

    if (n == 0) {
        set_status("No changes to save.");
        EnableWindow(savebutton, FALSE);
        goto out;
    }

    err = update_session_settings(current_session, keys, values, n);
    if (err) {
        wchar_t *werr = ansi_to_w(err);
        wchar_t *caption = tr_w("Save failed");

        MessageBoxW(mainwnd, werr, caption, MB_ICONERROR | MB_OK);

        sfree(werr);
        sfree(caption);
        sfree(err);
        goto out;
    }

    if (user_changed) {
        sfree(loaded_user);
        loaded_user = user_w;
        user_w = NULL;
    }
    if (pass_changed) {
        burnwcs(loaded_pass);
        loaded_pass = pass_w;
        pass_w = NULL;
    }

    set_status("Saved.");
    EnableWindow(savebutton, FALSE);

  out:
    sfree(user_w);
    burnwcs(pass_w);
    sfree(user_ansi);
    burnstr(pass_ansi);
}

static void do_close(void)
{
    if (confirm_discard())
        DestroyWindow(mainwnd);
}

/* ----------------------------------------------------------------------
 * Window plumbing.
 */

static HWND create_tree(int x, int y, int w, int h, int id)
{
    HWND child = CreateWindowExA(
        WS_EX_CLIENTEDGE, WC_TREEVIEWA, "",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
        TVS_HASLINES | TVS_LINESATROOT | TVS_HASBUTTONS |
        TVS_SHOWSELALWAYS,
        S(x), S(y), S(w), S(h),
        mainwnd, (HMENU)(INT_PTR)id, inst, NULL);

    SendMessageW(child, WM_SETFONT, (WPARAM)guifont, MAKELPARAM(TRUE, 0));
    return child;
}

static void create_ui(HWND hwnd)
{
    guifont = make_font();

    create_child_tr(L"BUTTON", "Saved Sessions", BS_GROUPBOX, 0,
                    12, 12, 330, 356, 0);

    tree = create_tree(24, 36, 306, 318, IDC_SESSIONTREE);

    create_child_tr(L"BUTTON", "Login details", BS_GROUPBOX, 0,
                    354, 12, 314, 356, 0);

    create_child_tr(L"STATIC", "Username", SS_LEFT, 0,
                    366, 46, 88, 20, 0);
    useredit = create_child(L"EDIT", L"",
                            WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL,
                            WS_EX_CLIENTEDGE, 458, 42, 196, 24,
                            IDC_USERNAME);

    create_child_tr(L"STATIC", "Password", SS_LEFT, 0,
                    366, 82, 88, 20, 0);
    passedit = create_child(L"EDIT", L"",
                            WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL |
                            ES_PASSWORD,
                            WS_EX_CLIENTEDGE, 458, 78, 196, 24,
                            IDC_PASSWORD);

    showcheck = create_child_tr(L"BUTTON", "Show password",
                                BS_OWNERDRAW | WS_TABSTOP,
                                0, 458, 110, 196, 20, IDC_SHOWPASS);

    create_child_tr(L"STATIC",
                    "Only the username and password are changed; "
                    "all other settings are left alone.",
                    SS_LEFT, 0, 366, 148, 288, 44, 0);

    savebutton = create_child_tr(L"BUTTON", "Save",
                                 BS_DEFPUSHBUTTON | WS_TABSTOP,
                                 0, 464, 380, 96, 28, IDC_SAVE);
    closebutton = create_child_tr(L"BUTTON", "Close",
                                  BS_PUSHBUTTON | WS_TABSTOP,
                                  0, 572, 380, 96, 28, IDC_CLOSE);

    statuslabel = create_child(L"STATIC", L"",
                               SS_LEFT | SS_ENDELLIPSIS,
                               0, 14, 386, 440, 20, IDC_STATUS);

    set_fields_enabled(false);
    set_password_masked(true);
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg,
                                WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
      case WM_CREATE:
        mainwnd = hwnd;
        create_ui(hwnd);
        load_session_list();
        build_tree();
        set_status("Select a saved session on the left.");
        return 0;

      case WM_NOTIFY: {
        NMHDR *hdr = (NMHDR *)lParam;

        if (hdr->hwndFrom == tree) {
            NMTREEVIEW *nm = (NMTREEVIEW *)lParam;

            if (hdr->code == TVN_SELCHANGEDA ||
                hdr->code == TVN_SELCHANGEDW) {
                on_tree_selchanged(nm);
                return 0;
            }
            if (hdr->code == TVN_ITEMEXPANDEDA ||
                hdr->code == TVN_ITEMEXPANDEDW) {
                on_tree_expanded(nm);
                return 0;
            }
        }
        break;
      }

      case WM_DRAWITEM: {
        DRAWITEMSTRUCT *dis = (DRAWITEMSTRUCT *)lParam;

        if (dis->CtlID == IDC_SHOWPASS) {
            draw_show_checkbox(dis);
            return TRUE;
        }
        break;
      }

      case WM_COMMAND:
        if (LOWORD(wParam) == IDCANCEL) {
            do_close();
            return 0;
        }
        switch (LOWORD(wParam)) {
          case IDC_USERNAME:
          case IDC_PASSWORD:
            if (HIWORD(wParam) == EN_CHANGE && !loading)
                update_dirty_state();
            break;
          case IDC_SHOWPASS:
            if (HIWORD(wParam) == BN_CLICKED) {
                show_password = !show_password;
                InvalidateRect(showcheck, NULL, TRUE);
                set_password_masked(!show_password);
            }
            break;
          case IDC_SAVE:
          case IDOK:
            if (HIWORD(wParam) == BN_CLICKED || LOWORD(wParam) == IDOK)
                do_save();
            break;
          case IDC_CLOSE:
            if (HIWORD(wParam) == BN_CLICKED)
                do_close();
            break;
        }
        return 0;

      case WM_CLOSE:
        do_close();
        return 0;

      case WM_CTLCOLORSTATIC: {
        HWND ctl = (HWND)lParam;

        /*
         * The status label's text changes, so it needs an opaque
         * background to erase the old text. Its background colour is
         * the same as the window's, so it blends in.
         *
         * All the other static labels only ever show fixed text, so
         * let them show the background behind them instead of painting
         * a grey rectangle inside the group boxes.
         */
        if (ctl == statuslabel) {
            SetBkMode((HDC)wParam, OPAQUE);
            SetBkColor((HDC)wParam, GetSysColor(COLOR_3DFACE));
            return (LRESULT)GetSysColorBrush(COLOR_3DFACE);
        }

        SetBkMode((HDC)wParam, TRANSPARENT);
        return (LRESULT)GetStockObject(NULL_BRUSH);
      }

      case WM_DESTROY:
        free_current();
        free_tree_items();
        free_order();
        free_sessions();
        if (guifont)
            DeleteObject(guifont);
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hinst, HINSTANCE hprev,
                   LPSTR cmdline, int show)
{
    WNDCLASSEXW wc;
    MSG msg;
    RECT r;
    wchar_t *title;
    int width, height;

    (void)hprev;
    (void)cmdline;

    inst = hinst;
    i18n_init();
    InitCommonControls();
    dpi = get_dpi();

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_3DFACE);
    wc.lpszClassName = PWCLASS;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon)
        wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;

    if (!RegisterClassExW(&wc))
        return 1;

    width = S(680);
    height = S(424);
    r.left = r.top = 0;
    r.right = width;
    r.bottom = height;
    AdjustWindowRectEx(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
                       WS_MINIMIZEBOX, FALSE, WS_EX_CONTROLPARENT);

    title = tr_w("PuTTY Session Passwords");

    mainwnd = CreateWindowExW(
        WS_EX_CONTROLPARENT, PWCLASS, title,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX |
        WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT,
        r.right - r.left, r.bottom - r.top,
        NULL, NULL, inst, NULL);

    sfree(title);

    if (!mainwnd)
        return 1;

    {
        RECT wr, work;

        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        GetWindowRect(mainwnd, &wr);
        SetWindowPos(mainwnd, NULL,
                     work.left + ((work.right - work.left) -
                                  (wr.right - wr.left)) / 2,
                     work.top + ((work.bottom - work.top) -
                                 (wr.bottom - wr.top)) / 2,
                     0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    ShowWindow(mainwnd, show);
    UpdateWindow(mainwnd);

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(mainwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    return (int)msg.wParam;
}
