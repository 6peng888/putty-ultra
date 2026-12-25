/*
 * sftpgui.h - the Windows GUI's main-window file transfer panel.
 *
 * The panel does not dial a second connection. It asks the SSH backend
 * of an existing session for an extra 'session' channel (see
 * ssh_open_session_channel) and starts the "sftp" subsystem on it, so
 * the user is never asked for a password again.
 *
 * The panel is a full-height partition on the left-hand side of the
 * main window, shared by every session. It follows the active tab:
 * unsupported sessions show a placeholder, supported sessions that have
 * no transfer connection yet get a protocol chooser and a Connect
 * button, and each connected session keeps its own page (and transfer
 * connection) so hiding or reopening the panel reuses it.
 */

#ifndef PUTTY_WIN_SFTPGUI_H
#define PUTTY_WIN_SFTPGUI_H

/*
 * Show the file transfer panel and connect (or switch) the SSH
 * connection that 'be' belongs to, using the SFTP subsystem or plain
 * SCP. Asking again for the same session and protocol reuses the
 * existing connection.
 */
void sftp_gui_open(HWND parent, Backend *be, const wchar_t *tab_label,
                   const char *session_name, Conf *session_conf);
void scp_gui_open(HWND parent, Backend *be, const wchar_t *tab_label,
                  const char *session_name, Conf *session_conf);

/*
 * Whether the main-window file transfer partition is on show, and the
 * width in pixels it reserves when it is.
 */
bool sftpgui_panel_is_visible(void);
void sftpgui_panel_set_visible(bool visible);
int sftpgui_panel_width(void);

/* Resize the panel; the width is clamped to its minimum and maximum. */
void sftpgui_panel_set_width(int width);

/*
 * Place the panel at 'rc' (in the frame's client coordinates) and make
 * it follow the active session. 'supported' says whether the active
 * session can do file transfer; 'tab_label' and 'session_name' identify
 * it for a new connection. Pass NULL for 'rc' to hide the panel while
 * keeping every session's transfer connection alive.
 */
void sftpgui_frame_layout(HWND parent, Backend *active_be, bool supported,
                          const wchar_t *tab_label, const char *session_name,
                          Conf *session_conf, const RECT *rc);

/*
 * Destroy the transfer connection page belonging to 'be', if any.
 * Called when its session tab is closed or its backend goes away.
 */
void sftpgui_panel_close(Backend *be);

/*
 * Kept for the session tab code: the panel is shared, so its caption
 * does not need updating.
 */
void sftpgui_tab_label_changed(Backend *be, const wchar_t *tab_label);

#endif /* PUTTY_WIN_SFTPGUI_H */
