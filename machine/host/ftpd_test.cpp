/* SPDX-License-Identifier: GPL-2.0-or-later
 * pi/ftpserver.cpp on a PC, for ftpd_test.py: FOLDER PORT PASSWORD. FOLDER has
 * the drives as folders SD, Temp, USB0. Data ports as on the RAD. */
#include <winsock2.h>
#include <windows.h>
#include <filesystem>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include "../pi/ftpserver.h"
namespace fs = std::filesystem;
static SOCKET lis[1 + FTPD_SESSIONS], so[FTPD_SESSIONS * 2]; static int st[FTPD_SESSIONS * 2];
static bool nl(unsigned l, uint16_t p)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0); sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(p); a.sin_addr.s_addr = inet_addr("127.0.0.1"); u_long on = 1;
    if (bind(s, (sockaddr *)&a, sizeof a) || listen(s, 5)) { closesocket(s); return false; }
    ioctlsocket(s, FIONBIO, &on); lis[l] = s; return true;
}
static bool na(unsigned l, unsigned h) { SOCKET s = accept(lis[l], nullptr, nullptr); if (s == INVALID_SOCKET) return false; u_long on = 1; ioctlsocket(s, FIONBIO, &on); so[h] = s; st[h] = 1; return true; }
static void no(unsigned h, const char *ip, uint16_t p)
{
    so[h] = socket(AF_INET, SOCK_STREAM, 0); sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(p); a.sin_addr.s_addr = inet_addr(ip);
    st[h] = connect(so[h], (sockaddr *)&a, sizeof a) ? -1 : 1; u_long on = 1; ioctlsocket(so[h], FIONBIO, &on);
}
static int nr(unsigned h, uint8_t *b, unsigned n) { if (n < 1600) { puts("SMALL"); exit(3); } const int r = recv(so[h], (char *)b, int(n), 0); return r > 0 ? r : !r ? -1 : WSAGetLastError() == WSAEWOULDBLOCK ? 0 : -2; }
static int ns(unsigned h, const uint8_t *b, unsigned n) { const int r = send(so[h], (const char *)b, int(n), 0); return r >= 0 ? r : WSAGetLastError() == WSAEWOULDBLOCK ? 0 : -1; }
static const FtpdNet net = { nl, [](unsigned l) { closesocket(lis[l]); }, na, no, [](unsigned h) { return st[h]; }, nr, ns, [](unsigned) { return 0u; },
    [](unsigned h) { closesocket(so[h]); }, [](unsigned h, char ip[16]) { sockaddr_in a; int n = sizeof a; if (getpeername(so[h], (sockaddr *)&a, &n)) return false; snprintf(ip, 16, "%s", inet_ntoa(a.sin_addr)); return true; },
    [](uint8_t ip[4]) { ip[0] = 127; ip[1] = ip[2] = 0; ip[3] = 1; }, []() -> uint32_t { return GetTickCount(); } };
static std::string root; static uint64_t room = ~0ull; static int open_files;
static fs::path real(const char *p) { std::string s = p; const size_t c = s.find(':'); return fs::u8path(root + "/" + s.substr(0, c) + s.substr(c + 1)); }
struct Files : FtpdFiles {
    FILE *f[FTPD_SESSIONS]; fs::path to[FTPD_SESSIONS], part[FTPD_SESSIONS]; fs::directory_iterator d[FTPD_SESSIONS];
    static void fill(const fs::path &p, FtpdEntry *e)
    {
        std::error_code c; memset(e, 0, sizeof *e); snprintf(e->name, sizeof e->name, "%s", p.filename().u8string().c_str());
        e->folder = fs::is_directory(p, c); e->size = e->folder ? 0 : fs::file_size(p, c); e->local = e->utc = { 2026, 12, 25, 13, 14, 15 };
    }
    const char *drive(unsigned i) override { static const char *const n[] = { "Temp", "Flash", "SD", "USB0" }; return i < 4 ? n[i] : nullptr; }
    int stat(const char *p, FtpdEntry *e) override { const fs::path r = real(p); std::error_code c; if (!fs::exists(r, c)) return 0; fill(r, e); return 1; }
    bool may_read(const char *p) override { return !strstr(p, "secret"); }
    bool may_change(const char *p, bool) override { return strncmp(p, "SD:/", 4) || strchr(p + 4, '/'); }
    const char *dir_open(unsigned s, const char *p) override { std::error_code c; d[s] = fs::directory_iterator(real(p), c); open_files++; return nullptr; }
    int dir_next(unsigned s, FtpdEntry *e) override { if (d[s] == fs::directory_iterator()) return 0; fill(d[s]->path(), e); ++d[s]; return 1; }
    void dir_close(unsigned) override { open_files--; }
    const char *read_open(unsigned s, const char *p, uint64_t at) override { f[s] = _wfopen(real(p).c_str(), L"rb"); if (!f[s]) return "cannot open"; fseek(f[s], long(at), SEEK_SET); open_files++; return nullptr; }
    int read(unsigned s, uint8_t *b, unsigned n) override { return int(fread(b, 1, n, f[s])); }
    void read_close(unsigned s) override { fclose(f[s]); open_files--; }
    const char *write_open(unsigned s, const char *p, bool fresh, uint64_t at) override
    {
        to[s] = real(p); part[s] = to[s]; if (fresh) part[s] += ".part";
        f[s] = _wfopen(part[s].c_str(), fresh ? L"wb" : L"r+b"); if (!f[s]) return "cannot write";
        if (!fresh) { fseek(f[s], long(at), SEEK_SET); _chsize(_fileno(f[s]), long(at)); }
        open_files++; return nullptr;
    }
    const char *write(unsigned s, const uint8_t *b, unsigned n) override { if (room < n) return "The drive is full."; room -= n; return fwrite(b, 1, n, f[s]) == n ? nullptr : "bad"; }
    const char *write_close(unsigned s, bool keep) override
    {
        std::error_code c; fclose(f[s]); open_files--;
        if (part[s] == to[s]) return nullptr;
        if (keep) { fs::remove(to[s], c); fs::rename(part[s], to[s], c); } else fs::remove(part[s], c);
        return c ? "cannot rename" : nullptr;
    }
    const char *make(const char *p) override { std::error_code c; return fs::create_directory(real(p), c) ? nullptr : "cannot make"; }
    const char *remove(const char *p) override { std::error_code c; return fs::remove(real(p), c) ? nullptr : "It is not empty, or write-protected."; }
    const char *rename(const char *a, const char *b) override { std::error_code c; fs::rename(real(a), real(b), c); return c ? "cannot" : nullptr; }
};
int main(int, char **a)
{
    WSADATA w; WSAStartup(0x202, &w); root = a[1]; if (getenv("ROOM")) room = strtoull(getenv("ROOM"), nullptr, 0);
    static Files files; static FtpServer s(net, files);
    puts("ready"); fflush(stdout);
    for (unsigned was = 0;;) {
        if (!s.step(true, a[3], uint16_t(atoi(a[2])))) {
            Sleep(1);
            if (!s.sessions() && was != unsigned(open_files) + 1) { printf("OPEN %d\n", open_files); fflush(stdout); was = unsigned(open_files) + 1; }
        }
    }
}
