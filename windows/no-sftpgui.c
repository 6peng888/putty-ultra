/*
 * Stub for builds without the SSH backend (PuTTYtel): there is no
 * connection to browse, so the SFTP panel can never be opened.
 */

#include "putty.h"
#include "sftpgui.h"

void sftp_gui_open(HWND parent, Backend *be, const wchar_t *tab_label,
                   const char *session_name, Conf *session_conf)
{
    (void)parent;
    (void)be;
    (void)tab_label;
    (void)session_name;
    (void)session_conf;
}

void scp_gui_open(HWND parent, Backend *be, const wchar_t *tab_label,
                  const char *session_name, Conf *session_conf)
{
    (void)parent;
    (void)be;
    (void)tab_label;
    (void)session_name;
    (void)session_conf;
}

void sftpgui_tab_label_changed(Backend *be, const wchar_t *tab_label)
{
    (void)be;
    (void)tab_label;
}

bool sftpgui_panel_is_visible(void)
{
    return false;
}

void sftpgui_panel_set_visible(bool visible)
{
    (void)visible;
}

int sftpgui_panel_width(void)
{
    return 0;
}

void sftpgui_panel_set_width(int width)
{
    (void)width;
}

void sftpgui_frame_layout(HWND parent, Backend *active_be, bool supported,
                          const wchar_t *tab_label, const char *session_name,
                          Conf *session_conf, const RECT *rc)
{
    (void)parent;
    (void)active_be;
    (void)supported;
    (void)tab_label;
    (void)session_name;
    (void)session_conf;
    (void)rc;
}

void sftpgui_panel_close(Backend *be)
{
    (void)be;
}
