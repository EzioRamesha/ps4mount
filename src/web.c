/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 gasb07
 * Minimal HTTP server for the PS4Mount panel (one request per connection). */
#include "web.h"

#include <ctype.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "fm.h"
#include "page_data.h"

#define LOG_PATH "/data/ps4mount/log.txt"

int web_listen(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(WEB_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 8)) {
        if (s >= 0)
            close(s);
        return -1;
    }
    return s;
}

/* The panel is served from the daemon's main loop: a client that stops reading
 * (each write may block SO_SNDTIMEO) is dropped after SEND_LIMIT seconds. */
#define SEND_LIMIT 10
/* a client that drips the request line is dropped after READ_LIMIT seconds */
#define READ_LIMIT 3

static void send_all(int fd, const void *p, size_t n) {
    const char *c = p;
    time_t start = time(NULL);
    while (n && time(NULL) - start < SEND_LIMIT) {
        ssize_t w = write(fd, c, n);
        if (w <= 0)
            return;
        c += w;
        n -= (size_t)w;
    }
}

/* extra: more header lines, each ending with \r\n ("" for none). */
static void reply_with(int fd, const char *status, const char *type, const char *extra, const void *body, size_t len) {
    char head[384];
    int n = snprintf(head, sizeof(head),
                     "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                     "%sConnection: close\r\n\r\n",
                     status, type, len, extra);
    if (n < 0 || (size_t)n >= sizeof(head))
        return;
    send_all(fd, head, (size_t)n);
    send_all(fd, body, len);
}

static void reply(int fd, const char *status, const char *type, const void *body, size_t len) {
    reply_with(fd, status, type, "", body, len);
}

static void json_text(buf_t *b, const char *s) {
    for (const char *p = s; *p; p++) {
        if (*p == '"' || *p == '\\')
            buf_put(b, "\\", 1);
        if ((unsigned char)*p >= 0x20)
            buf_put(b, p, 1);
    }
}

static void json_msg(int fd, int ok, const char *msg) {
    buf_t b = {0};
    buf_printf(&b, "{\"ok\":%s,\"%s\":\"", ok ? "true" : "false", ok ? "message" : "error");
    json_text(&b, msg);
    buf_printf(&b, "\"}");
    reply(fd, ok ? "200 OK" : "400 Bad Request", "application/json; charset=utf-8", b.data, b.len);
    buf_free(&b);
}

/* A title id (CUSA and 5 digits) at p, ending there or at the next query parameter, copied
 * to tid. 0 when valid. */
static int title_at(const char *p, char *tid) {
    if (strncmp(p, "CUSA", 4))
        return -1;
    for (int i = 4; i < 9; i++)
        if (p[i] < '0' || p[i] > '9')
            return -1;
    if (p[9] && p[9] != '&')
        return -1;
    memcpy(tid, p, 9);
    tid[9] = 0;
    return 0;
}

/* Copies the percent-decoded value of key= from the query into out. -1 when missing/too long. */
static int fm_param(const char *path, const char *key, char *out, size_t cap) {
    char pat[16];
    snprintf(pat, sizeof(pat), "%s=", key);
    size_t plen = strlen(pat);

    const char *p = path;
    while ((p = strstr(p, pat)) != NULL) {
        /* Check if this match is properly anchored (after ? or &). */
        if (p > path && p[-1] != '?' && p[-1] != '&') {
            p++; /* Not anchored, try next occurrence. */
            continue;
        }

        /* Found a properly anchored match. */
        p += plen;
        size_t o = 0;
        while (*p && *p != '&' && *p != ' ') {
            char c = *p++;
            if (c == '%' && isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1])) {
                char h[3] = {p[0], p[1], 0};
                c = (char)strtol(h, NULL, 16);
                p += 2;
            } else if (c == '+') {
                c = ' ';
            }
            if (o + 1 >= cap)
                return -1;
            out[o++] = c;
        }
        out[o] = 0;
        return o ? 0 : -1;
    }
    return -1;
}

static int title_param(const char *path, char *tid) {
    const char *p = strstr(path, "title_id=");
    return p ? title_at(p + 9, tid) : -1;
}

/* content_id= of the query, an add-on ID like UP0001-CUSA00001_00-ADDON00000000001. 0 when valid. */
static int content_param(const char *path, char *cid) {
    const char *p = strstr(path, "content_id=");
    if (!p)
        return -1;
    p += 11;
    for (int i = 0; i < 36; i++) {
        char c = p[i];
        int alnum = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (i == 6 || i == 19 ? c != '-' : i == 16 ? c != '_' : !alnum)
            return -1;
        cid[i] = c;
    }
    cid[36] = 0;
    return (p[36] && p[36] != '&') || strncmp(cid + 7, "CUSA", 4) ? -1 : 0;
}

/* The form field name in body, URL-decoded into out. 0 when present and it fits. */
static int form_value(const char *body, const char *name, char *out, size_t n) {
    size_t nl = strlen(name);
    const char *p = body;
    while (p && *p) {
        if (!strncmp(p, name, nl) && p[nl] == '=') {
            size_t o = 0;
            for (p += nl + 1; *p && *p != '&'; p++) {
                int c = (unsigned char)*p;
                if (c == '%' && p[1] && p[2]) {
                    char hex[3] = {p[1], p[2], 0};
                    char *end;
                    c = (int)strtol(hex, &end, 16);
                    if (*end)
                        return -1;
                    p += 2;
                } else if (c == '+')
                    c = ' ';
                if (o + 1 >= n || c < 0x20)
                    return -1;
                out[o++] = (char)c;
            }
            out[o] = 0;
            return 0;
        }
        p = strchr(p, '&');
        if (p)
            p++;
    }
    return -1;
}

/* drive= of the query: usb0 to usb7 or ext0 to ext1. 1 when given and valid, 0 when absent,
 * -1 when invalid. */
static int drive_param(const char *path, char *drive, size_t n) {
    const char *p = strstr(path, "drive=");
    if (!p)
        return 0;
    p += 6;
    size_t l = strcspn(p, "&");
    if (n < 5 || l != 4 || !((!strncmp(p, "usb", 3) && p[3] >= '0' && p[3] <= '7') ||
                             (!strncmp(p, "ext", 3) && p[3] >= '0' && p[3] <= '1')))
        return -1;
    snprintf(drive, n, "%.4s", p);
    return 1;
}

/* version= of the query: "" (the highest), "none" or an APP_VER like 01.05. 0 when valid. */
static int version_param(const char *path, char *ver, size_t n) {
    const char *p = strstr(path, "version=");
    if (!p || n < 8)
        return -1;
    p += 8;
    size_t l = strcspn(p, "&");
    if (l == 4 && !strncmp(p, "none", 4)) {
        snprintf(ver, n, "none");
        return 0;
    }
    if (l && (l != 5 || p[2] != '.'))
        return -1;
    for (size_t i = 0; i < l; i++)
        if (i != 2 && (p[i] < '0' || p[i] > '9'))
            return -1;
    snprintf(ver, n, "%.*s", (int)l, p);
    return 0;
}

/* Replies {"<key>":"<text>"} with the text escaped for JSON. */
static void reply_text_json(int fd, const char *key, const buf_t *b) {
    buf_t j = {0};
    buf_printf(&j, "{\"%s\":\"", key);
    for (size_t i = 0; i < b->len; i++) {
        char c = (char)b->data[i];
        if (c == '\n')
            buf_put(&j, "\\n", 2);
        else if (c == '"' || c == '\\') {
            buf_put(&j, "\\", 1);
            buf_put(&j, &c, 1);
        } else if ((unsigned char)c >= 0x20)
            buf_put(&j, &c, 1);
    }
    buf_printf(&j, "\"}");
    reply(fd, "200 OK", "application/json; charset=utf-8", j.data, j.len);
    buf_free(&j);
}

/* Value of header name (lower case, with the colon) in the head of the request, trimmed. */
static void header_value(const char *req, const char *end, const char *name, char *out, size_t n) {
    size_t nl = strlen(name);
    out[0] = 0;
    for (const char *p = strstr(req, "\r\n"); p && p + 2 < end; p = strstr(p + 2, "\r\n")) {
        if (strncasecmp(p + 2, name, nl))
            continue;
        const char *v = p + 2 + nl;
        while (*v == ' ')
            v++;
        size_t l = strcspn(v, "\r\n");
        while (l && v[l - 1] == ' ')
            l--;
        if (l < n)
            snprintf(out, n, "%.*s", (int)l, v);
        return;
    }
}

static int pin_fails;
static time_t pin_locked_until;

/* 0 when the request may use /api/: no PIN is set, or X-PIN matches. Else replies 401/429. */
static int pin_guard(int fd, const char *req, const char *end) {
    static const char locked[] = "{\"ok\":false,\"error\":\"pin-locked\"}", wrong[] = "{\"ok\":false,\"error\":\"pin\"}";
    const char *pin = app_pin();
    if (!pin[0])
        return 0;
    time_t now = time(NULL);
    if (now < pin_locked_until) {
        reply(fd, "429 Too Many Requests", "application/json; charset=utf-8", locked, sizeof(locked) - 1);
        return -1;
    }
    char got[16];
    header_value(req, end, "x-pin:", got, sizeof(got));
    size_t pl = strlen(pin), gl = strlen(got);
    unsigned diff = (unsigned)(pl ^ gl);
    for (size_t i = 0; i < pl; i++)
        diff |= (unsigned char)pin[i] ^ (unsigned char)(i < gl ? got[i] : 0);
    if (!diff) {
        pin_fails = 0;
        return 0;
    }
    if (got[0] && ++pin_fails >= PIN_MAX_FAILS) {
        pin_fails = 0;
        pin_locked_until = now + PIN_LOCK_SECONDS;
        printf("[web] %d wrong PINs: panel locked for %d s\n", PIN_MAX_FAILS, PIN_LOCK_SECONDS);
    }
    reply(fd, "401 Unauthorized", "application/json; charset=utf-8", wrong, sizeof(wrong) - 1);
    return -1;
}

static void send_log(int fd) {
    buf_t b = {0};
    int f = open(LOG_PATH, O_RDONLY);
    if (f >= 0) {
        off_t end = lseek(f, 0, SEEK_END), start = end > 16384 ? end - 16384 : 0;
        lseek(f, start, SEEK_SET);
        char tmp[4096];
        ssize_t n;
        while ((n = read(f, tmp, sizeof(tmp))) > 0)
            buf_put(&b, tmp, (size_t)n);
        close(f);
    }
    reply_text_json(fd, "log", &b);
    buf_free(&b);
}

/* The whole log as a file to save (its last LOG_DOWNLOAD_MAX bytes if it ever grew past that). */
#define LOG_DOWNLOAD_MAX (4 << 20)

static void send_log_file(int fd) {
    buf_t b = {0};
    int f = open(LOG_PATH, O_RDONLY);
    if (f >= 0) {
        off_t end = lseek(f, 0, SEEK_END), start = end > LOG_DOWNLOAD_MAX ? end - LOG_DOWNLOAD_MAX : 0;
        lseek(f, start, SEEK_SET);
        char tmp[8192];
        ssize_t n;
        while (b.len < LOG_DOWNLOAD_MAX && (n = read(f, tmp, sizeof(tmp))) > 0)
            buf_put(&b, tmp, (size_t)n);
        close(f);
    }
    reply_with(fd, "200 OK", "text/plain; charset=utf-8",
               "Content-Disposition: attachment; filename=\"ps4mount-log.txt\"\r\n", b.data, b.len);
    buf_free(&b);
}

void web_serve(int listen_fd) {
    int fd = accept(listen_fd, NULL, NULL);
    if (fd >= 0)
        web_handle(fd);
}

/* Largest request: the add-on choice of a game with hundreds of add-ons lists them all. */
#define REQ_MAX (256 * 1024)

static void web_request(int fd, char *req, size_t size);

void web_handle(int fd) {
    char *req = malloc(REQ_MAX);
    if (req)
        web_request(fd, req, REQ_MAX);
    else
        close(fd);
    free(req);
}

static void web_request(int fd, char *req, size_t size) {
    struct timeval rtv = {2, 0}, stv = {3, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rtv, sizeof(rtv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
    ssize_t n = read(fd, req, size - 1);
    if (n <= 0) {
        close(fd);
        return;
    }
    req[n] = 0;
    /* A long fm path (the move API can be several KB percent-encoded) may legitimately span
     * more than one TCP segment, so the first read above can return before the request line
     * is fully buffered. Parsing method/path against a half-arrived line would make the 414
     * guard below misread a merely-not-yet-received target as too long. Keep reading (bounded
     * by the same SO_RCVTIMEO as a stalled client) until a newline shows the line is complete,
     * or the buffer is full (a genuinely over-long target, which the 414 guard then catches).
     * The per-read SO_RCVTIMEO alone is not enough: a client that drips one byte every couple
     * of seconds would keep every read() succeeding and stall the daemon's single-threaded
     * main loop for as long as it likes, so this also enforces a READ_LIMIT cumulative deadline,
     * exactly like send_all's SEND_LIMIT above. */
    time_t read_start = time(NULL);
    while (!memchr(req, '\n', (size_t)n) && (size_t)n < size - 1 && time(NULL) - read_start < READ_LIMIT) {
        ssize_t m = read(fd, req + n, size - 1 - (size_t)n);
        if (m <= 0)
            break;
        n += m;
        req[n] = 0;
    }
    /* the body of a POST may arrive after the headers */
    char *body = strstr(req, "\r\n\r\n");
    const char *cl = strstr(req, "Content-Length:");
    if (!cl)
        cl = strstr(req, "content-length:");
    long want = cl ? strtol(cl + 15, NULL, 10) : 0;
    while (want > 0 && (size_t)n < size - 1 && (!body || (long)(n - (body + 4 - req)) < want) &&
           time(NULL) - read_start < READ_LIMIT) {
        ssize_t m = read(fd, req + n, size - 1 - (size_t)n);
        if (m <= 0)
            break;
        n += m;
        req[n] = 0;
        body = strstr(req, "\r\n\r\n");
    }
    const char *head_end = body ? body : req + n;
    body = body ? body + 4 : req + n;
    /* path is sized for the fm API's worst case: /api/fm/move?src=<enc>&dst=<enc> with each
     * path up to 1023 bytes percent-encoded (up to x3) plus the literal parts. */
    char method[8] = "", path[8192] = "", tid[10], msg[256];
    int consumed = 0;
    sscanf(req, "%7s %8191s%n", method, path, &consumed);
    /* %8191s stops at the field width even when the real request target is longer, which
     * would otherwise let a truncated-but-syntactically-valid path (e.g. naming the parent
     * of the intended file) slip through and be dispatched. Refuse instead of guessing: the
     * character right after the token we scanned must be request-line whitespace, or the
     * target did not fit and we must not proceed. */
    if (consumed > 0 && path[0] && req[consumed] != ' ' && req[consumed] != '\r' && req[consumed] != '\n') {
        reply(fd, "414 URI Too Long", "text/plain", "uri too long\n", 13);
        close(fd);
        return;
    }
    int post = !strcmp(method, "POST");

    if (!strncmp(path, "/api/", 5) && pin_guard(fd, req, head_end)) {
        close(fd);
        return;
    }
    if (!strcmp(path, "/") || !strcmp(path, "/index.html")) {
        reply(fd, "200 OK", "text/html; charset=utf-8", index_html, sizeof(index_html));
    } else if (!strcmp(path, "/legacy") || !strcmp(path, "/legacy.html")) {
        reply(fd, "200 OK", "text/html; charset=utf-8", legacy_html, sizeof(legacy_html));
    } else if (!strcmp(path, "/api/games")) {
        buf_t b = {0};
        app_games_json(&b);
        reply(fd, "200 OK", "application/json; charset=utf-8", b.data, b.len);
        buf_free(&b);
    } else if (!strncmp(path, "/icon/", 6)) {
        buf_t b = {0};
        /* the id becomes part of file paths: nothing but a title id */
        if (strlen(path + 6) == 9 && !title_at(path + 6, tid) && !app_icon(tid, &b))
            reply(fd, "200 OK", "image/png", b.data, b.len);
        else
            reply(fd, "404 Not Found", "text/plain", "no icon\n", 8);
        buf_free(&b);
    } else if (post && !strncmp(path, "/api/mount", 10)) {
        if (title_param(path, tid))
            json_msg(fd, 0, "invalid title_id");
        else {
            int rc = app_add(tid, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (post && !strncmp(path, "/api/unmount", 12)) {
        if (title_param(path, tid))
            json_msg(fd, 0, "invalid title_id");
        else {
            int rc = app_remove(tid, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (!post && !strncmp(path, "/api/fm/list", 12)) {
        char p[1024];
        if (fm_param(path, "path", p, sizeof(p)) || !fm_path_ok(p))
            json_msg(fd, 0, "invalid path");
        else {
            buf_t b = {0};
            if (!app_fm_list(p, &b, msg, sizeof(msg)))
                reply(fd, "200 OK", "application/json; charset=utf-8", b.data, b.len);
            else
                json_msg(fd, 0, msg);
            buf_free(&b);
        }
    } else if (post && !strncmp(path, "/api/fm/mkdir", 13)) {
        char p[1024], name[256];
        if (fm_param(path, "path", p, sizeof(p)) || !fm_path_ok(p))
            json_msg(fd, 0, "invalid path");
        else if (fm_param(path, "name", name, sizeof(name)) || !fm_name_ok(name))
            json_msg(fd, 0, "invalid name");
        else {
            int rc = app_fm_mkdir(p, name, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (post && !strncmp(path, "/api/fm/rename", 14)) {
        char p[1024], name[256];
        if (fm_param(path, "path", p, sizeof(p)) || !fm_path_ok(p) || fm_is_drive_root(p))
            json_msg(fd, 0, "invalid path");
        else if (fm_param(path, "name", name, sizeof(name)) || !fm_name_ok(name))
            json_msg(fd, 0, "invalid name");
        else {
            int rc = app_fm_rename(p, name, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (post && !strncmp(path, "/api/fm/delete", 14)) {
        char p[1024];
        if (fm_param(path, "path", p, sizeof(p)) || !fm_path_ok(p) || fm_is_drive_root(p))
            json_msg(fd, 0, "invalid path");
        else {
            int rc = app_fm_delete(p, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (post && !strncmp(path, "/api/fm/move", 12)) {
        char s[1024], d[1024];
        if (fm_param(path, "src", s, sizeof(s)) || !fm_path_ok(s) || fm_is_drive_root(s) ||
            fm_param(path, "dst", d, sizeof(d)) || !fm_path_ok(d))
            json_msg(fd, 0, "invalid path");
        else {
            int rc = app_fm_move(s, d, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (!post && !strcmp(path, "/api/fm/task")) {
        buf_t b = {0};
        app_fm_task_json(&b);
        reply(fd, "200 OK", "application/json; charset=utf-8", b.data, b.len);
        buf_free(&b);
    } else if (post && !strncmp(path, "/api/fm/copy", 12)) {
        /* srcs come in the body (not the query): a multi-select copy of many long pkg paths
         * can easily outgrow a query string. copy/conflict are required, not defaulted, same
         * strict style as every other fm route below. */
        char d[1024], cp[4], cf[4];
        ssize_t body_len = n - (body - req);
        if (fm_param(path, "dst", d, sizeof(d)) || !fm_path_ok(d) ||
            fm_param(path, "copy", cp, sizeof(cp)) || cp[0] < '0' || cp[0] > '1' || cp[1] ||
            fm_param(path, "conflict", cf, sizeof(cf)) || cf[0] < '0' || cf[0] > '3' || cf[1])
            json_msg(fd, 0, "invalid path");
        else if (want > 0 && body_len < want)
            /* The body is shorter than its own declared Content-Length: the client stalled
             * or the srcs list did not fit before the read deadline. Processing it anyway
             * would silently start a real copy/move on a smaller set of files than the user
             * selected, so refuse instead of guessing. */
            json_msg(fd, 0, "Too many files selected at once, try fewer");
        else {
            int rc = app_fm_copy(body, d, cp[0] - '0', cf[0] - '0', msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (post && !strcmp(path, "/api/fm/cancel")) {
        int rc = app_fm_cancel(msg, sizeof(msg));
        json_msg(fd, !rc, msg);
    } else if (post && (!strncmp(path, "/api/exclude", 12) || !strncmp(path, "/api/include", 12))) {
        if (title_param(path, tid))
            json_msg(fd, 0, "invalid title_id");
        else {
            int rc = app_exclude(tid, path[5] == 'e', msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (post && !strcmp(path, "/api/resume")) {
        int rc = app_resume(msg, sizeof(msg));
        json_msg(fd, !rc, msg);
    } else if (post && !strncmp(path, "/api/rescan", 11) && (path[11] == 0 || path[11] == '?')) {
        char drive[8];
        int rc = drive_param(path, drive, sizeof(drive));
        if (rc < 0)
            json_msg(fd, 0, "invalid drive");
        else {
            rc = app_rescan(rc ? drive : NULL, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (post && !strncmp(path, "/api/speedtest", 14) && (path[14] == 0 || path[14] == '?')) {
        char drive[8];
        if (drive_param(path, drive, sizeof(drive)) != 1)
            json_msg(fd, 0, "invalid drive");
        else {
            int rc = app_speedtest(drive, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (post && !strncmp(path, "/api/launch", 11) && (path[11] == 0 || path[11] == '?')) {
        /* force comes from the query (e.g. &force=1); our panel's plain /api/launch call never
         * sends it, so it keeps behaving like a plain launch attempt that can report a blocking
         * game (rc == 1) without closing it. */
        if (title_param(path, tid))
            json_msg(fd, 0, "invalid title_id");
        else {
            int rc = app_launch(tid, strstr(path, "&force=1") != NULL, msg, sizeof(msg));
            if (rc == 1) {
                /* another game is open: the panel asks before it is closed */
                buf_t b = {0};
                buf_printf(&b, "{\"ok\":false,\"confirm\":true,\"open\":\"");
                for (const char *c = msg; *c; c++) {
                    if (*c == '"' || *c == '\\')
                        buf_put(&b, "\\", 1);
                    if ((unsigned char)*c >= 0x20)
                        buf_put(&b, c, 1);
                }
                buf_printf(&b, "\"}");
                reply(fd, "200 OK", "application/json; charset=utf-8", b.data, b.len);
                buf_free(&b);
            } else
                json_msg(fd, !rc, msg);
        }
    } else if (!post && !strncmp(path, "/api/game?", 10)) {
        buf_t b = {0};
        if (title_param(path, tid))
            json_msg(fd, 0, "invalid title_id");
        else if (app_game_json(tid, &b, msg, sizeof(msg)))
            json_msg(fd, 0, msg);
        else
            reply(fd, "200 OK", "application/json; charset=utf-8", b.data, b.len);
        buf_free(&b);
    } else if (post && !strncmp(path, "/api/update?", 12)) {
        /* Same URL serves two panel flows: our quick toggle sends the chosen version in the
         * query ("version="), the game page sends the chosen update file in the POST body
         * ("file="). Dispatch on which one is present. */
        if (title_param(path, tid))
            json_msg(fd, 0, "invalid title_id");
        else if (strstr(path, "version=")) {
            char ver[8];
            if (version_param(path, ver, sizeof(ver)))
                json_msg(fd, 0, "invalid title_id or version");
            else {
                int rc = app_set_update(tid, ver, msg, sizeof(msg));
                json_msg(fd, !rc, msg);
            }
        } else {
            char file[128];
            if (form_value(body, "file", file, sizeof(file)))
                json_msg(fd, 0, "invalid update file");
            else {
                int rc = app_choose_update(tid, file, msg, sizeof(msg));
                json_msg(fd, !rc, msg);
            }
        }
    } else if (post && !strncmp(path, "/api/dlc?", 9)) {
        size_t cap = strlen(body) + 1; /* the decoded list is never longer than the body */
        char *on = malloc(cap);
        if (title_param(path, tid))
            json_msg(fd, 0, "invalid title_id");
        else if (!on || form_value(body, "on", on, cap))
            json_msg(fd, 0, "invalid add-on list");
        else {
            int rc = app_choose_dlc(tid, on, msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
        free(on);
    } else if (post && !strncmp(path, "/api/restore", 12) && (path[12] == 0 || path[12] == '?')) {
        /* ?title_id=<one game>, body title_ids=<games, comma separated>, or neither for all */
        int rc;
        const char *list = strstr(body, "title_ids=");
        if (strstr(path, "title_id="))
            rc = title_param(path, tid) ? (snprintf(msg, sizeof(msg), "invalid title_id"), -1)
                                        : app_restore(tid, msg, sizeof(msg));
        else if (list) {
            char tids[4096];
            size_t o = 0;
            for (const char *c = list + 10; *c && *c != '&' && o + 1 < sizeof(tids); c++) {
                if (!strncmp(c, "%2C", 3) || !strncmp(c, "%2c", 3)) {
                    tids[o++] = ',';
                    c += 2;
                } else
                    tids[o++] = *c;
            }
            tids[o] = 0;
            rc = app_restore(tids, msg, sizeof(msg));
        } else
            rc = app_restore(NULL, msg, sizeof(msg));
        json_msg(fd, !rc, msg);
    } else if (!strcmp(path, "/api/config") && !post) {
        buf_t b = {0};
        app_config_json(&b);
        reply(fd, "200 OK", "application/json; charset=utf-8", b.data, b.len);
        buf_free(&b);
    } else if (post && !strcmp(path, "/api/config")) {
        int rc = app_config_set(body, msg, sizeof(msg));
        json_msg(fd, !rc, msg);
    } else if (!strcmp(path, "/api/log")) {
        send_log(fd);
    } else if (!strcmp(path, "/api/log.txt")) {
        send_log_file(fd);
    } else if (!strcmp(path, "/api/lang")) {
        char j[32];
        snprintf(j, sizeof(j), "{\"lang\":\"%s\"}", app_lang());
        reply(fd, "200 OK", "application/json; charset=utf-8", j, strlen(j));
    } else if (!strcmp(path, "/api/problems")) {
        buf_t b = {0};
        app_problems_json(&b);
        reply(fd, "200 OK", "application/json; charset=utf-8", b.data, b.len);
        buf_free(&b);
    } else if (post && !strncmp(path, "/api/addon?", 11)) {
        char cid[37];
        const char *on = strstr(path, "on=");
        if (content_param(path, cid) || !on || (on[3] != '0' && on[3] != '1') || (on[4] && on[4] != '&'))
            json_msg(fd, 0, "invalid content_id or on");
        else {
            int rc = app_addon(cid, on[3] == '1', msg, sizeof(msg));
            json_msg(fd, !rc, msg);
        }
    } else if (!strcmp(path, "/api/diag")) {
        buf_t b = {0};
        app_diag(&b);
        reply_text_json(fd, "text", &b);
        buf_free(&b);
    } else if (!strcmp(path, "/api/stop/check")) {
        char name[128] = "";
        buf_t b = {0};
        app_stop_open(name, sizeof(name));
        buf_printf(&b, "{\"ok\":true,\"open\":\"");
        json_text(&b, name);
        buf_printf(&b, "\"}");
        reply(fd, "200 OK", "application/json; charset=utf-8", b.data, b.len);
        buf_free(&b);
    } else if (post && !strcmp(path, "/api/stop")) {
        int rc = app_stop(msg, sizeof(msg));
        json_msg(fd, !rc, msg);
    } else {
        reply(fd, "404 Not Found", "text/plain", "not found\n", 10);
    }
    close(fd);
}
