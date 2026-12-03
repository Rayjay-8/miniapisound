#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <process.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#include <BaseTsd.h>
typedef SSIZE_T ssize_t;
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <strings.h>
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
typedef SOCKET sock_t;
#define SOCK_INVALID INVALID_SOCKET
#define FILE_OPEN_FLAGS (O_WRONLY | O_CREAT | O_TRUNC | O_BINARY)
#define FILE_CREAT_MODE (_S_IREAD | _S_IWRITE)
#else
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
typedef int sock_t;
#define SOCK_INVALID (-1)
#define FILE_OPEN_FLAGS (O_WRONLY | O_CREAT | O_TRUNC)
#define FILE_CREAT_MODE 0644
#endif

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define DEFAULT_PORT 8080
#define BACKLOG 16
#define HDR_BUF 8192
#define PATH_MAX_LEN 1024
#define MAX_UPLOAD (64L * 1024L * 1024L)

static const char *media_dir = ".";

static const char *x_strcasestr(const char *haystack, const char *needle) {
    size_t nlen;
    if (!haystack || !needle) {
        return NULL;
    }
    nlen = strlen(needle);
    if (nlen == 0) {
        return haystack;
    }
    for (; *haystack; haystack++) {
        if (strncasecmp(haystack, needle, nlen) == 0) {
            return haystack;
        }
    }
    return NULL;
}

static void *x_memmem(const void *haystack, size_t haystack_len, const void *needle,
                      size_t needle_len) {
    const unsigned char *h = (const unsigned char *)haystack;
    const unsigned char *n = (const unsigned char *)needle;
    size_t i;
    if (needle_len == 0) {
        return (void *)haystack;
    }
    if (needle_len > haystack_len) {
        return NULL;
    }
    for (i = 0; i <= haystack_len - needle_len; i++) {
        if (h[i] == n[0] && memcmp(h + i, n, needle_len) == 0) {
            return (void *)(h + i);
        }
    }
    return NULL;
}

#define strcasestr x_strcasestr
#define memmem x_memmem

static int sock_init(void) {
#ifdef _WIN32
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? 0 : -1;
#else
    return 0;
#endif
}

static void sock_close(sock_t fd) {
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

static int sock_intr(void) {
#ifdef _WIN32
    return WSAGetLastError() == WSAEINTR;
#else
    return errno == EINTR;
#endif
}

static ssize_t sock_recv(sock_t fd, void *buf, size_t len) {
#ifdef _WIN32
    int n;
    if (len > (size_t)INT_MAX) {
        len = (size_t)INT_MAX;
    }
    n = recv(fd, (char *)buf, (int)len, 0);
    return (ssize_t)n;
#else
    return recv(fd, buf, len, 0);
#endif
}

static ssize_t sock_send(sock_t fd, const void *buf, size_t len) {
#ifdef _WIN32
    int n;
    if (len > (size_t)INT_MAX) {
        len = (size_t)INT_MAX;
    }
    n = send(fd, (const char *)buf, (int)len, 0);
    return (ssize_t)n;
#else
    return send(fd, buf, len, 0);
#endif
}

static int sock_set_rcvtimeo(sock_t fd, int seconds) {
#ifdef _WIN32
    DWORD ms = (DWORD)seconds * 1000u;
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof(ms));
#else
    struct timeval tv;
    tv.tv_sec = seconds;
    tv.tv_usec = 0;
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

static int file_open_write(const char *path) {
#ifdef _WIN32
    return _open(path, FILE_OPEN_FLAGS, FILE_CREAT_MODE);
#else
    return open(path, FILE_OPEN_FLAGS, FILE_CREAT_MODE);
#endif
}

static int file_close(int fd) {
#ifdef _WIN32
    return _close(fd);
#else
    return close(fd);
#endif
}

static int file_sync(int fd) {
#ifdef _WIN32
    return _commit(fd);
#else
    return fsync(fd);
#endif
}

static int file_unlink(const char *path) {
#ifdef _WIN32
    return _unlink(path);
#else
    return unlink(path);
#endif
}

static int file_rename_replace(const char *src, const char *dst) {
#ifdef _WIN32
    if (MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING)) {
        return 0;
    }
    _unlink(dst);
    return rename(src, dst);
#else
    return rename(src, dst);
#endif
}

static int proc_id(void) {
#ifdef _WIN32
    return (int)_getpid();
#else
    return (int)getpid();
#endif
}

static void sock_perror(const char *msg) {
#ifdef _WIN32
    fprintf(stderr, "%s: WSA error %d\n", msg, WSAGetLastError());
#else
    perror(msg);
#endif
}

#ifndef _WIN32
static void reap_children(int sig) {
    (void)sig;
    while (waitpid(-1, NULL, WNOHANG) > 0) {
    }
}
#endif

static int hex_val(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static int url_decode(const char *in, char *out, size_t out_sz) {
    size_t j = 0;
    size_t i;
    for (i = 0; in[i] != '\0'; i++) {
        if (j + 1 >= out_sz) {
            return -1;
        }
        if (in[i] == '+') {
            out[j++] = ' ';
        } else if (in[i] == '%' && in[i + 1] && in[i + 2]) {
            int hi = hex_val(in[i + 1]);
            int lo = hex_val(in[i + 2]);
            if (hi < 0 || lo < 0) {
                return -1;
            }
            out[j++] = (char)((hi << 4) | lo);
            i += 2;
        } else {
            out[j++] = in[i];
        }
    }
    out[j] = '\0';
    return 0;
}

static int is_safe_filename(const char *name) {
    const char *p;
    if (name[0] == '\0' || name[0] == '.') {
        return 0;
    }
    for (p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-')) {
            return 0;
        }
        if (p[0] == '.' && p[1] == '.') {
            return 0;
        }
    }
    return 1;
}

static void send_all(sock_t fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = sock_send(fd, buf + sent, len - sent);
        if (n <= 0) {
            return;
        }
        sent += (size_t)n;
    }
}

static void http_reply_c(sock_t fd, int code, const char *status,
                         const char *content_type, const char *body) {
    char header[512];
    int n = snprintf(header, sizeof(header),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     code, status, content_type, strlen(body));
    if (n > 0) {
        send_all(fd, header, (size_t)n);
        send_all(fd, body, strlen(body));
    }
}

static void http_reply(sock_t fd, int code, const char *status, const char *body) {
    http_reply_c(fd, code, status, "text/plain; charset=utf-8", body);
}

static void http_reply_html(sock_t fd, int code, const char *status,
                            const char *body) {
    http_reply_c(fd, code, status, "text/html; charset=utf-8", body);
}

static const char upload_form_html[] =
    "<!DOCTYPE html>\n"
    "<html lang=\"pt-BR\">\n"
    "<head>\n"
    "<meta charset=\"utf-8\">\n"
    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
    "<title>miniapisound — upload</title>\n"
    "<style>\n"
    "body{font-family:system-ui,sans-serif;max-width:28rem;margin:2rem auto;padding:0 "
    "1rem;}\n"
    "input[type=file]{display:block;margin:.75rem 0;}\n"
    "button{padding:.5rem 1rem;cursor:pointer;}\n"
    "</style>\n"
    "</head>\n"
    "<body>\n"
    "<h1>Enviar áudio</h1>\n"
    "<form method=\"post\" action=\"/upload\" enctype=\"multipart/form-data\">\n"
    "<label for=\"file\">Arquivo</label>\n"
    "<input id=\"file\" name=\"file\" type=\"file\" accept=\"audio/*,.mp3,.wav,.ogg,"
    ".flac,.m4a,.aac,.opus\" required>\n"
    "<button type=\"submit\">Enviar</button>\n"
    "</form>\n"
    "<p><a href=\"/health\">health</a></p>\n"
    "</body>\n"
    "</html>\n";

#ifndef _WIN32
static int sink_is_unusable(const char *name) {
    return strcasestr(name, "loopback") || strcasestr(name, "aloop") ||
           strcasestr(name, "microphone") || strcasestr(name, "input");
}

static int sink_is_preferred(const char *name) {
    return strcasestr(name, "USB_Audio") || strcasestr(name, "iec958") ||
           strcasestr(name, "analog-stereo") || strcasestr(name, "hdmi");
}
#endif

static void pick_pulse_sink(char *out, size_t out_sz) {
    out[0] = '\0';
#ifdef _WIN32
    (void)out_sz;
#else
    {
        const char *env = getenv("PULSE_SINK");
        FILE *fp;
        char line[512];
        char fallback[256] = "";

        if (env && env[0]) {
            snprintf(out, out_sz, "%s", env);
            return;
        }

        fp = popen("pactl list short sinks 2>/dev/null", "r");
        if (!fp) {
            return;
        }

        while (fgets(line, sizeof(line), fp)) {
            char name[256];
            if (sscanf(line, "%*s %255s", name) != 1) {
                continue;
            }
            if (sink_is_unusable(name)) {
                continue;
            }
            if (sink_is_preferred(name)) {
                snprintf(out, out_sz, "%s", name);
                pclose(fp);
                return;
            }
            if (!fallback[0]) {
                snprintf(fallback, sizeof(fallback), "%s", name);
            }
        }
        pclose(fp);
        if (fallback[0]) {
            snprintf(out, out_sz, "%s", fallback);
        }
    }
#endif
}

#ifdef _WIN32
static int spawn_detached(char *cmdline) {
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessA(NULL, cmdline, NULL, NULL, FALSE,
                        DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi)) {
        return -1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

static int play_file(const char *path, const char *sink, int volume) {
    char abs[PATH_MAX_LEN];
    char quoted[PATH_MAX_LEN + 8];
    char cmd[PATH_MAX_LEN + 256];
    DWORD n;
    int scale;
    (void)sink;
    if (strchr(path, '"') != NULL) {
        return -1;
    }
    n = GetFullPathNameA(path, (DWORD)sizeof(abs), abs, NULL);
    if (n == 0 || n >= (DWORD)sizeof(abs)) {
        return -1;
    }
    snprintf(quoted, sizeof(quoted), "\"%s\"", abs);

    if (volume >= 0) {
        snprintf(cmd, sizeof(cmd), "mpv --no-video --really-quiet --volume=%d %s",
                 volume, quoted);
        if (spawn_detached(cmd) == 0) {
            fprintf(stderr, "play %s sink=(system default) volume=%d\n", path, volume);
            return 0;
        }
        snprintf(cmd, sizeof(cmd),
                 "ffplay -nodisp -autoexit -loglevel error -volume %d %s", volume,
                 quoted);
        if (spawn_detached(cmd) == 0) {
            fprintf(stderr, "play %s sink=(system default) volume=%d\n", path, volume);
            return 0;
        }
        scale = (int)((volume * 32768L) / 100);
        snprintf(cmd, sizeof(cmd), "mpg123 -q -f %d %s", scale, quoted);
        if (spawn_detached(cmd) == 0) {
            fprintf(stderr, "play %s sink=(system default) volume=%d\n", path, volume);
            return 0;
        }
    } else {
        snprintf(cmd, sizeof(cmd), "mpv --no-video --really-quiet %s", quoted);
        if (spawn_detached(cmd) == 0) {
            fprintf(stderr, "play %s sink=(system default) volume=default\n", path);
            return 0;
        }
        snprintf(cmd, sizeof(cmd), "ffplay -nodisp -autoexit -loglevel error %s",
                 quoted);
        if (spawn_detached(cmd) == 0) {
            fprintf(stderr, "play %s sink=(system default) volume=default\n", path);
            return 0;
        }
        snprintf(cmd, sizeof(cmd), "mpg123 -q %s", quoted);
        if (spawn_detached(cmd) == 0) {
            fprintf(stderr, "play %s sink=(system default) volume=default\n", path);
            return 0;
        }
    }

    snprintf(cmd, sizeof(cmd), "cmd.exe /c start \"\" %s", quoted);
    if (spawn_detached(cmd) == 0) {
        if (volume >= 0) {
            fprintf(stderr, "play %s sink=(system default) volume=%d\n", path, volume);
        } else {
            fprintf(stderr, "play %s sink=(system default) volume=default\n", path);
        }
        return 0;
    }
    return -1;
}
#else
static int play_file(const char *path, const char *sink, int volume) {
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid > 0) {
        if (volume >= 0) {
            fprintf(stderr, "play %s sink=%s volume=%d pid=%d\n", path,
                    sink[0] ? sink : "(default)", volume, (int)pid);
        } else {
            fprintf(stderr, "play %s sink=%s volume=default pid=%d\n", path,
                    sink[0] ? sink : "(default)", (int)pid);
        }
        return 0;
    }

    if (setsid() < 0) {
        _exit(1);
    }

    if (sink[0]) {
        setenv("PULSE_SINK", sink, 1);
    }

    {
        int nullfd = open("/dev/null", O_RDWR);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            dup2(nullfd, STDOUT_FILENO);
            if (nullfd > 2) {
                close(nullfd);
            }
        }
        {
            int fd;
            for (fd = 3; fd < 256; fd++) {
                close(fd);
            }
        }
    }

    if (volume >= 0) {
        char vol_mpv[32];
        char vol_mpg[32];
        char vol_ff[16];
        int scale = (int)((volume * 32768L) / 100);
        snprintf(vol_mpv, sizeof(vol_mpv), "--volume=%d", volume);
        snprintf(vol_mpg, sizeof(vol_mpg), "%d", scale);
        snprintf(vol_ff, sizeof(vol_ff), "%d", volume);
        execl("/usr/bin/mpv", "mpv", "--no-video", "--really-quiet", vol_mpv, path,
              (char *)NULL);
        execl("/usr/bin/mpg123", "mpg123", "-q", "-f", vol_mpg, path, (char *)NULL);
        execl("/usr/bin/ffplay", "ffplay", "-nodisp", "-autoexit", "-loglevel",
              "error", "-volume", vol_ff, path, (char *)NULL);
    } else {
        execl("/usr/bin/mpv", "mpv", "--no-video", "--really-quiet", path,
              (char *)NULL);
        execl("/usr/bin/mpg123", "mpg123", "-q", path, (char *)NULL);
        execl("/usr/bin/ffplay", "ffplay", "-nodisp", "-autoexit", "-loglevel",
              "error", path, (char *)NULL);
    }
    _exit(127);
}
#endif

static const char *query_value(const char *query, const char *key, char *out,
                               size_t out_sz) {
    size_t key_len = strlen(key);
    const char *p = query;
    while (p && *p) {
        const char *amp = strchr(p, '&');
        size_t part_len = amp ? (size_t)(amp - p) : strlen(p);
        if (part_len > key_len && strncmp(p, key, key_len) == 0 &&
            p[key_len] == '=') {
            size_t val_len = part_len - key_len - 1;
            if (val_len + 1 > out_sz) {
                return NULL;
            }
            memcpy(out, p + key_len + 1, val_len);
            out[val_len] = '\0';
            return out;
        }
        p = amp ? amp + 1 : NULL;
    }
    return NULL;
}

static int parse_volume(const char *s, int *out) {
    char *end = NULL;
    long v;
    if (!s || s[0] == '\0') {
        return -1;
    }
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < 0 || v > 100) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

static int has_audio_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    const char *ext;
    if (!dot || dot == name || dot[1] == '\0') {
        return 0;
    }
    ext = dot + 1;
    return strcasecmp(ext, "mp3") == 0 || strcasecmp(ext, "wav") == 0 ||
           strcasecmp(ext, "ogg") == 0 || strcasecmp(ext, "flac") == 0 ||
           strcasecmp(ext, "m4a") == 0 || strcasecmp(ext, "aac") == 0 ||
           strcasecmp(ext, "opus") == 0;
}

static int header_value(const char *msg, size_t header_len, const char *key,
                        char *out, size_t out_sz) {
    size_t key_len = strlen(key);
    size_t i = 0;
    while (i < header_len && msg[i] != '\n') {
        i++;
    }
    if (i >= header_len) {
        return -1;
    }
    i++;
    while (i < header_len) {
        size_t line;
        size_t line_len;
        if (i + 1 < header_len && msg[i] == '\r' && msg[i + 1] == '\n') {
            return -1;
        }
        line = i;
        while (i + 1 < header_len && !(msg[i] == '\r' && msg[i + 1] == '\n')) {
            i++;
        }
        if (i + 1 >= header_len) {
            return -1;
        }
        line_len = i - line;
        if (line_len > key_len && strncasecmp(msg + line, key, key_len) == 0 &&
            msg[line + key_len] == ':') {
            size_t v = line + key_len + 1;
            size_t val_len;
            while (v < line + line_len && (msg[v] == ' ' || msg[v] == '\t')) {
                v++;
            }
            val_len = (line + line_len) - v;
            while (val_len > 0 &&
                   (msg[v + val_len - 1] == ' ' || msg[v + val_len - 1] == '\t')) {
                val_len--;
            }
            if (val_len + 1 > out_sz) {
                return -1;
            }
            memcpy(out, msg + v, val_len);
            out[val_len] = '\0';
            return 0;
        }
        i += 2;
    }
    return -1;
}

static int read_headers(sock_t cfd, char *buf, size_t buf_sz, size_t *total,
                        size_t *header_len) {
    size_t n = 0;
    while (n + 1 < buf_sz) {
        size_t i;
        ssize_t r = sock_recv(cfd, buf + n, buf_sz - 1 - n);
        if (r < 0) {
            if (sock_intr()) {
                continue;
            }
            return -1;
        }
        if (r == 0) {
            break;
        }
        n += (size_t)r;
        for (i = 0; i + 3 < n; i++) {
            if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' &&
                buf[i + 3] == '\n') {
                buf[n] = '\0';
                *total = n;
                *header_len = i + 2;
                return 0;
            }
        }
    }
    return -1;
}

static int write_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
#ifdef _WIN32
        unsigned int chunk = (unsigned int)(len - off);
        int n;
        if (chunk > 32768u) {
            chunk = 32768u;
        }
        n = _write(fd, buf + off, chunk);
#else
        ssize_t n = write(fd, buf + off, len - off);
#endif
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int read_full_body(sock_t cfd, const char *initial, size_t initial_len,
                          long content_length, unsigned char **out,
                          size_t *out_len) {
    size_t need;
    unsigned char *buf;
    size_t got = 0;
    if (content_length < 0 || content_length > MAX_UPLOAD) {
        return -1;
    }
    need = (size_t)content_length;
    buf = (unsigned char *)malloc(need);
    if (!buf) {
        return -1;
    }
    if (initial_len > 0) {
        size_t take = initial_len;
        if (take > need) {
            take = need;
        }
        memcpy(buf, initial, take);
        got = take;
    }
    while (got < need) {
        size_t chunk = need - got;
        ssize_t r;
        if (chunk > 8192) {
            chunk = 8192;
        }
        r = sock_recv(cfd, buf + got, chunk);
        if (r < 0) {
            if (sock_intr()) {
                continue;
            }
            free(buf);
            return -1;
        }
        if (r == 0) {
            free(buf);
            return -1;
        }
        got += (size_t)r;
    }
    *out = buf;
    *out_len = got;
    return 0;
}

static int multipart_boundary(const char *ctype, char *boundary, size_t bsz) {
    const char *p = strcasestr(ctype, "boundary=");
    size_t j = 0;
    if (!p) {
        return -1;
    }
    p += 9;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && j + 1 < bsz) {
            boundary[j++] = *p++;
        }
        if (*p != '"') {
            return -1;
        }
    } else {
        while (*p && *p != ';' && *p != ' ' && *p != '\t' && j + 1 < bsz) {
            boundary[j++] = *p++;
        }
    }
    boundary[j] = '\0';
    return j > 0 ? 0 : -1;
}

static int extract_filename_from_part(const unsigned char *hdr, size_t hdr_len,
                                      char *out, size_t out_sz) {
    char line[512];
    size_t i = 0;
    while (i < hdr_len) {
        size_t line_end = i;
        size_t ll;
        while (line_end + 1 < hdr_len &&
               !(hdr[line_end] == '\r' && hdr[line_end + 1] == '\n')) {
            line_end++;
        }
        ll = line_end - i;
        if (ll >= sizeof(line)) {
            ll = sizeof(line) - 1;
        }
        memcpy(line, hdr + i, ll);
        line[ll] = '\0';

        if (strncasecmp(line, "Content-Disposition:", 20) == 0) {
            const char *fn = strcasestr(line, "filename=");
            char raw[256];
            size_t rj = 0;
            size_t k;
            const char *base;
            if (!fn) {
                return -1;
            }
            fn += 9;
            if (*fn == '"') {
                fn++;
                while (*fn && *fn != '"' && rj + 1 < sizeof(raw)) {
                    raw[rj++] = *fn++;
                }
            } else if (*fn == '\'') {
                fn++;
                while (*fn && *fn != '\'' && rj + 1 < sizeof(raw)) {
                    raw[rj++] = *fn++;
                }
            } else {
                while (*fn && *fn != ';' && *fn != ' ' && *fn != '\t' &&
                       rj + 1 < sizeof(raw)) {
                    raw[rj++] = *fn++;
                }
            }
            raw[rj] = '\0';
            if (rj == 0) {
                return -1;
            }
            base = raw;
            for (k = 0; raw[k]; k++) {
                if (raw[k] == '/' || raw[k] == '\\') {
                    base = raw + k + 1;
                }
            }
            if (snprintf(out, out_sz, "%s", base) >= (int)out_sz) {
                return -1;
            }
            return 0;
        }
        if (line_end + 1 >= hdr_len) {
            break;
        }
        i = line_end + 2;
    }
    return -1;
}

static int save_multipart_upload(unsigned char *body, size_t body_len,
                                 const char *boundary, const char *dest,
                                 char *filename, size_t filename_sz) {
    char delim[128];
    char search[140];
    int dn;
    int sn;
    size_t delim_len;
    size_t search_len;
    size_t off = 0;

    dn = snprintf(delim, sizeof(delim), "--%s", boundary);
    if (dn < 0 || (size_t)dn >= sizeof(delim)) {
        return -1;
    }
    delim_len = (size_t)dn;

    sn = snprintf(search, sizeof(search), "\r\n--%s", boundary);
    if (sn < 0 || (size_t)sn >= sizeof(search)) {
        return -1;
    }
    search_len = (size_t)sn;
    (void)delim_len;

    if (body_len >= delim_len + 2 && memcmp(body, "--", 2) == 0) {
        unsigned char *line_end =
            (unsigned char *)memmem(body, body_len, (const unsigned char *)"\r\n", 2);
        if (!line_end) {
            return -1;
        }
        off = (size_t)(line_end - body) + 2;
    }

    while (off < body_len) {
        unsigned char *hdr_end =
            (unsigned char *)memmem(body + off, body_len - off,
                                    (const unsigned char *)"\r\n\r\n", 4);
        size_t hdr_len;
        char part_name[256];
        unsigned char *next;
        if (!hdr_end) {
            return -1;
        }
        hdr_len = (size_t)(hdr_end - (body + off));

        if (extract_filename_from_part(body + off, hdr_len, part_name,
                                       sizeof(part_name)) == 0) {
            size_t data_start = (size_t)(hdr_end - body) + 4;
            unsigned char *data_end =
                (unsigned char *)memmem(body + data_start, body_len - data_start,
                                        (const unsigned char *)search, search_len);
            size_t data_len;
            int fd;
            if (!data_end) {
                char closeb[132];
                int cn = snprintf(closeb, sizeof(closeb), "\r\n--%s--", boundary);
                if (cn < 0) {
                    return -1;
                }
                data_end = (unsigned char *)memmem(body + data_start,
                                                   body_len - data_start,
                                                   (const unsigned char *)closeb,
                                                   (size_t)cn);
                if (!data_end) {
                    return -1;
                }
            }
            data_len = (size_t)(data_end - (body + data_start));
            if (!is_safe_filename(part_name) || !has_audio_ext(part_name)) {
                return -1;
            }
            if (snprintf(filename, filename_sz, "%s", part_name) >=
                (int)filename_sz) {
                return -1;
            }
            fd = file_open_write(dest);
            if (fd < 0) {
                return -1;
            }
            if (write_all(fd, (const char *)body + data_start, data_len) != 0) {
                file_close(fd);
                file_unlink(dest);
                return -1;
            }
            if (file_sync(fd) != 0) {
                file_close(fd);
                file_unlink(dest);
                return -1;
            }
            file_close(fd);
            return 0;
        }

        next = (unsigned char *)memmem(body + off, body_len - off,
                                       (const unsigned char *)search, search_len);
        if (!next) {
            break;
        }
        off = (size_t)(next - body) + search_len;
        if (off + 2 <= body_len && body[off] == '-' && body[off + 1] == '-') {
            break;
        }
    }
    return -1;
}

static int save_upload(sock_t cfd, const char *initial, size_t initial_len,
                       long content_length, const char *dest) {
    char tmp[PATH_MAX_LEN];
    int nw = snprintf(tmp, sizeof(tmp), "%s/.up.%d.tmp", media_dir, proc_id());
    int fd;
    long remaining;
    char buf[8192];
    if (nw < 0 || (size_t)nw >= sizeof(tmp)) {
        return -1;
    }

    fd = file_open_write(tmp);
    if (fd < 0) {
        return -1;
    }

    remaining = content_length;
    if (initial_len > 0) {
        size_t take = initial_len;
        if ((long)take > remaining) {
            take = (size_t)remaining;
        }
        if (write_all(fd, initial, take) != 0) {
            file_close(fd);
            file_unlink(tmp);
            return -1;
        }
        remaining -= (long)take;
    }

    while (remaining > 0) {
        size_t chunk = sizeof(buf);
        ssize_t r;
        if ((long)chunk > remaining) {
            chunk = (size_t)remaining;
        }
        r = sock_recv(cfd, buf, chunk);
        if (r < 0) {
            if (sock_intr()) {
                continue;
            }
            file_close(fd);
            file_unlink(tmp);
            return -1;
        }
        if (r == 0) {
            file_close(fd);
            file_unlink(tmp);
            return -1;
        }
        if (write_all(fd, buf, (size_t)r) != 0) {
            file_close(fd);
            file_unlink(tmp);
            return -1;
        }
        remaining -= r;
    }

    if (file_sync(fd) != 0) {
        file_close(fd);
        file_unlink(tmp);
        return -1;
    }
    if (file_close(fd) != 0) {
        file_unlink(tmp);
        return -1;
    }
    if (file_rename_replace(tmp, dest) != 0) {
        file_unlink(tmp);
        return -1;
    }
    return 0;
}

static int resolve_audio_name(sock_t cfd, const char *query, char *full,
                              size_t full_sz, char *filename, size_t filename_sz,
                              int require_audio_ext) {
    char raw_file[256];
    int m;
    if (!query_value(query, "file", raw_file, sizeof(raw_file))) {
        http_reply(cfd, 400, "Bad Request", "missing file=\n");
        return -1;
    }

    if (url_decode(raw_file, filename, filename_sz) != 0 ||
        !is_safe_filename(filename) ||
        (require_audio_ext && !has_audio_ext(filename))) {
        http_reply(cfd, 400, "Bad Request", "invalid file name\n");
        return -1;
    }

    m = snprintf(full, full_sz, "%s/%s", media_dir, filename);
    if (m < 0 || (size_t)m >= full_sz) {
        http_reply(cfd, 400, "Bad Request", "path too long\n");
        return -1;
    }
    return 0;
}

static void handle_client(sock_t cfd) {
    char req[HDR_BUF];
    size_t total = 0;
    size_t header_len = 0;
    char method[8] = {0};
    char target[1024] = {0};
    char *qmark;
    char path[512];
    char query[512] = {0};

    sock_set_rcvtimeo(cfd, 30);

    if (read_headers(cfd, req, sizeof(req), &total, &header_len) != 0) {
        http_reply(cfd, 400, "Bad Request", "bad request\n");
        return;
    }

    if (sscanf(req, "%7s %1023s", method, target) != 2) {
        http_reply(cfd, 400, "Bad Request", "bad request\n");
        return;
    }

    if (strcmp(method, "GET") != 0 && strcmp(method, "POST") != 0) {
        http_reply(cfd, 405, "Method Not Allowed", "use GET or POST\n");
        return;
    }

    qmark = strchr(target, '?');
    if (qmark) {
        size_t path_len = (size_t)(qmark - target);
        if (path_len >= sizeof(path)) {
            http_reply(cfd, 414, "URI Too Long", "uri too long\n");
            return;
        }
        memcpy(path, target, path_len);
        path[path_len] = '\0';
        strncpy(query, qmark + 1, sizeof(query) - 1);
    } else {
        strncpy(path, target, sizeof(path) - 1);
        path[sizeof(path) - 1] = '\0';
    }

    if (strcmp(path, "/health") == 0 || strcmp(path, "/") == 0) {
        if (strcmp(method, "GET") != 0) {
            http_reply(cfd, 405, "Method Not Allowed", "use GET\n");
            return;
        }
        http_reply(cfd, 200, "OK", "ok\n");
        return;
    }

    if (strcmp(path, "/upload") == 0) {
        char len_buf[32];
        char *end;
        long content_length;
        size_t body_off;
        size_t initial_len;
        char ctype[256];
        char boundary[128];
        int is_multipart;
        char filename[256];
        char full[PATH_MAX_LEN];

        if (strcmp(method, "GET") == 0) {
            http_reply_html(cfd, 200, "OK", upload_form_html);
            return;
        }
        if (strcmp(method, "POST") != 0) {
            http_reply(cfd, 405, "Method Not Allowed", "use GET or POST\n");
            return;
        }

        if (header_value(req, header_len, "Content-Length", len_buf,
                         sizeof(len_buf)) != 0) {
            http_reply(cfd, 411, "Length Required", "missing Content-Length\n");
            return;
        }
        end = NULL;
        errno = 0;
        content_length = strtol(len_buf, &end, 10);
        if (errno != 0 || end == len_buf || *end != '\0' || content_length < 0) {
            http_reply(cfd, 400, "Bad Request", "invalid Content-Length\n");
            return;
        }
        if (content_length == 0) {
            http_reply(cfd, 400, "Bad Request", "empty body\n");
            return;
        }
        if (content_length > MAX_UPLOAD) {
            http_reply(cfd, 413, "Payload Too Large", "file too large\n");
            return;
        }

        body_off = header_len + 2;
        initial_len = total > body_off ? total - body_off : 0;

        is_multipart =
            header_value(req, header_len, "Content-Type", ctype, sizeof(ctype)) ==
                0 &&
            strncasecmp(ctype, "multipart/form-data", 19) == 0 &&
            multipart_boundary(ctype, boundary, sizeof(boundary)) == 0;

        if (is_multipart) {
            unsigned char *body = NULL;
            size_t body_len = 0;
            char tmp[PATH_MAX_LEN];
            int tw;
            int m;
            struct stat st;
            long saved_bytes;
            char html[768];

            if (read_full_body(cfd, req + body_off, initial_len, content_length,
                               &body, &body_len) != 0) {
                http_reply(cfd, 500, "Internal Server Error", "read body failed\n");
                return;
            }
            tw = snprintf(tmp, sizeof(tmp), "%s/.up.%d.tmp", media_dir, proc_id());
            if (tw < 0 || (size_t)tw >= sizeof(tmp)) {
                free(body);
                http_reply(cfd, 500, "Internal Server Error", "path error\n");
                return;
            }
            filename[0] = '\0';
            if (save_multipart_upload(body, body_len, boundary, tmp, filename,
                                      sizeof(filename)) != 0) {
                free(body);
                file_unlink(tmp);
                http_reply_html(
                    cfd, 400, "Bad Request",
                    "<!DOCTYPE html><html><body><p>Arquivo inválido ou sem "
                    "extensão de áudio.</p><p><a href=\"/upload\">Voltar</a></"
                    "p></body></html>");
                return;
            }
            free(body);

            m = snprintf(full, sizeof(full), "%s/%s", media_dir, filename);
            if (m < 0 || (size_t)m >= sizeof(full) ||
                file_rename_replace(tmp, full) != 0) {
                file_unlink(tmp);
                http_reply_html(cfd, 500, "Internal Server Error",
                                "<!DOCTYPE html><html><body><p>Falha ao "
                                "salvar.</p><p><a href=\"/upload\">Voltar</a></"
                                "p></body></html>");
                return;
            }

            saved_bytes = content_length;
            if (stat(full, &st) == 0) {
                saved_bytes = (long)st.st_size;
            }

            snprintf(html, sizeof(html),
                     "<!DOCTYPE html>\n"
                     "<html lang=\"pt-BR\">\n"
                     "<head><meta charset=\"utf-8\"><title>Enviado</title></"
                     "head>\n"
                     "<body>\n"
                     "<p>Salvo: <strong>%s</strong> (%ld bytes)</p>\n"
                     "<p><a href=\"/upload\">Enviar outro</a> · "
                     "<a href=\"/play?file=%s\">Tocar</a></p>\n"
                     "</body></html>\n",
                     filename, saved_bytes, filename);
            http_reply_html(cfd, 200, "OK", html);
            return;
        }

        if (resolve_audio_name(cfd, query, full, sizeof(full), filename,
                               sizeof(filename), 1) != 0) {
            return;
        }

        if (save_upload(cfd, req + body_off, initial_len, content_length, full) !=
            0) {
            http_reply(cfd, 500, "Internal Server Error", "failed to save file\n");
            return;
        }

        {
            char body[512];
            snprintf(body, sizeof(body), "saved %s\nbytes=%ld\n", filename,
                     content_length);
            http_reply(cfd, 200, "OK", body);
        }
        return;
    }

    if (strcmp(path, "/play") != 0) {
        http_reply(cfd, 404, "Not Found", "not found\n");
        return;
    }
    if (strcmp(method, "GET") != 0) {
        http_reply(cfd, 405, "Method Not Allowed", "use GET\n");
        return;
    }

    {
        char filename[256];
        char full[PATH_MAX_LEN];
        int volume = -1;
        char raw_volume[32];
        struct stat st;
        char sink[256];
        char body[512];
        const char *dev_label;

        if (resolve_audio_name(cfd, query, full, sizeof(full), filename,
                               sizeof(filename), 0) != 0) {
            return;
        }

        if (query_value(query, "volume", raw_volume, sizeof(raw_volume))) {
            char decoded[32];
            if (url_decode(raw_volume, decoded, sizeof(decoded)) != 0 ||
                parse_volume(decoded, &volume) != 0) {
                http_reply(cfd, 400, "Bad Request", "volume must be 0-100\n");
                return;
            }
        }

        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) {
            http_reply(cfd, 404, "Not Found", "file not found\n");
            return;
        }

        pick_pulse_sink(sink, sizeof(sink));
        if (play_file(full, sink, volume) != 0) {
            http_reply(cfd, 500, "Internal Server Error",
                       "failed to start player\n");
            return;
        }

#ifdef _WIN32
        dev_label = "(system default)";
#else
        dev_label = sink[0] ? sink : "(pulse default)";
#endif
        if (volume >= 0) {
            snprintf(body, sizeof(body), "playing %s\nsink=%s\nvolume=%d\n",
                     filename, sink[0] ? sink : dev_label, volume);
        } else {
            snprintf(body, sizeof(body), "playing %s\nsink=%s\nvolume=default\n",
                     filename, sink[0] ? sink : dev_label);
        }
        http_reply(cfd, 200, "OK", body);
    }
}

int main(int argc, char **argv) {
    int port = DEFAULT_PORT;
    sock_t sfd;
    int yes = 1;
    struct sockaddr_in addr;

    if (argc > 1) {
        port = atoi(argv[1]);
        if (port <= 0 || port > 65535) {
            fprintf(stderr, "invalid port\n");
            return 1;
        }
    }
    if (argc > 2) {
        media_dir = argv[2];
    }

    if (sock_init() != 0) {
        fprintf(stderr, "socket init failed\n");
        return 1;
    }

#ifndef _WIN32
    signal(SIGCHLD, reap_children);
    signal(SIGPIPE, SIG_IGN);
#endif

    sfd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sfd == SOCK_INVALID) {
        sock_perror("socket");
        return 1;
    }
#ifndef _WIN32
    fcntl(sfd, F_SETFD, FD_CLOEXEC);
#endif

#ifdef _WIN32
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
#else
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#endif

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        sock_perror("bind");
        sock_close(sfd);
        return 1;
    }
    if (listen(sfd, BACKLOG) < 0) {
        sock_perror("listen");
        sock_close(sfd);
        return 1;
    }

    fprintf(stderr, "listening on http://0.0.0.0:%d  media=%s\n", port, media_dir);
    fprintf(stderr, "GET /play?file=g.mp3&volume=50\n");
    fprintf(stderr, "GET  /upload  (form HTML)\n");
    fprintf(stderr, "POST /upload  multipart/form-data ou ?file=name.mp3\n");

    for (;;) {
        sock_t cfd = accept(sfd, NULL, NULL);
        if (cfd == SOCK_INVALID) {
#ifdef _WIN32
            if (WSAGetLastError() == WSAEINTR) {
                continue;
            }
#else
            if (errno == EINTR) {
                continue;
            }
#endif
            sock_perror("accept");
            continue;
        }
#ifndef _WIN32
        fcntl(cfd, F_SETFD, FD_CLOEXEC);
#endif
        handle_client(cfd);
        sock_close(cfd);
    }
}
