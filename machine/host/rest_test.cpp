/* SPDX-License-Identifier: GPL-2.0-or-later
 * The REST API (pi/restapi.cpp) on the PC: a small web server on 127.0.0.1
 * with a pretended machine behind it, whose actions it prints.
 * rest_test PORT FOLDER [PASSWORD]: FOLDER has SD, Temp, USB0 ... as folders. */
#include "../pi/restapi.h"
#include <winsock2.h>
#include <sys/stat.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include <strings.h>
#include <string.h>

static std::string root;
static std::string real(const char *p) { std::string s = p; s.erase(s.find(':'), 1); return root + "/" + s; }
struct Fake : RestHost {
    UceSettings s, saved; uint8_t mem[65536] = {}; bool menu = false;
    RestDrive d[2] = {}; uint64_t keys = 0; unsigned joy[2] = {}; bool dirty = false;
    Fake() { uce_settings_default(&s); s.drive_emulated = 1; s.rest = 1; saved = s; for (int u = 0; u < 2; u++) { d[u].number = 8 + u; d[u].type = 1541; strcpy(d[u].rom, "Missing"); d[u].on = !u; } }
    void info(RestInfo *i) override { i->version = "3.14"; strcpy(i->mac, "02:00:00:AB:CD:EF"); }
    const UceSettings &settings() override { return s; }
    RestResult apply(const UceSettings &n) override { s = n; printf("apply turbo %d mode %d reu %d drive %d/%d %d/%d sid2 %x\n", s.turbo, s.turbo_mode, s.reu_kb, s.drive_emulated, s.drive_number, s.drive2, s.drive2_number, s.sid2_addr); d[0].number = s.drive_number; d[1].number = s.drive2_number; return REST_OK; }
    bool save_settings() override { saved = s; printf("save\n"); return true; }
    bool stored_settings(UceSettings *t) override { *t = saved; return true; }
    int stat(const char *p, RestFile *f) override
    {
        struct ::stat st; const std::string r = real(p);
        *f = RestFile();
        if (::stat(r.c_str(), &st)) { const std::string up = r.substr(0, r.rfind('/')); return ::stat(up.c_str(), &st) ? 2 : 1; }
        f->folder = (st.st_mode & S_IFDIR) != 0; f->size = f->folder ? 0 : st.st_size;
        strcpy(f->name, strrchr(p, '/') + 1);
        return 0;
    }
    bool may_read(const char *p) override { return !strstr(p, "network-key"); }
    bool may_change(const char *) override { return true; }
    uint8_t *read(const char *p, unsigned *n) override
    {
        FILE *f = fopen(real(p).c_str(), "rb"); if (!f) return nullptr;
        uint8_t *b = (uint8_t *)malloc(4 << 20); *n = (unsigned)fread(b, 1, 4 << 20, f); fclose(f); return b;
    }
    void release(uint8_t *b) override { free(b); }
    bool write(const char *p, const uint8_t *b, unsigned n) override
    {
        std::string r = real(p); _mkdir(r.substr(0, r.rfind('/')).c_str());
        FILE *f = fopen(r.c_str(), "wb"); if (!f) return false;
        fwrite(b, 1, n, f); fclose(f); printf("write %s %u\n", p, n); return true;
    }
    unsigned blank(bool d81, const char *name, uint8_t *) override { printf("blank %d %s\n", d81, name); return d81 ? 819200 : 174848; }
    RestResult read_mem(uint16_t a, uint8_t *o, unsigned n) override { memcpy(o, mem + a, n); return REST_OK; }
    RestResult write_mem(uint16_t a, const uint8_t *i, unsigned n) override { memcpy(mem + a, i, n); return REST_OK; }
    RestResult machine(int w) override { printf("machine %d\n", w); if (w == REST_MENU) menu = !menu; return REST_OK; }
    RestResult run(int w, const uint8_t *b, unsigned n, const char *p, unsigned song, char *err, unsigned en) override
    {
        printf("run %d %u bytes %02x%02x '%s' song %u\n", w, n, b[0], b[1], p, song);
        if (n < 3) { snprintf(err, en, "This is not a program."); return REST_BAD_FORMAT; }
        return REST_OK;
    }
    void drive(int u, RestDrive *o) override { *o = d[u]; }
    RestResult drive_do(int u, int w, char *, unsigned) override
    {
        printf("drive %d do %d\n", u, w);
        if (w == REST_REMOVE) { if (dirty) return REST_MODIFIED; d[u].disk = false; }
        if (w == REST_ON || w == REST_OFF) d[u].on = w == REST_ON;
        return REST_OK;
    }
    RestResult mount(int u, const uint8_t *, unsigned n, const char *p, int mode, char *err, unsigned en) override
    {
        printf("mount %d %u bytes '%s' mode %x\n", u, n, p, mode);
        if (n < 1000) { snprintf(err, en, "This is not a disk."); return REST_BAD_FORMAT; }
        d[u].disk = true; strcpy(d[u].path, p); strcpy(d[u].file, strrchr(p, '/') + 1); return REST_OK;
    }
    bool menu_screen(uint8_t *o) override { if (!menu) return false; memset(o, 'A', 1000); memset(o + 1000, 1, 1000); return true; }
    void hold(uint64_t k, unsigned a, unsigned b) override { keys = k; joy[0] = a; joy[1] = b; printf("hold %016llx %x %x\n", (unsigned long long)k, a, b); }
    void restore_key() override { printf("restore\n"); }
    void input(RestInput *i) override { i->keys = keys; i->joy[0] = joy[0]; i->joy[1] = joy[1]; i->restore = false; i->mouse = false; i->buttons = 0; }
    void heap(unsigned *f, unsigned *l, unsigned *t) override { *f = 5; *l = 4; *t = 9; }
    uint8_t debug_reg() override { return 0xa5; }
    RestResult stream(int which, const char *to) override { printf("stream %d %s\n", which, to ? to : "off"); return to && !strcmp(to, "bad:") ? REST_BAD_FORMAT : REST_OK; }
    void sleep(unsigned) override {}
    uint16_t to_unicode(uint8_t c) override { return c == 0x84 ? 0xe4 : '?'; }        /* a umlaut in code page 850 */
    uint8_t from_unicode(uint16_t c) override { return c == 0xe4 ? 0x84 : 0; }
};

static std::string field(const std::string &h, const char *n)
{
    for (size_t p = h.find("\r\n"); p != std::string::npos; p = h.find("\r\n", p + 2))
        if (!strncasecmp(h.c_str() + p + 2, n, strlen(n)) && h[p + 2 + strlen(n)] == ':') { size_t a = p + 3 + strlen(n); while (h[a] == ' ') a++; return h.substr(a, h.find("\r\n", a) - a); }
    return "";
}
static std::string filename(const std::string &h) { size_t p = h.find("filename=\""); return p == std::string::npos ? "" : h.substr(p + 10, h.find('"', p + 10) - p - 10); }

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    root = argv[2];
    static Fake f;
    if (argc > 3) snprintf(f.s.rest_password, sizeof f.s.rest_password, "%s", argv[3]);
    WSADATA w; WSAStartup(0x202, &w);
    const SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a = {}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons((u_short)atoi(argv[1]));
    if (bind(l, (sockaddr *)&a, sizeof a) || listen(l, 9)) return 1;
    for (;;) {
        const SOCKET c = accept(l, nullptr, nullptr);
        std::string in; char b[65536]; int n; size_t e; bool more = false;
        while ((e = in.find("\r\n\r\n")) == std::string::npos && (n = recv(c, b, sizeof b, 0)) > 0) in.append(b, n);
        if (e == std::string::npos) { closesocket(c); continue; }
        const std::string head = in.substr(0, e + 2); std::string body = in.substr(e + 4);
        const size_t len = atoi(field(head, "Content-Length").c_str());
        if (!field(head, "Expect").empty()) send(c, "HTTP/1.1 100 Continue\r\n\r\n", 25, 0);
        while (body.size() < len && (n = recv(c, b, sizeof b, 0)) > 0) body.append(b, n);
        (void)more;
        const std::string method = head.substr(0, head.find(' ')); const size_t u = method.size() + 1;
        const std::string uri = head.substr(u, head.find(' ', u) - u), type = field(head, "Content-Type"), pw = field(head, "X-Password"), org = field(head, "Origin"), host = field(head, "Host"), plain = type.substr(0, type.find(';'));
        static RestRequest q; memset(&q, 0, sizeof q);
        q.method = method == "PUT" ? REST_PUT : method == "POST" ? REST_POST : REST_GET;
        q.uri = uri.c_str(); q.password = pw.c_str(); q.origin = org.c_str(); q.host = host.c_str(); q.content_type = plain.c_str();
        std::vector<std::string> parts, names;
        if (plain == "multipart/form-data") {
            const std::string m = "--" + type.substr(type.find("boundary=") + 9);
            for (size_t p = body.find(m); p != std::string::npos; ) {
                const size_t x = body.find(m, p + 1); if (x == std::string::npos) break;
                const std::string s = body.substr(p, x - p); const size_t d = s.find("\r\n\r\n");
                names.push_back(filename(s.substr(0, d))); parts.push_back(s.substr(d + 4, s.size() - d - 6)); p = x;
            }
        } else if (!body.empty()) { parts.push_back(body); names.push_back(filename(field(head, "Content-Disposition"))); }
        for (size_t i = 0; i < parts.size() && i < 2; i++) { q.part[i].data = (const uint8_t *)parts[i].data(); q.part[i].len = (unsigned)parts[i].size(); snprintf(q.part[i].name, 128, "%s", names[i].c_str()); q.parts++; }
        static uint8_t out[131072]; RestAnswer r = {}; r.out = out; r.max = sizeof out;
        const bool ok = rest_handle(f, q, r);
        if (!ok) { r.status = 404; r.len = 0; r.type = "text/html"; r.header[0] = 0; }
        char h[400]; n = snprintf(h, sizeof h, "HTTP/1.1 %d X\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\n%s\r\n", r.status, r.type, r.len, r.header);
        send(c, h, n, 0); send(c, (char *)out, (int)r.len, 0); closesocket(c);
    }
}
