// BT4 Overdrive installer: turns YOUR copy of Dragon Ball Z: Budokai Tenkaichi 4 (PS2 disc image, B14 Rev2
// LATINO) into the files the Wii U port reads from the SD card.
//
// Copyright 2026 dotnginx. Licensed under the Apache License, Version 2.0 (see LICENSE).
//
//   bt4ov-installer [DISC.iso] [DESTINATION]
//
// With no arguments it asks for both: a file dialog (Windows; zenity or kdialog on Linux) or the terminal.
// Dragging the .iso onto the program also works. DESTINATION is the SD card's root, or any folder whose contents
// are later copied to the card's root.
//
// What it writes, under DESTINATION:
//   bt4/gamedata/pzs4us0.pak ... pzs4us3.pak   the disc's four archives, one entry per file of the game (read by the
//                                              port's pak reader, format "WPLPAK1" below)
//   bt4/gamedata/disc/...                      the disc's loose files the port reads directly
//   bt4/gamedata/.bt4-language, .installed-bt4-b14rev2
//   bt4/saves/
//   + everything in the "files" folder next to this program (the port itself: wiiu/apps/bt4/bt4_wiiu.wuhb and its
//     fonts, menus and translations under bt4/)
//
// Nothing from the game is in this program: it only reads the disc image you give it, and checks it is the
// supported release before writing anything.

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

const char *kTitle = "BT4 Overdrive - Instalador";

// The supported disc: SHA-1 of three of its files (B14 Rev2 LATINO, SLUS-21978).
const char *kExeSha1 = "caea50ebcdab5ae80b47e12c6d4bf3247e50784f";   // SLUS_219.78
const char *kOverlaySha1 = "de91913f40bd675d70ee748aa16a42a96dff5919"; // BIN/DBZP.BIN
const char *kIndexSha1 = "989ee93cbd31508717bc245793c1e89c50109e0f";   // BIN/DBZ4.BIN
const char *kMarker = "BT4 B14 Rev2 LATINO; SLUS_219.78; native profile 7\n";

// The pack files: under 2 GB each (the Wii U's file offsets are 32-bit), entries 64-byte aligned.
const uint64_t kVolume = 1900000000ull;
const uint64_t kAlign = 64;

struct Failure {
    std::string why;
};

// ---------------------------------------------------------------------------------------------------- messages
#ifdef _WIN32
std::wstring wide(const std::string &s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, NULL, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) {
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    }
    return w;
}
std::string narrow(const std::wstring &w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, NULL, 0, NULL, NULL);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) {
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], n, NULL, NULL);
    }
    return s;
}
#endif

bool gGui = false; // dialogs are used (no terminal to talk to)

std::string shell_quote(const std::string &s) {
    std::string q = "'";
    for (char c : s) {
        if (c == '\'') {
            q += "'\\''";
        } else {
            q += c;
        }
    }
    return q + "'";
}

std::string run_capture(const std::string &cmd) {
#ifdef _WIN32
    (void)cmd;
    return "";
#else
    std::string out;
    FILE *p = popen(cmd.c_str(), "r");
    if (!p) {
        return out;
    }
    char buf[1024];
    while (fgets(buf, sizeof buf, p)) {
        out += buf;
    }
    pclose(p);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
        out.pop_back();
    }
    return out;
#endif
}

bool have(const char *tool) {
#ifdef _WIN32
    (void)tool;
    return false;
#else
    return !run_capture(std::string("command -v ") + tool + " 2>/dev/null").empty();
#endif
}

void message(const std::string &text, bool error) {
    printf("\n%s\n", text.c_str());
    fflush(stdout);
#ifdef _WIN32
    MessageBoxW(NULL, wide(text).c_str(), wide(kTitle).c_str(), MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION));
#else
    if (gGui) {
        if (have("zenity")) {
            run_capture(std::string("zenity ") + (error ? "--error" : "--info") + " --title=" + shell_quote(kTitle) +
                        " --text=" + shell_quote(text) + " 2>/dev/null");
        } else if (have("kdialog")) {
            run_capture(std::string("kdialog --title ") + shell_quote(kTitle) + (error ? " --error " : " --msgbox ") +
                        shell_quote(text) + " 2>/dev/null");
        }
    }
#endif
}

// ----------------------------------------------------------------------------------------------- choosing paths
std::string ask_iso() {
#ifdef _WIN32
    wchar_t file[4096] = L"";
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof of;
    of.lpstrFilter = L"Imagen de disco de PS2 (*.iso)\0*.iso\0Todos los archivos\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = 4096;
    of.lpstrTitle = L"Elige tu ISO de Budokai Tenkaichi 4 (B14 Rev2 LATINO)";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    return GetOpenFileNameW(&of) ? narrow(file) : "";
#else
    if (gGui && have("zenity")) {
        return run_capture("zenity --file-selection --title=" +
                           shell_quote("Elige tu ISO de Budokai Tenkaichi 4 (B14 Rev2 LATINO)") +
                           " --file-filter='ISO | *.iso *.ISO' 2>/dev/null");
    }
    if (gGui && have("kdialog")) {
        return run_capture("kdialog --getopenfilename ~ 'ISO (*.iso *.ISO)' 2>/dev/null");
    }
    char line[4096];
    printf("Ruta de tu ISO de Budokai Tenkaichi 4 (puedes arrastrarla aqui): ");
    fflush(stdout);
    if (!fgets(line, sizeof line, stdin)) {
        return "";
    }
    std::string s = line;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    if (s.size() >= 2 && (s[0] == '\'' || s[0] == '"') && s.back() == s[0]) {
        s = s.substr(1, s.size() - 2);
    }
    return s;
#endif
}

std::string ask_destination() {
#ifdef _WIN32
    BROWSEINFOW bi = {};
    bi.lpszTitle = L"Elige la tarjeta SD de la Wii U (su raiz) o una carpeta vacia";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&bi);
    if (!id) {
        return "";
    }
    wchar_t path[MAX_PATH * 4] = L"";
    bool ok = SHGetPathFromIDListW(id, path);
    CoTaskMemFree(id);
    return ok ? narrow(path) : "";
#else
    if (gGui && have("zenity")) {
        return run_capture("zenity --file-selection --directory --title=" +
                           shell_quote("Elige la tarjeta SD de la Wii U (su raiz) o una carpeta vacia") + " 2>/dev/null");
    }
    if (gGui && have("kdialog")) {
        return run_capture("kdialog --getexistingdirectory ~ 2>/dev/null");
    }
    char line[4096];
    printf("Carpeta de destino (la raiz de la SD de la Wii U, o una carpeta vacia): ");
    fflush(stdout);
    if (!fgets(line, sizeof line, stdin)) {
        return "";
    }
    std::string s = line;
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
        s.pop_back();
    }
    if (s.size() >= 2 && (s[0] == '\'' || s[0] == '"') && s.back() == s[0]) {
        s = s.substr(1, s.size() - 2);
    }
    return s;
#endif
}

fs::path upath(const std::string &utf8) {
#ifdef _WIN32
    return fs::path(wide(utf8));
#else
    return fs::path(utf8);
#endif
}

std::string ustr(const fs::path &p) {
#ifdef _WIN32
    return narrow(p.wstring());
#else
    return p.string();
#endif
}

// --------------------------------------------------------------------------------------------------- progress
struct Progress {
    uint64_t done = 0, total = 1;
    int lastPercent = -1;
    std::string stage;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now(), shown;
#ifndef _WIN32
    FILE *bar = NULL; // zenity --progress, when there is no terminal
#endif

    void open_bar() {
#ifndef _WIN32
        if (gGui && have("zenity")) {
            bar = popen(("zenity --progress --auto-close --no-cancel --title=" + shell_quote(kTitle) +
                         " --text=" + shell_quote("Preparando...") + " --percentage=0 2>/dev/null")
                            .c_str(),
                        "w");
        }
#endif
    }
    void close_bar() {
#ifndef _WIN32
        if (bar) {
            fprintf(bar, "100\n");
            pclose(bar);
            bar = NULL;
        }
#endif
    }
    void set_stage(const std::string &s) {
        stage = s;
        lastPercent = -1;
        show(true);
    }
    void add(uint64_t n) {
        done += n;
        show(false);
    }
    void show(bool force) {
        int percent = (int)(done * 100 / (total ? total : 1));
        auto now = std::chrono::steady_clock::now();
        if (!force && percent == lastPercent && now - shown < std::chrono::milliseconds(500)) {
            return;
        }
        shown = now;
        lastPercent = percent;
        double secs = std::chrono::duration<double>(now - start).count();
        double mbs = secs > 0.5 ? done / 1048576.0 / secs : 0.0;
        printf("\r  %3d%%  %-34s %6.0f / %.0f MB  (%.0f MB/s)   ", percent, stage.c_str(), done / 1048576.0,
               total / 1048576.0, mbs);
        fflush(stdout);
#ifndef _WIN32
        if (bar) {
            fprintf(bar, "%d\n# %s  (%d%%)\n", percent < 100 ? percent : 99, stage.c_str(), percent);
            fflush(bar);
        }
#endif
    }
};

// ------------------------------------------------------------------------------------------------------- SHA-1
struct Sha1 {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint8_t buf[64];
    size_t used = 0;
    uint64_t bytes = 0;

    static uint32_t rotl(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }
    void block(const uint8_t *p) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) {
            w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
        }
        for (int i = 16; i < 80; i++) {
            w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) {
                f = (b & c) | (~b & d);
                k = 0x5A827999u;
            } else if (i < 40) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1u;
            } else if (i < 60) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCu;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6u;
            }
            uint32_t t = rotl(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rotl(b, 30);
            b = a;
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    void update(const uint8_t *p, size_t n) {
        bytes += n;
        while (n) {
            size_t take = std::min(n, 64 - used);
            memcpy(buf + used, p, take);
            used += take;
            p += take;
            n -= take;
            if (used == 64) {
                block(buf);
                used = 0;
            }
        }
    }
    std::string hex() {
        uint64_t bits = bytes * 8;
        uint8_t one = 0x80, zero = 0;
        update(&one, 1);
        while (used != 56) {
            update(&zero, 1);
        }
        uint8_t len[8];
        for (int i = 0; i < 8; i++) {
            len[i] = (uint8_t)(bits >> (56 - 8 * i));
        }
        update(len, 8);
        char out[41];
        for (int i = 0; i < 5; i++) {
            snprintf(out + 8 * i, 9, "%08x", h[i]);
        }
        return out;
    }
};

// -------------------------------------------------------------------------------------------- the disc image
struct DiscFile {
    std::string name; // upper case, '/' between folders, without ";1"
    uint64_t offset, size;
};

class Disc {
public:
    explicit Disc(const fs::path &path) : in(path, std::ios::binary) {
        if (!in) {
            throw Failure{"No se pudo abrir la ISO:\n" + ustr(path)};
        }
        uint8_t pvd[2048];
        read(16 * 2048ull, pvd, sizeof pvd);
        if (pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5) != 0) {
            throw Failure{"Ese archivo no es una imagen de disco ISO.\n"
                          "Si es .chd, .cso, .7z o .zip, conviertelo o descomprimelo a .iso primero."};
        }
        walk(le32(pvd + 156 + 2), le32(pvd + 156 + 10), "", 0);
    }
    void read(uint64_t offset, void *to, size_t n) {
        in.clear();
        in.seekg((std::streamoff)offset);
        in.read((char *)to, (std::streamsize)n);
        if ((size_t)in.gcount() != n) {
            throw Failure{"La ISO esta incompleta o danada (no se pudo leer hasta el final)."};
        }
    }
    const DiscFile *find(const std::string &name) const {
        for (const DiscFile &f : files) {
            if (f.name == name) {
                return &f;
            }
        }
        return NULL;
    }
    std::vector<uint8_t> load(const DiscFile &f) {
        std::vector<uint8_t> v((size_t)f.size);
        read(f.offset, v.data(), v.size());
        return v;
    }

private:
    std::ifstream in;
    std::vector<DiscFile> files;

    static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
    void walk(uint32_t sector, uint32_t size, const std::string &dir, int depth) {
        if (size > 16u << 20 || depth > 8) {
            return;
        }
        std::vector<uint8_t> d(size);
        read(sector * 2048ull, d.data(), size);
        size_t at = 0;
        while (at + 33 < size) {
            uint8_t len = d[at];
            if (len == 0) { // the rest of this sector is empty
                at = (at / 2048 + 1) * 2048;
                continue;
            }
            if (at + len > size || len < 34) {
                break;
            }
            uint32_t where = le32(&d[at + 2]), bytes = le32(&d[at + 10]);
            uint8_t flags = d[at + 25], nameLen = d[at + 32];
            std::string name((const char *)&d[at + 33], std::min<size_t>(nameLen, len - 33));
            at += len;
            if (nameLen == 1 && (name[0] == 0 || name[0] == 1)) {
                continue;
            }
            size_t semi = name.find(';');
            if (semi != std::string::npos) {
                name.resize(semi);
            }
            if (!name.empty() && name.back() == '.') {
                name.pop_back();
            }
            for (char &c : name) {
                c = (char)toupper((unsigned char)c);
            }
            if (flags & 2) {
                walk(where, bytes, dir + name + "/", depth + 1);
            } else if (!files.empty() && files.back().name == dir + name) {
                files.back().size += bytes; // a file in more than one extent
            } else {
                files.push_back({dir + name, where * 2048ull, bytes});
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------------- writing
void write_all(std::ofstream &out, const void *p, size_t n, const fs::path &path) {
    out.write((const char *)p, (std::streamsize)n);
    if (!out) {
        throw Failure{"No se pudo escribir en:\n" + ustr(path) + "\n\nComprueba que haya espacio libre (hacen falta unos 6 GB)."};
    }
}

void put_be32(std::vector<uint8_t> &v, uint32_t x) {
    v.push_back((uint8_t)(x >> 24));
    v.push_back((uint8_t)(x >> 16));
    v.push_back((uint8_t)(x >> 8));
    v.push_back((uint8_t)x);
}

// Copies `size` bytes of the disc at `offset` to an open file, counting them in the progress.
void copy_out(Disc &disc, uint64_t offset, uint64_t size, std::ofstream &out, const fs::path &path,
              std::vector<uint8_t> &buf, Progress &progress) {
    while (size) {
        size_t n = (size_t)std::min<uint64_t>(size, buf.size());
        disc.read(offset, buf.data(), n);
        write_all(out, buf.data(), n, path);
        offset += n;
        size -= n;
        progress.add(n);
    }
}

// One of the disc's four archives (DATA/PZS4USn.AFS) as a pack. The list of its entries is in BIN/DBZ4.BIN, just
// before the archive's name: 16 bytes (0, size of the list, count, count), then at +0x11A one 16-bit length in
// 2048-byte sectors per entry; the entries follow each other in the archive.
//
// Pack format ("WPLPAK1"): header "WPLPAK1\0", count (32-bit big-endian), number of volumes; then per entry its
// volume, offset in that volume and size (three 32-bit big-endian values; size 0xFFFFFFFF: no entry); entries
// start at 64-byte boundaries. The first volume is pzs4usN.pak, the next ones pzs4usN.pak.1, .pak.2 ...
struct Entry {
    uint64_t discOffset, size;
    uint32_t volume, offset;
};

std::vector<Entry> archive_entries(const std::vector<uint8_t> &index, const DiscFile &afs, int part) {
    char name[16];
    snprintf(name, sizeof name, "pzs4us%d.afs", part);
    const uint8_t *begin = index.data(), *end = begin + index.size();
    const uint8_t *found = std::search(begin, end, (const uint8_t *)name, (const uint8_t *)name + strlen(name) + 1);
    if (found == end || found - begin < 16) {
        throw Failure{"La lista de archivos del disco (DBZ4.BIN) no tiene la parte " + std::string(name) + "."};
    }
    size_t at = (size_t)(found - begin) - 16;
    uint32_t head[4];
    memcpy(head, begin + at, 16); // (little-endian on the disc; the program checks the values below)
    for (uint32_t &h : head) {
        const uint8_t *b = (const uint8_t *)&h;
        h = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
    }
    uint32_t count = head[2];
    if (head[0] != 0 || head[3] != count || head[1] != 0x11A + count * 2 || at + head[1] > index.size()) {
        throw Failure{"La lista de archivos del disco (DBZ4.BIN) no tiene la forma esperada."};
    }
    std::vector<Entry> entries(count);
    uint64_t offset = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *p = begin + at + 0x11A + i * 2;
        uint64_t bytes = (uint64_t)(p[0] | p[1] << 8) * 2048;
        if (offset + bytes > afs.size) { // the last entry may stop short of its last sector
            if (i != count - 1 || offset >= afs.size || offset + bytes - afs.size >= 2048) {
                throw Failure{"La ISO esta incompleta: el archivo " + afs.name + " es mas corto de lo esperado."};
            }
            bytes = afs.size - offset;
        }
        entries[i].discOffset = afs.offset + offset;
        entries[i].size = bytes;
        offset += (uint64_t)(p[0] | p[1] << 8) * 2048;
    }
    // laid out in volumes
    uint32_t volume = 0;
    uint64_t pos = (16 + 12ull * count + kAlign - 1) / kAlign * kAlign;
    for (Entry &e : entries) {
        if (pos + e.size > kVolume && pos > kAlign) {
            volume++;
            pos = 0;
        }
        e.volume = volume;
        e.offset = (uint32_t)pos;
        pos = (pos + e.size + kAlign - 1) / kAlign * kAlign;
    }
    return entries;
}

void write_pack(Disc &disc, const std::vector<Entry> &entries, const fs::path &first, std::vector<uint8_t> &buf,
                Progress &progress) {
    uint32_t volumes = entries.empty() ? 1 : entries.back().volume + 1;
    std::vector<uint8_t> head;
    const char magic[8] = {'W', 'P', 'L', 'P', 'A', 'K', '1', '\0'};
    head.insert(head.end(), magic, magic + 8);
    put_be32(head, (uint32_t)entries.size());
    put_be32(head, volumes);
    for (const Entry &e : entries) {
        put_be32(head, e.volume);
        put_be32(head, e.offset);
        put_be32(head, (uint32_t)e.size);
    }
    // remove the extra volumes of an earlier, larger pack
    for (uint32_t k = volumes; k < volumes + 8; k++) {
        std::error_code ec;
        fs::remove(fs::path(first.native() + upath("." + std::to_string(k)).native()), ec);
    }
    size_t next = 0;
    for (uint32_t v = 0; v < volumes; v++) {
        fs::path path = v == 0 ? first : fs::path(first.native() + upath("." + std::to_string(v)).native());
        fs::path temp = fs::path(path.native() + upath(".part").native());
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw Failure{"No se pudo crear:\n" + ustr(temp)};
        }
        uint64_t pos = 0;
        if (v == 0) {
            write_all(out, head.data(), head.size(), temp);
            pos = head.size();
        }
        static const uint8_t zeros[kAlign] = {};
        for (; next < entries.size() && entries[next].volume == v; next++) {
            const Entry &e = entries[next];
            if (pos < e.offset) {
                write_all(out, zeros, (size_t)(e.offset - pos), temp);
                pos = e.offset;
            }
            copy_out(disc, e.discOffset, e.size, out, temp, buf, progress);
            pos += e.size;
        }
        out.close();
        if (!out) {
            throw Failure{"No se pudo terminar de escribir:\n" + ustr(temp) + "\n\nComprueba que haya espacio libre."};
        }
        std::error_code ec;
        fs::remove(path, ec);
        fs::rename(temp, path, ec);
        if (ec) {
            throw Failure{"No se pudo renombrar:\n" + ustr(temp)};
        }
    }
}

void write_file(const fs::path &path, const std::string &text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    write_all(out, text.data(), text.size(), path);
}

// The port's own files (the "files" folder next to the program) copied over the destination.
uint64_t tree_bytes(const fs::path &from) {
    uint64_t n = 0;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        if (it->is_regular_file(ec)) {
            n += it->file_size(ec);
        }
    }
    return n;
}

void copy_tree(const fs::path &from, const fs::path &to, std::vector<uint8_t> &buf, Progress &progress) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(from, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec)) {
        fs::path rel = fs::relative(it->path(), from, ec), dest = to / rel;
        if (it->is_directory(ec)) {
            fs::create_directories(dest, ec);
            continue;
        }
        if (!it->is_regular_file(ec)) {
            continue;
        }
        fs::create_directories(dest.parent_path(), ec);
        std::ifstream in(it->path(), std::ios::binary);
        std::ofstream out(dest, std::ios::binary | std::ios::trunc);
        if (!in || !out) {
            throw Failure{"No se pudo copiar:\n" + ustr(it->path()) + "\na\n" + ustr(dest)};
        }
        while (in) {
            in.read((char *)buf.data(), (std::streamsize)buf.size());
            std::streamsize n = in.gcount();
            if (n > 0) {
                write_all(out, buf.data(), (size_t)n, dest);
                progress.add((uint64_t)n);
            }
        }
    }
    if (ec) {
        throw Failure{"No se pudo leer la carpeta:\n" + ustr(from)};
    }
}

fs::path program_folder(const char *argv0) {
#ifdef _WIN32
    (void)argv0;
    wchar_t self[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(NULL, self, MAX_PATH * 4);
    return fs::path(std::wstring(self, n)).parent_path();
#else
    std::error_code ec;
    fs::path self = fs::read_symlink("/proc/self/exe", ec);
    if (ec) {
        self = fs::absolute(argv0, ec);
    }
    return self.parent_path();
#endif
}

// -------------------------------------------------------------------------------------------------------- install
void install(const std::string &isoPath, const std::string &destPath, const fs::path &files) {
    Disc disc(upath(isoPath));
    printf("Comprobando la ISO...\n");
    fflush(stdout);
    const DiscFile *exe = disc.find("SLUS_219.78"), *overlay = disc.find("BIN/DBZP.BIN"), *index = disc.find("BIN/DBZ4.BIN");
    if (!exe || !overlay || !index) {
        throw Failure{"Esta ISO no es Dragon Ball Z: Budokai Tenkaichi 4 (SLUS-21978).\n"
                      "Hace falta la version B14 Rev2 LATINO."};
    }
    if (exe->size > (16u << 20) || overlay->size > (16u << 20) || index->size > (16u << 20)) {
        throw Failure{"La ISO no tiene la forma esperada."};
    }
    std::vector<uint8_t> indexData = disc.load(*index);
    {
        Sha1 a, b, c;
        std::vector<uint8_t> x = disc.load(*exe), y = disc.load(*overlay);
        a.update(x.data(), x.size());
        b.update(y.data(), y.size());
        c.update(indexData.data(), indexData.size());
        if (a.hex() != kExeSha1 || b.hex() != kOverlaySha1 || c.hex() != kIndexSha1) {
            throw Failure{"Esta ISO de Budokai Tenkaichi 4 no es la version soportada.\n"
                          "BT4 Overdrive necesita la B14 Rev2 LATINO (SLUS-21978)."};
        }
    }
    printf("ISO correcta: Budokai Tenkaichi 4 B14 Rev2 LATINO.\n");

    const char *loose[] = {"BIN/DBZ4.BIN", "BIN/DBZP.BIN", "DATA/PZS4US.DIR", "DATA/ZS4USED.ADX",
                           "DATA/ZS4USED.PSS", "DATA/ZS4USOP.ADX", "DATA/ZS4USOP.PSS", "SLUS_219.78"};
    std::vector<std::vector<Entry>> packs;
    Progress progress;
    progress.total = 0;
    for (int part = 0; part < 4; part++) {
        std::string name = "DATA/PZS4US" + std::to_string(part) + ".AFS";
        const DiscFile *afs = disc.find(name);
        if (!afs) {
            throw Failure{"A la ISO le falta " + name + "."};
        }
        packs.push_back(archive_entries(indexData, *afs, part));
        for (const Entry &e : packs.back()) {
            progress.total += e.size;
        }
    }
    for (const char *name : loose) {
        const DiscFile *f = disc.find(name);
        if (!f) {
            throw Failure{"A la ISO le falta " + std::string(name) + "."};
        }
        progress.total += f->size;
    }
    bool haveFiles = fs::is_directory(files);
    if (haveFiles) {
        progress.total += tree_bytes(files);
    }

    fs::path dest = upath(destPath), data = dest / "bt4" / "gamedata";
    std::error_code ec;
    fs::create_directories(data / "disc" / "BIN", ec);
    fs::create_directories(data / "disc" / "DATA", ec);
    fs::create_directories(dest / "bt4" / "saves", ec);
    if (!fs::is_directory(data / "disc" / "DATA")) {
        throw Failure{"No se pudo crear la carpeta:\n" + ustr(data) + "\n\nComprueba que la SD no este protegida contra escritura."};
    }
    // a table list left by an older version on the card makes the new one hang at start: the package carries its own
    fs::remove(dest / "bt4" / "bt4_wiiu.dat", ec);

    std::vector<uint8_t> buf(4u << 20);
    progress.open_bar();
    for (int part = 0; part < 4; part++) {
        progress.set_stage("Datos del juego " + std::to_string(part + 1) + " de 4");
        write_pack(disc, packs[part], data / ("pzs4us" + std::to_string(part) + ".pak"), buf, progress);
    }
    progress.set_stage("Videos y archivos del disco");
    for (const char *name : loose) {
        const DiscFile *f = disc.find(name);
        fs::path path = data / "disc" / upath(name);
        fs::path temp = fs::path(path.native() + upath(".part").native());
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw Failure{"No se pudo crear:\n" + ustr(temp)};
        }
        copy_out(disc, f->offset, f->size, out, temp, buf, progress);
        out.close();
        fs::remove(path, ec);
        fs::rename(temp, path, ec);
        if (ec) {
            throw Failure{"No se pudo terminar de escribir:\n" + ustr(path)};
        }
    }
    write_file(data / ".bt4-language", "es\n");
    write_file(data / ".installed-bt4-b14rev2", kMarker);
    if (haveFiles) {
        progress.set_stage("El port para Wii U");
        copy_tree(files, dest, buf, progress);
    }
    progress.set_stage("Listo");
    progress.close_bar();
    printf("\n");
}

} // namespace

#ifdef _WIN32
int wmain_impl(std::vector<std::string> args)
#else
int main_impl(std::vector<std::string> args)
#endif
{
    printf("==============================================================\n");
    printf("  BT4 OVERDRIVE - Instalador para Wii U          por dotnginx\n");
    printf("==============================================================\n\n");
    printf("Convierte TU ISO de Dragon Ball Z: Budokai Tenkaichi 4\n");
    printf("(B14 Rev2 LATINO) en los archivos que van en la SD de la Wii U.\n\n");
    fs::path files = program_folder(args.empty() ? "" : args[0].c_str()) / "files";
    std::string iso = args.size() > 1 ? args[1] : "", dest = args.size() > 2 ? args[2] : "";
    if (iso.empty()) {
        iso = ask_iso();
    }
    if (iso.empty()) {
        message("No elegiste ninguna ISO. No se hizo nada.", true);
        return 1;
    }
    if (dest.empty()) {
        dest = ask_destination();
    }
    if (dest.empty()) {
        message("No elegiste destino. No se hizo nada.", true);
        return 1;
    }
    printf("ISO:     %s\nDestino: %s\n\n", iso.c_str(), dest.c_str());
    try {
        if (!fs::is_directory(files)) {
            throw Failure{"Falta la carpeta \"files\" junto al instalador.\n"
                          "Descomprime el ZIP completo y abre el instalador desde ahi."};
        }
        auto start = std::chrono::steady_clock::now();
        install(iso, dest, files);
        int secs = (int)std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        char done[512];
        snprintf(done, sizeof done,
                 "Listo en %d min %d s.\n\n"
                 "Si elegiste la SD: ponla en la Wii U y abre \"BT4 Overdrive\" desde el menu.\n"
                 "Si elegiste otra carpeta: copia todo lo que hay dentro a la RAIZ de la SD.",
                 secs / 60, secs % 60);
        message(done, false);
    } catch (const Failure &f) {
        message("No se pudo completar la instalacion:\n\n" + f.why, true);
        return 1;
    } catch (const std::exception &e) {
        message(std::string("No se pudo completar la instalacion:\n\n") + e.what(), true);
        return 1;
    }
    return 0;
}

#ifdef _WIN32
int main() {
    SetConsoleOutputCP(CP_UTF8);
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    for (int i = 0; i < argc; i++) {
        args.push_back(narrow(argv[i]));
    }
    LocalFree(argv);
    int r = wmain_impl(args);
    printf("\nPulsa Enter para cerrar...");
    fflush(stdout);
    getchar();
    return r;
}
#else
int main(int argc, char **argv) {
    gGui = !isatty(0) || !isatty(1);
    std::vector<std::string> args(argv, argv + argc);
    return main_impl(args);
}
#endif
