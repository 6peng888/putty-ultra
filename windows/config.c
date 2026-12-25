/*
 * config.c - the Windows-specific parts of the PuTTY configuration
 * box.
 */

#include <assert.h>
#include <stdlib.h>

#include "putty.h"
#include "dialog.h"
#include "storage.h"
#include "i18n.h"

static void about_handler(dlgcontrol *ctrl, dlgparam *dlg,
                          void *data, int event)
{
    HWND *hwndp = (HWND *)ctrl->context.p;

    if (event == EVENT_ACTION) {
        modal_about_box(*hwndp);
    }
}

static void preferences_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                void *data, int event)
{
    HWND *hwndp = (HWND *)ctrl->context.p;

    if (event == EVENT_ACTION) {
        modal_preferences_box(*hwndp);
    }
}

/*
 * The Quick Input page. It manages the items shown in the bottom panel:
 * in the configuration box they are this profile's items, kept in
 * CONF_quick_input; in the Preferences box they are the shared items,
 * kept in CONF_pref_quick_input in the preferences Conf.
 */
struct quickpanel_data {
    Conf *conf;                        /* the configuration being edited */
    bool shared;                       /* true for the global/shared items */
    dlgcontrol *listbox;
    dlgcontrol *namebox;
    dlgcontrol *textbox;
    dlgcontrol *newbutton;
    dlgcontrol *savebutton;
    dlgcontrol *delbutton;
    char **names;
    char **texts;
    int count;
    int selected;                      /* item being edited, or -1 */
};

static void quickpanel_clear_items(struct quickpanel_data *qp)
{
    for (int i = 0; i < qp->count; i++) {
        sfree(qp->names[i]);
        sfree(qp->texts[i]);
    }
    sfree(qp->names);
    sfree(qp->texts);
    qp->names = NULL;
    qp->texts = NULL;
    qp->count = 0;
}

static void quickpanel_freefn(void *vdata)
{
    struct quickpanel_data *qp = (struct quickpanel_data *)vdata;

    quickpanel_clear_items(qp);
}

/* Read the stored items into the in-memory list. */
static void quickpanel_reload(struct quickpanel_data *qp)
{
    quickpanel_clear_items(qp);
    qp->selected = -1;
    quick_input_list_decode(
        conf_get_str(qp->conf, qp->shared ?
                     CONF_pref_quick_input : CONF_quick_input),
        &qp->names, &qp->texts, &qp->count);
}

/* Write the in-memory list back into the Conf, encoded as one string. */
static void quickpanel_store(struct quickpanel_data *qp)
{
    char *value = quick_input_list_encode(qp->names, qp->texts, qp->count);

    conf_set_str(qp->conf, qp->shared ?
                 CONF_pref_quick_input : CONF_quick_input, value);
    sfree(value);
}

/* Show the item list, selecting entry `select' (or none if negative). */
static void quickpanel_fill(struct quickpanel_data *qp, dlgparam *dlg,
                            int select)
{
    dlg_update_start(qp->listbox, dlg);
    dlg_listbox_clear(qp->listbox, dlg);
    for (int i = 0; i < qp->count; i++)
        dlg_listbox_addwithid(qp->listbox, dlg, qp->names[i], i);
    if (select >= 0 && select < qp->count)
        dlg_listbox_select(qp->listbox, dlg, select);
    dlg_update_done(qp->listbox, dlg);
}

/* Put item `idx' (or nothing) into the edit boxes. */
static void quickpanel_edit_item(struct quickpanel_data *qp, dlgparam *dlg,
                                 int idx)
{
    qp->selected = idx;
    if (idx >= 0 && idx < qp->count) {
        dlg_editbox_set(qp->namebox, dlg, qp->names[idx]);
        dlg_editbox_set(qp->textbox, dlg, qp->texts[idx]);
    } else {
        dlg_editbox_set(qp->namebox, dlg, "");
        dlg_editbox_set(qp->textbox, dlg, "");
    }
}

/*
 * True if the edit boxes hold something not yet saved: a fresh item
 * partly filled in, or a change to the item currently selected.
 */
static bool quickpanel_has_unsaved(struct quickpanel_data *qp, dlgparam *dlg)
{
    char *name = dlg_editbox_get(qp->namebox, dlg);
    char *text = dlg_editbox_get(qp->textbox, dlg);
    bool unsaved;

    if (qp->selected >= 0 && qp->selected < qp->count) {
        int sel = dlg_listbox_index(qp->listbox, dlg);
        int idx = (sel >= 0) ? dlg_listbox_getid(qp->listbox, dlg, sel) : -1;

        if (idx < 0 || idx >= qp->count)
            unsaved = (name[0] != '\0' || text[0] != '\0');
        else
            unsaved = strcmp(name, qp->names[idx]) != 0 ||
                strcmp(text, qp->texts[idx]) != 0;
    } else {
        unsaved = (name[0] != '\0' || text[0] != '\0');
    }

    sfree(name);
    sfree(text);
    return unsaved;
}

static void quickpanel_handler(dlgcontrol *ctrl, dlgparam *dlg,
                               void *data, int event)
{
    struct quickpanel_data *qp = (struct quickpanel_data *)ctrl->context.p;

    /* The Conf being edited is handed to us with every event. */
    qp->conf = (Conf *)data;

    if (event == EVENT_REFRESH) {
        if (ctrl == qp->listbox) {
            quickpanel_reload(qp);
            quickpanel_fill(qp, dlg, -1);
            quickpanel_edit_item(qp, dlg, -1);
        }
    } else if (event == EVENT_SELCHANGE) {
        /* A click on the list puts that item into the edit boxes. */
        if (ctrl == qp->listbox) {
            int sel = dlg_listbox_index(ctrl, dlg);

            if (sel >= 0)
                quickpanel_edit_item(qp, dlg,
                                     dlg_listbox_getid(ctrl, dlg, sel));
        }
    } else if (event == EVENT_VALCHANGE) {
        /*
         * The list was just reordered, by dragging a row. Rebuild the
         * item array to match the list's new order, and save it.
         */
        if (ctrl == qp->listbox) {
            int n = qp->count;
            char **names = snewn(n, char *);
            char **texts = snewn(n, char *);

            for (int i = 0; i < n; i++) {
                int old = dlg_listbox_getid(ctrl, dlg, i);
                bool ok = (old >= 0 && old < n);

                names[i] = ok ? qp->names[old] : dupstr("");
                texts[i] = ok ? qp->texts[old] : dupstr("");
            }
            sfree(qp->names);
            sfree(qp->texts);
            qp->names = names;
            qp->texts = texts;

            quickpanel_store(qp);

            {
                int sel = dlg_listbox_index(ctrl, dlg);

                qp->selected = (sel >= 0) ?
                    dlg_listbox_getid(ctrl, dlg, sel) : -1;
            }
            quickpanel_edit_item(qp, dlg, qp->selected);
        }
    } else if (event == EVENT_ACTION) {
        if (ctrl == qp->newbutton) {
            /*
             * Starting a new item would drop whatever is typed but not
             * saved, so make sure that is what the user wants.
             */
            if (quickpanel_has_unsaved(qp, dlg) &&
                !dlg_confirm_msg(dlg, "Quick Input Items",
                                 "The item you have typed has not been saved. "
                                 "Discard it and start a new one?"))
                return;
            quickpanel_edit_item(qp, dlg, -1);
        } else if (ctrl == qp->savebutton) {
            char *name = dlg_editbox_get(qp->namebox, dlg);
            char *text = dlg_editbox_get(qp->textbox, dlg);
            int sel = dlg_listbox_index(qp->listbox, dlg);
            int idx = (sel >= 0) ?
                dlg_listbox_getid(qp->listbox, dlg, sel) : -1;

            if (!name[0]) {
                dlg_error_msg(dlg, "Give the item a name.");
            } else if (idx >= 0 && idx < qp->count) {
                sfree(qp->names[idx]);
                sfree(qp->texts[idx]);
                qp->names[idx] = name;
                qp->texts[idx] = text;
                name = text = NULL;
                quickpanel_store(qp);
                quickpanel_fill(qp, dlg, idx);
                qp->selected = idx;
            } else if (qp->count < 99) {
                int idx = qp->count;

                qp->names = sresize(qp->names, qp->count + 1, char *);
                qp->texts = sresize(qp->texts, qp->count + 1, char *);
                qp->names[idx] = name;
                qp->texts[idx] = text;
                name = text = NULL;
                qp->count++;
                qp->selected = idx;
                quickpanel_store(qp);
                quickpanel_fill(qp, dlg, idx);
            } else {
                dlg_error_msg(dlg, "No room for another item.");
            }
            sfree(name);
            sfree(text);
        }
    }
}

static void quick_delete_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                 void *data, int event)
{
    struct quickpanel_data *qp = (struct quickpanel_data *)ctrl->context.p;

    qp->conf = (Conf *)data;

    if (event == EVENT_ACTION) {
        int sel = dlg_listbox_index(qp->listbox, dlg);
        int i = (sel >= 0) ? dlg_listbox_getid(qp->listbox, dlg, sel) : -1;

        if (i < 0) {
            dlg_beep(dlg);
        } else {
            sfree(qp->names[i]);
            sfree(qp->texts[i]);
            for (; i + 1 < qp->count; i++) {
                qp->names[i] = qp->names[i + 1];
                qp->texts[i] = qp->texts[i + 1];
            }
            qp->count--;
            quickpanel_store(qp);
            quickpanel_fill(qp, dlg, -1);
            qp->selected = -1;
        }
    }
}

/*
 * Build the Quick Input management page in `b'. When `shared' is false the
 * page edits the items for the session/profile being configured; when
 * true it edits the shared items stored in the preferences file.
 */
void *quick_input_page_setup(struct controlbox *b, bool shared)
{
    struct quickpanel_data *qp = (struct quickpanel_data *)
        ctrl_alloc_with_free(b, sizeof(struct quickpanel_data),
                             quickpanel_freefn);
    struct controlset *s;
    dlgcontrol *c;

    qp->listbox = NULL;
    qp->namebox = NULL;
    qp->textbox = NULL;
    qp->newbutton = NULL;
    qp->savebutton = NULL;
    qp->delbutton = NULL;
    qp->names = NULL;
    qp->texts = NULL;
    qp->count = 0;
    qp->selected = -1;
    qp->conf = NULL;
    qp->shared = shared;

    ctrl_settitle(b, "Quick Input",
                  shared ? "Quick input items shown in every session's panel" :
                  "Quick input items shown in this session's panel");
    s = ctrl_getset(b, "Quick Input", "items", NULL);

    /*
     * The item list across the full width, then the name field, then
     * the text to send, each below its own caption so the fields all
     * line up at the same left edge, and the buttons along the bottom.
     * The list is a drag list, so its rows can be reordered by
     * dragging; it is tall both to fill the page height and to scroll
     * once there are more items than fit.
     */
    c = ctrl_draglist(s, "Items (drag to reorder):", NO_SHORTCUT,
                      HELPCTX(no_help), quickpanel_handler, P(qp));
    c->column = 0;
    c->listbox.height = 10;
    c->listbox.nobuttons = true;   /* reordered by dragging */
    qp->listbox = c;

    ctrl_text(s, "Name:", HELPCTX(no_help));
    c = ctrl_editbox(s, NULL, NO_SHORTCUT, 100, HELPCTX(no_help),
                     quickpanel_handler, P(qp), P(NULL));
    qp->namebox = c;

    ctrl_text(s, "Text:", HELPCTX(no_help));
    c = ctrl_editbox_multiline(s, NULL, 10, HELPCTX(no_help),
                               quickpanel_handler, P(qp), P(NULL));
    qp->textbox = c;

    ctrl_columns(s, 3, 33, 34, 33);

    c = ctrl_pushbutton(s, "New", NO_SHORTCUT, HELPCTX(no_help),
                        quickpanel_handler, P(qp));
    c->column = 0;
    qp->newbutton = c;

    c = ctrl_pushbutton(s, "Modify", NO_SHORTCUT, HELPCTX(no_help),
                        quickpanel_handler, P(qp));
    c->column = 1;
    qp->savebutton = c;

    c = ctrl_pushbutton(s, "Delete", NO_SHORTCUT, HELPCTX(no_help),
                        quick_delete_handler, P(qp));
    c->column = 2;
    qp->delbutton = c;

    ctrl_columns(s, 1, 100);

    return qp;
}

static void help_handler(dlgcontrol *ctrl, dlgparam *dlg,
                         void *data, int event)
{
    HWND *hwndp = (HWND *)ctrl->context.p;

    if (event == EVENT_ACTION) {
        show_help(*hwndp);
    }
}

static void variable_pitch_handler(dlgcontrol *ctrl, dlgparam *dlg,
                                   void *data, int event)
{
    if (event == EVENT_REFRESH) {
        dlg_checkbox_set(ctrl, dlg, !dlg_get_fixed_pitch_flag(dlg));
    } else if (event == EVENT_VALCHANGE) {
        dlg_set_fixed_pitch_flag(dlg, !dlg_checkbox_get(ctrl, dlg));
    }
}

/*
 * The File Transfer bookmarks. Each saved session keeps its own lists of
 * directory bookmarks for the file-transfer panel's local and remote
 * panes; each pane has a page of its own under the File Transfer branch.
 * The lists live in the session's config (CONF_sftp_bookmarks_l for the
 * local pane, CONF_sftp_bookmarks_r for the remote one), each as a single
 * encoded string (see sftp_bookmarks_encode in storage.c), so they load
 * and save with the rest of the profile's settings. When no session is
 * chosen (the unnamed default) the pages are empty and do nothing.
 */
struct bmkpanel_data {
    Conf *conf;                        /* the configuration being edited */
    bool local;                        /* this page's pane: local or remote */
    int key;                           /* this pane's Conf option */
    dlgcontrol *listbox;
    dlgcontrol *pathbox;
    dlgcontrol *newbutton;
    dlgcontrol *savebutton;
    dlgcontrol *delbutton;
    char **paths;                      /* one directory per entry */
    int count;
    int selected;                      /* entry being edited, or -1 */
};

static void bmkpanel_clear_items(struct bmkpanel_data *bp)
{
    for (int i = 0; i < bp->count; i++)
        sfree(bp->paths[i]);
    sfree(bp->paths);
    bp->paths = NULL;
    bp->count = 0;
}

static void bmkpanel_freefn(void *vdata)
{
    struct bmkpanel_data *bp = (struct bmkpanel_data *)vdata;

    bmkpanel_clear_items(bp);
}

/* Read this page's pane's bookmarks out of the Conf into the list. */
static void bmkpanel_reload(struct bmkpanel_data *bp)
{
    char **paths = NULL;
    int npaths = 0;

    bmkpanel_clear_items(bp);
    bp->selected = -1;

    if (!bp->conf)
        return;

    sftp_bookmarks_decode(conf_get_str(bp->conf, bp->key), &paths, &npaths);
    for (int i = 0; i < npaths; i++) {
        bp->paths = sresize(bp->paths, bp->count + 1, char *);
        bp->paths[bp->count++] = paths[i];
    }
    sfree(paths);
}

/* Write this page's list back into the Conf, leaving the other pane's
 * bookmarks as they were. */
static void bmkpanel_store(struct bmkpanel_data *bp)
{
    char *value;

    if (!bp->conf)
        return;

    value = sftp_bookmarks_encode(bp->paths, bp->count);
    conf_set_str(bp->conf, bp->key, value);
    sfree(value);
}

/* Show the entry list, selecting entry `select' (or none if negative). */
static void bmkpanel_fill(struct bmkpanel_data *bp, dlgparam *dlg, int select)
{
    dlg_update_start(bp->listbox, dlg);
    dlg_listbox_clear(bp->listbox, dlg);
    for (int i = 0; i < bp->count; i++)
        dlg_listbox_addwithid(bp->listbox, dlg, bp->paths[i], i);
    if (select >= 0 && select < bp->count)
        dlg_listbox_select(bp->listbox, dlg, select);
    dlg_update_done(bp->listbox, dlg);
}

/* Put entry `idx' (or nothing) into the edit box. */
static void bmkpanel_edit_item(struct bmkpanel_data *bp, dlgparam *dlg, int idx)
{
    bp->selected = idx;
    if (idx >= 0 && idx < bp->count)
        dlg_editbox_set(bp->pathbox, dlg, bp->paths[idx]);
    else
        dlg_editbox_set(bp->pathbox, dlg, "");
}

static void bmkpanel_handler(dlgcontrol *ctrl, dlgparam *dlg,
                             void *data, int event)
{
    struct bmkpanel_data *bp = (struct bmkpanel_data *)ctrl->context.p;

    bp->conf = (Conf *)data;

    if (event == EVENT_REFRESH) {
        if (ctrl == bp->listbox) {
            bmkpanel_reload(bp);
            bmkpanel_fill(bp, dlg, -1);
            bmkpanel_edit_item(bp, dlg, -1);
        }
    } else if (event == EVENT_SELCHANGE) {
        if (ctrl == bp->listbox) {
            int sel = dlg_listbox_index(ctrl, dlg);

            if (sel >= 0)
                bmkpanel_edit_item(bp, dlg, dlg_listbox_getid(ctrl, dlg, sel));
        }
    } else if (event == EVENT_VALCHANGE) {
        /* The list was just reordered, by dragging a row. Rebuild the
         * array to match the list's new order, then save. */
        if (ctrl == bp->listbox) {
            int n = bp->count;
            char **paths = snewn(n, char *);

            for (int i = 0; i < n; i++) {
                int old = dlg_listbox_getid(ctrl, dlg, i);
                bool ok = (old >= 0 && old < n);

                paths[i] = ok ? bp->paths[old] : dupstr("");
            }
            sfree(bp->paths);
            bp->paths = paths;

            bmkpanel_store(bp);

            {
                int sel = dlg_listbox_index(ctrl, dlg);

                bp->selected = (sel >= 0) ?
                    dlg_listbox_getid(ctrl, dlg, sel) : -1;
            }
        }
    } else if (event == EVENT_ACTION) {
        if (ctrl == bp->newbutton) {
            bmkpanel_edit_item(bp, dlg, -1);
        } else if (ctrl == bp->savebutton) {
            char *path = dlg_editbox_get(bp->pathbox, dlg);
            int sel = dlg_listbox_index(bp->listbox, dlg);
            int idx = (sel >= 0) ?
                dlg_listbox_getid(bp->listbox, dlg, sel) : -1;

            if (!path[0]) {
                dlg_error_msg(dlg, "Please enter a directory to bookmark.");
            } else if (idx >= 0 && idx < bp->count) {
                sfree(bp->paths[idx]);
                bp->paths[idx] = path;
                path = NULL;
                bmkpanel_store(bp);
                bmkpanel_fill(bp, dlg, idx);
                bp->selected = idx;
            } else if (bp->count < 99) {
                int i = bp->count;

                bp->paths = sresize(bp->paths, bp->count + 1, char *);
                bp->paths[i] = path;
                path = NULL;
                bp->count++;
                bp->selected = i;
                bmkpanel_store(bp);
                bmkpanel_fill(bp, dlg, i);
            } else {
                dlg_error_msg(dlg, "No room for another bookmark.");
            }
            sfree(path);
        }
    }
}

static void bmk_delete_handler(dlgcontrol *ctrl, dlgparam *dlg,
                               void *data, int event)
{
    struct bmkpanel_data *bp = (struct bmkpanel_data *)ctrl->context.p;

    bp->conf = (Conf *)data;

    if (event == EVENT_ACTION) {
        int sel = dlg_listbox_index(bp->listbox, dlg);
        int i = (sel >= 0) ? dlg_listbox_getid(bp->listbox, dlg, sel) : -1;

        if (i < 0) {
            dlg_beep(dlg);
        } else {
            sfree(bp->paths[i]);
            for (; i + 1 < bp->count; i++)
                bp->paths[i] = bp->paths[i + 1];
            bp->count--;
            bmkpanel_store(bp);
            bmkpanel_fill(bp, dlg, -1);
            bp->selected = -1;
        }
    }
}

/*
 * Build one pane's bookmark page: the list across the full width (a drag
 * list, so its rows can be reordered by dragging), then the path field,
 * then the buttons along the bottom. `path' is the controlset path, whose
 * last element is also the tree label; `name' keys the controlset; `key'
 * is the Conf option this pane's list is stored in.
 */
static void bmkpanel_build(struct controlbox *b, const char *path,
                           const char *name, int key, bool local)
{
    struct bmkpanel_data *bp = (struct bmkpanel_data *)
        ctrl_alloc_with_free(b, sizeof(struct bmkpanel_data), bmkpanel_freefn);
    struct controlset *s;
    dlgcontrol *c;

    bp->conf = NULL;
    bp->local = local;
    bp->key = key;
    bp->listbox = NULL;
    bp->pathbox = NULL;
    bp->newbutton = NULL;
    bp->savebutton = NULL;
    bp->delbutton = NULL;
    bp->paths = NULL;
    bp->count = 0;
    bp->selected = -1;

    s = ctrl_getset(b, path, name, NULL);

    c = ctrl_draglist(s, "Bookmarks (drag to reorder):", NO_SHORTCUT,
                      HELPCTX(no_help), bmkpanel_handler, P(bp));
    c->column = 0;
    c->listbox.height = 10;
    c->listbox.nobuttons = true;   /* reordered by dragging */
    bp->listbox = c;

    ctrl_text(s, "Path:", HELPCTX(no_help));
    c = ctrl_editbox(s, NULL, NO_SHORTCUT, 100, HELPCTX(no_help),
                     bmkpanel_handler, P(bp), P(NULL));
    bp->pathbox = c;

    ctrl_columns(s, 3, 33, 34, 33);

    c = ctrl_pushbutton(s, "New", NO_SHORTCUT, HELPCTX(no_help),
                        bmkpanel_handler, P(bp));
    c->column = 0;
    bp->newbutton = c;

    c = ctrl_pushbutton(s, "Modify", NO_SHORTCUT, HELPCTX(no_help),
                        bmkpanel_handler, P(bp));
    c->column = 1;
    bp->savebutton = c;

    c = ctrl_pushbutton(s, "Delete", NO_SHORTCUT, HELPCTX(no_help),
                        bmk_delete_handler, P(bp));
    c->column = 2;
    bp->delbutton = c;

    ctrl_columns(s, 1, 100);
}

void win_setup_config_box(struct controlbox *b, HWND *hwndp, bool has_help,
                          bool midsession, int protocol)
{
    const struct BackendVtable *backvt;
    bool resize_forbidden = false;
    struct controlset *s;
    dlgcontrol *c;
    char *str;

    if (!midsession) {
        /*
         * Add the About, Preferences and Help buttons to the standard
         * panel. Preferences belongs here as well as on the title bar's
         * menu, because that menu only exists once a session window is
         * open - which is exactly the case this box is used in.
         */
        s = ctrl_getset(b, "", "", "");
        c = ctrl_pushbutton(s, "About", 'a', HELPCTX(no_help),
                            about_handler, P(hwndp));
        c->column = 0;
        if (has_help) {
            c = ctrl_pushbutton(s, "Help", 'h', HELPCTX(no_help),
                                help_handler, P(hwndp));
            c->column = 1;
        }
        /*
         * No accelerator: every letter the standard panel could use is
         * already a mnemonic in one of the panels shown beside it.
         */
        c = ctrl_pushbutton(s, "Preferences", NO_SHORTCUT, HELPCTX(no_help),
                            preferences_handler, P(hwndp));
        /* Immediately after About, or after Help if that is shown too. */
        c->column = has_help ? 2 : 1;
    }

    /*
     * Full-screen mode is a Windows peculiarity; hence
     * scrollbar_in_fullscreen is as well.
     */
    s = ctrl_getset(b, "Window", "scrollback",
                    "Control the scrollback in the window");
    ctrl_checkbox(s, "Display scrollbar in full screen mode", 'i',
                  HELPCTX(window_scrollback),
                  conf_checkbox_handler,
                  I(CONF_scrollbar_in_fullscreen));
    /*
     * Really this wants to go just after `Display scrollbar'. See
     * if we can find that control, and do some shuffling.
     */
    {
        int i;
        for (i = 0; i < s->ncontrols; i++) {
            c = s->ctrls[i];
            if (c->type == CTRL_CHECKBOX &&
                c->context.i == CONF_scrollbar) {
                /*
                 * Control i is the scrollbar checkbox.
                 * Control s->ncontrols-1 is the scrollbar-in-FS one.
                 */
                if (i < s->ncontrols-2) {
                    c = s->ctrls[s->ncontrols-1];
                    memmove(s->ctrls+i+2, s->ctrls+i+1,
                            (s->ncontrols-i-2)*sizeof(dlgcontrol *));
                    s->ctrls[i+1] = c;
                }
                break;
            }
        }
    }

    /*
     * Windows has the AltGr key, which has various Windows-
     * specific options.
     */
    s = ctrl_getset(b, "Terminal/Keyboard", "features",
                    "Enable extra keyboard features:");
    ctrl_checkbox(s, "AltGr acts as Compose key", 't',
                  HELPCTX(keyboard_compose),
                  conf_checkbox_handler, I(CONF_compose_key));
    ctrl_checkbox(s, "Control-Alt is different from AltGr", 'd',
                  HELPCTX(keyboard_ctrlalt),
                  conf_checkbox_handler, I(CONF_ctrlaltkeys));

    /*
     * Windows allows an arbitrary .WAV to be played as a bell, and
     * also the use of the PC speaker. For this we must search the
     * existing controlset for the radio-button set controlling the
     * `beep' option, and add extra buttons to it.
     *
     * Note that although this _looks_ like a hideous hack, it's
     * actually all above board. The well-defined interface to the
     * per-platform dialog box code is the _data structures_ `union
     * control', `struct controlset' and so on; so code like this
     * that reaches into those data structures and changes bits of
     * them is perfectly legitimate and crosses no boundaries. All
     * the ctrl_* routines that create most of the controls are
     * convenient shortcuts provided on the cross-platform side of
     * the interface, and template creation code is under no actual
     * obligation to use them.
     */
    s = ctrl_getset(b, "Terminal/Bell", "style", "Set the style of bell");
    {
        int i;
        for (i = 0; i < s->ncontrols; i++) {
            c = s->ctrls[i];
            if (c->type == CTRL_RADIO &&
                c->context.i == CONF_beep) {
                assert(c->handler == conf_radiobutton_handler);
                c->radio.nbuttons += 2;
                c->radio.buttons =
                    sresize(c->radio.buttons, c->radio.nbuttons, char *);
                c->radio.buttons[c->radio.nbuttons-1] =
                    dupstr("Play a custom sound file");
                c->radio.buttons[c->radio.nbuttons-2] =
                    dupstr("Beep using the PC speaker");
                c->radio.buttondata =
                    sresize(c->radio.buttondata, c->radio.nbuttons, intorptr);
                c->radio.buttondata[c->radio.nbuttons-1] = I(BELL_WAVEFILE);
                c->radio.buttondata[c->radio.nbuttons-2] = I(BELL_PCSPEAKER);
                if (c->radio.shortcuts) {
                    c->radio.shortcuts =
                        sresize(c->radio.shortcuts, c->radio.nbuttons, char);
                    c->radio.shortcuts[c->radio.nbuttons-1] = NO_SHORTCUT;
                    c->radio.shortcuts[c->radio.nbuttons-2] = NO_SHORTCUT;
                }
                break;
            }
        }
    }
    ctrl_filesel(s, "Custom sound file to play as a bell:", NO_SHORTCUT,
                 FILTER_SOUND_FILES, false, "Select bell sound file",
                 HELPCTX(bell_style),
                 conf_filesel_handler, I(CONF_bell_wavefile));

    /*
     * While we've got this box open, taskbar flashing on a bell is
     * also Windows-specific.
     */
    ctrl_radiobuttons(s, "Taskbar/caption indication on bell:", 'i', 3,
                      HELPCTX(bell_taskbar),
                      conf_radiobutton_handler,
                      I(CONF_beep_ind),
                      "Disabled", I(B_IND_DISABLED),
                      "Flashing", I(B_IND_FLASH),
                      "Steady", I(B_IND_STEADY));

    /*
     * The sunken-edge border is a Windows GUI feature.
     */
    s = ctrl_getset(b, "Window/Appearance", "border",
                    "Adjust the window border");
    ctrl_checkbox(s, "Sunken-edge border (slightly thicker)", 's',
                  HELPCTX(appearance_border),
                  conf_checkbox_handler, I(CONF_sunken_edge));

    /*
     * Configurable font quality settings for Windows.
     */
    s = ctrl_getset(b, "Window/Appearance", "font",
                    "Font settings");
    ctrl_checkbox(s, "Allow selection of variable-pitch fonts", NO_SHORTCUT,
                  HELPCTX(appearance_font), variable_pitch_handler, I(0));
    ctrl_radiobuttons(s, "Font quality:", 'q', 2,
                      HELPCTX(appearance_font),
                      conf_radiobutton_handler,
                      I(CONF_font_quality),
                      "Antialiased", I(FQ_ANTIALIASED),
                      "Non-Antialiased", I(FQ_NONANTIALIASED),
                      "ClearType", I(FQ_CLEARTYPE),
                      "Default", I(FQ_DEFAULT));

    /*
     * Cyrillic Lock is a horrid misfeature even on Windows, and
     * the least we can do is ensure it never makes it to any other
     * platform (at least unless someone fixes it!).
     */
    s = ctrl_getset(b, "Window/Translation", "tweaks", NULL);
    ctrl_checkbox(s, "Caps Lock acts as Cyrillic switch", 's',
                  HELPCTX(translation_cyrillic),
                  conf_checkbox_handler,
                  I(CONF_xlat_capslockcyr));

    /*
     * On Windows we can use but not enumerate translation tables
     * from the operating system. Briefly document this.
     */
    s = ctrl_getset(b, "Window/Translation", "trans",
                    "Character set translation on received data");
    ctrl_text(s, "(Codepages supported by Windows but not listed here, "
              "such as CP866 on many systems, can be entered manually)",
              HELPCTX(translation_codepage));

    /*
     * Windows has the weird OEM font mode, which gives us some
     * additional options when working with line-drawing
     * characters.
     */
    str = dupprintf(i18n_or("Adjust how %s displays line drawing characters"), appname);
    s = ctrl_getset(b, "Window/Translation", "linedraw", str);
    sfree(str);
    {
        int i;
        for (i = 0; i < s->ncontrols; i++) {
            c = s->ctrls[i];
            if (c->type == CTRL_RADIO &&
                c->context.i == CONF_vtmode) {
                assert(c->handler == conf_radiobutton_handler);
                c->radio.nbuttons += 3;
                c->radio.buttons =
                    sresize(c->radio.buttons, c->radio.nbuttons, char *);
                c->radio.buttons[c->radio.nbuttons-3] =
                    dupstr("Font has XWindows encoding");
                c->radio.buttons[c->radio.nbuttons-2] =
                    dupstr("Use font in both ANSI and OEM modes");
                c->radio.buttons[c->radio.nbuttons-1] =
                    dupstr("Use font in OEM mode only");
                c->radio.buttondata =
                    sresize(c->radio.buttondata, c->radio.nbuttons, intorptr);
                c->radio.buttondata[c->radio.nbuttons-3] = I(VT_XWINDOWS);
                c->radio.buttondata[c->radio.nbuttons-2] = I(VT_OEMANSI);
                c->radio.buttondata[c->radio.nbuttons-1] = I(VT_OEMONLY);
                if (!c->radio.shortcuts) {
                    int j;
                    c->radio.shortcuts = snewn(c->radio.nbuttons, char);
                    for (j = 0; j < c->radio.nbuttons; j++)
                        c->radio.shortcuts[j] = NO_SHORTCUT;
                } else {
                    c->radio.shortcuts = sresize(c->radio.shortcuts,
                                                 c->radio.nbuttons, char);
                }
                c->radio.shortcuts[c->radio.nbuttons-3] = 'x';
                c->radio.shortcuts[c->radio.nbuttons-2] = 'b';
                c->radio.shortcuts[c->radio.nbuttons-1] = 'e';
                break;
            }
        }
    }

    /*
     * RTF paste is Windows-specific.
     */
    s = ctrl_getset(b, "Window/Selection/Copy", "format",
                    "Formatting of copied characters");
    ctrl_checkbox(s, "Copy to clipboard in RTF as well as plain text", 'f',
                  HELPCTX(copy_rtf),
                  conf_checkbox_handler, I(CONF_rtf_paste));

    /*
     * Windows often has no middle button, so we supply a selection
     * mode in which the more critical Paste action is available on
     * the right button instead.
     */
    s = ctrl_getset(b, "Window/Selection", "mouse",
                    "Control use of mouse");
    ctrl_radiobuttons(s, "Action of mouse buttons:", 'm', 1,
                      HELPCTX(selection_buttons),
                      conf_radiobutton_handler,
                      I(CONF_mouse_is_xterm),
                      "Windows (Middle extends, Right brings up menu)", I(2),
                      "Compromise (Middle extends, Right pastes)", I(0),
                      "xterm (Right extends, Middle pastes)", I(1));
    /*
     * This really ought to go at the _top_ of its box, not the
     * bottom, so we'll just do some shuffling now we've set it
     * up...
     */
    c = s->ctrls[s->ncontrols-1];      /* this should be the new control */
    memmove(s->ctrls+1, s->ctrls, (s->ncontrols-1)*sizeof(dlgcontrol *));
    s->ctrls[0] = c;

    /*
     * Logical palettes don't even make sense anywhere except Windows.
     */
    s = ctrl_getset(b, "Window/Colours", "general",
                    "General options for colour usage");
    ctrl_checkbox(s, "Attempt to use logical palettes", 'l',
                  HELPCTX(colours_logpal),
                  conf_checkbox_handler, I(CONF_try_palette));
    ctrl_checkbox(s, "Use system colours", 's',
                  HELPCTX(colours_system),
                  conf_checkbox_handler, I(CONF_system_colour));


    /*
     * Resize-by-changing-font is a Windows insanity.
     */

    backvt = backend_vt_from_proto(protocol);
    if (backvt)
        resize_forbidden = (backvt->flags & BACKEND_RESIZE_FORBIDDEN);
    if (!midsession || !resize_forbidden) {
        s = ctrl_getset(b, "Window", "size", "Set the size of the window");
        ctrl_radiobuttons(s, "When window is resized:", 'z', 1,
                          HELPCTX(window_resize),
                          conf_radiobutton_handler,
                          I(CONF_resize_action),
                          "Change the number of rows and columns", I(RESIZE_TERM),
                          "Change the size of the font", I(RESIZE_FONT),
                          "Change font size only when maximised", I(RESIZE_EITHER),
                          "Forbid resizing completely", I(RESIZE_DISABLED));
    }

    /*
     * The Window/Behaviour options that used to live here (ALT-F4,
     * ALT-Space, ALT alone, always on top, Alt+Enter full screen) are
     * now application-wide preferences, configured in the Preferences
     * dialogue instead of per session.
     */

    /*
     * Windows supports a local-command proxy.
     */
    if (!midsession) {
        int i;
        s = ctrl_getset(b, "Connection/Proxy", "basics", NULL);
        for (i = 0; i < s->ncontrols; i++) {
            c = s->ctrls[i];
            if (c->type == CTRL_LISTBOX &&
                c->handler == proxy_type_handler) {
                c->context.i |= PROXY_UI_FLAG_LOCAL;
                break;
            }
        }
    }

    /*
     * $XAUTHORITY is not reliable on Windows, so we provide a
     * means to override it.
     */
    if (!midsession && backend_vt_from_proto(PROT_SSH)) {
        s = ctrl_getset(b, "Connection/SSH/X11", "x11", "X11 forwarding");
        ctrl_filesel(s, "X authority file for local display", 't',
                     FILTER_ALL_FILES, false, "Select X authority file",
                     HELPCTX(ssh_tunnels_xauthority),
                     conf_filesel_handler, I(CONF_xauthfile));
    }

    /*
     * The Quick Input page. The items are the ones the panel at the
     * bottom of the window shows for the saved session currently chosen
     * in the Sessions page; they live in that session's own
     * configuration file, so they are edited here directly rather than
     * through a Conf setting. When no session is chosen (the unnamed
     * default), the page is empty and does nothing.
     */
    quick_input_page_setup(b, false);

    /*
     * The File Transfer bookmarks. The paths are the ones the
     * file-transfer panel saves for the saved session currently chosen
     * in the Sessions page; like the quick input items they live in that
     * session's own configuration, so they are edited here directly
     * rather than through a Conf setting. The branch has a page per
     * pane, so the local and remote bookmarks are shown separately. When
     * no session is chosen (the unnamed default), the pages are empty
     * and do nothing.
     */
    ctrl_settitle(b, "File Transfer", "File Transfer");
    bmkpanel_build(b, "File Transfer/Local bookmarks", "local",
                   CONF_sftp_bookmarks_l, true);
    bmkpanel_build(b, "File Transfer/Remote bookmarks", "remote",
                   CONF_sftp_bookmarks_r, false);
}
