/*
 * storage.c: Windows-specific implementation of the interface
 * defined in storage.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <assert.h>
#include "putty.h"
#include "storage.h"

#include <shlobj.h>
#ifndef CSIDL_APPDATA
#define CSIDL_APPDATA 0x001a
#endif
#ifndef CSIDL_LOCAL_APPDATA
#define CSIDL_LOCAL_APPDATA 0x001c
#endif
#ifndef CSIDL_PROFILE
#define CSIDL_PROFILE 0x0028
#endif

static const char *const reg_jumplist_key = PUTTY_REG_POS "\\Jumplist";
static const char *const reg_jumplist_value = "Recent sessions";
static const char *const reg_sessions_key = PUTTY_REG_POS "\\Sessions";
static const char *const host_ca_key = PUTTY_REG_POS "\\SshHostCAs";

static bool tried_shgetfolderpath = false;
static HMODULE shell32_module = NULL;
DECL_WINDOWS_FUNCTION(static, HRESULT, SHGetFolderPathA,
                      (HWND, int, HANDLE, DWORD, LPSTR));

/* ======================================================================
 * Saved sessions.
 *
 * Saved sessions are stored as files rather than as Registry keys, so
 * that they can be organised into folders. The arrangement is
 *
 *   ~\.putty\sessions\                   one file per saved session
 *       spark-4-211                      the session "spark-4-211"
 *       prod\web-01                      the session "prod/web-01"
 *
 * so a '/' in a session name denotes a folder, which is represented on
 * disk by a subdirectory of that name.
 *
 * Each session file is a plain text file of `keyword=value' lines; see
 * put_setting_line() for the details of the encoding. File names are
 * escaped, because session names were historically Registry key names
 * and so may contain characters that Windows file names can't (and
 * because Windows silently discards a trailing '.' or space).
 * ====================================================================== */

/*
 * Everything PuTTY saves - saved sessions and their arrangement files,
 * application-wide preferences, quick input items, and the local secret
 * key used to encrypt passwords - lives in the `~/.putty' directory
 * (that is, %USERPROFILE%\.putty on Windows). This matches PuTTY's
 * behaviour on Unix, so the whole directory can be copied between
 * machines unchanged.
 */
#define PUTTY_DIR_SUBDIR  ".putty"

#define SESSIONS_SUBDIR   ".putty\\sessions"
#define SESSIONS_TEMPFILE ".putty\\.sessions-saving"
#define SESSIONS_STATE    ".putty\\.sessions-state"

/*
 * The local secret key used to encrypt saved passwords; see the long
 * comment at the end of this file.
 */
#define SECRET_KEY_SUBDIR   PUTTY_DIR_SUBDIR
#define SECRET_KEY_FILENAME "local_secret.key"
#define SECRET_KEY_BYTES    32
#define PASSWORD_PREFIX     "AES1:"
#define PASSWORD_PREFIX_LEN (sizeof(PASSWORD_PREFIX) - 1)
#define PASSWORD_BLOCKLEN   16

static void migrate_registry_sessions_if_needed(void);
static void migrate_registry_session(HKEY parent, const char *subname,
                                     const char *sessionname);
static const char *home_dir(void);

/* Return a path of the form %USERPROFILE%\<subpath>, or NULL. */
static char *appdata_subpath(const char *subpath)
{
    const char *dir = home_dir();
    if (!dir)
        return NULL;
    return dupcat(dir, "\\", subpath);
}

/*
 * Find the user's home directory: everything PuTTY saves lives under
 * ~/.putty within it. %USERPROFILE% is the usual definition of `~' on
 * Windows; fall back to the shell's idea of the profile directory.
 */
static const char *home_dir(void)
{
    static bool tried = false;
    static char *cached = NULL;

    if (!tried) {
        char path[MAX_PATH + 1];
        DWORD len;

        tried = true;

        len = GetEnvironmentVariable("USERPROFILE", path, lenof(path));
        if (len > 0 && len < lenof(path))
            return cached = dupstr(path);

        if (!tried_shgetfolderpath) {
            shell32_module = load_system32_dll("shell32.dll");
            GET_WINDOWS_FUNCTION(shell32_module, SHGetFolderPathA);
            tried_shgetfolderpath = true;
        }
        if (p_SHGetFolderPathA &&
            SUCCEEDED(p_SHGetFolderPathA(NULL, CSIDL_PROFILE, NULL,
                                         SHGFP_TYPE_CURRENT, path)))
            cached = dupstr(path);
    }

    return cached;
}

/* Return ~/.putty, or NULL. */
static char *secret_key_dir(void)
{
    const char *dir = home_dir();
    if (!dir)
        return NULL;
    return dupcat(dir, "\\", SECRET_KEY_SUBDIR);
}

/* Return ~/.putty/local_secret.key, or NULL. */
char *local_secret_key_path(void)
{
    char *dir = secret_key_dir();
    char *path;

    if (!dir)
        return NULL;

    path = dupcat(dir, "\\", SECRET_KEY_FILENAME);
    sfree(dir);
    return path;
}

static bool path_is_dir(const char *path)
{
    DWORD attrs = GetFileAttributes(path);
    return attrs != INVALID_FILE_ATTRIBUTES &&
        (attrs & FILE_ATTRIBUTE_DIRECTORY);
}

static bool path_exists(const char *path)
{
    return GetFileAttributes(path) != INVALID_FILE_ATTRIBUTES;
}

/* Create one directory, tolerating the case where it already exists. */
static bool ensure_dir(const char *path)
{
    if (CreateDirectory(path, NULL))
        return true;
    return path_is_dir(path);
}

/* Create a directory and all of its parents. */
static bool create_dir_tree(const char *path)
{
    char *copy = dupstr(path);
    char *start = copy;
    char *p;
    bool ok = true;

    /* Leave a leading drive specification such as "C:" alone. */
    if (start[0] && start[1] == ':')
        start += 2;

    for (p = start; *p; p++) {
        if (*p != '\\' || p == start || p[-1] == '\\')
            continue;
        *p = '\0';
        if (!ensure_dir(copy))
            ok = false;
        *p = '\\';
    }

    if (!ensure_dir(copy))
        ok = false;

    sfree(copy);
    return ok;
}

/*
 * Move a single file from `src' to `dst', replacing `dst' if it
 * already exists. Returns true on success.
 */
static bool move_file(const char *src, const char *dst)
{
    return MoveFileEx(src, dst, MOVEFILE_REPLACE_EXISTING) != 0;
}

/*
 * Recursively move the contents of directory `src' into directory
 * `dst', creating `dst' and any subdirectories as needed. Files that
 * already exist in `dst' are left alone, so re-running this after a
 * partial migration can't clobber newer data; the source copy of such
 * a file is simply deleted once we know `dst' has it. Empty
 * directories in `src' are removed afterwards.
 */
static void move_dir_contents(const char *src, const char *dst)
{
    char *pattern = dupcat(src, "\\*");
    WIN32_FIND_DATA fd;
    HANDLE h = FindFirstFile(pattern, &fd);

    sfree(pattern);

    if (h == INVALID_HANDLE_VALUE)
        return;

    ensure_dir(dst);

    do {
        char *ssub, *dsub;

        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, ".."))
            continue;

        ssub = dupcat(src, "\\", fd.cFileName);
        dsub = dupcat(dst, "\\", fd.cFileName);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            move_dir_contents(ssub, dsub);
            RemoveDirectory(ssub);
        } else {
            if (!move_file(ssub, dsub) && path_exists(dsub))
                DeleteFile(ssub);
        }

        sfree(ssub);
        sfree(dsub);
    } while (FindNextFile(h, &fd));

    FindClose(h);
}

/*
 * Up to and including version 0.xx, PuTTY saved its sessions,
 * preferences and quick input items under %APPDATA%\PuTTY. It now uses
 * ~/.putty, matching PuTTY on Unix. On the first run after the change,
 * if the old directory exists and the new one does not, move its
 * contents across so saved sessions aren't lost. (The local secret key
 * used to encrypt passwords already lived in ~/.putty, so it is
 * unaffected.)
 */
static void migrate_appdata_dir_if_needed(void)
{
    const char *home = home_dir();
    char *old_dir, *new_dir;

    if (!home)
        return;

    old_dir = dupcat(home, "\\AppData\\Roaming\\PuTTY");
    new_dir = dupcat(home, "\\", PUTTY_DIR_SUBDIR);

    if (path_exists(old_dir) && !path_exists(new_dir))
        move_dir_contents(old_dir, new_dir);

    sfree(old_dir);
    sfree(new_dir);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static bool ascii_caseeq(const char *a, const char *b, size_t len)
{
    size_t i;

    for (i = 0; i < len; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'a' && ca <= 'z')
            ca -= 'a' - 'A';
        if (cb >= 'a' && cb <= 'z')
            cb -= 'a' - 'A';
        if (ca != cb)
            return false;
    }
    return true;
}

/*
 * True if this name component can't be used as a file name as it
 * stands: "." and "..", and the reserved DOS device names (which are
 * special even with an extension, e.g. "con.txt").
 */
static bool is_reserved_dos_name(const char *in, size_t len)
{
    static const char *const names[] = {
        "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
        "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7",
        "LPT8", "LPT9",
    };
    size_t base = 0, i;

    if ((len == 1 && in[0] == '.') || (len == 2 && in[0] == '.' &&
                                       in[1] == '.'))
        return true;

    while (base < len && in[base] != '.')
        base++;

    for (i = 0; i < lenof(names); i++)
        if (strlen(names[i]) == base && ascii_caseeq(in, names[i], base))
            return true;

    return false;
}

static void put_escaped_byte(strbuf *out, unsigned char c)
{
    static const char hex[] = "0123456789ABCDEF";
    put_byte(out, '%');
    put_byte(out, hex[c >> 4]);
    put_byte(out, hex[c & 15]);
}

/* Escape one component of a session name, so it can be a file name. */
static void escape_name_component(const char *in, size_t len, strbuf *out)
{
    size_t i;

    /*
     * Escape the first character of anything that a file name can't be
     * given verbatim, so that no component can collide with "." or a
     * reserved device name.
     */
    if (is_reserved_dos_name(in, len)) {
        put_escaped_byte(out, (unsigned char)in[0]);
        put_data(out, in + 1, len - 1);
        return;
    }

    for (i = 0; i < len; i++) {
        unsigned char c = in[i];
        if (c == '%' || c == '\\' || c == '/' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
            c < 0x20 || (i + 1 == len && (c == '.' || c == ' '))) {
            put_escaped_byte(out, c);
        } else {
            put_byte(out, c);
        }
    }
}

static void unescape_name_component(const char *in, size_t len, strbuf *out)
{
    size_t i;

    for (i = 0; i < len; i++) {
        if (in[i] == '%' && i + 2 < len) {
            int hi = hexval(in[i+1]), lo = hexval(in[i+2]);
            if (hi >= 0 && lo >= 0) {
                put_byte(out, (hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        put_byte(out, in[i]);
    }
}

/*
 * The folder in which saved sessions live. Creating it (and importing
 * any old Registry-based sessions into it) is done on the first call.
 */
static const char *sessions_root(void)
{
    static bool tried = false;
    static char *cached = NULL;

    if (!tried) {
        tried = true;
        cached = appdata_subpath(SESSIONS_SUBDIR);
        if (cached) {
            migrate_appdata_dir_if_needed();
            create_dir_tree(cached);
            migrate_registry_sessions_if_needed();
        }
    }

    return cached;
}

/*
 * Translate a session name such as "prod/web-01" into the path of the
 * file which stores it. Returns NULL, and fills in *errmsg if it isn't
 * NULL, if the name can't be represented as a set of file names.
 */
static char *session_name_to_path(const char *name, char **errmsg)
{
    const char *root = sessions_root();
    strbuf *sb;
    const char *p;

    if (!root) {
        if (errmsg)
            *errmsg = dupstr("Unable to find the folder in which to save "
                             "sessions:\nno home directory is available");
        return NULL;
    }

    sb = strbuf_new();
    put_data(sb, root, strlen(root));

    for (p = name; ; ) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);

        if (len == 0) {
            if (errmsg)
                *errmsg = dupprintf("Invalid session name \"%s\":\n"
                                    "folder names must not be empty", name);
            strbuf_free(sb);
            return NULL;
        }

        put_byte(sb, '\\');
        escape_name_component(p, len, sb);

        if (!slash)
            break;
        p = slash + 1;
    }

    return strbuf_to_str(sb);
}

/* Create the folder which will contain a session file. */
static bool create_parent_dirs(const char *path)
{
    char *copy = dupstr(path);
    char *slash = strrchr(copy, '\\');
    bool ok = true;

    if (slash && slash > copy && slash[-1] != ':') {
        *slash = '\0';
        ok = create_dir_tree(copy);
    }

    sfree(copy);
    return ok;
}

/*
 * The body of a session file is a sequence of `keyword=value' lines,
 * with the value stored exactly as it is - the same format used by
 * PuTTY on other platforms, so that session files can be copied
 * between them.
 */
static void put_setting_line(strbuf *sb, const char *key, const char *value)
{
    put_data(sb, key, strlen(key));
    put_byte(sb, '=');
    put_data(sb, value, strlen(value));
    put_byte(sb, '\n');
}

static char *lookup_setting(const char *data, const char *key)
{
    size_t keylen = strlen(key);
    const char *p = data;

    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t linelen = eol ? (size_t)(eol - p) : strlen(p);

        /* Tolerate files which have been through a CRLF conversion. */
        while (linelen > 0 && p[linelen-1] == '\r')
            linelen--;

        if (linelen > keylen && p[keylen] == '=' &&
            !memcmp(p, key, keylen)) {
            strbuf *sb = strbuf_new();
            put_data(sb, p + keylen + 1, linelen - keylen - 1);
            return strbuf_to_str(sb);
        }

        if (!eol)
            break;
        p = eol + 1;
    }

    return NULL;
}

struct settings_w {
    char *path;
    strbuf *body;
};

settings_w *open_settings_w(const char *sessionname, char **errmsg)
{
    char *path;
    settings_w *handle;

    *errmsg = NULL;

    if (!sessionname || !*sessionname)
        sessionname = "Default Settings";

    path = session_name_to_path(sessionname, errmsg);
    if (!path)
        return NULL;

    if (path_is_dir(path)) {
        *errmsg = dupprintf("Unable to save session \"%s\":\n"
                            "a folder of that name already exists",
                            sessionname);
        sfree(path);
        return NULL;
    }

    if (!create_parent_dirs(path)) {
        char *dir = dupstr(path);
        *strrchr(dir, '\\') = '\0';
        *errmsg = dupprintf("Unable to create the folder for session \"%s\":\n"
                            "%s\n%s", sessionname, dir,
                            win_strerror(GetLastError()));
        sfree(dir);
        sfree(path);
        return NULL;
    }

    handle = snew(settings_w);
    handle->path = path;
    handle->body = strbuf_new();
    return handle;
}

void write_setting_s(settings_w *handle, const char *key, const char *value)
{
    if (!handle)
        return;

    /*
     * The saved password is stored encrypted, using the local secret
     * key. If it's already in encrypted form (that is, a saved session
     * has been loaded into the config box and saved again without the
     * password being changed), leave it exactly as it is, so that we
     * don't encrypt the ciphertext a second time.
     */
    if (!strcmp(key, "Password") && *value &&
        !local_secret_is_encrypted(value)) {
        char *encrypted = local_secret_encrypt(value);
        if (encrypted) {
            put_setting_line(handle->body, key, encrypted);
            burnstr(encrypted);
            return;
        }
    }

    put_setting_line(handle->body, key, value);
}

void write_setting_i(settings_w *handle, const char *key, int value)
{
    if (handle) {
        char *str = dupprintf("%d", value);
        put_setting_line(handle->body, key, str);
        sfree(str);
    }
}

/*
 * The session file line that holds a session's quick input items. It is
 * not a Conf setting, so it must be listed in extra_session_keys above to
 * survive a save from the configuration box.
 */
#define SESSION_QUICK_INPUT_KEY "QuickInput"

/*
 * Lines whose keys are not part of a Conf, but which some feature keeps
 * in the session file anyway. They must survive a save from the
 * configuration box, which otherwise rewrites the whole file from the
 * Conf and would silently drop them.
 */
static const char *const extra_session_keys[] = {
    "QuickInput",
};

/*
 * Does the session body `body' already contain a line for `key'?
 */
static bool session_body_has_key(strbuf *body, const char *key)
{
    const char *p = body->s, *end = body->s + body->len;
    size_t keylen = strlen(key);

    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t linelen = nl ? (size_t)(nl - p) : (size_t)(end - p);

        if (linelen > keylen && p[keylen] == '=' &&
            !memcmp(p, key, keylen))
            return true;

        if (!nl)
            break;
        p = nl + 1;
    }
    return false;
}

/*
 * If `body' (about to be written to `path') does not already carry one of
 * the extra settings keys, and the existing file at `path' does, append
 * that line to `body' so the setting is carried across.
 */
static void preserve_extra_session_lines(const char *path, strbuf *body)
{
    HANDLE f;
    strbuf *old;
    char buf[4096];
    DWORD got;

    f = CreateFile(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                   NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;                        /* nothing to preserve */

    old = strbuf_new();
    while (ReadFile(f, buf, sizeof(buf), &got, NULL) && got > 0)
        put_data(old, buf, got);
    CloseHandle(f);

    for (size_t i = 0; i < lenof(extra_session_keys); i++) {
        const char *p = old->s, *end = old->s + old->len;
        size_t keylen = strlen(extra_session_keys[i]);

        if (session_body_has_key(body, extra_session_keys[i]))
            continue;
        while (p < end) {
            const char *nl = memchr(p, '\n', (size_t)(end - p));
            size_t linelen = nl ? (size_t)(nl - p) + 1 : (size_t)(end - p);

            if (linelen > keylen && p[keylen] == '=' &&
                !memcmp(p, extra_session_keys[i], keylen)) {
                put_data(body, p, linelen);
                if (body->s[body->len - 1] != '\n')
                    put_byte(body, '\n');
                break;
            }

            if (!nl)
                break;
            p += linelen;
        }
    }

    strbuf_free(old);
}

void close_settings_w(settings_w *handle)
{
    /*
     * Write the new session to a temporary file and then rename it into
     * place, so that an interrupted write can't leave a half-written
     * session behind.
     */
    char *tmp = appdata_subpath(SESSIONS_TEMPFILE);
    bool ok = false;

    /*
     * The generic saver only knows about the settings that live in a
     * Conf, so anything else kept in the session file (the session's
     * quick input items, for one) would be dropped on every save from
     * the configuration box. Carry those lines across from the file we
     * are about to replace.
     */
    preserve_extra_session_lines(handle->path, handle->body);

    if (tmp) {
        HANDLE f = CreateFile(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            ok = WriteFile(f, handle->body->s, handle->body->len,
                           &written, NULL) &&
                written == handle->body->len;
            CloseHandle(f);
            if (ok) {
                ok = MoveFileEx(tmp, handle->path, MOVEFILE_REPLACE_EXISTING);
            }
            if (!ok)
                DeleteFile(tmp);
        }
        sfree(tmp);
    }

    if (!ok)
        nonfatal("Unable to save the session to\n%s\n%s",
                 handle->path, win_strerror(GetLastError()));

    strbuf_free(handle->body);
    sfree(handle->path);
    sfree(handle);
}

/*
 * Update a subset of a saved session's `keyword=value' lines, leaving
 * every other line in the file untouched. This is used by the session
 * password editor, which only wants to change UserName and Password
 * without rewriting all the session's other settings.
 *
 * Returns NULL on success, or a dynamically allocated error message.
 * The value for the key "Password" may be either plaintext (which we
 * encrypt if possible) or an already encrypted value.
 */
char *update_session_settings(const char *sessionname,
                              const char *const *keys,
                              const char *const *values, int nkeys)
{
    char *errmsg = NULL;
    char *path = session_name_to_path(sessionname, &errmsg);
    strbuf *oldbody = strbuf_new();
    strbuf *newbody = strbuf_new();
    int i;

    if (!path) {
        /* session_name_to_path filled in errmsg */
        goto out;
    }

    if (path_is_dir(path)) {
        errmsg = dupprintf("Unable to save session \"%s\":\n"
                           "a folder of that name already exists",
                           sessionname);
        goto out;
    }

    /* Read the existing body, if there is one. */
    {
        HANDLE f = CreateFile(path, GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE |
                              FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            char buf[4096];
            DWORD len;
            while (ReadFile(f, buf, sizeof(buf), &len, NULL) && len > 0)
                put_data(oldbody, buf, len);
            CloseHandle(f);
        } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            errmsg = dupprintf("Unable to read session \"%s\":\n%s\n%s",
                               sessionname, path,
                               win_strerror(GetLastError()));
            goto out;
        }
    }

    /* Copy every line whose key we are not replacing. */
    {
        const char *p = oldbody->s, *end = oldbody->s + oldbody->len;

        while (p < end) {
            const char *nl = memchr(p, '\n', end - p);
            size_t len = nl ? (size_t)(nl - p) + 1 : (size_t)(end - p);
            size_t linelen = len;
            bool replace = false;

            while (linelen > 0 &&
                   (p[linelen-1] == '\n' || p[linelen-1] == '\r'))
                linelen--;

            {
                const char *eq = memchr(p, '=', linelen);
                if (eq) {
                    size_t keylen = eq - p;

                    for (i = 0; i < nkeys; i++) {
                        if (strlen(keys[i]) == keylen &&
                            !memcmp(p, keys[i], keylen)) {
                            replace = true;
                            break;
                        }
                    }
                }
            }

            if (!replace)
                put_data(newbody, p, len);

            if (!nl)
                break;
            p += len;
        }
    }

    /* Make sure the existing tail is line-terminated, then append. */
    if (newbody->len > 0 && newbody->s[newbody->len - 1] != '\n')
        put_byte(newbody, '\n');

    for (i = 0; i < nkeys; i++) {
        const char *value = values[i] ? values[i] : "";
        char *encrypted = NULL;

        if (!strcmp(keys[i], "Password") && *value &&
            !local_secret_is_encrypted(value)) {
            encrypted = local_secret_encrypt(value);
            if (encrypted)
                value = encrypted;
        }

        put_setting_line(newbody, keys[i], value);

        if (encrypted)
            burnstr(encrypted);
    }

    if (!create_parent_dirs(path)) {
        char *dir = dupstr(path);
        *strrchr(dir, '\\') = '\0';
        errmsg = dupprintf("Unable to create the folder for session \"%s\":\n"
                           "%s\n%s", sessionname, dir,
                           win_strerror(GetLastError()));
        sfree(dir);
        goto out;
    }

    /* Write to a temporary file and rename it into place, as in
     * close_settings_w(), so an interrupted write can't damage the
     * session. */
    {
        char *tmp = appdata_subpath(SESSIONS_TEMPFILE);
        bool ok = false;

        if (tmp) {
            HANDLE f = CreateFile(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, NULL);
            if (f != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                ok = WriteFile(f, newbody->s, newbody->len,
                               &written, NULL) &&
                    written == newbody->len;
                CloseHandle(f);
                if (ok)
                    ok = MoveFileEx(tmp, path, MOVEFILE_REPLACE_EXISTING);
                if (!ok)
                    DeleteFile(tmp);
            }
            sfree(tmp);
        }

        if (!ok)
            errmsg = dupprintf("Unable to save session \"%s\":\n%s\n%s",
                               sessionname, path,
                               win_strerror(GetLastError()));
    }

  out:
    strbuf_free(oldbody);
    strbuf_free(newbody);
    sfree(path);
    return errmsg;
}

struct settings_r {
    char *body;                        /* contents of the session file */
};

/*
 * Read a session out of the Registry, in the same `keyword=value' text
 * format that session files use, and return it - or NULL if there is no
 * such session in the Registry.
 *
 * Saved sessions now live in files, and are only ever written there.
 * But we still read the Registry as a fallback, because other programs
 * create a session there and then run us with -load: WinSCP, for
 * example, writes a temporary session to the Registry and then runs
 *
 *     putty -load "WinSCP temporary session" -pwfile ...
 *
 * expecting PuTTY to pick the session up from there.
 */
static char *registry_session_body(const char *sessionname)
{
    HKEY rkey = open_regkey_ro(HKEY_CURRENT_USER, reg_sessions_key);
    HKEY key;
    strbuf *escaped, *body;
    int i;

    if (!rkey)
        return NULL;

    escaped = strbuf_new();
    escape_registry_key(sessionname, escaped);
    key = open_regkey_ro(rkey, escaped->s);
    strbuf_free(escaped);
    close_regkey(rkey);

    if (!key)
        return NULL;                   /* no such session */

    body = strbuf_new();

    for (i = 0; ; i++) {
        strbuf *vname = strbuf_new(), *vdata = strbuf_new();
        DWORD type;

        if (!enum_regvalue(key, i, vname, &type, vdata)) {
            strbuf_free(vname);
            strbuf_free(vdata);
            break;
        }

        if (type == REG_SZ) {
            put_setting_line(body, vname->s, vdata->s);
        } else if (type == REG_DWORD && vdata->len >= 4) {
            DWORD value;
            char *valstr;

            memcpy(&value, vdata->s, 4);
            valstr = dupprintf("%d", (int)value);
            put_setting_line(body, vname->s, valstr);
            sfree(valstr);
        }

        strbuf_free(vname);
        strbuf_free(vdata);
    }

    close_regkey(key);
    return strbuf_to_str(body);
}

settings_r *open_settings_r(const char *sessionname)
{
    char *path;
    HANDLE f;
    strbuf *sb;
    settings_r *handle;
    char buf[4096];
    DWORD len;

    if (!sessionname || !*sessionname)
        sessionname = "Default Settings";

    path = session_name_to_path(sessionname, NULL);
    if (path) {
        f = CreateFile(path, GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE |
                       FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        sfree(path);

        if (f != INVALID_HANDLE_VALUE) {
            sb = strbuf_new();
            while (ReadFile(f, buf, sizeof(buf), &len, NULL) && len > 0)
                put_data(sb, buf, len);
            CloseHandle(f);

            handle = snew(settings_r);
            handle->body = strbuf_to_str(sb);
            return handle;
        }
    }

    /*
     * There's no file of that name, so look in the Registry. This can
     * only find a session which something else put there, since we
     * never save sessions to the Registry any more; see the comment on
     * registry_session_body() above.
     */
    {
        char *body = registry_session_body(sessionname);
        if (body) {
            handle = snew(settings_r);
            handle->body = body;
            return handle;
        }
    }

    return NULL;
}

char *read_setting_s(settings_r *handle, const char *key)
{
    if (!handle)
        return NULL;
    return lookup_setting(handle->body, key);
}

int read_setting_i(settings_r *handle, const char *key, int defvalue)
{
    char *val;
    int ret;

    if (!handle)
        return defvalue;

    val = lookup_setting(handle->body, key);
    if (!val)
        return defvalue;

    ret = (int)strtol(val, NULL, 10);
    sfree(val);
    return ret;
}

FontSpec *read_setting_fontspec(settings_r *handle, const char *name)
{
    char *settingname;
    char *fontname;
    FontSpec *ret;
    int isbold, height, charset;

    fontname = read_setting_s(handle, name);
    if (!fontname)
        return NULL;

    settingname = dupcat(name, "IsBold");
    isbold = read_setting_i(handle, settingname, -1);
    sfree(settingname);
    if (isbold == -1) {
        sfree(fontname);
        return NULL;
    }

    settingname = dupcat(name, "CharSet");
    charset = read_setting_i(handle, settingname, -1);
    sfree(settingname);
    if (charset == -1) {
        sfree(fontname);
        return NULL;
    }

    settingname = dupcat(name, "Height");
    height = read_setting_i(handle, settingname, INT_MIN);
    sfree(settingname);
    if (height == INT_MIN) {
        sfree(fontname);
        return NULL;
    }

    ret = fontspec_new(fontname, isbold, height, charset);
    sfree(fontname);
    return ret;
}

void write_setting_fontspec(settings_w *handle,
                            const char *name, FontSpec *font)
{
    char *settingname;

    write_setting_s(handle, name, font->name);
    settingname = dupcat(name, "IsBold");
    write_setting_i(handle, settingname, font->isbold);
    sfree(settingname);
    settingname = dupcat(name, "CharSet");
    write_setting_i(handle, settingname, font->charset);
    sfree(settingname);
    settingname = dupcat(name, "Height");
    write_setting_i(handle, settingname, font->height);
    sfree(settingname);
}

Filename *read_setting_filename(settings_r *handle, const char *name)
{
    char *tmp = read_setting_s(handle, name);
    if (tmp) {
        Filename *ret = filename_from_str(tmp);
        sfree(tmp);
        return ret;
    } else
        return NULL;
}

void write_setting_filename(settings_w *handle,
                            const char *name, Filename *result)
{
    /*
     * When saving a session involving a Filename, we use the 'cpath'
     * member of the Filename structure, because otherwise we break
     * backwards compatibility with existing saved sessions.
     *
     * This means that 'exotic' filenames - those including Unicode
     * characters outside the host system's CP_ACP default code page -
     * cannot be represented faithfully, and saving and reloading a
     * Conf including one will break it.
     *
     * This can't be fixed without breaking backwards compatibility,
     * and if we're going to break compatibility then we should break
     * it good and hard (the Nanny Ogg principle), and devise a
     * completely fresh storage representation that fixes as many
     * other legacy problems as possible at the same time.
     */
    write_setting_s(handle, name, result->cpath); /* FIXME */
}

void close_settings_r(settings_r *handle)
{
    if (handle) {
        sfree(handle->body);
        sfree(handle);
    }
}

/*
 * True if a directory (which we're thinking of deleting) has nothing
 * in it at all.
 */
static bool dir_is_empty(const char *dir)
{
    char *pattern = dupcat(dir, "\\*");
    WIN32_FIND_DATA fd;
    HANDLE h = FindFirstFile(pattern, &fd);
    bool empty = true;

    sfree(pattern);

    if (h == INVALID_HANDLE_VALUE)
        return true;

    do {
        if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, "..")) {
            empty = false;
            break;
        }
    } while (FindNextFile(h, &fd));

    FindClose(h);
    return empty;
}

/*
 * Delete any folders that a deletion has left empty, up to but not
 * including the folder that holds all the sessions.
 */
static void prune_empty_dirs(const char *filepath)
{
    const char *root = sessions_root();
    char *dir, *slash;

    if (!root)
        return;

    dir = dupstr(filepath);
    slash = strrchr(dir, '\\');
    if (!slash) {
        sfree(dir);
        return;
    }
    *slash = '\0';

    while (strlen(dir) > strlen(root) && dir_is_empty(dir)) {
        if (!RemoveDirectory(dir))
            break;
        slash = strrchr(dir, '\\');
        if (!slash)
            break;
        *slash = '\0';
    }

    sfree(dir);
}

void del_settings(const char *sessionname)
{
    char *path = session_name_to_path(sessionname, NULL);

    if (!path)
        return;

    DeleteFile(path);
    prune_empty_dirs(path);
    sfree(path);

    remove_session_from_jumplist(sessionname);
}

/*
 * Move a session file (or a folder of them) to a new name. Windows
 * refuses to rename something to a name which differs from its own only
 * in case, on the grounds that the destination already exists, so in
 * that situation we go via a temporary name instead.
 */
static bool rename_session_file(const char *oldpath, const char *newpath)
{
    char *tmp;
    DWORD err;

    if (MoveFileEx(oldpath, newpath, 0))
        return true;

    err = GetLastError();
    if (err != ERROR_ALREADY_EXISTS && err != ERROR_FILE_EXISTS &&
        err != ERROR_ACCESS_DENIED)
        return false;

    tmp = dupcat(oldpath, ".renaming");
    if (!MoveFileEx(oldpath, tmp, 0)) {
        sfree(tmp);
        return false;
    }
    if (!MoveFileEx(tmp, newpath, 0)) {
        /* Put it back where it came from, so the session isn't lost. */
        MoveFileEx(tmp, oldpath, 0);
        sfree(tmp);
        return false;
    }
    sfree(tmp);
    return true;
}

char *rename_settings(const char *oldname, const char *newname)
{
    char *oldpath, *newpath, *errmsg = NULL;
    bool is_folder;

    if (!newname || !*newname)
        return dupstr("A session cannot be given an empty name");

    oldpath = session_name_to_path(oldname, &errmsg);
    if (!oldpath)
        return errmsg ? errmsg : dupstr("Invalid session name");

    newpath = session_name_to_path(newname, &errmsg);
    if (!newpath) {
        sfree(oldpath);
        return errmsg ? errmsg : dupstr("Invalid session name");
    }

    /*
     * A folder of sessions is stored as a directory, so renaming one
     * just means moving the directory, which takes all the sessions
     * inside it along at once.
     */
    is_folder = path_is_dir(oldpath);

    if (!is_folder && !path_exists(oldpath)) {
        errmsg = dupprintf("Unable to rename \"%s\":\n"
                           "there is no session or folder of that name",
                           oldname);
        goto out;
    }

    /*
     * If the two names are the same but for their case, then a rename
     * changing only the case is meant, and the destination appearing to
     * exist is not a collision: it is the very thing being renamed.
     */
    {
        bool case_only = (stricmp(oldpath, newpath) == 0);

        if (!case_only && path_is_dir(newpath)) {
            errmsg = dupprintf("Unable to rename \"%s\" to \"%s\":\n"
                               "a folder of that name already exists",
                               oldname, newname);
            goto out;
        }

        /* Refuse to overwrite another session. */
        if (!case_only && path_exists(newpath)) {
            errmsg = dupprintf("Unable to rename \"%s\" to \"%s\":\n"
                               "a session of that name already exists",
                               oldname, newname);
            goto out;
        }
    }

    if (!create_parent_dirs(newpath)) {
        errmsg = dupprintf("Unable to create the folder for \"%s\":\n%s",
                           newname, win_strerror(GetLastError()));
        goto out;
    }

    if (!rename_session_file(oldpath, newpath)) {
        errmsg = dupprintf("Unable to rename \"%s\" to \"%s\":\n%s",
                           oldname, newname, win_strerror(GetLastError()));
        goto out;
    }

    /*
     * Tidy away the folder the session used to be in, if that has been
     * left empty. (For a folder rename this is the folder's own parent,
     * not the folder itself.)
     */
    prune_empty_dirs(oldpath);
    if (!is_folder)
        remove_session_from_jumplist(oldname);

  out:
    sfree(oldpath);
    sfree(newpath);
    return errmsg;
}

struct settings_e {
    char **names;                      /* names of all the sessions */
    int nnames;
    int i;
};

static void add_session_name(char ***names, int *nnames, size_t *size,
                             const char *name)
{
    sgrowarray(*names, *size, *nnames);
    (*names)[(*nnames)++] = dupstr(name);
}

/*
 * Find all the session files at or below a directory. `prefix' holds
 * the session-name prefix of that directory, with '/' separators.
 */
static void enum_session_files(const char *dir, strbuf *prefix,
                               char ***names, int *nnames, size_t *size)
{
    char *pattern = dupcat(dir, "\\*");
    WIN32_FIND_DATA fd;
    HANDLE h = FindFirstFile(pattern, &fd);

    sfree(pattern);

    if (h == INVALID_HANDLE_VALUE)
        return;

    do {
        size_t prefixlen = prefix->len;
        char *subdir;

        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, ".."))
            continue;

        if (prefixlen)
            put_byte(prefix, '/');
        unescape_name_component(fd.cFileName, strlen(fd.cFileName), prefix);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            subdir = dupcat(dir, "\\", fd.cFileName);
            enum_session_files(subdir, prefix, names, nnames, size);
            sfree(subdir);
        } else {
            add_session_name(names, nnames, size, prefix->s);
        }

        strbuf_shrink_to(prefix, prefixlen);
    } while (FindNextFile(h, &fd));

    FindClose(h);
}

settings_e *enum_settings_start(void)
{
    const char *root = sessions_root();
    settings_e *e;
    strbuf *prefix;
    size_t size = 0;

    if (!root)
        return NULL;

    e = snew(settings_e);
    e->names = NULL;
    e->nnames = e->i = 0;

    prefix = strbuf_new();
    enum_session_files(root, prefix, &e->names, &e->nnames, &size);
    strbuf_free(prefix);

    return e;
}

bool enum_settings_next(settings_e *e, strbuf *sb)
{
    const char *name;

    if (!e || e->i >= e->nnames)
        return false;

    name = e->names[e->i++];
    put_data(sb, name, strlen(name));
    return true;
}

void enum_settings_finish(settings_e *e)
{
    int i;

    if (!e)
        return;

    for (i = 0; i < e->nnames; i++)
        sfree(e->names[i]);
    sfree(e->names);
    sfree(e);
}

/* ======================================================================
 * How the user has arranged the saved sessions, and a few other bits
 * of persistent state that describe the session list as a whole:
 *
 *  - the order they have dragged the sessions into,
 *  - which folders they have open,
 *  - whether the old Registry-based sessions have been migrated yet.
 *
 * None of these belongs to any individual session, so they are kept in
 * a single file of their own, in the same directory as the sessions
 * folder but not inside it: anything inside that folder would be
 * enumerated as a session, and a folder full of sessions is likely to
 * be copied about without this being meaningful any more.
 *
 * The file is a sequence of records, each a four-byte tag followed by
 * a four-byte little-endian length and that many bytes of payload. The
 * two name lists store their entries back to back, each terminated by
 * a NUL; the migration flag has no payload. Keeping them in one file
 * means the whole session-list state is written and copied as a unit,
 * and adding a new kind of state later is just another tag.
 * ====================================================================== */

#define SESSIONS_STATE_ORDER    "ORD "
#define SESSIONS_STATE_EXPANDED "EXP "
#define SESSIONS_STATE_MIGRATED "MIGR"

/*
 * Before the state was kept in one file, these three were separate
 * files, and a build from that time may have left them behind. They
 * are read once and folded into the state file, after which they are
 * deleted.
 */
#define LEGACY_SESSIONS_ORDER    ".putty\\.sessions-order"
#define LEGACY_SESSIONS_EXPANDED ".putty\\.sessions-expanded"
#define LEGACY_SESSIONS_MARKER   ".putty\\.sessions-migrated"

/* Append a record (four-byte tag, length, payload) to `out'. */
static void put_state_record(strbuf *out, const char *tag,
                             const void *data, size_t len)
{
    unsigned char hdr[8];

    memcpy(hdr, tag, 4);
    hdr[4] = (unsigned char)(len & 0xFF);
    hdr[5] = (unsigned char)((len >> 8) & 0xFF);
    hdr[6] = (unsigned char)((len >> 16) & 0xFF);
    hdr[7] = (unsigned char)((len >> 24) & 0xFF);
    put_data(out, hdr, 8);
    if (len)
        put_data(out, data, len);
}

/* Read a whole file into a strbuf, or return NULL if there isn't one. */
static strbuf *read_whole_file(const char *path)
{
    strbuf *sb = NULL;
    HANDLE f = CreateFile(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

    if (f != INVALID_HANDLE_VALUE) {
        char buf[4096];
        DWORD got;

        sb = strbuf_new();
        while (ReadFile(f, buf, sizeof(buf), &got, NULL) && got > 0)
            put_data(sb, buf, got);
        CloseHandle(f);
    }

    return sb;
}

/* Replace a file with the given data, writing to a temporary file and
 * renaming it into place so an interrupted write leaves nothing
 * half-written behind. */
static bool write_whole_file(const char *path, const void *data, size_t len)
{
    char *tmp = dupcat(path, ".tmp");
    bool ok = false;
    HANDLE f = CreateFile(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);

    if (f != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;

        ok = WriteFile(f, data, len, &wrote, NULL) && wrote == len;
        CloseHandle(f);
        if (ok)
            ok = MoveFileEx(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
        if (!ok)
            DeleteFile(tmp);
    }
    sfree(tmp);

    return ok;
}

/*
 * Fold the legacy separate state files (order, expanded folders and
 * the migration marker) into the single state file. Runs at most once
 * per process; the legacy files are removed once their contents have
 * been carried over. If the state file already exists there is nothing
 * to do beyond cleaning up any legacy files left behind.
 */
static void migrate_legacy_state_if_needed(void)
{
    static bool tried = false;
    char *state_path, *order_path, *expanded_path, *marker_path;
    strbuf *out;
    bool any = false;

    if (tried)
        return;
    tried = true;

    state_path = appdata_subpath(SESSIONS_STATE);
    if (!state_path)
        return;

    order_path = appdata_subpath(LEGACY_SESSIONS_ORDER);
    expanded_path = appdata_subpath(LEGACY_SESSIONS_EXPANDED);
    marker_path = appdata_subpath(LEGACY_SESSIONS_MARKER);

    out = strbuf_new();

    if (!path_exists(state_path)) {
        if (order_path && path_exists(order_path)) {
            strbuf *data = read_whole_file(order_path);
            if (data) {
                if (data->len > 0)
                    put_state_record(out, SESSIONS_STATE_ORDER,
                                     data->s, data->len);
                strbuf_free(data);
            }
            any = true;
        }
        if (expanded_path && path_exists(expanded_path)) {
            strbuf *data = read_whole_file(expanded_path);
            if (data) {
                if (data->len > 0)
                    put_state_record(out, SESSIONS_STATE_EXPANDED,
                                     data->s, data->len);
                strbuf_free(data);
            }
            any = true;
        }
        if (marker_path && path_exists(marker_path)) {
            put_state_record(out, SESSIONS_STATE_MIGRATED, "1", 1);
            any = true;
        }
        if (any)
            write_whole_file(state_path, out->s, out->len);
    }

    if (order_path)
        DeleteFile(order_path);
    if (expanded_path)
        DeleteFile(expanded_path);
    if (marker_path)
        DeleteFile(marker_path);

    strbuf_free(out);
    sfree(order_path);
    sfree(expanded_path);
    sfree(marker_path);
    sfree(state_path);
}

/* Read one record of the state file, or NULL if it isn't there. */
static strbuf *read_state_record(const char *tag)
{
    char *path;
    strbuf *file = NULL, *payload = NULL;

    migrate_appdata_dir_if_needed();
    migrate_legacy_state_if_needed();
    path = appdata_subpath(SESSIONS_STATE);

    if (path)
        file = read_whole_file(path);

    if (file) {
        size_t i = 0;

        while (i + 8 <= file->len) {
            const unsigned char *p = (const unsigned char *)file->s + i;
            size_t len = ((size_t)p[4]) | ((size_t)p[5] << 8) |
                ((size_t)p[6] << 16) | ((size_t)p[7] << 24);

            if (i + 8 + len > file->len)
                break;                 /* truncated record: give up */

            if (!memcmp(p, tag, 4)) {
                payload = strbuf_new();
                put_data(payload, p + 8, len);
                break;
            }

            i += 8 + len;
        }

        strbuf_free(file);
    }

    if (payload && payload->len == 0) {
        strbuf_free(payload);
        payload = NULL;                /* nothing useful in it */
    }

    sfree(path);
    return payload;
}

/*
 * Add or replace one record of the state file, leaving the others as
 * they are. Passing a NULL or empty `data' removes the record.
 */
static void write_state_record(const char *tag, strbuf *data)
{
    char *path;
    strbuf *file = NULL, *out;
    size_t i = 0;

    migrate_appdata_dir_if_needed();
    migrate_legacy_state_if_needed();
    path = appdata_subpath(SESSIONS_STATE);
    if (!path)
        return;

    /* Read the existing file, if any, so the other records survive. */
    file = read_whole_file(path);

    out = strbuf_new();

    /*
     * Copy across every record whose tag isn't the one we're writing,
     * then append the new value (if any) at the end.
     */
    if (file) {
        while (i + 8 <= file->len) {
            const unsigned char *p = (const unsigned char *)file->s + i;
            size_t len = ((size_t)p[4]) | ((size_t)p[5] << 8) |
                ((size_t)p[6] << 16) | ((size_t)p[7] << 24);
            size_t reclen;

            if (i + 8 + len > file->len)
                break;

            reclen = 8 + len;
            if (memcmp(p, tag, 4) != 0)
                put_data(out, p, reclen);

            i += reclen;
        }
    }

    if (data && data->len > 0) {
        put_state_record(out, tag, data->s, data->len);
    }

    write_whole_file(path, out->s, out->len);

    strbuf_free(out);
    if (file)
        strbuf_free(file);
    sfree(path);
}

strbuf *read_sessions_order(void)
{
    return read_state_record(SESSIONS_STATE_ORDER);
}

void write_sessions_order(strbuf *data)
{
    write_state_record(SESSIONS_STATE_ORDER, data);
}

strbuf *read_expanded_folders(void)
{
    return read_state_record(SESSIONS_STATE_EXPANDED);
}

void write_expanded_folders(strbuf *data)
{
    write_state_record(SESSIONS_STATE_EXPANDED, data);
}

/* ======================================================================
 * Application-wide preferences.
 *
 * These are settings of the program rather than of any session, so
 * they get a file of their own in the same directory as the session
 * arrangement files. The format is the same `keyword=value' text used
 * elsewhere, one setting per line; anything unrecognised is ignored,
 * so an older build simply keeps its defaults for settings a newer one
 * has added.
 * ====================================================================== */

#define GUI_PREFS_FILE    ".putty\\.preferences"
#define QUICK_INPUTS      ".putty\\.quick-input"
#define PREF_QUICK_INPUT_PREFIX "QuickInput="

/*
 * The version of the preferences file that the values in memory were
 * read from (or written to). Comparing it with the file's current
 * write time is how a change made in another window - or in another
 * copy of PuTTY altogether - is noticed without re-reading the file on
 * every keystroke.
 */
static FILETIME gui_prefs_stamp;
static bool gui_prefs_stamp_valid = false;

/* Fetch the preferences file's last write time, if it exists. */
static bool gui_prefs_file_stamp(FILETIME *stamp)
{
    char *path = appdata_subpath(GUI_PREFS_FILE);
    WIN32_FILE_ATTRIBUTE_DATA fad;
    bool ok = false;

    if (path) {
        ok = GetFileAttributesEx(path, GetFileExInfoStandard, &fad) != 0;
        if (ok)
            *stamp = fad.ftLastWriteTime;
        sfree(path);
    }
    return ok;
}

/* Read the raw preferences file, or return NULL if there isn't one. */
static strbuf *read_prefs_raw(void)
{
    char *path = appdata_subpath(GUI_PREFS_FILE);
    strbuf *sb = path ? read_whole_file(path) : NULL;

    sfree(path);
    return sb;
}

/* Convert an old quick-input file's contents to the encoded QuickInput
 * value. It accepts either the newer single-line form or the original
 * NUL-terminated name/text pairs. */
static strbuf *legacy_quick_input_value(strbuf *legacy)
{
    const char *prefix = PREF_QUICK_INPUT_PREFIX;
    size_t plen = strlen(prefix);
    strbuf *out = strbuf_new();

    if (legacy->len >= plen && !memcmp(legacy->s, prefix, plen)) {
        const char *p = legacy->s + plen;
        const char *end = legacy->s + legacy->len;

        while (p < end && *p != '\r' && *p != '\n')
            put_byte(out, *p++);
        return out;
    }

    {
        const char *p = legacy->s, *end = legacy->s + legacy->len;
        char **names = NULL, **texts = NULL;
        int count = 0;
        char *encoded;

        while (p < end) {
            const char *z0 = memchr(p, '\0', (size_t)(end - p));
            const char *z1;

            if (!z0)
                break;
            z1 = memchr(z0 + 1, '\0', (size_t)(end - (z0 + 1)));
            if (!z1)
                break;

            names = sresize(names, count + 1, char *);
            texts = sresize(texts, count + 1, char *);
            names[count] = dupstr(p);
            texts[count] = dupstr(z0 + 1);
            count++;
            p = z1 + 1;
        }

        encoded = quick_input_list_encode(names, texts, count);
        put_data(out, encoded, strlen(encoded));
        sfree(encoded);
        for (int i = 0; i < count; i++) {
            sfree(names[i]);
            sfree(texts[i]);
        }
        sfree(names);
        sfree(texts);
    }
    return out;
}

/* Make sure the directory that holds ~/.putty/.preferences exists. */
static void ensure_prefs_dir(void)
{
    char *dir = appdata_subpath(PUTTY_DIR_SUBDIR);

    migrate_appdata_dir_if_needed();
    if (dir) {
        create_dir_tree(dir);
        sfree(dir);
    }
}

/* Set all application-wide preference defaults in `conf'. */
static void gui_prefs_defaults(Conf *conf)
{
    /* Everything is on unless the file says otherwise. */
    conf_set_bool(conf, CONF_pref_ctrl_digit_switch, true);
    conf_set_bool(conf, CONF_pref_ctrl_shift_w_close, true);
    conf_set_bool(conf, CONF_pref_batch_input_show, false);
    conf_set_bool(conf, CONF_pref_batch_input_send_ctrl_enter, true);
    conf_set_bool(conf, CONF_pref_quick_input_show, false);
    conf_set_bool(conf, CONF_pref_file_transfer_show, false);
    conf_set_bool(conf, CONF_pref_tunnel_show, false);
    conf_set_bool(conf, CONF_pref_open_main_window, false);
    conf_set_bool(conf, CONF_pref_warn_on_close, true);
    conf_set_bool(conf, CONF_pref_alt_f4, true);
    conf_set_bool(conf, CONF_pref_alt_space, false);
    conf_set_bool(conf, CONF_pref_alt_only, false);
    conf_set_bool(conf, CONF_pref_always_on_top, false);
    conf_set_bool(conf, CONF_pref_fullscreen_on_alt_enter, false);
    conf_set_int(conf, CONF_pref_close_on_exit, AUTO);
    conf_set_str(conf, CONF_pref_quick_input, "");
}

/* Set one preference from a `name=value' line. */
static void gui_prefs_set_line(Conf *conf, const char *line, size_t len)
{
    const char *eq = memchr(line, '=', len);
    size_t namelen;
    bool value;

    if (!eq)
        return;

    namelen = (size_t)(eq - line);
    value = ((size_t)(eq + 1 - line) < len && eq[1] == '1');

    if (namelen == strlen("close_on_exit") &&
        !memcmp(line, "close_on_exit", namelen)) {
        /* Stored as a digit: 0 = never, 1 = always, 2 = only on clean exit. */
        char c = ((size_t)(eq + 1 - line) < len ? eq[1] : '2');
        conf_set_int(conf, CONF_pref_close_on_exit,
                     c == '0' ? FORCE_OFF : c == '1' ? FORCE_ON : AUTO);
        return;
    }
    if (namelen == strlen("QuickInput") &&
        !memcmp(line, "QuickInput", namelen)) {
        size_t vlen = len - (namelen + 1);
        char *v = snewn(vlen + 1, char);

        memcpy(v, eq + 1, vlen);
        v[vlen] = '\0';
        conf_set_str(conf, CONF_pref_quick_input, v);
        sfree(v);
    } else if (namelen == strlen("ctrl_digit_switch") &&
               !memcmp(line, "ctrl_digit_switch", namelen))
        conf_set_bool(conf, CONF_pref_ctrl_digit_switch, value);
    else if (namelen == strlen("ctrl_shift_w_close") &&
             !memcmp(line, "ctrl_shift_w_close", namelen))
        conf_set_bool(conf, CONF_pref_ctrl_shift_w_close, value);
    else if (namelen == strlen("batch_input_show") &&
             !memcmp(line, "batch_input_show", namelen))
        conf_set_bool(conf, CONF_pref_batch_input_show, value);
    else if (namelen == strlen("batch_input_send_ctrl_enter") &&
             !memcmp(line, "batch_input_send_ctrl_enter", namelen))
        conf_set_bool(conf, CONF_pref_batch_input_send_ctrl_enter, value);
    else if (namelen == strlen("quick_input_show") &&
             !memcmp(line, "quick_input_show", namelen))
        conf_set_bool(conf, CONF_pref_quick_input_show, value);
    else if (namelen == strlen("file_transfer_show") &&
             !memcmp(line, "file_transfer_show", namelen))
        conf_set_bool(conf, CONF_pref_file_transfer_show, value);
    else if (namelen == strlen("tunnel_show") &&
             !memcmp(line, "tunnel_show", namelen))
        conf_set_bool(conf, CONF_pref_tunnel_show, value);
    else if (namelen == strlen("open_main_window") &&
             !memcmp(line, "open_main_window", namelen))
        conf_set_bool(conf, CONF_pref_open_main_window, value);
    else if (namelen == strlen("warn_on_close") &&
             !memcmp(line, "warn_on_close", namelen))
        conf_set_bool(conf, CONF_pref_warn_on_close, value);
    else if (namelen == strlen("alt_f4") &&
             !memcmp(line, "alt_f4", namelen))
        conf_set_bool(conf, CONF_pref_alt_f4, value);
    else if (namelen == strlen("alt_space") &&
             !memcmp(line, "alt_space", namelen))
        conf_set_bool(conf, CONF_pref_alt_space, value);
    else if (namelen == strlen("alt_only") &&
             !memcmp(line, "alt_only", namelen))
        conf_set_bool(conf, CONF_pref_alt_only, value);
    else if (namelen == strlen("always_on_top") &&
             !memcmp(line, "always_on_top", namelen))
        conf_set_bool(conf, CONF_pref_always_on_top, value);
    else if (namelen == strlen("fullscreen_on_alt_enter") &&
             !memcmp(line, "fullscreen_on_alt_enter", namelen))
        conf_set_bool(conf, CONF_pref_fullscreen_on_alt_enter, value);
}

void gui_prefs_load(Conf *conf)
{
    strbuf *sb;
    const char *p, *end;
    bool saw_quick_input = false;

    gui_prefs_defaults(conf);

    sb = read_prefs_raw();
    if (sb) {
        p = sb->s;
        end = sb->s + sb->len;
        while (p < end) {
            const char *nl = memchr(p, '\n', (size_t)(end - p));
            const char *linestart = p;
            size_t len;

            if (nl) {
                len = (size_t)(nl - linestart);
                p = nl + 1;
            } else {
                len = (size_t)(end - linestart);
                p = end;
            }

            /* Tolerate CRLF line endings. */
            if (len > 0 && linestart[len - 1] == '\r')
                len--;
            if (len > 0) {
                const char *prefix = PREF_QUICK_INPUT_PREFIX;
                size_t plen = strlen(prefix);

                if (len >= plen && !memcmp(linestart, prefix, plen))
                    saw_quick_input = true;
                gui_prefs_set_line(conf, linestart, len);
            }
        }
        strbuf_free(sb);
    }

    if (!saw_quick_input) {
        /* No QuickInput line yet: pick up an old separate file and fold
         * it into .preferences. */
        char *path = appdata_subpath(QUICK_INPUTS);
        strbuf *legacy = path ? read_whole_file(path) : NULL;

        sfree(path);
        if (legacy) {
            strbuf *value = legacy_quick_input_value(legacy);

            strbuf_free(legacy);
            conf_set_str(conf, CONF_pref_quick_input, value->s);
            strbuf_free(value);
            gui_prefs_save(conf);
            return;
        }
    }

    gui_prefs_stamp_valid = gui_prefs_file_stamp(&gui_prefs_stamp);
}

/*
 * True if every application-wide preference, including the shared quick
 * input items, is the same in both Conf objects.
 */
bool gui_prefs_conf_equal(Conf *a, Conf *b)
{
    static const int bool_keys[] = {
        CONF_pref_ctrl_digit_switch,
        CONF_pref_ctrl_shift_w_close,
        CONF_pref_batch_input_show,
        CONF_pref_batch_input_send_ctrl_enter,
        CONF_pref_quick_input_show,
        CONF_pref_file_transfer_show,
        CONF_pref_tunnel_show,
        CONF_pref_open_main_window,
        CONF_pref_warn_on_close,
        CONF_pref_alt_f4,
        CONF_pref_alt_space,
        CONF_pref_alt_only,
        CONF_pref_always_on_top,
        CONF_pref_fullscreen_on_alt_enter,
    };

    for (size_t i = 0; i < lenof(bool_keys); i++)
        if (conf_get_bool(a, bool_keys[i]) != conf_get_bool(b, bool_keys[i]))
            return false;
    if (conf_get_int(a, CONF_pref_close_on_exit) !=
        conf_get_int(b, CONF_pref_close_on_exit))
        return false;
    if (strcmp(conf_get_str(a, CONF_pref_quick_input),
               conf_get_str(b, CONF_pref_quick_input)))
        return false;
    return true;
}

/*
 * Re-read the preferences if the file has been changed since it was
 * last read or written, and report whether anything was reloaded.
 * This is what makes a change made in one window (or one copy of the
 * program) take effect in the others without waiting for a restart.
 */
bool gui_prefs_reload_if_changed(Conf *conf)
{
    FILETIME stamp;

    if (!gui_prefs_file_stamp(&stamp))
        return false;
    if (gui_prefs_stamp_valid &&
        stamp.dwLowDateTime == gui_prefs_stamp.dwLowDateTime &&
        stamp.dwHighDateTime == gui_prefs_stamp.dwHighDateTime)
        return false;

    gui_prefs_load(conf);
    return true;
}

bool gui_prefs_save(Conf *conf)
{
    strbuf *sb;
    strbuf *old;
    char *path, *oldpath;
    bool wrote = false;

    /*
     * The file lives in the same directory as the saved sessions, which
     * may not exist yet if the user has never saved one. Do the
     * migration first, so that creating the directory here can't stop
     * the old %APPDATA%\PuTTY tree from being moved across.
     */
    ensure_prefs_dir();

    sb = strbuf_new();
    put_fmt(sb, "ctrl_digit_switch=%d\r\n",
            conf_get_bool(conf, CONF_pref_ctrl_digit_switch) ? 1 : 0);
    put_fmt(sb, "ctrl_shift_w_close=%d\r\n",
            conf_get_bool(conf, CONF_pref_ctrl_shift_w_close) ? 1 : 0);
    put_fmt(sb, "batch_input_show=%d\r\n",
            conf_get_bool(conf, CONF_pref_batch_input_show) ? 1 : 0);
    put_fmt(sb, "batch_input_send_ctrl_enter=%d\r\n",
            conf_get_bool(conf, CONF_pref_batch_input_send_ctrl_enter) ? 1 : 0);
    put_fmt(sb, "quick_input_show=%d\r\n",
            conf_get_bool(conf, CONF_pref_quick_input_show) ? 1 : 0);
    put_fmt(sb, "file_transfer_show=%d\r\n",
            conf_get_bool(conf, CONF_pref_file_transfer_show) ? 1 : 0);
    put_fmt(sb, "tunnel_show=%d\r\n",
            conf_get_bool(conf, CONF_pref_tunnel_show) ? 1 : 0);
    put_fmt(sb, "open_main_window=%d\r\n",
            conf_get_bool(conf, CONF_pref_open_main_window) ? 1 : 0);
    put_fmt(sb, "warn_on_close=%d\r\n",
            conf_get_bool(conf, CONF_pref_warn_on_close) ? 1 : 0);
    put_fmt(sb, "alt_f4=%d\r\n",
            conf_get_bool(conf, CONF_pref_alt_f4) ? 1 : 0);
    put_fmt(sb, "alt_space=%d\r\n",
            conf_get_bool(conf, CONF_pref_alt_space) ? 1 : 0);
    put_fmt(sb, "alt_only=%d\r\n",
            conf_get_bool(conf, CONF_pref_alt_only) ? 1 : 0);
    put_fmt(sb, "always_on_top=%d\r\n",
            conf_get_bool(conf, CONF_pref_always_on_top) ? 1 : 0);
    put_fmt(sb, "fullscreen_on_alt_enter=%d\r\n",
            conf_get_bool(conf, CONF_pref_fullscreen_on_alt_enter) ? 1 : 0);
    {
        int close_on_exit = conf_get_int(conf, CONF_pref_close_on_exit);
        put_fmt(sb, "close_on_exit=%d\r\n",
                close_on_exit == FORCE_OFF ? 0 :
                close_on_exit == FORCE_ON ? 1 : 2);
    }
    put_fmt(sb, "%s%s\r\n", PREF_QUICK_INPUT_PREFIX,
            conf_get_str(conf, CONF_pref_quick_input));

    /* Avoid touching the file (and alarming other windows) when nothing
     * has actually changed. */
    old = read_prefs_raw();
    if (old) {
        bool same = old->len == sb->len && !memcmp(old->s, sb->s, sb->len);
        strbuf_free(old);
        if (same) {
            strbuf_free(sb);
            gui_prefs_stamp_valid = gui_prefs_file_stamp(&gui_prefs_stamp);
            return false;
        }
    }

    path = appdata_subpath(GUI_PREFS_FILE);
    if (path) {
        wrote = write_whole_file(path, sb->s, sb->len);
        sfree(path);
    }
    strbuf_free(sb);

    if (wrote) {
        /* The separate legacy quick-input file has been folded in. */
        oldpath = appdata_subpath(QUICK_INPUTS);
        if (oldpath) {
            DeleteFile(oldpath);
            sfree(oldpath);
        }
    }

    gui_prefs_stamp_valid = gui_prefs_file_stamp(&gui_prefs_stamp);
    return wrote;
}

/*
 * Encoding for the quick input items kept in CONF_quick_input.
 *
 * The items are a run of records separated by ',', each record being the
 * percent-encoded name, then ':', then the percent-encoded text the item
 * sends. Percent-encoding every byte that is not a plain alphanumeric (or
 * '.', '_', '-') means a record can hold any byte at all, separators
 * included, and still be read back exactly.
 * ====================================================================== */

static bool sq_encode_safe(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

static void sq_encode_field(strbuf *sb, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";

    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;

        if (sq_encode_safe(c)) {
            put_byte(sb, c);
        } else {
            put_byte(sb, '%');
            put_byte(sb, hex[c >> 4]);
            put_byte(sb, hex[c & 0xF]);
        }
    }
}

static int sq_hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Decode one percent-encoded field from `p' up to (not including) `end'. */
static char *sq_decode_field(const char *p, const char *end)
{
    strbuf *sb = strbuf_new();

    while (p < end) {
        if (*p == '%' && p + 2 < end) {
            int hi = sq_hexval(p[1]), lo = sq_hexval(p[2]);

            if (hi >= 0 && lo >= 0) {
                put_byte(sb, (char)((hi << 4) | lo));
                p += 3;
                continue;
            }
        }
        put_byte(sb, *p++);
    }

    return strbuf_to_str(sb);
}

/*
 * Build the encoded value for CONF_quick_input from a list of items. The
 * caller frees the result.
 */
char *quick_input_list_encode(char **names, char **texts, int count)
{
    strbuf *sb = strbuf_new();

    for (int i = 0; i < count; i++) {
        if (i)
            put_byte(sb, ',');
        sq_encode_field(sb, names[i]);
        put_byte(sb, ':');
        sq_encode_field(sb, texts[i]);
    }

    return strbuf_to_str(sb);
}

/*
 * Parse a CONF_quick_input value into a fresh list of items (the caller
 * frees the strings and the arrays with sfree). Malformed records are
 * skipped.
 */
void quick_input_list_decode(const char *value,
                             char ***names, char ***texts, int *count)
{
    const char *p = value ? value : "";

    *names = NULL;
    *texts = NULL;
    *count = 0;

    while (*p) {
        const char *comma = strchr(p, ',');
        const char *rec_end = comma ? comma : p + strlen(p);
        const char *colon = memchr(p, ':', (size_t)(rec_end - p));

        if (colon) {
            char *name = sq_decode_field(p, colon);
            char *text = sq_decode_field(colon + 1, rec_end);

            *names = sresize(*names, *count + 1, char *);
            *texts = sresize(*texts, *count + 1, char *);
            (*names)[*count] = name;
            (*texts)[*count] = text;
            (*count)++;
        }

        if (!comma)
            break;
        p = comma + 1;
    }
}

/*
 * Encoding for the file-transfer window's path bookmarks kept in
 * CONF_sftp_bookmarks_l and CONF_sftp_bookmarks_r.
 *
 * Like the quick input items, the value is a run of records separated by
 * ',', each record being a percent-encoded directory.
 */
char *sftp_bookmarks_encode(char **paths, int npaths)
{
    strbuf *sb = strbuf_new();

    for (int i = 0; i < npaths; i++) {
        if (i)
            put_byte(sb, ',');
        sq_encode_field(sb, paths[i]);
    }

    return strbuf_to_str(sb);
}

/*
 * Parse a CONF_sftp_bookmarks_l/r value into a bookmark list (the
 * caller frees the strings and array with sfree). Malformed records are
 * skipped. The output array may be NULL with a count of 0 when there
 * are no bookmarks.
 */
void sftp_bookmarks_decode(const char *value, char ***paths, int *npaths)
{
    const char *p = value ? value : "";

    *paths = NULL;
    *npaths = 0;

    while (*p) {
        const char *comma = strchr(p, ',');
        const char *rec_end = comma ? comma : p + strlen(p);
        char *path;

        if (rec_end > p) {
            path = sq_decode_field(p, rec_end);
            *paths = sresize(*paths, *npaths + 1, char *);
            (*paths)[(*npaths)++] = path;
        }

        if (!comma)
            break;
        p = comma + 1;
    }
}

/*
 * Copy a session out of the Registry and into a file, and then record
 * that we've done that, so we never do it again unless the marker file
 * is deliberately deleted.
 */
static void migrate_registry_session(HKEY parent, const char *subname,
                                     const char *sessionname)
{
    HKEY key = open_regkey_ro(parent, subname);
    char *errmsg = NULL;
    settings_w *handle;
    int i;

    if (!key)
        return;

    handle = open_settings_w(sessionname, &errmsg);
    sfree(errmsg);

    if (!handle) {
        close_regkey(key);
        return;
    }

    for (i = 0; ; i++) {
        strbuf *vname = strbuf_new(), *vdata = strbuf_new();
        DWORD type;

        if (!enum_regvalue(key, i, vname, &type, vdata)) {
            strbuf_free(vname);
            strbuf_free(vdata);
            break;
        }

        if (type == REG_SZ) {
            write_setting_s(handle, vname->s, vdata->s);
        } else if (type == REG_DWORD && vdata->len >= 4) {
            DWORD value;
            memcpy(&value, vdata->s, 4);
            write_setting_i(handle, vname->s, (int)value);
        }

        strbuf_free(vname);
        strbuf_free(vdata);
    }

    close_settings_w(handle);
    close_regkey(key);
}

static void migrate_registry_sessions_if_needed(void)
{
    HKEY key;
    int i;

    if (read_state_record(SESSIONS_STATE_MIGRATED)) {
        /*
         * The migration has already been done; the flag record being
         * present is how we know.
         */
        return;
    }

    /*
     * Nothing is deleted from the Registry, so the old Registry-based
     * sessions survive as a backup.
     */
    key = open_regkey_ro(HKEY_CURRENT_USER, reg_sessions_key);
    if (key) {
        for (i = 0; ; i++) {
            char *subname = enum_regkey(key, i);
            strbuf *name;

            if (!subname)
                break;

            name = strbuf_new();
            unescape_registry_key(subname, name);
            migrate_registry_session(key, subname, name->s);
            strbuf_free(name);
            sfree(subname);
        }
        close_regkey(key);
    }

    {
        strbuf *flag = strbuf_new();
        put_byte(flag, '1');
        write_state_record(SESSIONS_STATE_MIGRATED, flag);
        strbuf_free(flag);
    }
}

/* Delete a directory and everything in it. */
static void remove_dir_recursive(const char *dir)
{
    char *pattern = dupcat(dir, "\\*");
    WIN32_FIND_DATA fd;
    HANDLE h = FindFirstFile(pattern, &fd);

    sfree(pattern);

    if (h != INVALID_HANDLE_VALUE) {
        do {
            char *sub;
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, ".."))
                continue;
            sub = dupcat(dir, "\\", fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                remove_dir_recursive(sub);
            else
                DeleteFile(sub);
            sfree(sub);
        } while (FindNextFile(h, &fd));
        FindClose(h);
    }

    RemoveDirectory(dir);
}

static void hostkey_regname(strbuf *sb, const char *hostname,
                            int port, const char *keytype)
{
    put_fmt(sb, "%s@%d:", keytype, port);
    escape_registry_key(hostname, sb);
}

int check_stored_host_key(const char *hostname, int port,
                          const char *keytype, const char *key)
{
    /*
     * Read a saved key in from the registry and see what it says.
     */
    strbuf *regname = strbuf_new();
    hostkey_regname(regname, hostname, port, keytype);

    HKEY rkey = open_regkey_ro(HKEY_CURRENT_USER,
                               PUTTY_REG_POS "\\SshHostKeys");
    if (!rkey) {
        strbuf_free(regname);
        return 1;                      /* key does not exist in registry */
    }

    char *otherstr = get_reg_sz(rkey, regname->s);
    if (!otherstr && !strcmp(keytype, "rsa")) {
        /*
         * Key didn't exist. If the key type is RSA, we'll try
         * another trick, which is to look up the _old_ key format
         * under just the hostname and translate that.
         */
        char *justhost = regname->s + 1 + strcspn(regname->s, ":");
        char *oldstyle = get_reg_sz(rkey, justhost);

        if (oldstyle) {
            /*
             * The old format is two old-style bignums separated by
             * a slash. An old-style bignum is made of groups of
             * four hex digits: digits are ordered in sensible
             * (most to least significant) order within each group,
             * but groups are ordered in silly (least to most)
             * order within the bignum. The new format is two
             * ordinary C-format hex numbers (0xABCDEFG...XYZ, with
             * A nonzero except in the special case 0x0, which
             * doesn't appear anyway in RSA keys) separated by a
             * comma. All hex digits are lowercase in both formats.
             */
            strbuf *new = strbuf_new();
            const char *q = oldstyle;
            int i, j;

            for (i = 0; i < 2; i++) {
                int ndigits, nwords;
                put_datapl(new, PTRLEN_LITERAL("0x"));
                ndigits = strcspn(q, "/");      /* find / or end of string */
                nwords = ndigits / 4;
                /* now trim ndigits to remove leading zeros */
                while (q[(ndigits - 1) ^ 3] == '0' && ndigits > 1)
                    ndigits--;
                /* now move digits over to new string */
                for (j = ndigits; j-- > 0 ;)
                    put_byte(new, q[j ^ 3]);
                q += nwords * 4;
                if (*q) {
                    q++;                 /* eat the slash */
                    put_byte(new, ',');  /* add a comma */
                }
            }

            /*
             * Now _if_ this key matches, we'll enter it in the new
             * format. If not, we'll assume something odd went
             * wrong, and hyper-cautiously do nothing.
             */
            if (!strcmp(new->s, key)) {
                put_reg_sz(rkey, regname->s, new->s);
                otherstr = strbuf_to_str(new);
            } else {
                strbuf_free(new);
            }
        }

        sfree(oldstyle);
    }

    close_regkey(rkey);

    int compare = otherstr ? strcmp(otherstr, key) : -1;

    sfree(otherstr);
    strbuf_free(regname);

    if (!otherstr)
        return 1;                      /* key does not exist in registry */
    else if (compare)
        return 2;                      /* key is different in registry */
    else
        return 0;                      /* key matched OK in registry */
}

bool have_ssh_host_key(const char *hostname, int port,
                       const char *keytype)
{
    /*
     * If we have a host key, check_stored_host_key will return 0 or 2.
     * If we don't have one, it'll return 1.
     */
    return check_stored_host_key(hostname, port, keytype, "") != 1;
}

void store_host_key(Seat *seat, const char *hostname, int port,
                    const char *keytype, const char *key)
{
    strbuf *regname = strbuf_new();
    hostkey_regname(regname, hostname, port, keytype);

    HKEY rkey = create_regkey(HKEY_CURRENT_USER,
                              PUTTY_REG_POS "\\SshHostKeys");
    if (rkey) {
        put_reg_sz(rkey, regname->s, key);
        close_regkey(rkey);
    } /* else key does not exist in registry */

    strbuf_free(regname);
}

struct host_ca_enum {
    HKEY key;
    int i;
};

host_ca_enum *enum_host_ca_start(void)
{
    host_ca_enum *e;
    HKEY key;

    if (!(key = open_regkey_ro(HKEY_CURRENT_USER, host_ca_key)))
        return NULL;

    e = snew(host_ca_enum);
    e->key = key;
    e->i = 0;

    return e;
}

bool enum_host_ca_next(host_ca_enum *e, strbuf *sb)
{
    char *regbuf = enum_regkey(e->key, e->i);
    if (!regbuf)
        return false;

    unescape_registry_key(regbuf, sb);
    sfree(regbuf);
    e->i++;
    return true;
}

void enum_host_ca_finish(host_ca_enum *e)
{
    close_regkey(e->key);
    sfree(e);
}

host_ca *host_ca_load(const char *name)
{
    strbuf *sb;
    const char *s;

    sb = strbuf_new();
    escape_registry_key(name, sb);
    HKEY rkey = open_regkey_ro(HKEY_CURRENT_USER, host_ca_key, sb->s);
    strbuf_free(sb);

    if (!rkey)
        return NULL;

    host_ca *hca = host_ca_new();
    hca->name = dupstr(name);

    DWORD val;

    if ((s = get_reg_sz(rkey, "PublicKey")) != NULL)
        hca->ca_public_key = base64_decode_sb(ptrlen_from_asciz(s));

    if ((s = get_reg_sz(rkey, "Validity")) != NULL) {
        hca->validity_expression = strbuf_to_str(
            percent_decode_sb(ptrlen_from_asciz(s)));
    } else if ((sb = get_reg_multi_sz(rkey, "MatchHosts")) != NULL) {
        BinarySource src[1];
        BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(sb));
        CertExprBuilder *eb = cert_expr_builder_new();

        const char *wc;
        while (wc = get_asciz(src), !get_err(src))
            cert_expr_builder_add(eb, wc);

        hca->validity_expression = cert_expr_expression(eb);
        cert_expr_builder_free(eb);
    }

    if (get_reg_dword(rkey, "PermitRSASHA1", &val))
        hca->opts.permit_rsa_sha1 = val;
    if (get_reg_dword(rkey, "PermitRSASHA256", &val))
        hca->opts.permit_rsa_sha256 = val;
    if (get_reg_dword(rkey, "PermitRSASHA512", &val))
        hca->opts.permit_rsa_sha512 = val;

    close_regkey(rkey);
    return hca;
}

char *host_ca_save(host_ca *hca)
{
    if (!*hca->name)
        return dupstr("CA record must have a name");

    strbuf *sb = strbuf_new();
    escape_registry_key(hca->name, sb);
    HKEY rkey = create_regkey(HKEY_CURRENT_USER, host_ca_key, sb->s);
    if (!rkey) {
        char *err = dupprintf("Unable to create registry key\n"
                              "HKEY_CURRENT_USER\\%s\\%s", host_ca_key, sb->s);
        strbuf_free(sb);
        return err;
    }
    strbuf_free(sb);

    strbuf *base64_pubkey = base64_encode_sb(
        ptrlen_from_strbuf(hca->ca_public_key), 0);
    put_reg_sz(rkey, "PublicKey", base64_pubkey->s);
    strbuf_free(base64_pubkey);

    strbuf *validity = percent_encode_sb(
        ptrlen_from_asciz(hca->validity_expression), NULL);
    put_reg_sz(rkey, "Validity", validity->s);
    strbuf_free(validity);

    put_reg_dword(rkey, "PermitRSASHA1", hca->opts.permit_rsa_sha1);
    put_reg_dword(rkey, "PermitRSASHA256", hca->opts.permit_rsa_sha256);
    put_reg_dword(rkey, "PermitRSASHA512", hca->opts.permit_rsa_sha512);

    close_regkey(rkey);
    return NULL;
}

char *host_ca_delete(const char *name)
{
    HKEY rkey = open_regkey_rw(HKEY_CURRENT_USER, host_ca_key);
    if (!rkey)
        return NULL;

    strbuf *sb = strbuf_new();
    escape_registry_key(name, sb);
    del_regkey(rkey, sb->s);
    strbuf_free(sb);

    return NULL;
}

/*
 * Open (or delete) the random seed file.
 */
enum { DEL, OPEN_R, OPEN_W };
static bool try_random_seed(char const *path, int action, HANDLE *ret)
{
    if (action == DEL) {
        if (!DeleteFile(path) && GetLastError() != ERROR_FILE_NOT_FOUND) {
            nonfatal("Unable to delete '%s': %s", path,
                     win_strerror(GetLastError()));
        }
        *ret = INVALID_HANDLE_VALUE;
        return false;                  /* so we'll do the next ones too */
    }

    *ret = CreateFile(path,
                      action == OPEN_W ? GENERIC_WRITE : GENERIC_READ,
                      action == OPEN_W ? 0 : (FILE_SHARE_READ |
                                              FILE_SHARE_WRITE),
                      NULL,
                      action == OPEN_W ? CREATE_ALWAYS : OPEN_EXISTING,
                      action == OPEN_W ? FILE_ATTRIBUTE_NORMAL : 0,
                      NULL);

    return (*ret != INVALID_HANDLE_VALUE);
}

static bool try_random_seed_and_free(char *path, int action, HANDLE *hout)
{
    bool retd = try_random_seed(path, action, hout);
    sfree(path);
    return retd;
}

static HANDLE access_random_seed(int action)
{
    HANDLE rethandle;

    /*
     * Iterate over a selection of possible random seed paths until
     * we find one that works.
     *
     * We do this iteration separately for reading and writing,
     * meaning that we will automatically migrate random seed files
     * if a better location becomes available (by reading from the
     * best location in which we actually find one, and then
     * writing to the best location in which we can _create_ one).
     */

    /*
     * First, try the location specified by the user in the
     * Registry, if any.
     */
    {
        HKEY rkey = open_regkey_ro(HKEY_CURRENT_USER, PUTTY_REG_POS);
        if (rkey) {
            char *regpath = get_reg_sz(rkey, "RandSeedFile");
            close_regkey(rkey);
            if (regpath) {
                bool success = try_random_seed(regpath, action, &rethandle);
                sfree(regpath);
                if (success)
                    return rethandle;
            }
        }
    }

    /*
     * Next, try the user's local Application Data directory,
     * followed by their non-local one. This is found using the
     * SHGetFolderPath function, which won't be present on all
     * versions of Windows.
     */
    if (!tried_shgetfolderpath) {
        /* This is likely only to bear fruit on systems with IE5+
         * installed, or WinMe/2K+. There is some faffing with
         * SHFOLDER.DLL we could do to try to find an equivalent
         * on older versions of Windows if we cared enough.
         * However, the invocation below requires IE5+ anyway,
         * so stuff that. */
        shell32_module = load_system32_dll("shell32.dll");
        GET_WINDOWS_FUNCTION(shell32_module, SHGetFolderPathA);
        tried_shgetfolderpath = true;
    }
    if (p_SHGetFolderPathA) {
        char profile[MAX_PATH + 1];
        if (SUCCEEDED(p_SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA,
                                         NULL, SHGFP_TYPE_CURRENT, profile)) &&
            try_random_seed_and_free(dupcat(profile, "\\PUTTY.RND"),
                                     action, &rethandle))
            return rethandle;

        if (SUCCEEDED(p_SHGetFolderPathA(NULL, CSIDL_APPDATA,
                                         NULL, SHGFP_TYPE_CURRENT, profile)) &&
            try_random_seed_and_free(dupcat(profile, "\\PUTTY.RND"),
                                     action, &rethandle))
            return rethandle;
    }

    /*
     * Failing that, try %HOMEDRIVE%%HOMEPATH% as a guess at the
     * user's home directory.
     */
    {
        char drv[MAX_PATH], path[MAX_PATH];

        DWORD drvlen = GetEnvironmentVariable("HOMEDRIVE", drv, sizeof(drv));
        DWORD pathlen = GetEnvironmentVariable("HOMEPATH", path, sizeof(path));

        /* We permit %HOMEDRIVE% to expand to an empty string, but if
         * %HOMEPATH% does that, we abort the attempt. Same if either
         * variable overflows its buffer. */
        if (drvlen == 0)
            drv[0] = '\0';

        if (drvlen < lenof(drv) && pathlen < lenof(path) && pathlen > 0 &&
            try_random_seed_and_free(
                dupcat(drv, path, "\\PUTTY.RND"), action, &rethandle))
            return rethandle;
    }

    /*
     * And finally, fall back to C:\WINDOWS.
     */
    {
        char windir[MAX_PATH];
        DWORD len = GetWindowsDirectory(windir, sizeof(windir));
        if (len < lenof(windir) &&
            try_random_seed_and_free(
                dupcat(windir, "\\PUTTY.RND"), action, &rethandle))
            return rethandle;
    }

    /*
     * If even that failed, give up.
     */
    return INVALID_HANDLE_VALUE;
}

void read_random_seed(noise_consumer_t consumer)
{
    HANDLE seedf = access_random_seed(OPEN_R);

    if (seedf != INVALID_HANDLE_VALUE) {
        while (1) {
            char buf[1024];
            DWORD len;

            if (ReadFile(seedf, buf, sizeof(buf), &len, NULL) && len)
                consumer(buf, len);
            else
                break;
        }
        CloseHandle(seedf);
    }
}

void write_random_seed(void *data, int len)
{
    HANDLE seedf = access_random_seed(OPEN_W);

    if (seedf != INVALID_HANDLE_VALUE) {
        DWORD lenwritten;

        WriteFile(seedf, data, len, &lenwritten, NULL);
        CloseHandle(seedf);
    }
}

/*
 * Internal function supporting the jump list registry code. All the
 * functions to add, remove and read the list have substantially
 * similar content, so this is a generalisation of all of them which
 * transforms the list in the registry by prepending 'add' (if
 * non-null), removing 'rem' from what's left (if non-null), and
 * returning the resulting concatenated list of strings in 'out' (if
 * non-null).
 */
static int transform_jumplist_registry(
    const char *add, const char *rem, char **out)
{
    HKEY rkey = create_regkey(HKEY_CURRENT_USER, reg_jumplist_key);
    if (!rkey)
        return JUMPLISTREG_ERROR_KEYOPENCREATE_FAILURE;

    /* Get current list of saved sessions in the registry. */
    strbuf *oldlist = get_reg_multi_sz(rkey, reg_jumplist_value);
    if (!oldlist) {
        /* Start again with the empty list. */
        oldlist = strbuf_new();
        put_data(oldlist, "\0\0", 2);
    }

    /*
     * Modify the list, if we're modifying.
     */
    bool write_failure = false;
    if (add || rem) {
        BinarySource src[1];
        BinarySource_BARE_INIT_PL(src, ptrlen_from_strbuf(oldlist));
        strbuf *newlist = strbuf_new();

        /* First add the new item to the beginning of the list. */
        if (add)
            put_asciz(newlist, add);

        /* Now add the existing list, taking care to leave out the removed
         * item, if it was already in the existing list. */
        while (true) {
            const char *olditem = get_asciz(src);
            if (get_err(src))
                break;

            if (!rem || strcmp(olditem, rem) != 0) {
                /* Check if this is a valid session, otherwise don't add. */
                settings_r *psettings_tmp = open_settings_r(olditem);
                if (psettings_tmp != NULL) {
                    close_settings_r(psettings_tmp);
                    put_asciz(newlist, olditem);
                }
            }
        }

        /* Save the new list to the registry. */
        write_failure = !put_reg_multi_sz(rkey, reg_jumplist_value, newlist);

        strbuf_free(oldlist);
        oldlist = newlist;
    }

    close_regkey(rkey);

    if (out && !write_failure)
        *out = strbuf_to_str(oldlist);
    else
        strbuf_free(oldlist);

    if (write_failure)
        return JUMPLISTREG_ERROR_VALUEWRITE_FAILURE;
    else
        return JUMPLISTREG_OK;
}

/* Adds a new entry to the jumplist entries in the registry. */
int add_to_jumplist_registry(const char *item)
{
    return transform_jumplist_registry(item, item, NULL);
}

/* Removes an item from the jumplist entries in the registry. */
int remove_from_jumplist_registry(const char *item)
{
    return transform_jumplist_registry(NULL, item, NULL);
}

/* Returns the jumplist entries from the registry. Caller must free
 * the returned pointer. */
char *get_jumplist_registry_entries (void)
{
    char *list_value;

    if (transform_jumplist_registry(NULL,NULL,&list_value) != JUMPLISTREG_OK) {
        list_value = snewn(2, char);
        *list_value = '\0';
        *(list_value + 1) = '\0';
    }
    return list_value;
}

/*
 * Recursively delete a registry key and everything under it.
 */
static void registry_recursive_remove(HKEY key)
{
    char *name;

    DWORD i = 0;
    while ((name = enum_regkey(key, i)) != NULL) {
        HKEY subkey = open_regkey_rw(key, name);
        if (subkey) {
            registry_recursive_remove(subkey);
            close_regkey(subkey);
        }
        del_regkey(key, name);
        sfree(name);
    }
}

void cleanup_all(void)
{
    /* ------------------------------------------------------------
     * Wipe out the random seed file, in all of its possible
     * locations.
     */
    access_random_seed(DEL);

    /* ------------------------------------------------------------
     * Ask Windows to delete any jump list information associated
     * with this installation of PuTTY.
     */
    clear_jumplist();

    /* ------------------------------------------------------------
     * Delete the files holding the saved sessions, and the marker
     * recording that we've already imported the old Registry-based
     * sessions.
     */
    {
        char *path = appdata_subpath(SESSIONS_SUBDIR);
        if (path) {
            remove_dir_recursive(path);
            sfree(path);
        }
        path = appdata_subpath(SESSIONS_TEMPFILE);
        if (path) {
            DeleteFile(path);
            sfree(path);
        }
        path = appdata_subpath(SESSIONS_STATE);
        if (path) {
            DeleteFile(path);
            sfree(path);
        }

        /*
         * Delete the local secret key too: with the sessions that were
         * encrypted with it gone, it has no further use, and leaving it
         * behind would be a lingering secret.
         */
        path = local_secret_key_path();
        if (path) {
            DeleteFile(path);
            sfree(path);
        }
    }

    /* ------------------------------------------------------------
     * Destroy all registry information associated with PuTTY.
     */

    /*
     * Open the main PuTTY registry key and remove everything in it.
     */
    HKEY key = open_regkey_rw(HKEY_CURRENT_USER, PUTTY_REG_POS);
    if (key) {
        registry_recursive_remove(key);
        close_regkey(key);
    }
    /*
     * Now open the parent key and remove the PuTTY main key. Once
     * we've done that, see if the parent key has any other
     * children.
     */
    if ((key = open_regkey_rw(HKEY_CURRENT_USER, PUTTY_REG_PARENT)) != NULL) {
        del_regkey(key, PUTTY_REG_PARENT_CHILD);
        char *name = enum_regkey(key, 0);
        close_regkey(key);

        /*
         * If the parent key had no other children, we must delete
         * it in its turn. That means opening the _grandparent_
         * key.
         */
        if (name) {
            sfree(name);
        } else {
            if ((key = open_regkey_rw(HKEY_CURRENT_USER,
                                      PUTTY_REG_GPARENT)) != NULL) {
                del_regkey(key, PUTTY_REG_GPARENT_CHILD);
                close_regkey(key);
            }
        }
    }
    /*
     * Now we're done.
     */
}

/* ======================================================================
 * Local secret key, and encryption of saved passwords.
 *
 * The Password setting of a saved session is written out encrypted,
 * so that anyone who can read the session file can't simply read the
 * password out of it. The key used for that lives in
 *
 *     %USERPROFILE%\.putty\local_secret.key
 *
 * (that is, ~/.putty/local_secret.key), alongside the sessions. The
 * file is 32 random bytes, generated the first time PuTTY needs it
 * (normally at startup, or the first time a password is saved).
 *
 * Passwords are encrypted with AES-256 in CBC mode, with a fresh
 * random IV for each one. The stored value is
 *
 *     AES1:<base64 of IV || ciphertext>
 *
 * so it's a single safe `keyword=value' line, and it's easy to tell an
 * encrypted password from a plaintext one (for backward compatibility
 * with sessions saved before this feature existed).
 *
 * The key is never used to decrypt anything until the moment a real
 * connection needs the password: the Conf holds the encrypted form for
 * as long as the session is merely being edited or saved.
 * ====================================================================== */

/* The bits of bcrypt.dll we use. Loading it dynamically avoids making
 * every consumer of storage.c link against it. (The declarations below
 * are compatible with those in <bcrypt.h>, which gets included
 * indirectly by some of the Windows headers.) */

DECL_WINDOWS_FUNCTION(static, LONG, BCryptOpenAlgorithmProvider,
                      (void **, const wchar_t *, const wchar_t *,
                       unsigned long));
DECL_WINDOWS_FUNCTION(static, LONG, BCryptCloseAlgorithmProvider,
                      (void *, unsigned long));
DECL_WINDOWS_FUNCTION(static, LONG, BCryptGetProperty,
                      (void *, const wchar_t *, unsigned char *,
                       unsigned long, unsigned long *, unsigned long));
DECL_WINDOWS_FUNCTION(static, LONG, BCryptSetProperty,
                      (void *, const wchar_t *, unsigned char *,
                       unsigned long, unsigned long));
DECL_WINDOWS_FUNCTION(static, LONG, BCryptGenerateSymmetricKey,
                      (void *, void **, unsigned char *, unsigned long,
                       unsigned char *, unsigned long, unsigned long));
DECL_WINDOWS_FUNCTION(static, LONG, BCryptDestroyKey, (void *));
DECL_WINDOWS_FUNCTION(static, LONG, BCryptEncrypt,
                      (void *, unsigned char *, unsigned long, void *,
                       unsigned char *, unsigned long, unsigned char *,
                       unsigned long, unsigned long *, unsigned long));
DECL_WINDOWS_FUNCTION(static, LONG, BCryptDecrypt,
                      (void *, unsigned char *, unsigned long, void *,
                       unsigned char *, unsigned long, unsigned char *,
                       unsigned long, unsigned long *, unsigned long));
DECL_WINDOWS_FUNCTION(static, LONG, BCryptGenRandom,
                      (void *, unsigned char *, unsigned long, unsigned long));

static bool bcrypt_loaded = false;
static HMODULE bcrypt_module = NULL;

static bool load_bcrypt(void)
{
    if (!bcrypt_loaded) {
        bcrypt_loaded = true;
        bcrypt_module = load_system32_dll("bcrypt.dll");
        if (bcrypt_module) {
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptOpenAlgorithmProvider);
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptCloseAlgorithmProvider);
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptGetProperty);
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptSetProperty);
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptGenerateSymmetricKey);
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptDestroyKey);
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptEncrypt);
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptDecrypt);
            GET_WINDOWS_FUNCTION(bcrypt_module, BCryptGenRandom);
        }
    }

    return bcrypt_module &&
        p_BCryptOpenAlgorithmProvider && p_BCryptCloseAlgorithmProvider &&
        p_BCryptGetProperty && p_BCryptSetProperty &&
        p_BCryptGenerateSymmetricKey && p_BCryptDestroyKey &&
        p_BCryptEncrypt && p_BCryptDecrypt && p_BCryptGenRandom;
}

static bool bcrypt_random_bytes(unsigned char *buf, size_t len)
{
    if (!load_bcrypt())
        return false;

    return p_BCryptGenRandom(NULL, buf, (unsigned long)len,
                             BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
}

/*
 * AES-256-CBC over a whole number of blocks, in place. Returns false if
 * anything goes wrong (including the crypto provider not being
 * available at all).
 */
static bool aes256_cbc_crypt(bool encrypt, const unsigned char *key,
                             const unsigned char *iv,
                             unsigned char *data, size_t len)
{
    void *alg = NULL, *hkey = NULL;
    unsigned char *keyobj = NULL;
    unsigned char outiv[PASSWORD_BLOCKLEN];
    unsigned char *out;
    unsigned long objsize = 0, outlen = 0;
    LONG status;
    bool ok = false;

    if (len == 0 || len % PASSWORD_BLOCKLEN != 0)
        return false;
    if (!load_bcrypt())
        return false;

    memcpy(outiv, iv, sizeof(outiv));
    out = snewn(len, unsigned char);

    if (p_BCryptOpenAlgorithmProvider(&alg, L"AES", NULL, 0) != 0)
        goto out;

    if (p_BCryptSetProperty(alg, L"ChainingMode",
                            (unsigned char *)L"ChainingModeCBC",
                            sizeof(L"ChainingModeCBC"), 0) != 0)
        goto out;

    if (p_BCryptGetProperty(alg, L"ObjectLength", (unsigned char *)&objsize,
                            sizeof(objsize), &outlen, 0) != 0)
        goto out;

    keyobj = snewn(objsize, unsigned char);
    if (p_BCryptGenerateSymmetricKey(alg, &hkey, keyobj, objsize,
                                     (unsigned char *)key,
                                     SECRET_KEY_BYTES, 0) != 0)
        goto out;

    if (encrypt) {
        status = p_BCryptEncrypt(hkey, data, (unsigned long)len, NULL,
                                 outiv, sizeof(outiv), out,
                                 (unsigned long)len, &outlen, 0);
    } else {
        status = p_BCryptDecrypt(hkey, data, (unsigned long)len, NULL,
                                 outiv, sizeof(outiv), out,
                                 (unsigned long)len, &outlen, 0);
    }

    if (status == 0 && outlen == len) {
        memcpy(data, out, len);
        ok = true;
    }

  out:
    if (hkey)
        p_BCryptDestroyKey(hkey);
    if (keyobj) {
        smemclr(keyobj, objsize);
        sfree(keyobj);
    }
    if (alg)
        p_BCryptCloseAlgorithmProvider(alg, 0);
    smemclr(outiv, sizeof(outiv));
    smemclr(out, len);
    sfree(out);
    return ok;
}

/*
 * The cached contents of the local secret key file. Loading it (and
 * generating it if it doesn't exist yet) is attempted only once per
 * process, unless it fails, in which case we'll try again next time.
 */
static bool secret_key_tried = false;
static bool secret_key_ok = false;
static unsigned char secret_key[SECRET_KEY_BYTES];

static bool read_secret_key_file(void)
{
    char *path = local_secret_key_path();
    bool ok = false;

    if (path) {
        HANDLE f = CreateFile(path, GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD got = 0;
            ok = ReadFile(f, secret_key, SECRET_KEY_BYTES, &got, NULL) &&
                got == SECRET_KEY_BYTES;
            CloseHandle(f);
        }
        sfree(path);
    }

    return ok;
}

static bool write_secret_key_file(const unsigned char *key)
{
    char *path = local_secret_key_path();
    char *tmp = path ? dupcat(path, ".tmp") : NULL;
    bool ok = false;

    if (path && tmp) {
        char *dir = secret_key_dir();
        if (dir) {
            create_dir_tree(dir);
            sfree(dir);
        }

        /*
         * Write to a temporary file and rename it into place, so that
         * an interrupted write can't leave a truncated key behind: if
         * that happened, every password encrypted with the old key
         * would become undecryptable.
         */
        HANDLE f = CreateFile(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD wrote = 0;
            ok = WriteFile(f, key, SECRET_KEY_BYTES, &wrote, NULL) &&
                wrote == SECRET_KEY_BYTES;
            CloseHandle(f);
            if (ok)
                ok = MoveFileEx(tmp, path, MOVEFILE_REPLACE_EXISTING);
            if (!ok)
                DeleteFile(tmp);
        }
    }

    sfree(tmp);
    sfree(path);
    return ok;
}

static const unsigned char *get_secret_key(void)
{
    if (!secret_key_tried) {
        secret_key_tried = true;

        if (read_secret_key_file()) {
            secret_key_ok = true;
        } else {
            /*
             * No usable key file yet, so this must be the first time
             * PuTTY has run (or the file has been damaged): invent a
             * fresh key and store it. If installing it fails, another
             * instance may have won the race to create the file, so
             * try reading it back and use that key instead.
             */
            if (bcrypt_random_bytes(secret_key, SECRET_KEY_BYTES) &&
                (write_secret_key_file(secret_key) ||
                 read_secret_key_file())) {
                secret_key_ok = true;
            } else {
                smemclr(secret_key, sizeof(secret_key));
            }
        }
    }

    return secret_key_ok ? secret_key : NULL;
}

bool init_local_secret_key(void)
{
    return get_secret_key() != NULL;
}

bool local_secret_is_encrypted(const char *value)
{
    return value && !strncmp(value, PASSWORD_PREFIX, PASSWORD_PREFIX_LEN);
}

char *local_secret_encrypt(const char *plaintext)
{
    const unsigned char *key = get_secret_key();
    size_t len, padlen, clen;
    unsigned char *blob;
    strbuf *b64;
    char *ret;

    if (!key)
        return NULL;

    len = strlen(plaintext);
    padlen = PASSWORD_BLOCKLEN - len % PASSWORD_BLOCKLEN;
    clen = len + padlen;

    blob = snewn(PASSWORD_BLOCKLEN + clen, unsigned char);

    /* Fresh random IV, stored alongside the ciphertext. */
    if (!bcrypt_random_bytes(blob, PASSWORD_BLOCKLEN)) {
        smemclr(blob, PASSWORD_BLOCKLEN + clen);
        sfree(blob);
        return NULL;
    }

    memcpy(blob + PASSWORD_BLOCKLEN, plaintext, len);
    memset(blob + PASSWORD_BLOCKLEN + len, (int)padlen, padlen);

    if (!aes256_cbc_crypt(true, key, blob, blob + PASSWORD_BLOCKLEN, clen)) {
        smemclr(blob, PASSWORD_BLOCKLEN + clen);
        sfree(blob);
        return NULL;
    }

    b64 = base64_encode_sb(
        make_ptrlen(blob, PASSWORD_BLOCKLEN + clen), 0);
    ret = dupcat(PASSWORD_PREFIX, b64->s);

    strbuf_free(b64);
    smemclr(blob, PASSWORD_BLOCKLEN + clen);
    sfree(blob);
    return ret;
}

char *local_secret_decrypt(const char *stored)
{
    const unsigned char *key;
    strbuf *blob;
    char *ret = NULL;
    size_t bodylen = 0, plen;
    unsigned char padlen;
    bool good;

    if (!local_secret_is_encrypted(stored))
        return NULL;

    key = get_secret_key();
    if (!key)
        return NULL;

    blob = base64_decode_sb(
        ptrlen_from_asciz(stored + PASSWORD_PREFIX_LEN));

    if (blob->len >= 2 * PASSWORD_BLOCKLEN &&
        (bodylen = blob->len - PASSWORD_BLOCKLEN) % PASSWORD_BLOCKLEN == 0 &&
        aes256_cbc_crypt(false, key, (unsigned char *)blob->s,
                         (unsigned char *)blob->s + PASSWORD_BLOCKLEN,
                         bodylen)) {
        /* Strip and verify the PKCS#7 padding. */
        padlen = (unsigned char)blob->s[blob->len - 1];
        good = (padlen >= 1 && padlen <= PASSWORD_BLOCKLEN);
        for (size_t i = 0; good && i < padlen; i++)
            good = ((unsigned char)blob->s[blob->len - 1 - i] == padlen);

        if (good) {
            plen = bodylen - padlen;
            ret = snewn(plen + 1, char);
            memcpy(ret, blob->s + PASSWORD_BLOCKLEN, plen);
            ret[plen] = '\0';
        }
    }

    smemclr(blob->s, blob->len);
    strbuf_free(blob);
    return ret;
}
