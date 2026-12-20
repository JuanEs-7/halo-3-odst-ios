// Halo 3: ODST Native PC Port - Windows GUI Launcher & First-Run Setup (Halo3ODST.exe)
//
// Zero-dependency Win32 GUI (/subsystem:windows, x86_64):
//   - Zero black console window when double-clicked or launched from Start Menu / Desktop
//   - Dark Halo 3: ODST setup window with drag-and-drop, native ISO/folder pickers,
//     and live progress bar reading `PROGRESS <pct> <msg>` from xiso.exe and shaderpack.exe
//   - Stores ODST game data in %LOCALAPPDATA%\halo3-odst and config in %APPDATA%\halo3-odst\halo3_odst.ini
//   - Hold Shift while launching (or pass --setup) to open Setup / Maintenance anytime
//   - Full CLI compatibility (--iso, --disc, --res, --scale, --fps, --raw-mouse, --lan, --live, etc.)

#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS

#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../sdk/kernel/storage.h"

#define IDI_ODST 101

__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001u;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

#define IDC_BTN_ISO     1001
#define IDC_BTN_FOLDER  1002
#define IDC_BTN_PLAY    1003
#define IDC_BTN_REBUILD 1004
#define IDC_BTN_DATA      1005
#define IDC_BTN_CANCEL    1006
#define IDC_EDIT_PROFILE  1008
#define IDC_BTN_PROF_MENU 1009
#define IDC_BTN_VERSION   1010
#define IDM_PROF_BASE     2000
#define IDM_VER_LATEST     2200
#define IDM_VER_PRERELEASE 2201
#define IDM_VER_BASE       2202
#define VERSION_LIST_MAX   20

#define WM_APP_PROGRESS (WM_APP + 1)
#define WM_APP_DONE     (WM_APP + 2)

#include "../shaders/shader_pack.h"
#include "../shaders/xenos_spirv_abi.h"

#define PATH_CAP 2048
#define CMD_CAP 12288
#define GAMERTAG_MAX 15
#define PROFILE_LIST_MAX 64

#include "launcher_theme.h"

typedef struct {
    wchar_t here_dir[PATH_CAP];
    wchar_t bin_dir[PATH_CAP];
    wchar_t data_dir[PATH_CAP];
    wchar_t profiles_dir[PATH_CAP];
    wchar_t iso_path[PATH_CAP];
    wchar_t disc_path[PATH_CAP];
    wchar_t saved_disc_path[PATH_CAP];
    wchar_t shader_pack[PATH_CAP];
    wchar_t local_version[128];
    wchar_t shader_abi[64];
    char    profile_name[GAMERTAG_MAX + 1];
    char    profiles[PROFILE_LIST_MAX][GAMERTAG_MAX + 1];
    int     profile_count;
    int     profile_from_cli;
    int     skip_launcher;
    int     original_shaders;
    int     original_shaders_from_cli;
    int     custom_shader_pack;
    int     portable_mode;
    int     data_scoped;
    int     reextract;
    int     rebuild_shaders;
    int     force_setup;
    int     headless;
    int     do_update; // 0 = auto, 1 = force, -1 = no
    int     include_prereleases;
    int     jobs;
} LauncherConfig;

typedef struct {
    HWND     hwnd;
    HFONT    font_title;
    HFONT    font_stage;
    HFONT    font_action;
    HFONT    font_body;
    HFONT    font_section;
    HFONT    font_small;
    HICON    icon_big;
    HICON    icon_small;
    HBRUSH   brush_input;
    UINT     dpi;
    HDC      art_dc, back_dc;
    HBITMAP  art_bitmap, back_bitmap;
    int      buffer_w, buffer_h;
    UINT     buffer_dpi;
    wchar_t  version_tag[192];
    int      progress_pending;

    HWND     btn_iso;
    HWND     btn_folder;
    HWND     btn_play;
    HWND     btn_rebuild;
    HWND     btn_data;
    HWND     btn_cancel;
    HWND     edit_profile;
    HWND     btn_prof_menu;
    HWND     btn_version;
    HWND     hover_btn;

    int      can_switch_version;
    wchar_t  ver_tags[VERSION_LIST_MAX][64];
    int      ver_is_pre[VERSION_LIST_MAX];
    int      ver_count;
    int      ver_loading;
    int      ver_done;
    wchar_t  ver_pinned[64];
    wchar_t  ver_switch_target[64];
    int      ver_switch_relaunch;

    int      busy;
    int      publishing;
    int      original_compile_job;
    int      ready_to_play;
    int      prewarming;
    HANDLE   prewarm_progress;
    int      prewarm_finished, prewarm_visible;
    int      launch_after_ui;
    int      has_error;
    int      progress_pct;
    int      chk_hover;
    int      orig_chk_hover;
    wchar_t  stage_text[256];
    wchar_t  detail_text[512];
    wchar_t  profile_err[128];

    CRITICAL_SECTION lock;
    HANDLE   worker_thread;
    HANDLE   active_child;
    volatile LONG cancel_requested;
} UiState;

static LauncherConfig g_cfg;
static UiState        g_ui;
static int            prepare_only, direct_play;

static void launcher_error(const wchar_t *msg, const wchar_t *title) {
    if (prepare_only || direct_play || g_cfg.headless) {
        fwprintf(stderr, L"%ls: %ls\n", title, msg);
        fflush(stderr);
    } else {
        MessageBoxW(NULL, msg, title, MB_ICONERROR);
    }
}

static int s_px(int v) {
    return MulDiv(v, (int)(g_ui.dpi ? g_ui.dpi : 96), 96);
}

static void trim_ws(wchar_t *s) {
    size_t n = wcslen(s);
    while (n > 0 && (s[n - 1] == L'\r' || s[n - 1] == L'\n' || s[n - 1] == L' ' || s[n - 1] == L'\t')) {
        s[--n] = 0;
    }
}

static int file_exists(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return (a != INVALID_FILE_ATTRIBUTES) && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static int dir_exists(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return (a != INVALID_FILE_ATTRIBUTES) && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static int join_path(wchar_t *out, size_t cap, const wchar_t *a, const wchar_t *b) {
    size_t la = wcslen(a), lb = wcslen(b);
    size_t sep = la > 0 && a[la - 1] != L'\\' && a[la - 1] != L'/';
    if (la + sep + lb >= cap) {
        out[0] = 0;
        return 0;
    }
    wmemcpy(out, a, la);
    if (sep) out[la++] = L'\\';
    wmemcpy(out + la, b, lb + 1);
    return 1;
}

// Keep the output terminated with CRTs that return -1 on truncation.
static int format_wide(wchar_t *out, size_t cap, const wchar_t *fmt, ...) {
    if (!out || !cap) return 0;
    out[0] = 0;
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf(out, cap, fmt, ap);
    va_end(ap);
    out[cap - 1] = 0;
    return n >= 0 && (size_t)n < cap;
}

static int absolute_path(wchar_t out[PATH_CAP], const wchar_t *path) {
    wchar_t full[PATH_CAP];
    DWORD n = GetFullPathNameW(path, PATH_CAP, full, NULL);
    if (!n || n >= PATH_CAP) return 0;
    wcscpy(out, full);
    return 1;
}

// The game uses narrow Win32 storage APIs. Check the handoff before staging files.
static int game_path_supported(const wchar_t *path, size_t suffix_length) {
    char narrow[PORT_STORAGE_PATH];
    wchar_t wide[PORT_STORAGE_PATH];
    int n = WideCharToMultiByte(CP_ACP, 0, path, -1, narrow, sizeof(narrow), NULL, NULL);
    return n > 0 && (size_t)n + suffix_length <= sizeof(narrow) &&
           MultiByteToWideChar(CP_ACP, 0, narrow, n, wide, PORT_STORAGE_PATH) &&
           wcscmp(path, wide) == 0;
}

static void ensure_dir_recursive(const wchar_t *path) {
    wchar_t tmp[PATH_CAP];
    wcsncpy(tmp, path, PATH_CAP - 1);
    tmp[PATH_CAP - 1] = 0;
    for (wchar_t *p = tmp; *p; ++p) {
        if (*p == L'/') *p = L'\\';
    }
    size_t len = wcslen(tmp);
    while (len > 3 && tmp[len - 1] == L'\\') tmp[--len] = 0;
    for (wchar_t *p = tmp + 1; *p; ++p) {
        if (*p == L'\\') {
            if (p > tmp && *(p - 1) == L':') continue;
            *p = 0;
            CreateDirectoryW(tmp, NULL);
            *p = L'\\';
        }
    }
    CreateDirectoryW(tmp, NULL);
}

static void read_small_text_file(const wchar_t *path, wchar_t *out, size_t cap) {
    out[0] = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[256];
    DWORD n = 0;
    if (ReadFile(h, buf, sizeof(buf) - 1, &n, NULL) && n > 0) {
        buf[n] = 0;
        if (n < sizeof(buf) - 1 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, buf, -1, out, (int)cap))
            trim_ws(out);
        else
            out[0] = 0;
    }
    CloseHandle(h);
}

static int write_small_text_file(const wchar_t *path, const wchar_t *text) {
    char utf8[256];
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8), NULL, NULL);
    if (!n) return 0;
    utf8[n - 1] = '\n';
    FILE *f = _wfopen(path, L"wb");
    if (!f) return 0;
    int ok = fwrite(utf8, 1, (size_t)n, f) == (size_t)n;
    return fclose(f) == 0 && ok;
}

static int is_valid_disc_dir(const wchar_t *dir) {
    if (!dir || !dir[0] || !dir_exists(dir)) return 0;
    wchar_t xex[PATH_CAP], mm[PATH_CAP], h100[PATH_CAP], intro[PATH_CAP], mid[PATH_CAP], arm[PATH_CAP];
    if (!join_path(xex, PATH_CAP, dir, L"default.xex") ||
        !join_path(mm, PATH_CAP, dir, L"maps\\mainmenu.map") ||
        !join_path(h100, PATH_CAP, dir, L"maps\\h100.map") ||
        !join_path(intro, PATH_CAP, dir, L"maps\\005_intro.map") ||
        !join_path(mid, PATH_CAP, dir, L"maps\\midship.map") ||
        !join_path(arm, PATH_CAP, dir, L"maps\\armory.map"))
        return 0;
    return file_exists(xex) && file_exists(mm) && file_exists(h100) &&
           !file_exists(intro) && !file_exists(mid) && !file_exists(arm);
}

static int xdvdfs_find_entry(FILE *fp, uint64_t part_base, uint32_t dir_sector, uint32_t dir_size,
                             const char *target, uint32_t *out_sec, uint32_t *out_sz, uint8_t *out_attr) {
    if (dir_size == 0 || dir_size > (16u << 20)) return 0;
    uint8_t *buf = (uint8_t *)malloc(dir_size);
    if (!buf) return 0;
    if (_fseeki64(fp, (int64_t)(part_base + (uint64_t)dir_sector * 2048ull), SEEK_SET) != 0 ||
        fread(buf, 1, dir_size, fp) != dir_size) {
        free(buf);
        return 0;
    }
    // This is the binary search tree within one directory. The caller only reads the root and maps/.
    uint16_t stack[4097] = {0};
    uint8_t visited[8192] = {0};
    size_t sp = 1;
    int found = 0;
    for (unsigned steps = 0; sp > 0 && steps < 4096; ++steps) {
        uint16_t node = stack[--sp];
        uint32_t off = (uint32_t)node * 4u;
        if (off + 14u > dir_size || (visited[node / 8] & (1u << (node % 8)))) continue;
        visited[node / 8] |= (uint8_t)(1u << (node % 8));
        uint16_t left  = (uint16_t)(buf[off] | ((uint16_t)buf[off + 1] << 8));
        uint16_t right = (uint16_t)(buf[off + 2] | ((uint16_t)buf[off + 3] << 8));
        uint32_t esec  = (uint32_t)buf[off + 4] | ((uint32_t)buf[off + 5] << 8) |
                         ((uint32_t)buf[off + 6] << 16) | ((uint32_t)buf[off + 7] << 24);
        uint32_t esz   = (uint32_t)buf[off + 8] | ((uint32_t)buf[off + 9] << 8) |
                         ((uint32_t)buf[off + 10] << 16) | ((uint32_t)buf[off + 11] << 24);
        uint8_t attr = buf[off + 12];
        uint8_t nlen = buf[off + 13];
        if (off + 14u + nlen > dir_size) continue;
        char ename[256];
        memcpy(ename, buf + off + 14, nlen);
        ename[nlen] = 0;
        if (_stricmp(ename, target) == 0) {
            if (out_sec) *out_sec = esec;
            if (out_sz) *out_sz = esz;
            if (out_attr) *out_attr = attr;
            found = 1;
            break;
        }
        if (left != 0 && left != 0xFFFF) stack[sp++] = left;
        if (right != 0 && right != 0xFFFF) stack[sp++] = right;
    }
    free(buf);
    return found;
}

// Fast (<1ms) check verifying an Xbox 360 XDVDFS ISO is Halo 3: ODST Campaign Disc 1.
static int validate_odst_iso(const wchar_t *iso_path, wchar_t *reason, size_t reason_cap) {
    if (reason && reason_cap) reason[0] = 0;
    if (!iso_path || !iso_path[0] || !file_exists(iso_path)) {
        if (reason && reason_cap) format_wide(reason, reason_cap, L"Choose an ISO file the launcher can read.");
        return 0;
    }
    FILE *fp = _wfopen(iso_path, L"rb");
    if (!fp) {
        if (reason && reason_cap) format_wide(reason, reason_cap, L"Choose an ISO file the launcher can read.");
        return 0;
    }
    static const uint64_t bases[] = { 0x00000000ull, 0x0FD90000ull, 0x02080000ull, 0x18300000ull };
    uint64_t part_base = 0;
    uint32_t root_sec = 0, root_sz = 0;
    int valid_xiso = 0;
    uint8_t hdr[32];
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); ++i) {
        if (_fseeki64(fp, (int64_t)(bases[i] + 32ull * 2048ull), SEEK_SET) != 0) continue;
        if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) continue;
        if (memcmp(hdr, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
            part_base = bases[i];
            root_sec = (uint32_t)hdr[20] | ((uint32_t)hdr[21] << 8) | ((uint32_t)hdr[22] << 16) | ((uint32_t)hdr[23] << 24);
            root_sz  = (uint32_t)hdr[24] | ((uint32_t)hdr[25] << 8) | ((uint32_t)hdr[26] << 16) | ((uint32_t)hdr[27] << 24);
            valid_xiso = 1;
            break;
        }
    }
    if (!valid_xiso) {
        fclose(fp);
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"Not a valid Xbox 360 XDVDFS disc image. Select Halo 3: ODST Campaign Disc 1.");
        return 0;
    }

    uint32_t maps_sec = 0, maps_sz = 0;
    uint8_t maps_attr = 0, xex_attr = 0;
    int has_xex = xdvdfs_find_entry(fp, part_base, root_sec, root_sz, "default.xex", NULL, NULL, &xex_attr) &&
                  !(xex_attr & 0x10u);
    int has_maps = xdvdfs_find_entry(fp, part_base, root_sec, root_sz, "maps", &maps_sec, &maps_sz, &maps_attr) &&
                   (maps_attr & 0x10u);
    if (!has_maps) {
        fclose(fp);
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"Not a valid Halo 3: ODST Campaign Disc 1 ISO (missing maps/h100.map).");
        return 0;
    }

    int has_intro    = xdvdfs_find_entry(fp, part_base, maps_sec, maps_sz, "005_intro.map", NULL, NULL, NULL);
    int has_midship  = xdvdfs_find_entry(fp, part_base, maps_sec, maps_sz, "midship.map",   NULL, NULL, NULL);
    int has_armory   = xdvdfs_find_entry(fp, part_base, maps_sec, maps_sz, "armory.map",    NULL, NULL, NULL);
    int has_h100     = xdvdfs_find_entry(fp, part_base, maps_sec, maps_sz, "h100.map",      NULL, NULL, NULL);
    int has_mainmenu = xdvdfs_find_entry(fp, part_base, maps_sec, maps_sz, "mainmenu.map",  NULL, NULL, NULL);
    fclose(fp);

    if (has_intro) {
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"That disc is Halo 3, not Halo 3: ODST. Select Halo 3: ODST Campaign Disc 1.");
        return 0;
    }
    if (has_midship || has_armory) {
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"That is ODST Disc 2 (Halo 3 Multiplayer). Select Halo 3: ODST Campaign Disc 1.");
        return 0;
    }
    if (!has_h100) {
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"Not a valid Halo 3: ODST Campaign Disc 1 ISO (missing maps/h100.map).");
        return 0;
    }
    if (!has_xex || !has_mainmenu) {
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"Not a valid Halo 3: ODST Campaign Disc 1 ISO (missing default.xex or maps/mainmenu.map).");
        return 0;
    }
    return 1;
}

static int gamertag_ieq(const char *a, const char *b) {
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return 0;
        a++; b++;
    }
    return *a == *b;
}

static int gamertag_valid(const char *tag) {
    if (!tag || !((tag[0] >= 'a' && tag[0] <= 'z') || (tag[0] >= 'A' && tag[0] <= 'Z'))) return 0;
    size_t n = 0;
    for (; tag[n]; ++n) {
        char c = tag[n];
        int alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        if (n >= GAMERTAG_MAX || !(alnum || (c == ' ' && tag[n - 1] != ' '))) return 0;
    }
    return n > 0 && tag[n - 1] != ' ';
}

static void trim_ascii(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
}

static void add_profile_unique(const char *tag) {
    if (!tag || !tag[0] || g_cfg.profile_count >= PROFILE_LIST_MAX) return;
    for (int i = 0; i < g_cfg.profile_count; ++i) {
        if (gamertag_ieq(g_cfg.profiles[i], tag)) return;
    }
    snprintf(g_cfg.profiles[g_cfg.profile_count], GAMERTAG_MAX + 1, "%s", tag);
    g_cfg.profile_count++;
}

static void load_launcher_prefs(void) {
    g_cfg.profile_count = 0;
    char saved_profile[GAMERTAG_MAX + 1] = {0};

    wchar_t ini_path[PATH_CAP];
    join_path(ini_path, PATH_CAP, g_cfg.data_dir, L"launcher.ini");
    FILE *f = _wfopen(ini_path, L"rb");
    if (f) {
        char line[PATH_CAP * 4 + 16];
        while (fgets(line, sizeof(line), f)) {
            // Strip only the record terminator. The disc path may end in spaces.
            line[strcspn(line, "\r\n")] = 0;
            if (strncmp(line, "profile=", 8) == 0) {
                snprintf(saved_profile, sizeof(saved_profile), "%s", line + 8);
                trim_ascii(saved_profile);
            } else if (strncmp(line, "skip_launcher=", 14) == 0) {
                g_cfg.skip_launcher = (atoi(line + 14) != 0);
            } else if (strncmp(line, "original_shaders=", 17) == 0) {
                if (!g_cfg.original_shaders_from_cli)
                    g_cfg.original_shaders = (atoi(line + 17) != 0);
            } else if (strncmp(line, "disc_path=", 10) == 0) {
                wchar_t path[PATH_CAP];
                if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line + 10, -1, path, PATH_CAP))
                    wcscpy(g_cfg.saved_disc_path, path);
            }
        }
        fclose(f);
    }

    wchar_t cat_path[PATH_CAP];
    join_path(cat_path, PATH_CAP, g_cfg.profiles_dir, L"catalog.txt");
    char catalog_tmp[PROFILE_LIST_MAX][GAMERTAG_MAX + 1];
    int catalog_n = 0;
    FILE *cf = _wfopen(cat_path, L"rb");
    if (cf) {
        char line[128];
        if (fgets(line, sizeof(line), cf) && strncmp(line, "H3PROFILES 1", 12) == 0) {
            while (fgets(line, sizeof(line), cf) && catalog_n < PROFILE_LIST_MAX) {
                trim_ascii(line);
                if (strlen(line) >= 18 && line[16] == ' ') {
                    const char *gt = line + 17;
                    if (gamertag_valid(gt)) {
                        snprintf(catalog_tmp[catalog_n++], GAMERTAG_MAX + 1, "%s", gt);
                    }
                }
            }
        }
        fclose(cf);
    }

    if (!g_cfg.profile_from_cli) {
        wchar_t env_w[64] = {0};
        char env_a[64] = {0};
        if (GetEnvironmentVariableW(L"ODST_PROFILE_NAME", env_w, 64) == 0) {
            GetEnvironmentVariableW(L"ODST_GAMERTAG", env_w, 64);
        }
        if (env_w[0]) WideCharToMultiByte(CP_UTF8, 0, env_w, -1, env_a, sizeof(env_a), NULL, NULL);
        if (env_a[0] && gamertag_valid(env_a)) {
            snprintf(g_cfg.profile_name, sizeof(g_cfg.profile_name), "%s", env_a);
        } else if (saved_profile[0] && gamertag_valid(saved_profile)) {
            snprintf(g_cfg.profile_name, sizeof(g_cfg.profile_name), "%s", saved_profile);
        } else {
            snprintf(g_cfg.profile_name, sizeof(g_cfg.profile_name), "Player 1");
        }
    }

    add_profile_unique(g_cfg.profile_name);
    add_profile_unique("Player 1");
    for (int i = 0; i < catalog_n; ++i) add_profile_unique(catalog_tmp[i]);

    // 4. Also pick up any Live-linked profiles in <data>\live_account.*.json
    wchar_t live_pat[PATH_CAP];
    join_path(live_pat, PATH_CAP, g_cfg.data_dir, L"live_account.*.json");
    WIN32_FIND_DATAW fd;
    HANDLE fh = FindFirstFileW(live_pat, &fd);
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t jp[PATH_CAP];
            join_path(jp, PATH_CAP, g_cfg.data_dir, fd.cFileName);
            FILE *jf = _wfopen(jp, L"rb");
            if (!jf) continue;
            char jbuf[512];
            size_t jr = fread(jbuf, 1, sizeof(jbuf) - 1, jf);
            fclose(jf);
            jbuf[jr] = 0;
            const char *k = strstr(jbuf, "\"gamertag\"");
            if (!k) continue;
            const char *c = strchr(k + 10, ':');
            if (!c) continue;
            const char *q1 = strchr(c + 1, '"');
            if (!q1) continue;
            const char *q2 = strchr(q1 + 1, '"');
            if (!q2 || q2 <= q1 + 1 || (size_t)(q2 - (q1 + 1)) > GAMERTAG_MAX) continue;
            char gt[GAMERTAG_MAX + 1];
            memcpy(gt, q1 + 1, (size_t)(q2 - (q1 + 1)));
            gt[q2 - (q1 + 1)] = 0;
            if (gamertag_valid(gt)) add_profile_unique(gt);
        } while (FindNextFileW(fh, &fd) && g_cfg.profile_count < PROFILE_LIST_MAX);
        FindClose(fh);
    }
}

static int write_launcher_prefs(const wchar_t *path, const wchar_t *disc) {
    FILE *f = _wfopen(path, L"wb");
    if (!f) return 0;
    int ok = fprintf(f, "profile=%s\nskip_launcher=%d\noriginal_shaders=%d\n",
            g_cfg.profile_name[0] ? g_cfg.profile_name : "Player 1",
            g_cfg.skip_launcher ? 1 : 0,
            g_cfg.original_shaders ? 1 : 0) >= 0;
    if (disc[0]) {
        char utf8[PATH_CAP * 4];
        ok = ok && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, disc, -1,
                                       utf8, sizeof(utf8), NULL, NULL) &&
             fprintf(f, "disc_path=%s\n", utf8) >= 0;
    }
    return fclose(f) == 0 && ok;
}

static void save_launcher_prefs(void) {
    ensure_dir_recursive(g_cfg.data_dir);
    wchar_t ini_path[PATH_CAP], tmp[PATH_CAP];
    if (!join_path(ini_path, PATH_CAP, g_cfg.data_dir, L"launcher.ini") ||
        !format_wide(tmp, PATH_CAP, L"%ls.%lu.tmp", ini_path, GetCurrentProcessId()))
        return;
    if (!write_launcher_prefs(tmp, g_cfg.saved_disc_path) ||
        !MoveFileExW(tmp, ini_path, MOVEFILE_REPLACE_EXISTING))
        DeleteFileW(tmp);
}

static int commit_selected_profile(wchar_t *err_out, size_t err_cap) {
    if (g_ui.edit_profile) {
        wchar_t wbuf[64] = {0};
        GetWindowTextW(g_ui.edit_profile, wbuf, 63);
        char abuf[64] = {0};
        WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, abuf, sizeof(abuf), NULL, NULL);
        snprintf(g_cfg.profile_name, sizeof(g_cfg.profile_name), "%s", abuf);
    }

    char cleaned[GAMERTAG_MAX + 1];
    const char *p = g_cfg.profile_name;
    while (*p == ' ') p++;
    snprintf(cleaned, sizeof(cleaned), "%s", p);
    trim_ascii(cleaned);
    if (!cleaned[0]) snprintf(cleaned, sizeof(cleaned), "Player 1");

    if (!gamertag_valid(cleaned)) {
        if (err_out) format_wide(err_out, err_cap, L"Start with a letter (1-15 chars)");
        return 0;
    }
    snprintf(g_cfg.profile_name, sizeof(g_cfg.profile_name), "%s", cleaned);
    add_profile_unique(cleaned);
    save_launcher_prefs();

    return 1;
}

static int file_is_newer(const wchar_t *a, const wchar_t *b) {
    WIN32_FILE_ATTRIBUTE_DATA fa, fb;
    if (!GetFileAttributesExW(a, GetFileExInfoStandard, &fa)) return 0;
    if (!GetFileAttributesExW(b, GetFileExInfoStandard, &fb)) return 1;
    return CompareFileTime(&fa.ftLastWriteTime, &fb.ftLastWriteTime) > 0;
}

static void parent_dir(const wchar_t *path, wchar_t *out, size_t cap) {
    wcsncpy(out, path, cap - 1);
    out[cap - 1] = 0;
    wchar_t *slash = wcsrchr(out, L'\\');
    wchar_t *fslash = wcsrchr(out, L'/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    if (slash == out || (slash == out + 2 && out[1] == L':')) slash[1] = 0;
    else if (slash) *slash = 0;
    else out[0] = 0;
}

static int validate_odst_disc_dir(wchar_t out[PATH_CAP], const wchar_t *path, wchar_t *reason, size_t reason_cap) {
    if (reason && reason_cap) reason[0] = 0;
    wchar_t candidate[PATH_CAP];
    if (!path || !path[0] || !absolute_path(candidate, path)) {
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"Select an extracted Halo 3: ODST Campaign Disc 1 folder.");
        return 0;
    }
    size_t len = wcslen(candidate);
    while (len > 3 && (candidate[len - 1] == L'\\' || candidate[len - 1] == L'/')) candidate[--len] = 0;

    if (!is_valid_disc_dir(candidate)) {
        const wchar_t *name = wcsrchr(candidate, L'\\');
        if (name && _wcsicmp(name + 1, L"maps") == 0) {
            wchar_t parent[PATH_CAP], pmaps[PATH_CAP];
            parent_dir(candidate, parent, PATH_CAP);
            if (join_path(pmaps, PATH_CAP, parent, L"maps") && dir_exists(pmaps)) {
                wcscpy(candidate, parent);
            }
        }
    }

    wchar_t intro[PATH_CAP], mid[PATH_CAP], arm[PATH_CAP];
    if (join_path(intro, PATH_CAP, candidate, L"maps\\005_intro.map") && file_exists(intro)) {
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"That disc is Halo 3, not Halo 3: ODST. Select Halo 3: ODST Campaign Disc 1.");
        return 0;
    }
    if ((join_path(mid, PATH_CAP, candidate, L"maps\\midship.map") && file_exists(mid)) ||
        (join_path(arm, PATH_CAP, candidate, L"maps\\armory.map") && file_exists(arm))) {
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"That is ODST Disc 2 (Halo 3 Multiplayer). Select Halo 3: ODST Campaign Disc 1.");
        return 0;
    }
    if (!is_valid_disc_dir(candidate)) {
        if (reason && reason_cap)
            format_wide(reason, reason_cap, L"Folder must contain default.xex, maps\\mainmenu.map, and maps\\h100.map.");
        return 0;
    }
    wcscpy(out, candidate);
    return 1;
}

static int normalize_disc_dir(wchar_t out[PATH_CAP], const wchar_t *path) {
    return validate_odst_disc_dir(out, path, NULL, 0);
}

static void write_console_or_stdout(const char *utf8) {
    DWORD len = (DWORD)strlen(utf8);
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE) {
        DWORD mode = 0, written = 0;
        if (GetConsoleMode(h, &mode)) {
            WriteConsoleA(h, utf8, len, &written, NULL);
            return;
        }
        if (WriteFile(h, utf8, len, &written, NULL) && written > 0) {
            return;
        }
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        h = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h && h != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(h, utf8, len, &written, NULL);
        }
    }
}

static void print_version(void) {
    char ver[128], abi[64], buf[512];
    WideCharToMultiByte(CP_UTF8, 0, g_cfg.local_version, -1, ver, sizeof(ver), NULL, NULL);
    WideCharToMultiByte(CP_UTF8, 0, g_cfg.shader_abi, -1, abi, sizeof(abi), NULL, NULL);
    snprintf(buf, sizeof(buf), "Halo 3: ODST PC Port %s (Windows, shader ABI %s)\r\n",
             ver[0] ? ver : "unknown", abi[0] ? abi : "unknown");
    write_console_or_stdout(buf);
}

static void print_help(void) {
    static const char *help =
        "Halo 3: ODST - Native 64-bit PC Port (Windows)\r\n"
        "\r\n"
        "Usage:\r\n"
        "  Halo3ODST.exe [C:\\path\\to\\Halo3ODST.iso | C:\\path\\to\\odst-disc] [options]\r\n"
        "\r\n"
        "Double-click Halo3ODST.exe for guided first-time setup (select your retail Halo 3: ODST\r\n"
        "Disc 1 image and play). Hold Shift while launching or pass --setup to reopen Setup.\r\n"
        "\r\n"
        "Disc & Setup:\r\n"
        "  --prepare               Prepare --disc DIR without a window, then exit\r\n"
        "  --play                  Start the prepared game directly\r\n"
        "  --setup                 Open the Setup & Maintenance window\r\n"
        "  --iso PATH              Retail Halo 3: ODST Disc 1 image (XGD2/Redump/raw XISO)\r\n"
        "  --disc PATH             Extracted ODST Disc 1 directory\r\n"
        "  --data PATH             Save/cache directory (default: %LOCALAPPDATA%\\halo3-odst)\r\n"
        "  --config PATH           Path to halo3_odst.ini config file\r\n"
#ifndef ODST_RELEASE_BUILD
        "  --shader-pack PATH      Override Pack v3 shader pack path\r\n"
#endif
        "  --reextract             Re-extract ISO even if cached disc exists\r\n"
        "  --original-shaders      Compile and use optional Xbox 360 Shaders\r\n"
        "  --rebuild-shaders       Re-translate optional Xbox 360 shaders\r\n"
        "  -j, --jobs N            Shader translation threads\r\n"
        "\r\n"
        "Graphics, Input & Multiplayer:\r\n"
        "  --res WxH               Window resolution (e.g. 1920x1080, 3840x2160)\r\n"
        "  --window-mode MODE      windowed, borderless, fullscreen\r\n"
        "  --renderer NAME         auto, vulkan\r\n"
#ifndef ODST_RELEASE_BUILD
        "  --scale 1|2|3           Internal render scale (1=720p, 2=1440p, 3=4K)\r\n"
#endif
        "  --fps N                 Target frame rate (30, 60, 120, 240, or 0 uncapped)\r\n"
#ifndef ODST_RELEASE_BUILD
        "  --interpolate 0|1       Toggle high-Hz frame interpolation\r\n"
        "  --no-interpolate        Shorthand for --interpolate 0\r\n"
#endif
        "  --vsync 0|1             Toggle VSync\r\n"
#ifndef ODST_RELEASE_BUILD
        "  --gamma N               Display gamma curve (0..3)\r\n"
        "  --gpu N                 Select Vulkan GPU index\r\n"
        "  --hd-text MODE          HD UI text mode (0=off, 1=native-resolution font, sdf=Guide SDF)\r\n"
        "  --raw-mouse             Enable raw mouse-look\r\n"
        "  --mouse-capture         Capture cursor to window\r\n"
#else
        "  --hd-text 0|1           Enable or disable HD UI text (default: 1)\r\n"
#endif
        "  --mouse-sens FLOAT      Mouse sensitivity multiplier\r\n"
#ifndef ODST_RELEASE_BUILD
        "  --players 1..4          Local split-screen players\r\n"
        "  --guests 0..3           Local guest players\r\n"
        "  --coop-4p               Allow 4-player local Campaign co-op\r\n"
#endif
        "  --gamertag NAME         Local profile / SlopBox Live gamertag\r\n"
#ifndef ODST_RELEASE_BUILD
        "  --audio-backend NAME    Audio backend\r\n"
        "  --audio-channels 2|6    Audio channels\r\n"
        "  --no-audio              Disable audio output\r\n"
#endif
        "  --voice / --no-voice    Enable or disable microphone voice chat\r\n"
#ifndef ODST_RELEASE_BUILD
        "  --lan                   Enable System Link LAN over UDP\r\n"
        "  --lan-port PORT         System Link UDP port\r\n"
        "  --lan-addr IP           System Link bind address\r\n"
        "  --lan-slots N           Multi-instance LAN slot count\r\n"
        "  --lan-peer IP[:PORT]    Additional LAN peer\r\n"
#endif
        "  --live URL              SlopBox Live server URL\r\n"
#ifndef ODST_RELEASE_BUILD
        "  --live-account PATH     Xbox Live account token JSON path\r\n"
        "  --map NAME              Quick-boot directly into a map\r\n"
        "  --frame-stats N         Print frame timing stats every N frames\r\n"
#endif
        "  --update / --no-update  Force or skip automatic update check\r\n"
        "  --prerelease            Include pre-releases when checking for updates\r\n"
        "  --version               Print bundled version and exit\r\n";
    write_console_or_stdout(help);
}

static int valid_pe(const wchar_t *path) {
    if (!file_exists(path)) return 0;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;
    uint8_t header[64], signature[4];
    int valid = 0;
    if (fread(header, 1, sizeof(header), f) == sizeof(header) && header[0] == 'M' && header[1] == 'Z') {
        uint32_t offset = (uint32_t)header[60] | ((uint32_t)header[61] << 8) |
                          ((uint32_t)header[62] << 16) | ((uint32_t)header[63] << 24);
        valid = _fseeki64(f, offset, SEEK_SET) == 0 &&
                fread(signature, 1, sizeof(signature), f) == sizeof(signature) &&
                memcmp(signature, "PE\0\0", sizeof(signature)) == 0;
    }
    fclose(f);
    return valid;
}

// Check the pack header, file length and table checksum before offering Play.
static int shader_pack_abi(const wchar_t *path) {
    if (!file_exists(path)) return 0;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return 0;

    union {
        struct s_shader_pack_file_header v2;
        struct s_shader_pack_file_header_v3 v3;
    } header;
    int abi = 0;
    if (fread(&header, 1, sizeof(header), f) != sizeof(header) ||
        header.v3.magic != SHADER_PACK_MAGIC ||
        _fseeki64(f, 0, SEEK_END) != 0 ||
        _ftelli64(f) != (int64_t)header.v3.file_size)
        goto done;

    uint32_t header_size, blob_offset, table_crc;
    int version_abi;
    if (header.v3.version == SHADER_PACK_VERSION_XENOS && header.v3.module_count && header.v3.xenos_count) {
        version_abi = (int)header.v3.abi_version;
        if (version_abi != XE_ABI_VERSION && version_abi != XE_ABI_VERSION_BINDLESS) goto done;
        header_size = version_abi == XE_ABI_VERSION_BINDLESS ? sizeof(struct s_shader_pack_file_header_v3_abi6)
                                                            : sizeof(header.v3);
        blob_offset = header.v3.blob_offset;
        table_crc = header.v3.table_crc32;
        if (header.v3.blob_size != header.v3.file_size - blob_offset) goto done;
    } else if (header.v2.version == SHADER_PACK_VERSION && header.v2.module_count && header.v2.microcode_count) {
        version_abi = SHADER_PACK_VERSION;
        header_size = sizeof(header.v2);
        blob_offset = header.v2.blob_offset;
        table_crc = header.v2.table_crc32;
        if (header.v2.blob_size != header.v2.file_size - blob_offset) goto done;
    } else {
        goto done;
    }
    if (header.v3.header_size != header_size || blob_offset <= header_size || blob_offset >= header.v3.file_size ||
        _fseeki64(f, header_size, SEEK_SET) != 0)
        goto done;

    uint32_t crc_table[256];
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t entry = i;
        for (int bit = 0; bit < 8; ++bit)
            entry = (entry >> 1) ^ ((entry & 1u) ? 0xedb88320u : 0);
        crc_table[i] = entry;
    }
    uint32_t crc = 0xffffffffu;
    uint8_t bytes[8192];
    for (uint32_t remaining = blob_offset - header_size; remaining > 0;) {
        size_t n = remaining < sizeof(bytes) ? remaining : sizeof(bytes);
        if (fread(bytes, 1, n, f) != n) goto done;
        for (size_t i = 0; i < n; ++i)
            crc = (crc >> 8) ^ crc_table[(crc ^ bytes[i]) & 0xffu];
        remaining -= (uint32_t)n;
    }
    if ((crc ^ 0xffffffffu) == table_crc) abi = version_abi;

done:
    fclose(f);
    return abi;
}

static int select_setup_disc(void) {
    if (g_cfg.disc_path[0])
        return normalize_disc_dir(g_cfg.disc_path, g_cfg.disc_path);
    if (g_cfg.saved_disc_path[0] && normalize_disc_dir(g_cfg.disc_path, g_cfg.saved_disc_path))
        return 1;
    wchar_t cached[PATH_CAP];
    if (join_path(cached, PATH_CAP, g_cfg.data_dir, L"disc") && normalize_disc_dir(g_cfg.disc_path, cached))
        return 1;
    if (join_path(cached, PATH_CAP, g_cfg.here_dir, L"disc") && normalize_disc_dir(g_cfg.disc_path, cached))
        return 1;
    return 0;
}

static const wchar_t *external_disc_path(const wchar_t *disc) {
    wchar_t cached[PATH_CAP];
    join_path(cached, PATH_CAP, g_cfg.data_dir, L"disc");
    return _wcsicmp(disc, cached) == 0 ? L"" : disc;
}

static int bundled_performance_pack(wchar_t *out, size_t cap) {
    wchar_t p[PATH_CAP];
    if (!join_path(p, PATH_CAP, g_cfg.bin_dir, L"odst_shaders_performance.pack")) return 0;
    if (shader_pack_abi(p) != SHADER_PACK_VERSION) return 0;
    if (out && cap) {
        if (wcslen(p) >= cap) return 0;
        wcscpy(out, p);
    }
    return 1;
}

static int managed_pack_current(void) {
    if (shader_pack_abi(g_cfg.shader_pack) != XE_ABI_VERSION) return 0;
    wchar_t pack_dir[PATH_CAP], sidecar[PATH_CAP], text[64];
    parent_dir(g_cfg.shader_pack, pack_dir, PATH_CAP);
    if (g_cfg.shader_abi[0]) {
        join_path(sidecar, PATH_CAP, pack_dir, L"abi.txt");
        read_small_text_file(sidecar, text, 64);
        if (wcscmp(text, g_cfg.shader_abi) != 0) return 0;
    }
    return 1;
}

static int check_setup_ready(wchar_t *reason_out, size_t reason_cap) {
    if (reason_out && reason_cap) reason_out[0] = 0;
    if (g_cfg.iso_path[0]) {
        if (reason_out) format_wide(reason_out, reason_cap, g_cfg.reextract ?
                                   L"Re-extracting the selected ODST Disc 1 image..." : L"Preparing the selected ODST Disc 1 image...");
        return 0;
    }
    if (!select_setup_disc()) {
        if (reason_out) format_wide(reason_out, reason_cap, L"Select your retail ODST Disc 1 image or extracted disc folder.");
        return 0;
    }
    if (!game_path_supported(g_cfg.disc_path, sizeof("\\maps\\mainmenu.map") - 1)) {
        if (reason_out) format_wide(reason_out, reason_cap, L"The disc path is too long or uses characters the game cannot open.");
        return 0;
    }
    if (g_cfg.custom_shader_pack && !shader_pack_abi(g_cfg.shader_pack)) {
        if (reason_out) format_wide(reason_out, reason_cap, L"The specified Vulkan shader pack is missing, corrupt, or incompatible.");
        return 0;
    }

    wchar_t pe[PATH_CAP], xex[PATH_CAP];
    join_path(pe, PATH_CAP, g_cfg.data_dir, L"default.pe");
    join_path(xex, PATH_CAP, g_cfg.disc_path, L"default.xex");
    if (!valid_pe(pe) || file_is_newer(xex, pe) ||
        _wcsicmp(external_disc_path(g_cfg.disc_path), external_disc_path(g_cfg.saved_disc_path)) != 0) {
        if (reason_out) format_wide(reason_out, reason_cap, L"Updating retail executable data...");
        return 0;
    }
    if (!g_cfg.custom_shader_pack) {
        if (g_cfg.original_shaders) {
            if (g_cfg.rebuild_shaders || !managed_pack_current()) {
                if (reason_out) format_wide(reason_out, reason_cap, L"Xbox 360 Shaders need to be compiled from your ODST disc.");
                return 0;
            }
        } else if (!bundled_performance_pack(NULL, 0) && !managed_pack_current()) {
            if (reason_out) format_wide(reason_out, reason_cap, L"Bundled shaders are missing. Select 'Xbox 360 Shaders' or reinstall.");
            return 0;
        }
    }
    return 1;
}

static void ui_set_status(int pct, int err, const wchar_t *stage, const wchar_t *detail) {
    EnterCriticalSection(&g_ui.lock);
    BOOL changed = (pct >= 0 && pct != g_ui.progress_pct) || err != g_ui.has_error ||
                   (stage && wcsncmp(g_ui.stage_text, stage, 255)) ||
                   (detail && wcsncmp(g_ui.detail_text, detail, 511));
    if (pct >= 0) g_ui.progress_pct = pct;
    g_ui.has_error = err;
    if (stage) {
        wcsncpy(g_ui.stage_text, stage, 255);
        g_ui.stage_text[255] = 0;
    }
    if (detail) {
        wcsncpy(g_ui.detail_text, detail, 511);
        g_ui.detail_text[511] = 0;
    }
    if (changed && g_ui.hwnd && !g_ui.progress_pending)
        g_ui.progress_pending = PostMessageW(g_ui.hwnd, WM_APP_PROGRESS, 0, 0);
    LeaveCriticalSection(&g_ui.lock);
    if (prepare_only && stage && !err && pct >= 0) {
        char utf8[256] = {0};
        WideCharToMultiByte(CP_UTF8, 0, stage, -1, utf8, sizeof(utf8), NULL, NULL);
        printf("progress %.2g %s\n", pct / 100.0, utf8);
        fflush(stdout);
    }
}

// Encode arguments using the Windows CRT backslash and quote rules.
static int build_command_line(wchar_t *out, size_t cap, const wchar_t *const argv[]) {
    if (!cap) return 0;
    out[0] = 0;
    size_t used = 0;
    for (size_t arg = 0; argv[arg]; ++arg) {
        if (cap - used < (arg ? 4u : 3u)) return 0;
        if (arg) out[used++] = L' ';
        out[used++] = L'"';
        const wchar_t *p = argv[arg];
        for (;;) {
            size_t slashes = 0;
            while (*p == L'\\') {
                ++slashes;
                ++p;
            }
            if (*p == L'"' || !*p) slashes *= 2;
            if (*p == L'"') ++slashes;
            if (slashes + (*p ? 3u : 2u) > cap - used) return 0;
            while (slashes > 0) {
                out[used++] = L'\\';
                --slashes;
            }
            if (!*p) break;
            out[used++] = *p++;
        }
        out[used++] = L'"';
    }
    out[used] = 0;
    return 1;
}

// Run a windowless child, parsing the setup or prewarm progress protocol.
#include "launcher_prewarm.h"

static int run_tool_with_progress(const wchar_t *const argv[], HANDLE log_file,
                                  int pct_start, int pct_end, const wchar_t *stage_label,
                                  wchar_t *last_err, size_t last_err_cap) {
    if (InterlockedCompareExchange(&g_ui.cancel_requested, 0, 0)) return -2;

    wchar_t cmd[CMD_CAP];
    if (!build_command_line(cmd, CMD_CAP, argv)) {
        format_wide(last_err, last_err_cap, L"The helper command line is too long.");
        return -1;
    }

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE read_pipe = NULL, write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) return -1;
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    // A detached console program still writes to the inherited pipe. This
    // avoids starting a hidden console host just to check a warm stamp.
    DWORD flags = stage_label ? CREATE_NO_WINDOW : DETACHED_PROCESS;
    const wchar_t *cwd = stage_label ? g_cfg.data_dir : g_cfg.here_dir;
    if (!CreateProcessW(argv[0], cmd, NULL, NULL, TRUE, flags, NULL, cwd, &si, &pi)) {
        DWORD error = GetLastError();
        CloseHandle(read_pipe);
        CloseHandle(write_pipe);
        format_wide(last_err, last_err_cap, L"Failed to launch helper tool (error %lu).", error);
        return -1;
    }
    CloseHandle(write_pipe);
    CloseHandle(pi.hThread);

    EnterCriticalSection(&g_ui.lock);
    g_ui.active_child = pi.hProcess;
    if (InterlockedCompareExchange(&g_ui.cancel_requested, 0, 0)) TerminateProcess(pi.hProcess, 1);
    LeaveCriticalSection(&g_ui.lock);

    char chunk[1024];
    char line[1024];
    size_t line_len = 0;
    DWORD nread = 0;
    while (ReadFile(read_pipe, chunk, sizeof(chunk), &nread, NULL) && nread > 0) {
        if (log_file && log_file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(log_file, chunk, nread, &written, NULL);
        }
        if (g_cfg.headless) {
            HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
            if (hOut && hOut != INVALID_HANDLE_VALUE) {
                DWORD w = 0;
                WriteFile(hOut, chunk, nread, &w, NULL);
            }
        }
        for (DWORD i = 0; i < nread; ++i) {
            char c = chunk[i];
            if (c == '\r') continue;
            if (c == '\n') {
                line[line_len] = 0;
                if (!stage_label) {
                    prewarm_progress(line);
                } else if (strncmp(line, "PROGRESS ", 9) == 0) {
                    char *endp = NULL;
                    long p = strtol(line + 9, &endp, 10);
                    if (p < 0) p = 0;
                    if (p > 100) p = 100;
                    const char *msg = (endp && *endp == ' ') ? (endp + 1) : "";
                    int mapped = pct_start + (int)((p * (pct_end - pct_start)) / 100);
                    wchar_t wmsg[512] = {0};
                    MultiByteToWideChar(CP_UTF8, 0, msg, -1, wmsg, 511);
                    ui_set_status(mapped, 0, stage_label, wmsg);
                } else if (line[0] == '[') {
                    int cur = 0, tot = 0;
                    if (sscanf(line, "[%d/%d]", &cur, &tot) == 2 && tot > 0) {
                        int p = (cur * 92) / tot;
                        int mapped = pct_start + (p * (pct_end - pct_start)) / 100;
                        wchar_t wline[512] = {0};
                        MultiByteToWideChar(CP_UTF8, 0, line, -1, wline, 511);
                        ui_set_status(mapped, 0, stage_label, wline);
                    } else if (strncmp(line, "[ SPA ]", 7) == 0) {
                        int mapped = pct_start + (96 * (pct_end - pct_start)) / 100;
                        ui_set_status(mapped, 0, stage_label, L"Extracting achievement data and icons...");
                    }
                } else if (line_len > 0) {
                    wchar_t wline[512] = {0};
                    MultiByteToWideChar(CP_UTF8, 0, line, -1, wline, 511);
                    wcsncpy(last_err, wline, last_err_cap - 1);
                    last_err[last_err_cap - 1] = 0;
                }
                line_len = 0;
            } else if (line_len < sizeof(line) - 1) {
                line[line_len++] = c;
            }
        }
    }
    CloseHandle(read_pipe);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);

    EnterCriticalSection(&g_ui.lock);
    g_ui.active_child = NULL;
    LeaveCriticalSection(&g_ui.lock);
    CloseHandle(pi.hProcess);

    if (InterlockedCompareExchange(&g_ui.cancel_requested, 0, 0)) return -2;
    return (int)exit_code;
}

typedef struct {
    wchar_t path[PATH_CAP];
    wchar_t tmp[PATH_CAP];
    wchar_t backup[PATH_CAP];
    int had_previous;
} SetupFile;

static int remove_setup_file(const wchar_t *path) {
    if (DeleteFileW(path)) return 1;
    DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

static int prepare_setup_file(SetupFile *file, const wchar_t *dir, const wchar_t *name) {
    if (!join_path(file->path, PATH_CAP, dir, name)) return 0;
    if (!format_wide(file->tmp, PATH_CAP, L"%ls.tmp", file->path) ||
        !format_wide(file->backup, PATH_CAP, L"%ls.bak", file->path)) {
        file->tmp[0] = 0;
        return 0;
    }
    if (prepare_only && file_exists(file->path) && !remove_setup_file(file->backup)) return 0;
    return remove_setup_file(file->tmp);
}

static int move_setup_path(const wchar_t *from, const wchar_t *to) {
    return MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING);
}

static int sync_setup_file(const wchar_t *path) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    BOOL ok = FlushFileBuffers(file);
    return CloseHandle(file) && ok;
}

// Only used on extracted staging trees and retired caches. Never traverse links.
static void remove_disc_tree(const wchar_t *path, unsigned depth) {
    if (depth == 0) return;
    DWORD attr = GetFileAttributesW(path);
    if (attr == INVALID_FILE_ATTRIBUTES) return;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        DeleteFileW(path);
        return;
    }
    if (!(attr & FILE_ATTRIBUTE_REPARSE_POINT)) {
        wchar_t child[PATH_CAP];
        WIN32_FIND_DATAW entry;
        if (!join_path(child, PATH_CAP, path, L"*")) return;
        HANDLE find = FindFirstFileW(child, &entry);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0) continue;
                if (join_path(child, PATH_CAP, path, entry.cFileName)) remove_disc_tree(child, depth - 1);
            } while (FindNextFileW(find, &entry));
            FindClose(find);
        }
    }
    RemoveDirectoryW(path);
}

static int setup_cancelled(void) {
    return InterlockedCompareExchange(&g_ui.cancel_requested, 0, 0) != 0;
}

static int start_publishing(void) {
    EnterCriticalSection(&g_ui.lock);
    int publish = !setup_cancelled();
    g_ui.publishing = publish;
    LeaveCriticalSection(&g_ui.lock);
    return publish;
}

// Keep backups until every replacement has been published.
static int publish_setup(SetupFile files[], size_t count, const wchar_t *disc, const wchar_t *staged_disc,
                         const wchar_t *disc_backup) {
    size_t published = 0;
    int saved_disc = 0, moved_disc = 0, ok = 0;
    for (size_t i = 0; i < count; ++i) {
        SetupFile *file = &files[i];
        if (!sync_setup_file(file->tmp)) goto finish;
        DWORD attr = GetFileAttributesW(file->path);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) goto finish;
            continue;
        }
        if (!CreateHardLinkW(file->backup, file->path, NULL) && !CopyFileW(file->path, file->backup, TRUE)) {
            DWORD error = GetLastError();
            if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) remove_setup_file(file->backup);
            goto finish;
        }
        file->had_previous = 1;
    }
    if (!start_publishing()) goto finish;
    if (staged_disc[0]) {
        if (GetFileAttributesW(disc_backup) != INVALID_FILE_ATTRIBUTES) goto finish;
        if (GetFileAttributesW(disc) != INVALID_FILE_ATTRIBUTES) {
            if (!MoveFileW(disc, disc_backup)) goto finish;
            saved_disc = 1;
        }
        if (!MoveFileW(staged_disc, disc)) goto finish;
        moved_disc = 1;
    }
    for (; published < count; ++published) {
        if (!move_setup_path(files[published].tmp, files[published].path)) goto finish;
    }
    ok = 1;

finish:
    if (!ok) {
        for (size_t i = 0; i < published; ++i) {
            if (files[i].had_previous) {
                move_setup_path(files[i].backup, files[i].path);
                files[i].had_previous = 0;
            } else {
                remove_setup_file(files[i].path);
            }
        }
        if (moved_disc) move_setup_path(disc, staged_disc);
        if (saved_disc) move_setup_path(disc_backup, disc);
    } else if (saved_disc) {
        remove_disc_tree(disc_backup, 32);
    }
    for (size_t i = 0; i < count; ++i) {
        if (files[i].had_previous) remove_setup_file(files[i].backup);
    }
    return ok;
}

#include "launcher_prepare.h"

static DWORD WINAPI setup_worker_proc(LPVOID param) {
    (void)param;
    SetupFile files[5] = {0};
    size_t count = 0;
    wchar_t cached_disc[PATH_CAP], staged_disc[PATH_CAP] = {0}, disc_backup[PATH_CAP] = {0};
    wchar_t pack_manifest[PATH_CAP] = {0}, last_err[512] = {0};
    int ok = 0, rc = 0;
    HANDLE lock = INVALID_HANDLE_VALUE, log_file = INVALID_HANDLE_VALUE;

    ensure_dir_recursive(g_cfg.data_dir);
    wchar_t lock_path[PATH_CAP], log_path[PATH_CAP];
    if (!join_path(lock_path, PATH_CAP, g_cfg.data_dir, L".setup.lock") ||
        !join_path(log_path, PATH_CAP, g_cfg.data_dir, L"setup.log") ||
        !join_path(cached_disc, PATH_CAP, g_cfg.data_dir, L"disc"))
        goto staging_failed;
    lock = CreateFileW(lock_path, GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (lock == INVALID_HANDLE_VALUE) {
        DWORD error = GetLastError();
        if (error != ERROR_SHARING_VIOLATION) goto staging_failed;
        ui_set_status(0, 1, L"Halo 3: ODST Setup Is Busy", L"Another launcher is preparing this data folder.");
        goto finish;
    }
    log_file = CreateFileW(log_path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                          CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

    if (g_cfg.custom_shader_pack && !shader_pack_abi(g_cfg.shader_pack)) {
        ui_set_status(0, 1, L"Invalid Vulkan Shader Pack",
                      L"The specified pack is missing, corrupt, or incompatible. Provide a valid pack or remove the override.");
        goto finish;
    }

    int has_base = select_setup_disc();
    int need_extract = g_cfg.iso_path[0] != 0;
    if (has_base && !need_extract && !game_path_supported(g_cfg.disc_path, sizeof("\\maps\\mainmenu.map") - 1)) {
        ui_set_status(0, 1, L"ODST Disc Path Error",
                      L"Choose a shorter disc path with characters supported by the Windows system code page.");
        goto finish;
    }

    int want_original = !g_cfg.custom_shader_pack && (g_cfg.original_shaders || !bundled_performance_pack(NULL, 0));
    if (prepare_only) {
        wchar_t h100[PATH_CAP];
        if (need_extract || !has_base || !join_path(h100, PATH_CAP, g_cfg.disc_path, L"maps\\h100.map") ||
            !file_exists(h100)) {
            ui_set_status(0, 1, L"Invalid Halo 3: ODST Disc",
                          L"Choose the extracted retail Halo 3: ODST Disc 1 folder with default.xex and maps\\h100.map.");
            goto finish;
        }
        if (prepared_version_current() && check_setup_ready(NULL, 0)) {
            ui_set_status(100, 0, L"Already built", NULL);
            ok = 1;
            goto finish;
        }
        wchar_t marker[PATH_CAP];
        if (!join_path(marker, PATH_CAP, g_cfg.data_dir, L"setup.ready") || !remove_setup_file(marker))
            goto staging_failed;
        if (want_original && !managed_pack_current()) g_cfg.rebuild_shaders = 1;
    }
    const wchar_t *disc = g_cfg.disc_path;
    if (need_extract) {
        if (!validate_odst_iso(g_cfg.iso_path, last_err, 512)) {
            ui_set_status(0, 1, L"Invalid ODST Disc Image", last_err);
            goto finish;
        }
        wchar_t xiso[PATH_CAP], disc_tmp[PATH_CAP];
        if (!join_path(xiso, PATH_CAP, g_cfg.bin_dir, L"xiso.exe") ||
            !join_path(disc_tmp, PATH_CAP, g_cfg.data_dir, L"disc.tmp") ||
            !join_path(disc_backup, PATH_CAP, g_cfg.data_dir, L"disc.bak"))
            goto staging_failed;
        remove_disc_tree(disc_tmp, 32);
        if (!CreateDirectoryW(disc_tmp, NULL)) goto staging_failed;
        wcscpy(staged_disc, disc_tmp);
        disc = staged_disc;
        const wchar_t *label = want_original ? L"Step 1 of 2 - Extracting ODST Disc 1 image"
                                             : L"Extracting ODST Disc 1 image";
        ui_set_status(1, 0, label, L"Scanning Xbox 360 disc image...");
        const wchar_t *argv[] = { xiso, L"extract", L"--progress", g_cfg.iso_path, disc, NULL };
        last_err[0] = 0;
        rc = run_tool_with_progress(argv, log_file, 0, want_original ? 55 : 92, label, last_err, 512);
        if (setup_cancelled()) goto cancelled;
        if (rc != 0 || !is_valid_disc_dir(disc)) {
            ui_set_status(0, 1, L"ISO Extraction Failed",
                          rc != 0 && last_err[0] ? last_err :
                          L"Select a retail Halo 3: ODST Campaign Disc 1 ISO with default.xex, maps\\mainmenu.map, and maps\\h100.map.");
            goto finish;
        }
    } else if (!has_base) {
        wchar_t folder_reason[256] = {0};
        if (g_cfg.disc_path[0])
            validate_odst_disc_dir(g_cfg.disc_path, g_cfg.disc_path, folder_reason, 256);
        ui_set_status(0, 1, L"Invalid ODST Disc Folder",
                      folder_reason[0] ? folder_reason :
                      L"Select an extracted disc folder with default.xex, maps\\mainmenu.map, and maps\\h100.map.");
        goto finish;
    }

    const wchar_t *external = need_extract ? L"" : external_disc_path(disc);
    int disc_changed = _wcsicmp(external, g_cfg.saved_disc_path) != 0;
    wchar_t xex[PATH_CAP], active_pe[PATH_CAP];
    if (!join_path(xex, PATH_CAP, disc, L"default.xex") ||
        !join_path(active_pe, PATH_CAP, g_cfg.data_dir, L"default.pe"))
        goto staging_failed;
    const wchar_t *pe = active_pe;
    int need_pe = need_extract || disc_changed || !valid_pe(pe) || file_is_newer(xex, pe);
    if (need_pe) {
        wchar_t xex2pe[PATH_CAP];
        SetupFile *output = &files[count++];
        if (!join_path(xex2pe, PATH_CAP, g_cfg.bin_dir, L"xex2pe.exe") ||
            !prepare_setup_file(output, g_cfg.data_dir, L"default.pe"))
            goto staging_failed;
        pe = output->tmp;
        const wchar_t *label = L"Unpacking default.xex";
        int unpack_start = need_extract ? (want_original ? 56 : 93) : 2;
        ui_set_status(unpack_start, 0, label, L"Preparing the retail executable...");
        const wchar_t *argv[] = { xex2pe, xex, pe, NULL };
        last_err[0] = 0;
        rc = run_tool_with_progress(argv, log_file, unpack_start, want_original ? unpack_start + 2 : 99, label, last_err, 512);
        if (setup_cancelled()) goto cancelled;
        if (rc != 0 || !valid_pe(pe)) {
            ui_set_status(0, 1, L"XEX Unpack Failed",
                          rc != 0 && last_err[0] ? last_err : L"Failed to unpack a valid retail executable. See setup.log for details.");
            goto finish;
        }
    }

    int compiled_original = 0;
    if (want_original && (need_pe || g_cfg.rebuild_shaders || !managed_pack_current())) {
        wchar_t pack_dir[PATH_CAP], maps[PATH_CAP], shaderpack[PATH_CAP], jobs[32], abi[8];
        parent_dir(g_cfg.shader_pack, pack_dir, PATH_CAP);
        ensure_dir_recursive(pack_dir);
        SetupFile *output = &files[count++];
        if (!join_path(maps, PATH_CAP, disc, L"maps") ||
            !join_path(shaderpack, PATH_CAP, g_cfg.bin_dir, L"shaderpack.exe") ||
            !prepare_setup_file(output, pack_dir, L"odst_shaders.pack") ||
            !format_wide(jobs, 32, L"%d", g_cfg.jobs) ||
            !format_wide(abi, 8, L"%d", XE_ABI_VERSION))
            goto staging_failed;
        if (!format_wide(pack_manifest, PATH_CAP, L"%ls.tsv", output->tmp)) {
            pack_manifest[0] = 0;
            goto staging_failed;
        }
        if (!remove_setup_file(pack_manifest)) goto staging_failed;
        const wchar_t *argv[] = { shaderpack, L"--xenos", L"--xenos-abi", abi, L"--all", L"--progress",
                                  L"--maps-dir", maps, L"--executable", pe, L"--out", output->tmp, L"-j", jobs, NULL };
        const wchar_t *label = L"Compiling Vulkan Shaders";
        int shader_start = need_extract ? 58 : 5;
        ui_set_status(shader_start, 0, label, L"Reading Halo 3: ODST map files...");
        last_err[0] = 0;
        rc = run_tool_with_progress(argv, log_file, shader_start, 99, label, last_err, 512);
        if (setup_cancelled()) goto cancelled;
        if (rc != 0 || shader_pack_abi(output->tmp) != XE_ABI_VERSION) {
            ui_set_status(0, 1, L"Shader Compilation Failed",
                          !g_ui.hwnd && rc != 0 && last_err[0] ? last_err :
                          L"Could not build the Original shader pack. See setup.log for details.");
            goto finish;
        }
        if (g_cfg.shader_abi[0]) {
            SetupFile *stamp = &files[count++];
            if (!prepare_setup_file(stamp, pack_dir, L"abi.txt") ||
                !write_small_text_file(stamp->tmp, g_cfg.shader_abi))
                goto staging_failed;
        }
        compiled_original = 1;
    }

    if (disc_changed) {
        SetupFile *prefs = &files[count++];
        if (!prepare_setup_file(prefs, g_cfg.data_dir, L"launcher.ini") ||
            !write_launcher_prefs(prefs->tmp, external))
            goto staging_failed;
    }
    if (prepare_only) {
        SetupFile *marker = &files[count++];
        if (!prepare_setup_file(marker, g_cfg.data_dir, L"setup.ready") ||
            !write_small_text_file(marker->tmp, SETUP_VERSION))
            goto staging_failed;
    }
    if (!publish_setup(files, count, cached_disc, staged_disc, disc_backup)) goto staging_failed;
    if (pack_manifest[0]) {
        wchar_t manifest[PATH_CAP];
        if (format_wide(manifest, PATH_CAP, L"%ls.tsv", g_cfg.shader_pack))
            move_setup_path(pack_manifest, manifest);
    }
    if (need_extract) {
        wcscpy(g_cfg.disc_path, cached_disc);
        g_cfg.iso_path[0] = 0;
        g_cfg.reextract = 0;
    }
    if (disc_changed) wcscpy(g_cfg.saved_disc_path, external);
    g_cfg.rebuild_shaders = 0;
    ui_set_status(prepare_only ? 100 : 0, 0, L"Ready to play",
                  (compiled_original || g_cfg.original_shaders) ? L"Retail disc and Xbox 360 Shaders ready." :
                  L"Retail disc ready.");
    ok = 1;
    goto finish;

staging_failed:
    if (!setup_cancelled()) {
        ui_set_status(0, 1, L"Setup Could Not Save Files",
                      L"Check available space, data-folder permissions, and path length, then try again.");
        goto finish;
    }
cancelled:
    if (g_ui.original_compile_job) {
        ui_set_status(0, 0, L"Ready to play", L"Xbox 360 Shaders compile cancelled.");
    } else {
        ui_set_status(0, 0, L"Setup cancelled.", L"Select your ODST Disc 1 image or disc folder to try again.");
    }

finish:
    for (size_t i = 0; i < count; ++i) {
        if (files[i].tmp[0]) remove_setup_file(files[i].tmp);
    }
    if (pack_manifest[0]) remove_setup_file(pack_manifest);
    if (staged_disc[0]) remove_disc_tree(staged_disc, 32);
    if ((g_cfg.headless || prepare_only) && !ok) fwprintf(stderr, L"%ls: %ls\n", g_ui.stage_text, g_ui.detail_text);
    if (log_file != INVALID_HANDLE_VALUE) CloseHandle(log_file);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    if (g_ui.hwnd) PostMessageW(g_ui.hwnd, WM_APP_DONE, (WPARAM)ok, 0);
    return ok ? 0 : 1;
}

static RECT scaled_rect(UiRect r) {
    RECT rect = {s_px(r.x), s_px(r.y), s_px(r.x + r.w), s_px(r.y + r.h)};
    return rect;
}

static void set_control_text(HWND control, const wchar_t *label) {
    wchar_t current[128];
    GetWindowTextW(control, current, 128);
    if (wcscmp(current, label) != 0) SetWindowTextW(control, label);
}

static void place_control(HWND control, UiRect r, const wchar_t *label, BOOL visible, BOOL enabled) {
    if (!control) return;
    DWORD style = (DWORD)GetWindowLongPtrW(control, GWL_STYLE);
    if (visible) {
        RECT old, next = scaled_rect(r);
        GetWindowRect(control, &old);
        MapWindowPoints(NULL, g_ui.hwnd, (POINT *)&old, 2);
        if (!EqualRect(&old, &next))
            SetWindowPos(control, NULL, next.left, next.top, next.right - next.left, next.bottom - next.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        if (label) set_control_text(control, label);
        if (!!IsWindowEnabled(control) != !!enabled) EnableWindow(control, enabled);
    }
    if (!!(style & WS_VISIBLE) != !!visible) ShowWindow(control, visible ? SW_SHOWNA : SW_HIDE);
}

// Called on layout/worker transitions only. Progress messages never touch child windows.
static void update_button_states(void) {
    BOOL idle = !g_ui.busy, ready = idle && g_ui.ready_to_play;
    BOOL rebuild = idle && g_cfg.original_shaders && !g_cfg.custom_shader_pack && !g_cfg.iso_path[0] && is_valid_disc_dir(g_cfg.disc_path);
    place_control(g_ui.btn_play, ui_primary, NULL, ready, TRUE);
    place_control(g_ui.btn_iso, ready ? ui_change_iso : ui_primary,
                  ready ? L"Change disc ISO" : L"Select ODST Disc 1 ISO", idle, TRUE);
    place_control(g_ui.btn_folder, ready ? ui_change_folder : ui_folder,
                  ready ? L"Choose folder" : L"Choose extracted folder", idle, TRUE);
    place_control(g_ui.btn_rebuild, ui_rebuild, NULL, TRUE, rebuild);
    place_control(g_ui.btn_data, ui_data, NULL, TRUE, TRUE);
    place_control(g_ui.btn_cancel, ui_close, idle ? L"Close" : L"Cancel", TRUE, TRUE);
    place_control(g_ui.edit_profile, (UiRect){UI_INP_X + 10, UI_INP_Y + 8, UI_INP_W - 20, 21},
                  NULL, idle, TRUE);
    place_control(g_ui.btn_prof_menu, (UiRect){UI_DRP_X, UI_DRP_Y, UI_DRP_W, UI_DRP_H},
                  NULL, TRUE, idle && g_cfg.profile_count > 1);
    if (g_ui.btn_version) {
        int vw = g_ui.ver_pinned[0] ? 186 : 112;
        place_control(g_ui.btn_version, (UiRect){776 - vw, 32, vw, 28},
                      g_ui.version_tag, g_ui.can_switch_version, idle);
    }
    InvalidateRect(g_ui.hwnd, NULL, FALSE);
}

static void set_graphics_environment(void) {
    if (g_cfg.data_scoped) SetEnvironmentVariableW(L"ODST_DATA", g_cfg.data_dir);
    SetEnvironmentVariableW(L"ODST_DISC", g_cfg.disc_path);
    if (g_cfg.custom_shader_pack) {
        SetEnvironmentVariableW(L"ODST_SHADER_PACK", g_cfg.shader_pack);
    } else if (!g_cfg.original_shaders) {
        wchar_t perf[PATH_CAP];
        if (bundled_performance_pack(perf, PATH_CAP))
            SetEnvironmentVariableW(L"ODST_SHADER_PACK", perf);
        else
            SetEnvironmentVariableW(L"ODST_SHADER_PACK", NULL);
    } else {
        SetEnvironmentVariableW(L"ODST_SHADER_PACK", NULL);
    }
    wchar_t tmp[64];
    if (!GetEnvironmentVariableW(L"ODST_VULKAN", tmp, 64))
        SetEnvironmentVariableW(L"ODST_VULKAN", L"1");
}

static DWORD WINAPI prewarm_worker(LPVOID unused) {
    (void)unused;
    wchar_t exe[PATH_CAP], error[128];
    const wchar_t *argv[] = {exe, NULL};
    if (join_path(exe, PATH_CAP, g_cfg.bin_dir, L"halo3-odst.exe"))
        run_tool_with_progress(argv, NULL, 0, 100, NULL, error, 128);
    EnterCriticalSection(&g_ui.lock);
    g_ui.prewarm_finished = 1;
    if (g_ui.hwnd) PostMessageW(g_ui.hwnd, WM_APP_DONE, 0, 0);
    LeaveCriticalSection(&g_ui.lock);
    return 0;
}

static void start_prewarm(void) {
    set_graphics_environment();
    g_ui.prewarming = g_ui.busy = 1;
    g_ui.publishing = 0;
    InterlockedExchange(&g_ui.cancel_requested, 0);
    g_ui.prewarm_progress = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (SetEnvironmentVariableW(L"ODST_PREWARM_ONLY", L"1"))
        g_ui.worker_thread = CreateThread(NULL, 0, prewarm_worker, NULL, 0, NULL);
    if (g_ui.hwnd && !g_ui.worker_thread) PostMessageW(g_ui.hwnd, WM_APP_DONE, 0, 0);
}

static void start_setup_worker(void) {
    if (g_ui.busy) return;
    InterlockedExchange(&g_ui.cancel_requested, 0);
    g_ui.publishing = 0;
    g_ui.ready_to_play = 0;
    g_ui.busy = 1;
    g_ui.has_error = 0;
    g_ui.progress_pct = 0;
    update_button_states();
    g_ui.worker_thread = CreateThread(NULL, 0, setup_worker_proc, NULL, 0, NULL);
    if (!g_ui.worker_thread) {
        g_ui.busy = 0;
        ui_set_status(0, 1, L"Setup Could Not Start", L"Try selecting your ODST media again.");
        update_button_states();
    }
}

static void pick_iso_file(HWND hwnd) {
    wchar_t path[PATH_CAP] = {0};
    OPENFILENAMEW ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Xbox 360 ISO Images (*.iso)\0*.iso\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = PATH_CAP;
    ofn.lpstrTitle = L"Select your retail Halo 3: ODST Disc 1 ISO";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        wchar_t reason[256] = {0};
        if (validate_odst_iso(path, reason, 256)) {
            wcsncpy(g_cfg.iso_path, path, PATH_CAP - 1);
            g_cfg.disc_path[0] = 0;
            g_cfg.reextract = 1;
            start_setup_worker();
        } else {
            ui_set_status(0, 1, L"Invalid ODST Disc Image", reason);
        }
    }
}

static void pick_disc_folder(HWND hwnd) {
    BROWSEINFOW bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.hwndOwner = hwnd;
    bi.lpszTitle = L"Select your extracted retail ODST Disc 1 folder (containing default.xex and maps\\)";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_NONEWFOLDERBUTTON;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t path[PATH_CAP] = {0};
        if (SHGetPathFromIDListW(pidl, path)) {
            wchar_t reason[256] = {0};
            if (!validate_odst_disc_dir(g_cfg.disc_path, path, reason, 256)) {
                ui_set_status(0, 1, L"Invalid ODST Disc Folder", reason);
            } else {
                g_cfg.iso_path[0] = 0;
                g_cfg.reextract = 0;
                start_setup_worker();
            }
        }
        CoTaskMemFree(pidl);
    }
}

static COLORREF gdi_color(uint32_t rgb) {
    return RGB(rgb >> 16, rgb >> 8, rgb);
}

static void draw_round_rect(HDC dc, RECT rect, int radius, uint32_t fill, uint32_t edge) {
    HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, gdi_color(fill));
    SetDCPenColor(dc, gdi_color(edge));
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, s_px(2 * radius), s_px(2 * radius));
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}

static void label(HDC dc, UiRect r, HFONT font, uint32_t color, const wchar_t *str, UINT flags) {
    RECT rect = scaled_rect(r);
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, gdi_color(color));
    DrawTextW(dc, str, -1, &rect, DT_NOPREFIX | flags);
    SelectObject(dc, old);
}

#define LINE_TEXT (DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS)

static void release_buffers(void) {
    if (g_ui.back_dc) DeleteDC(g_ui.back_dc);
    if (g_ui.art_dc) DeleteDC(g_ui.art_dc);
    if (g_ui.back_bitmap) DeleteObject(g_ui.back_bitmap);
    if (g_ui.art_bitmap) DeleteObject(g_ui.art_bitmap);
    g_ui.back_dc = g_ui.art_dc = NULL;
    g_ui.back_bitmap = g_ui.art_bitmap = NULL;
}

static void paint_static_labels(HDC dc) {
    label(dc, (UiRect){25, 22, 48, 48}, g_ui.font_small, COL_TEXT, L"ODST", LINE_TEXT | DT_CENTER);
    SetTextCharacterExtra(dc, s_px(3));
    label(dc, (UiRect){88, 20, 280, 52}, g_ui.font_title, COL_TEXT, L"HALO 3: ODST", LINE_TEXT);
    SetTextCharacterExtra(dc, 0);
    if (!g_ui.can_switch_version) {
        label(dc, (UiRect){284, 20, 492, 52}, g_ui.font_small, COL_TEXT_DIM, g_ui.version_tag, LINE_TEXT | DT_RIGHT);
    }
    label(dc, (UiRect){480, 101, 276, 36}, g_ui.font_section, COL_TEXT, L"Player profile", LINE_TEXT);
    label(dc, (UiRect){480, 139, 120, 27}, g_ui.font_body, COL_TEXT_DIM, L"Gamertag", LINE_TEXT);
    label(dc, (UiRect){600, 139, 156, 27}, g_ui.font_small, COL_TEXT_DIM, L"1–15 characters", LINE_TEXT | DT_RIGHT);
    label(dc, (UiRect){508, UI_CHK_Y + 20, 248, 26}, g_ui.font_small, COL_TEXT_DIM, L"Hold Shift on launch to reopen.", LINE_TEXT);
    label(dc, (UiRect){44, 380, 382, 36}, g_ui.font_section, COL_TEXT, L"Shader Cache", LINE_TEXT);
    label(dc, (UiRect){480, 380, 276, 36}, g_ui.font_section, COL_TEXT, L"Data folder", LINE_TEXT);
    label(dc, (UiRect){480, 408, 276, 23}, g_ui.font_small, COL_TEXT_DIM, g_cfg.data_dir,
          DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);
}

static BOOL ensure_buffers(HWND hwnd, HDC dc) {
    RECT client;
    GetClientRect(hwnd, &client);
    if (g_ui.back_dc && client.right == g_ui.buffer_w && client.bottom == g_ui.buffer_h &&
        g_ui.dpi == g_ui.buffer_dpi) return TRUE;
    release_buffers();
    if (client.right <= 0 || client.bottom <= 0) return FALSE;
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = client.right;
    bi.bmiHeader.biHeight = -client.bottom;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    g_ui.art_bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    g_ui.back_bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
    g_ui.art_dc = CreateCompatibleDC(dc);
    g_ui.back_dc = CreateCompatibleDC(dc);
    if (!g_ui.art_bitmap || !g_ui.back_bitmap || !g_ui.art_dc || !g_ui.back_dc) {
        release_buffers();
        return FALSE;
    }
    SelectObject(g_ui.art_dc, g_ui.art_bitmap);
    SelectObject(g_ui.back_dc, g_ui.back_bitmap);
    g_ui.buffer_w = client.right;
    g_ui.buffer_h = client.bottom;
    g_ui.buffer_dpi = g_ui.dpi;
    Surface art = {client.right, client.bottom, g_ui.dpi / 96.f, bits};
    paint_backdrop(&art, 0);
    paint_static_labels(g_ui.art_dc);
    return TRUE;
}

static void copy_rect(HDC dest, HDC source, RECT r) {
    BitBlt(dest, r.left, r.top, r.right - r.left, r.bottom - r.top, source, r.left, r.top, SRCCOPY);
}

// Paint each native button into the same off-screen DC as the parent. Its only visible
// draw is a single blit, including the correct card gradient behind its rounded corners.
static void draw_owner_button(const DRAWITEMSTRUCT *dis) {
    RECT r;
    GetWindowRect(dis->hwndItem, &r);
    MapWindowPoints(NULL, g_ui.hwnd, (POINT *)&r, 2);
    if (!ensure_buffers(g_ui.hwnd, dis->hDC)) return;
    HDC dc = g_ui.back_dc;
    copy_rect(dc, g_ui.art_dc, r);
    BOOL disabled = (dis->itemState & ODS_DISABLED) != 0;
    BOOL down = (dis->itemState & ODS_SELECTED) != 0;
    BOOL hot = dis->hwndItem == g_ui.hover_btn;
    BOOL primary = dis->CtlID == IDC_BTN_PLAY || (dis->CtlID == IDC_BTN_ISO && !g_ui.ready_to_play);
    BOOL is_ver = dis->CtlID == IDC_BTN_VERSION;
    uint32_t fill = disabled ? COL_BTN_DIS :
                    primary ? (down ? COL_GOLD_DN : hot ? COL_GOLD_HI : COL_GOLD) :
                    is_ver ? (down ? COL_BTN_DN : hot ? COL_BTN_HI : COL_BAR_BG) :
                              (down ? COL_BTN_DN : hot ? COL_BTN_HI : COL_BTN);
    uint32_t edge = primary ? fill : hot && !disabled ? COL_ACCENT : COL_LINE;
    uint32_t fg = disabled ? COL_TEXT_DIS : primary ? COL_INK : (is_ver && !hot) ? COL_TEXT_DIM : COL_TEXT;
    if ((dis->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS) edge = COL_ACCENT;
    draw_round_rect(dc, r, is_ver ? 6 : 9, fill, edge);
    if (dis->CtlID == IDC_BTN_PROF_MENU) {
        int x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
        POINT tri[] = {{x-s_px(5),y-s_px(2)}, {x+s_px(5),y-s_px(2)}, {x,y+s_px(3)}};
        HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        HGDIOBJ pen = SelectObject(dc, GetStockObject(NULL_PEN));
        SetDCBrushColor(dc, gdi_color(fg));
        Polygon(dc, tri, 3);
        SelectObject(dc, pen);
        SelectObject(dc, brush);
    } else if (is_ver) {
        wchar_t text[128];
        GetWindowTextW(dis->hwndItem, text, 128);
        RECT tr = r;
        tr.left += s_px(10);
        tr.right -= s_px(20);
        HGDIOBJ old = SelectObject(dc, g_ui.font_small);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, gdi_color(fg));
        DrawTextW(dc, text, -1, &tr, DT_NOPREFIX | DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, old);
        int x = r.right - s_px(12), y = (r.top + r.bottom) / 2;
        POINT tri[] = {{x-s_px(4),y-s_px(2)}, {x+s_px(4),y-s_px(2)}, {x,y+s_px(2)}};
        HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        HGDIOBJ pen = SelectObject(dc, GetStockObject(NULL_PEN));
        SetDCBrushColor(dc, gdi_color(fg));
        Polygon(dc, tri, 3);
        SelectObject(dc, pen);
        SelectObject(dc, brush);
    } else {
        wchar_t text[128];
        GetWindowTextW(dis->hwndItem, text, 128);
        HGDIOBJ old = SelectObject(dc, primary ? g_ui.font_action : g_ui.font_body);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, gdi_color(fg));
        DrawTextW(dc, text, -1, &r, DT_NOPREFIX | DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old);
    }
    BitBlt(dis->hDC, 0, 0, r.right-r.left, r.bottom-r.top, dc, r.left, r.top, SRCCOPY);
}

static void paint_status(HDC dc) {
    wchar_t stage[256], detail[512];
    EnterCriticalSection(&g_ui.lock);
    wcscpy(stage, g_ui.stage_text);
    wcscpy(detail, g_ui.detail_text);
    int pct = g_ui.progress_pct > 100 ? 100 : g_ui.progress_pct, err = g_ui.has_error;
    LeaveCriticalSection(&g_ui.lock);

    HFONT old = SelectObject(dc, g_ui.font_stage);
    SIZE extent;
    GetTextExtentPoint32W(dc, stage, (int)wcslen(stage), &extent);
    SelectObject(dc, old);
    label(dc, (UiRect){44, 101, 382, 38}, extent.cx > s_px(382) ? g_ui.font_section : g_ui.font_stage,
          err ? COL_ERR : COL_TEXT, stage, LINE_TEXT);
    label(dc, (UiRect){44, 143, 382, g_ui.busy ? 85 : 50}, err ? g_ui.font_small : g_ui.font_body, COL_TEXT_DIM, detail,
          DT_WORDBREAK | DT_END_ELLIPSIS);
    if (g_ui.busy) {
        UiRect bar = {44,242,382,8};
        draw_round_rect(dc, scaled_rect(bar), 4, COL_BAR_BG, COL_LINE);
        if (pct > 0) {
            bar.w = bar.w * pct / 100;
            draw_round_rect(dc, scaled_rect(bar), 4, COL_ACCENT, COL_ACCENT);
        }
        wchar_t percent[16];
        format_wide(percent, 16, L"%d%%", pct);
        label(dc, (UiRect){44, 254, 382, 28}, g_ui.font_body, COL_ACCENT, percent, LINE_TEXT | DT_RIGHT);
    }
}

static void paint_profile(HDC dc) {
    draw_round_rect(dc, scaled_rect((UiRect){UI_INP_X, UI_INP_Y, UI_INP_W, UI_INP_H}), 8, COL_BAR_BG,
                    g_ui.profile_err[0] ? COL_ERR : COL_LINE);
    if (g_ui.busy) {
        wchar_t name[GAMERTAG_MAX + 1];
        GetWindowTextW(g_ui.edit_profile, name, GAMERTAG_MAX + 1);
        label(dc, (UiRect){UI_INP_X+10, UI_INP_Y, UI_INP_W-20, UI_INP_H}, g_ui.font_body,
              COL_TEXT_DIS, name, LINE_TEXT);
    }
    label(dc, (UiRect){480, 207, 276, 27}, g_ui.font_small, COL_ERR, g_ui.profile_err, LINE_TEXT);
    RECT cb = scaled_rect((UiRect){UI_CHK_X, UI_CHK_Y+1, 18, 18});
    draw_round_rect(dc, cb, 4, g_cfg.skip_launcher ? COL_ACCENT : COL_BAR_BG,
                    g_ui.chk_hover && !g_ui.busy ? COL_ACCENT : COL_LINE);
    if (g_cfg.skip_launcher) {
        HPEN pen = CreatePen(PS_SOLID, s_px(2), gdi_color(COL_INK));
        HGDIOBJ old = SelectObject(dc, pen);
        MoveToEx(dc, cb.left + s_px(4), cb.top + s_px(9), NULL);
        LineTo(dc, cb.left + s_px(7), cb.top + s_px(12));
        LineTo(dc, cb.left + s_px(14), cb.top + s_px(5));
        SelectObject(dc, old);
        DeleteObject(pen);
    }
    label(dc, (UiRect){508, UI_CHK_Y - 5, 248, 29}, g_ui.font_body, g_ui.busy ? COL_TEXT_DIS : COL_TEXT,
          L"Skip launcher on startup", LINE_TEXT);

    int orig_en = !g_ui.busy && !g_cfg.custom_shader_pack;
    RECT ocb = scaled_rect((UiRect){UI_ORIG_CHK_X, UI_ORIG_CHK_Y + 1, 18, 18});
    draw_round_rect(dc, ocb, 4, (g_cfg.original_shaders && !g_cfg.custom_shader_pack) ? COL_ACCENT : COL_BAR_BG,
                    g_ui.orig_chk_hover && orig_en ? COL_ACCENT : COL_LINE);
    if (g_cfg.original_shaders && !g_cfg.custom_shader_pack) {
        HPEN pen = CreatePen(PS_SOLID, s_px(2), gdi_color(COL_INK));
        HGDIOBJ old = SelectObject(dc, pen);
        MoveToEx(dc, ocb.left + s_px(4), ocb.top + s_px(9), NULL);
        LineTo(dc, ocb.left + s_px(7), ocb.top + s_px(12));
        LineTo(dc, ocb.left + s_px(14), ocb.top + s_px(5));
        SelectObject(dc, old);
        DeleteObject(pen);
    }
    const wchar_t *orig_sub = g_cfg.custom_shader_pack ? L"Using custom shader pack." :
                              !g_cfg.original_shaders ? L"Only select this if you're having shader problems." :
                              managed_pack_current() ? L"Installed. Toggle with F10 in-game." :
                              L"Will compile from your ODST disc.";
    label(dc, (UiRect){508, UI_ORIG_CHK_Y - 5, 248, 29}, g_ui.font_body, orig_en ? COL_TEXT : COL_TEXT_DIS,
          L"Xbox 360 Shaders", LINE_TEXT);
    label(dc, (UiRect){508, UI_ORIG_CHK_Y + 24, 248, 36}, g_ui.font_small, COL_TEXT_DIM, orig_sub,
          DT_WORDBREAK | DT_END_ELLIPSIS);
}

static void paint_window(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(hwnd, &ps);
    RECT dirty = ps.rcPaint;
    if (IsRectEmpty(&dirty) || !ensure_buffers(hwnd, screen)) {
        EndPaint(hwnd, &ps);
        return;
    }
    HDC dc = g_ui.back_dc;
    int saved = SaveDC(dc);
    IntersectClipRect(dc, dirty.left, dirty.top, dirty.right, dirty.bottom);
    copy_rect(dc, g_ui.art_dc, dirty);
    RECT status = scaled_rect(ui_status);
    if (RectVisible(dc, &status)) paint_status(dc);
    RECT profile = scaled_rect((UiRect){UI_INP_X, UI_INP_Y, 276, 180});
    if (RectVisible(dc, &profile)) paint_profile(dc);
    RECT library = scaled_rect((UiRect){44, 408, 382, 23});
    if (RectVisible(dc, &library)) {
        const wchar_t *shader_sub = g_cfg.custom_shader_pack ? L"Using custom Vulkan shader pack" :
                                    !g_cfg.original_shaders ? (bundled_performance_pack(NULL, 0) ? L"Using built-in Performance shaders" : L"Bundled Performance shaders missing") :
                                    managed_pack_current() ? L"Xbox 360 Shaders cached" :
                                                             L"Compiled from disc when Xbox 360 Shaders is enabled";
        label(dc, (UiRect){44, 408, 382, 23}, g_ui.font_small, COL_TEXT_DIM, shader_sub, LINE_TEXT);
    }
    RestoreDC(dc, saved);
    copy_rect(screen, dc, dirty);
    EndPaint(hwnd, &ps);
}

static RECT skip_checkbox_rect(void) {
    return scaled_rect((UiRect){UI_CHK_X, UI_CHK_Y, UI_CHK_W, UI_CHK_H});
}

static RECT orig_checkbox_rect(void) {
    return scaled_rect((UiRect){UI_ORIG_CHK_X, UI_ORIG_CHK_Y, UI_ORIG_CHK_W, UI_ORIG_CHK_H});
}

static void set_profile_error(HWND hwnd, const wchar_t *error) {
    if (wcscmp(error, g_ui.profile_err) == 0) return;
    wcscpy(g_ui.profile_err, error);
    RECT r = scaled_rect((UiRect){UI_INP_X, UI_INP_Y, 276, 66});
    InvalidateRect(hwnd, &r, FALSE);
}

static void show_profile_menu(HWND hwnd) {
    if (g_cfg.profile_count <= 1) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    for (int i = 0; i < g_cfg.profile_count; ++i) {
        wchar_t wname[64] = {0};
        MultiByteToWideChar(CP_UTF8, 0, g_cfg.profiles[i], -1, wname, 63);
        UINT flags = MF_STRING | (gamertag_ieq(g_cfg.profiles[i], g_cfg.profile_name) ? MF_CHECKED : 0);
        AppendMenuW(menu, flags, (UINT_PTR)(IDM_PROF_BASE + i), wname);
    }
    RECT br;
    GetWindowRect(g_ui.btn_prof_menu, &br);
    TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, br.left - s_px(UI_DRP_X - UI_INP_X), br.bottom + s_px(2), 0, hwnd, NULL);
    DestroyMenu(menu);
}

static void relaunch_self_after_update(void);

static const wchar_t *version_norm_w(const wchar_t *s) {
    if (!s) return L"";
    if (s[0] == L'v' || s[0] == L'V') return s + 1;
    return s;
}

static int version_eq_w(const wchar_t *a, const wchar_t *b) {
    return _wcsicmp(version_norm_w(a), version_norm_w(b)) == 0;
}

static int can_switch_version_win(void) {
    wchar_t managed[2];
    if (GetEnvironmentVariableW(L"RECOMPLAUNCHER", managed, 2) == 1 && managed[0] == L'1') return 0;
    wchar_t ps1[PATH_CAP];
    join_path(ps1, PATH_CAP, g_cfg.bin_dir, L"update.ps1");
    return file_exists(ps1) ? 1 : 0;
}

static void load_pinned_version_win(void) {
    g_ui.ver_pinned[0] = 0;
    wchar_t path[PATH_CAP];
    join_path(path, PATH_CAP, g_cfg.data_dir, L"pinned_version.txt");
    wchar_t buf[64] = {0};
    read_small_text_file(path, buf, 64);
    size_t n = wcslen(buf);
    while (n > 0 && (buf[n - 1] == L'\r' || buf[n - 1] == L'\n' || buf[n - 1] == L' ' || buf[n - 1] == L'\t'))
        buf[--n] = 0;
    if (buf[0] && _wcsicmp(buf, L"latest") != 0 && _wcsicmp(buf, L"auto") != 0) {
        wcsncpy(g_ui.ver_pinned, buf, 63);
        g_ui.ver_pinned[63] = 0;
    }
}

static void save_pinned_version_win(const wchar_t *tag) {
    wchar_t path[PATH_CAP];
    join_path(path, PATH_CAP, g_cfg.data_dir, L"pinned_version.txt");
    if (!tag || !tag[0] || _wcsicmp(tag, L"latest") == 0 || _wcsicmp(tag, L"auto") == 0) {
        g_ui.ver_pinned[0] = 0;
        DeleteFileW(path);
        return;
    }
    ensure_dir_recursive(g_cfg.data_dir);
    HANDLE hf = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf != INVALID_HANDLE_VALUE) {
        char utf8[96] = {0};
        int len = WideCharToMultiByte(CP_UTF8, 0, tag, -1, utf8, (int)sizeof(utf8) - 2, NULL, NULL);
        if (len > 1) {
            utf8[len - 1] = '\n';
            DWORD written = 0;
            WriteFile(hf, utf8, (DWORD)len, &written, NULL);
        }
        CloseHandle(hf);
    }
    wcsncpy(g_ui.ver_pinned, tag, 63);
    g_ui.ver_pinned[63] = 0;
}

static int version_is_prerelease_channel_w(void) {
    return _wcsicmp(g_ui.ver_pinned, L"prerelease") == 0 || _wcsicmp(g_ui.ver_pinned, L"pre") == 0;
}

static void format_version_label_win(void) {
    char raw_version[512] = "", tag[560];
    WideCharToMultiByte(CP_UTF8, 0, g_cfg.local_version, -1, raw_version, sizeof(raw_version), NULL, NULL);
    version_tag(tag, sizeof(tag), raw_version);
    wchar_t base[160] = {0};
    MultiByteToWideChar(CP_UTF8, 0, tag, -1, base, 159);
    if (g_ui.can_switch_version && version_is_prerelease_channel_w()) {
        _snwprintf(g_ui.version_tag, 191, L"%ls (Pre-release)", base);
        g_ui.version_tag[191] = 0;
    } else if (g_ui.can_switch_version && g_ui.ver_pinned[0]) {
        _snwprintf(g_ui.version_tag, 191, L"%ls (Pinned)", base);
        g_ui.version_tag[191] = 0;
    } else {
        wcsncpy(g_ui.version_tag, base, 191);
        g_ui.version_tag[191] = 0;
    }
}

static DWORD WINAPI version_list_worker_win(LPVOID unused) {
    (void)unused;
    wchar_t ps1[PATH_CAP], system_dir[PATH_CAP], powershell[PATH_CAP];
    join_path(ps1, PATH_CAP, g_cfg.bin_dir, L"update.ps1");
    UINT system_len = GetSystemDirectoryW(system_dir, PATH_CAP);
    wchar_t tags[VERSION_LIST_MAX][64];
    int is_pre[VERSION_LIST_MAX] = {0};
    int count = 0;
    if (file_exists(ps1) && system_len && system_len < PATH_CAP &&
        join_path(powershell, PATH_CAP, system_dir, L"WindowsPowerShell\\v1.0\\powershell.exe")) {
        wchar_t cmd[CMD_CAP];
        const wchar_t *argv[] = {
            powershell, L"-NoProfile", L"-NonInteractive", L"-WindowStyle", L"Hidden", L"-ExecutionPolicy",
            L"Bypass", L"-File", ps1, L"-InstallDir", g_cfg.here_dir, L"-ListVersions", NULL
        };
        if (build_command_line(cmd, CMD_CAP, argv)) {
            SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
            HANDLE rd = NULL, wr = NULL;
            if (CreatePipe(&rd, &wr, &sa, 0)) {
                SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
                STARTUPINFOW si;
                ZeroMemory(&si, sizeof(si));
                si.cb = sizeof(si);
                si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
                si.hStdOutput = wr;
                si.hStdError = wr;
                si.wShowWindow = SW_HIDE;
                PROCESS_INFORMATION pi;
                ZeroMemory(&pi, sizeof(pi));
                BOOL ok = CreateProcessW(powershell, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, g_cfg.here_dir, &si, &pi);
                CloseHandle(wr);
                if (ok) {
                    char buf[4096];
                    DWORD total = 0, got = 0;
                    while (total < sizeof(buf) - 1 && ReadFile(rd, buf + total, (DWORD)(sizeof(buf) - 1 - total), &got, NULL) && got > 0) {
                        total += got;
                    }
                    buf[total] = 0;
                    WaitForSingleObject(pi.hProcess, 5000);
                    CloseHandle(pi.hProcess);
                    CloseHandle(pi.hThread);
                    char *p = buf;
                    while (*p && count < VERSION_LIST_MAX) {
                        char *nl = strchr(p, '\n');
                        if (nl) *nl = 0;
                        size_t len = strlen(p);
                        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) p[--len] = 0;
                        if (p[0]) {
                            int pre = 0;
                            char *tab = strchr(p, '\t');
                            if (tab) {
                                *tab = 0;
                                if (strcmp(tab + 1, "pre") == 0) pre = 1;
                            }
                            if (p[0]) {
                                MultiByteToWideChar(CP_UTF8, 0, p, -1, tags[count], 63);
                                tags[count][63] = 0;
                                is_pre[count] = pre;
                                count++;
                            }
                        }
                        if (!nl) break;
                        p = nl + 1;
                    }
                }
                CloseHandle(rd);
            }
        }
    }
    EnterCriticalSection(&g_ui.lock);
    g_ui.ver_count = count;
    for (int i = 0; i < count; ++i) {
        wcsncpy(g_ui.ver_tags[i], tags[i], 63);
        g_ui.ver_tags[i][63] = 0;
        g_ui.ver_is_pre[i] = is_pre[i];
    }
    g_ui.ver_loading = 0;
    g_ui.ver_done = 1;
    LeaveCriticalSection(&g_ui.lock);
    return 0;
}

static DWORD WINAPI version_switch_worker_win(LPVOID unused) {
    (void)unused;
    wchar_t target[64] = {0};
    EnterCriticalSection(&g_ui.lock);
    wcsncpy(target, g_ui.ver_switch_target, 63);
    g_ui.ver_switch_relaunch = 0;
    LeaveCriticalSection(&g_ui.lock);

    wchar_t stage[128];
    _snwprintf(stage, 127, L"Switching to %ls...", target[0] ? target : L"latest");
    stage[127] = 0;
    ui_set_status(35, 0, stage, L"Downloading release and verifying SHA-256 checksum...");

    wchar_t ps1[PATH_CAP], system_dir[PATH_CAP], powershell[PATH_CAP];
    join_path(ps1, PATH_CAP, g_cfg.bin_dir, L"update.ps1");
    UINT system_len = GetSystemDirectoryW(system_dir, PATH_CAP);
    DWORD code = 1;
    if (file_exists(ps1) && system_len && system_len < PATH_CAP &&
        join_path(powershell, PATH_CAP, system_dir, L"WindowsPowerShell\\v1.0\\powershell.exe")) {
        wchar_t cmd[CMD_CAP];
        const wchar_t *argv[] = {
            powershell, L"-NoProfile", L"-NonInteractive", L"-WindowStyle", L"Hidden", L"-ExecutionPolicy",
            L"Bypass", L"-File", ps1, L"-InstallDir", g_cfg.here_dir, L"-CurrentVersion",
            g_cfg.local_version, L"-TargetVersion", target[0] ? target : L"latest", NULL
        };
        if (build_command_line(cmd, CMD_CAP, argv)) {
            STARTUPINFOW si;
            ZeroMemory(&si, sizeof(si));
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi;
            ZeroMemory(&pi, sizeof(pi));
            if (CreateProcessW(powershell, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, g_cfg.here_dir, &si, &pi)) {
                EnterCriticalSection(&g_ui.lock);
                g_ui.active_child = pi.hProcess;
                LeaveCriticalSection(&g_ui.lock);
                if (WaitForSingleObject(pi.hProcess, INFINITE) == WAIT_OBJECT_0)
                    GetExitCodeProcess(pi.hProcess, &code);
                EnterCriticalSection(&g_ui.lock);
                g_ui.active_child = NULL;
                LeaveCriticalSection(&g_ui.lock);
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
            }
        }
    }

    if (code == 10) {
        g_ui.ver_switch_relaunch = 1;
        ui_set_status(100, 0, L"Version updated", L"Relaunching Halo 3: ODST...");
    } else if (code == 0) {
        ui_set_status(0, 0, L"Ready to play", L"Already running the selected version.");
    } else {
        ui_set_status(0, 1, L"Version switch failed", L"Could not download or verify the selected release. Check your internet connection.");
    }
    if (g_ui.hwnd) PostMessageW(g_ui.hwnd, WM_APP_DONE, (WPARAM)(code == 10 || code == 0), 0);
    return 0;
}

static void start_version_switch_win(const wchar_t *target) {
    if (g_ui.busy) return;
    g_ui.busy = 1;
    g_ui.has_error = 0;
    InterlockedExchange(&g_ui.cancel_requested, 0);
    EnterCriticalSection(&g_ui.lock);
    wcsncpy(g_ui.ver_switch_target, target ? target : L"latest", 63);
    g_ui.ver_switch_target[63] = 0;
    g_ui.ver_switch_relaunch = 0;
    LeaveCriticalSection(&g_ui.lock);
    update_button_states();
    g_ui.worker_thread = CreateThread(NULL, 0, version_switch_worker_win, NULL, 0, NULL);
    if (!g_ui.worker_thread) {
        g_ui.busy = 0;
        update_button_states();
    }
}

static void show_version_menu(HWND hwnd) {
    if (!g_ui.can_switch_version) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    int pre_channel = version_is_prerelease_channel_w();
    UINT latest_flags = MF_STRING | (g_ui.ver_pinned[0] == 0 ? MF_CHECKED : 0);
    UINT pre_flags = MF_STRING | (pre_channel ? MF_CHECKED : 0);
    AppendMenuW(menu, latest_flags, (UINT_PTR)IDM_VER_LATEST, L"Latest (Stable)");
    AppendMenuW(menu, pre_flags, (UINT_PTR)IDM_VER_PRERELEASE, L"Latest (Pre-release)");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    EnterCriticalSection(&g_ui.lock);
    int vcount = g_ui.ver_count;
    int vloading = g_ui.ver_loading;
    wchar_t vtags[VERSION_LIST_MAX][64];
    int vpre[VERSION_LIST_MAX];
    for (int i = 0; i < vcount; ++i) {
        wcsncpy(vtags[i], g_ui.ver_tags[i], 64);
        vpre[i] = g_ui.ver_is_pre[i];
    }
    LeaveCriticalSection(&g_ui.lock);
    if (vcount == 0) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, vloading ? L"Fetching versions..." : L"No releases available");
    } else {
        for (int i = 0; i < vcount; ++i) {
            wchar_t label_buf[96];
            int is_cur = version_eq_w(vtags[i], g_cfg.local_version);
            if (vpre[i] && is_cur)
                _snwprintf(label_buf, 95, L"%ls (pre, current)", vtags[i]);
            else if (vpre[i])
                _snwprintf(label_buf, 95, L"%ls (pre)", vtags[i]);
            else if (is_cur)
                _snwprintf(label_buf, 95, L"%ls (current)", vtags[i]);
            else
                _snwprintf(label_buf, 95, L"%ls", vtags[i]);
            label_buf[95] = 0;
            UINT flags = MF_STRING | (g_ui.ver_pinned[0] && !pre_channel && version_eq_w(vtags[i], g_ui.ver_pinned) ? MF_CHECKED : 0);
            AppendMenuW(menu, flags, (UINT_PTR)(IDM_VER_BASE + i), label_buf);
        }
    }
    RECT br;
    GetWindowRect(g_ui.btn_version, &br);
    TrackPopupMenu(menu, TPM_RIGHTALIGN | TPM_TOPALIGN, br.right, br.bottom + s_px(2), 0, hwnd, NULL);
    DestroyMenu(menu);
}

static HFONT make_font(int size, int weight) {
    return CreateFontW(-s_px(size), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FF_SWISS, L"Segoe UI");
}

static void delete_fonts(void) {
    DeleteObject(g_ui.font_title);
    DeleteObject(g_ui.font_stage);
    DeleteObject(g_ui.font_section);
    DeleteObject(g_ui.font_body);
    DeleteObject(g_ui.font_small);
    DeleteObject(g_ui.font_action);
}

static void size_fonts(void) {
    if (g_ui.font_body) {
        // Release the edit's reference before replacing its font.
        SendMessageW(g_ui.edit_profile, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), FALSE);
        delete_fonts();
    }
    g_ui.font_title = make_font(28, FW_MEDIUM);
    g_ui.font_stage = make_font(25, FW_SEMIBOLD);
    g_ui.font_section = make_font(20, FW_SEMIBOLD);
    g_ui.font_body = make_font(15, FW_NORMAL);
    g_ui.font_small = make_font(13, FW_NORMAL);
    g_ui.font_action = make_font(16, FW_SEMIBOLD);
    if (g_ui.edit_profile) SendMessageW(g_ui.edit_profile, WM_SETFONT, (WPARAM)g_ui.font_body, TRUE);
}

// A fixed layout can exceed a laptop's work area at large text scales. Keep the
// native frame at monitor DPI and fit the client, including its footer, inside it.
static void fit_launcher(HWND hwnd, UINT dpi, RECT anchor, BOOL center) {
    typedef BOOL (WINAPI *AdjustForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
    AdjustForDpi adjust = (AdjustForDpi)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    DWORD ex_style = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    RECT frame = {0};
    if (!adjust || !adjust(&frame, style, FALSE, ex_style, dpi))
        AdjustWindowRectEx(&frame, style, FALSE, ex_style);
    int fw = frame.right - frame.left, fh = frame.bottom - frame.top;
    MONITORINFO mi = {0};
    mi.cbSize = sizeof(mi);
    BOOL has_work = GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &mi);
    RECT work = mi.rcWork;
    int scale = (int)dpi;
    if (has_work) {
        scale = min(scale, (work.right - work.left - fw) * 96 / UI_WIDTH);
        scale = min(scale, (work.bottom - work.top - fh) * 96 / UI_HEIGHT);
    }
    UINT next = (UINT)max(scale, 1);
    BOOL changed = next != g_ui.dpi;
    g_ui.dpi = next;
    int w = s_px(UI_WIDTH) + fw, h = s_px(UI_HEIGHT) + fh;
    int x = anchor.left, y = anchor.top;
    if (has_work) {
        if (center) {
            x = (work.left + work.right - w) / 2;
            y = (work.top + work.bottom - h) / 2;
        }
        x = max(work.left, min(x, work.right - w));
        y = max(work.top, min(y, work.bottom - h));
    }
    if (changed && g_ui.font_body) size_fonts();
    SetWindowPos(hwnd, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    if (changed && g_ui.btn_cancel) update_button_states();
}

static LRESULT CALLBACK setup_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_DPICHANGED:
        if (g_ui.hwnd) fit_launcher(hwnd, HIWORD(wp), *(RECT *)lp, FALSE);
        return 0;
    case WM_SIZE:
        // Rebuild both surfaces at the new client size on the next paint.
        if (g_ui.back_dc && (LOWORD(lp) != g_ui.buffer_w || HIWORD(lp) != g_ui.buffer_h))
            release_buffers();
        return 0;
    case WM_PAINT:
        paint_window(hwnd);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, gdi_color(COL_TEXT));
        SetBkColor(hdc, gdi_color(COL_BAR_BG));
        return (LRESULT)g_ui.brush_input;
    }

    case WM_DRAWITEM:
        draw_owner_button((const DRAWITEMSTRUCT *)lp);
        return TRUE;

    case WM_MOUSEMOVE: {
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        RECT cbr = skip_checkbox_rect();
        int ch = (!g_ui.busy && PtInRect(&cbr, pt)) ? 1 : 0;
        if (ch != g_ui.chk_hover) {
            g_ui.chk_hover = ch;
            InvalidateRect(hwnd, &cbr, FALSE);
        }
        RECT ocbr = orig_checkbox_rect();
        int och = (!g_ui.busy && !g_cfg.custom_shader_pack && PtInRect(&ocbr, pt)) ? 1 : 0;
        if (och != g_ui.orig_chk_hover) {
            g_ui.orig_chk_hover = och;
            InvalidateRect(hwnd, &ocbr, FALSE);
        }
        HWND child = ChildWindowFromPoint(hwnd, pt);
        if (child == hwnd) child = NULL;
        if (child != g_ui.hover_btn) {
            HWND prev = g_ui.hover_btn;
            g_ui.hover_btn = child;
            if (prev) InvalidateRect(prev, NULL, FALSE);
            if (child) InvalidateRect(child, NULL, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        if (!g_ui.busy) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            RECT cbr = skip_checkbox_rect();
            if (PtInRect(&cbr, pt)) {
                g_cfg.skip_launcher = !g_cfg.skip_launcher;
                save_launcher_prefs();
                InvalidateRect(hwnd, &cbr, FALSE);
                return 0;
            }
            RECT ocbr = orig_checkbox_rect();
            if (!g_cfg.custom_shader_pack && PtInRect(&ocbr, pt)) {
                g_cfg.original_shaders = !g_cfg.original_shaders;
                save_launcher_prefs();
                if (g_cfg.original_shaders && select_setup_disc() && !managed_pack_current()) {
                    g_ui.original_compile_job = 1;
                    start_setup_worker();
                } else {
                    g_ui.ready_to_play = check_setup_ready(NULL, 0);
                    if (g_ui.ready_to_play) {
                        ui_set_status(0, 0, L"Ready to play",
                                      g_cfg.original_shaders ? L"Retail disc and Xbox 360 Shaders ready." :
                                      L"Retail disc ready.");
                    }
                    update_button_states();
                }
                return 0;
            }
        }
        break;
    }

    case WM_DROPFILES: {
        HDROP hdrop = (HDROP)wp;
        if (g_ui.busy) { DragFinish(hdrop); return 0; }
        wchar_t dropped[PATH_CAP] = {0};
        UINT dropped_len = DragQueryFileW(hdrop, 0, NULL, 0);
        if (dropped_len >= PATH_CAP) {
            ui_set_status(0, 1, L"ODST Path Is Too Long", L"Choose a media path shorter than 2048 characters.");
        } else if (DragQueryFileW(hdrop, 0, dropped, PATH_CAP) > 0) {
            wchar_t reason[256] = {0};
            if (dir_exists(dropped)) {
                if (validate_odst_disc_dir(g_cfg.disc_path, dropped, reason, 256)) {
                    g_cfg.iso_path[0] = 0;
                    g_cfg.reextract = 0;
                    commit_selected_profile(NULL, 0);
                    start_setup_worker();
                } else {
                    ui_set_status(0, 1, L"Invalid ODST Disc Folder", reason);
                }
            } else if (file_exists(dropped)) {
                if (validate_odst_iso(dropped, reason, 256)) {
                    wcsncpy(g_cfg.iso_path, dropped, PATH_CAP - 1);
                    g_cfg.disc_path[0] = 0;
                    g_cfg.reextract = 1;
                    commit_selected_profile(NULL, 0);
                    start_setup_worker();
                } else {
                    ui_set_status(0, 1, L"Invalid ODST Disc Image", reason);
                }
            }
        }
        DragFinish(hdrop);
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (g_ui.prewarming && id != IDC_BTN_CANCEL) return 0;
        if (id == IDC_EDIT_PROFILE && HIWORD(wp) == EN_CHANGE) {
            set_profile_error(hwnd, L"");
            return 0;
        }
        if (id >= IDM_PROF_BASE && id < IDM_PROF_BASE + g_cfg.profile_count) {
            int idx = id - IDM_PROF_BASE;
            snprintf(g_cfg.profile_name, sizeof(g_cfg.profile_name), "%s", g_cfg.profiles[idx]);
            wchar_t wname[64] = {0};
            MultiByteToWideChar(CP_UTF8, 0, g_cfg.profile_name, -1, wname, 63);
            if (g_ui.edit_profile) set_control_text(g_ui.edit_profile, wname);
            set_profile_error(hwnd, L"");
            save_launcher_prefs();
            return 0;
        }
        if (id == IDM_VER_LATEST) {
            save_pinned_version_win(NULL);
            format_version_label_win();
            update_button_states();
            EnterCriticalSection(&g_ui.lock);
            int target_idx = -1;
            for (int i = 0; i < g_ui.ver_count; ++i) {
                if (!g_ui.ver_is_pre[i]) { target_idx = i; break; }
            }
            int need_switch = target_idx >= 0 && !version_eq_w(g_ui.ver_tags[target_idx], g_cfg.local_version);
            LeaveCriticalSection(&g_ui.lock);
            if (need_switch) start_version_switch_win(L"latest");
            return 0;
        }
        if (id == IDM_VER_PRERELEASE) {
            save_pinned_version_win(L"prerelease");
            format_version_label_win();
            update_button_states();
            EnterCriticalSection(&g_ui.lock);
            int need_switch = g_ui.ver_count > 0 && !version_eq_w(g_ui.ver_tags[0], g_cfg.local_version);
            LeaveCriticalSection(&g_ui.lock);
            if (need_switch) start_version_switch_win(L"prerelease");
            return 0;
        }
        if (id >= IDM_VER_BASE && id < IDM_VER_BASE + VERSION_LIST_MAX) {
            int idx = id - IDM_VER_BASE;
            wchar_t chosen[64] = {0};
            EnterCriticalSection(&g_ui.lock);
            if (idx >= 0 && idx < g_ui.ver_count) {
                wcsncpy(chosen, g_ui.ver_tags[idx], 63);
                chosen[63] = 0;
            }
            LeaveCriticalSection(&g_ui.lock);
            if (chosen[0]) {
                save_pinned_version_win(chosen);
                format_version_label_win();
                update_button_states();
                if (!version_eq_w(chosen, g_cfg.local_version)) {
                    start_version_switch_win(chosen);
                }
            }
            return 0;
        }
        if (id == IDC_BTN_ISO || id == IDC_BTN_FOLDER || id == IDC_BTN_PLAY) {
            wchar_t error[128] = L"";
            int valid = commit_selected_profile(error, 128);
            set_profile_error(hwnd, error);
            if (!valid) return 0;
        }
        switch (id) {
        case IDC_BTN_PROF_MENU:
            show_profile_menu(hwnd);
            return 0;
        case IDC_BTN_VERSION:
            show_version_menu(hwnd);
            return 0;
        case IDC_BTN_ISO:
            pick_iso_file(hwnd);
            return 0;
        case IDC_BTN_FOLDER:
            pick_disc_folder(hwnd);
            return 0;
        case IDC_BTN_PLAY:
            start_prewarm();
            return 0;
        case IDC_BTN_REBUILD:
            g_cfg.rebuild_shaders = 1;
            start_setup_worker();
            return 0;
        case IDC_BTN_DATA:
            ensure_dir_recursive(g_cfg.data_dir);
            ShellExecuteW(hwnd, L"open", g_cfg.data_dir, NULL, NULL, SW_SHOWNORMAL);
            return 0;
        case IDC_BTN_CANCEL:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    }

    case WM_APP_PROGRESS: {
        EnterCriticalSection(&g_ui.lock);
        g_ui.progress_pending = 0;
        LeaveCriticalSection(&g_ui.lock);
        if (g_ui.prewarming && !g_ui.prewarm_visible) {
            g_ui.prewarm_visible = 1;
            update_button_states();
        }
        RECT status = scaled_rect(ui_status);
        InvalidateRect(hwnd, &status, FALSE);
        return 0;
    }

    case WM_APP_DONE:
        if (g_ui.worker_thread) {
            WaitForSingleObject(g_ui.worker_thread, 2000);
            CloseHandle(g_ui.worker_thread);
            g_ui.worker_thread = NULL;
        }
        g_ui.busy = 0;
        if (g_ui.ver_switch_relaunch) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (g_ui.prewarming) {
            g_ui.launch_after_ui = !g_ui.cancel_requested;
            DestroyWindow(hwnd);
            return 0;
        }
        if (wp == 0 && g_ui.original_compile_job && !managed_pack_current()) {
            g_cfg.original_shaders = 0;
            save_launcher_prefs();
        }
        g_ui.original_compile_job = 0;
        g_ui.ready_to_play = check_setup_ready(NULL, 0);
        update_button_states();
        return 0;

    case WM_CLOSE:
        if (g_ui.busy) {
            EnterCriticalSection(&g_ui.lock);
            if (!g_ui.publishing) {
                InterlockedExchange(&g_ui.cancel_requested, 1);
                if (g_ui.active_child) TerminateProcess(g_ui.active_child, 1);
            }
            LeaveCriticalSection(&g_ui.lock);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static WNDPROC g_orig_btn_proc = NULL;

static LRESULT CALLBACK btn_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_MOUSEMOVE) {
        if (g_ui.hover_btn != hwnd) {
            HWND prev = g_ui.hover_btn;
            g_ui.hover_btn = hwnd;
            if (prev) InvalidateRect(prev, NULL, FALSE);
            InvalidateRect(hwnd, NULL, FALSE);
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
        }
    } else if (msg == WM_MOUSELEAVE) {
        if (g_ui.hover_btn == hwnd) {
            g_ui.hover_btn = NULL;
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    return CallWindowProcW(g_orig_btn_proc, hwnd, msg, wp, lp);
}

static HWND make_button(HWND parent, HINSTANCE hInst, int id, const wchar_t *label) {
    HWND b = CreateWindowExW(0, L"BUTTON", label, WS_CHILD | WS_CLIPSIBLINGS | BS_OWNERDRAW,
                             0, 0, 0, 0, parent, (HMENU)(INT_PTR)id, hInst, NULL);
    if (b) {
        WNDPROC prev = (WNDPROC)SetWindowLongPtrW(b, GWLP_WNDPROC, (LONG_PTR)btn_subclass_proc);
        if (!g_orig_btn_proc) g_orig_btn_proc = prev;
    }
    return b;
}

static int run_setup_gui(HINSTANCE hInst, int auto_start) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    SetProcessDPIAware(); // system-aware fallback for launches without the packaged PMv2 manifest
    // Query system DPI
    HDC sc = GetDC(NULL);
    g_ui.dpi = sc ? (UINT)GetDeviceCaps(sc, LOGPIXELSX) : 96;
    if (sc) ReleaseDC(NULL, sc);

    g_ui.brush_input = CreateSolidBrush(gdi_color(COL_BAR_BG));
    g_ui.icon_big = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_ODST), IMAGE_ICON,
                                      s_px(48), s_px(48), LR_DEFAULTCOLOR);
    g_ui.icon_small = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_ODST), IMAGE_ICON,
                                        s_px(16), s_px(16), LR_DEFAULTCOLOR);

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = setup_wnd_proc;
    wc.hInstance = hInst;
    wc.hIcon = g_ui.icon_big;
    wc.hIconSm = g_ui.icon_small;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"Halo3ODSTSetupWindow";
    RegisterClassExW(&wc);

    int cw = s_px(UI_WIDTH), ch = s_px(UI_HEIGHT);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    RECT wr = { 0, 0, cw, ch };
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    int ww = wr.right - wr.left;
    int wh = wr.bottom - wr.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

    HWND hwnd = CreateWindowExW(WS_EX_ACCEPTFILES, L"Halo3ODSTSetupWindow", L"Halo 3: ODST",
                                style, sx, sy, ww, wh, NULL, NULL, hInst, NULL);
    EnterCriticalSection(&g_ui.lock);
    g_ui.hwnd = hwnd;
    int finished = g_ui.prewarm_finished;
    if (hwnd && finished) PostMessageW(hwnd, WM_APP_DONE, 0, 0);
    LeaveCriticalSection(&g_ui.lock);
    if (!hwnd) goto cleanup;
    typedef UINT (WINAPI *WindowDpiFn)(HWND);
    WindowDpiFn window_dpi = (WindowDpiFn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    GetWindowRect(hwnd, &wr);
    fit_launcher(hwnd, window_dpi ? window_dpi(hwnd) : g_ui.dpi, wr, TRUE);
    load_pinned_version_win();
    g_ui.can_switch_version = can_switch_version_win();
    format_version_label_win();
    size_fonts();

    // Enable Windows 10/11 dark titlebar if dwmapi.dll is available
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) {
        typedef HRESULT (WINAPI *DwmSetAttrFn)(HWND, DWORD, LPCVOID, DWORD);
        DwmSetAttrFn fn = (DwmSetAttrFn)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
        if (fn) {
            BOOL dark = TRUE;
            if (FAILED(fn(hwnd, 20, &dark, sizeof(dark)))) {
                fn(hwnd, 19, &dark, sizeof(dark));
            }
        }
        FreeLibrary(dwm);
    }

    wchar_t wprof[64] = {0};
    MultiByteToWideChar(CP_UTF8, 0, g_cfg.profile_name[0] ? g_cfg.profile_name : "Player 1", -1, wprof, 63);
    g_ui.edit_profile = CreateWindowExW(0, L"EDIT", wprof, WS_CHILD | WS_CLIPSIBLINGS | ES_AUTOHSCROLL,
                                        0, 0, 0, 0,
                                        hwnd, (HMENU)IDC_EDIT_PROFILE, hInst, NULL);
    if (g_ui.edit_profile) {
        SendMessageW(g_ui.edit_profile, WM_SETFONT, (WPARAM)g_ui.font_body, TRUE);
        SendMessageW(g_ui.edit_profile, EM_SETLIMITTEXT, GAMERTAG_MAX, 0);
    }
    g_ui.btn_prof_menu = make_button(hwnd, hInst, IDC_BTN_PROF_MENU, L"Choose profile");
    g_ui.btn_version = make_button(hwnd, hInst, IDC_BTN_VERSION, g_ui.version_tag);
    if (g_ui.can_switch_version && !g_ui.ver_done && !g_ui.ver_loading) {
        g_ui.ver_loading = 1;
        HANDLE vt = CreateThread(NULL, 0, version_list_worker_win, NULL, 0, NULL);
        if (vt) CloseHandle(vt);
        else g_ui.ver_loading = 0;
    }

    if (!g_ui.prewarming) {
        wchar_t reason[256];
        g_ui.ready_to_play = check_setup_ready(reason, 256);
        if (g_ui.ready_to_play && !auto_start) {
            ui_set_status(0, 0, L"Ready to play",
                          g_cfg.custom_shader_pack ? L"Retail disc and custom shader pack ready." :
                          g_cfg.original_shaders ? L"Retail disc and Xbox 360 Shaders ready." :
                          L"Retail disc ready.");
        } else {
            ui_set_status(0, 0, L"Set up Halo 3: ODST", reason[0] ? reason : L"Preparing ODST data...");
        }
    }

    g_ui.btn_play = make_button(hwnd, hInst, IDC_BTN_PLAY, L"Play ODST");
    g_ui.btn_iso = make_button(hwnd, hInst, IDC_BTN_ISO, L"Select ODST Disc 1 ISO");
    g_ui.btn_folder = make_button(hwnd, hInst, IDC_BTN_FOLDER, L"Choose extracted folder");
    g_ui.btn_rebuild = make_button(hwnd, hInst, IDC_BTN_REBUILD, L"Rebuild Shaders");
    g_ui.btn_data = make_button(hwnd, hInst, IDC_BTN_DATA, L"Open data folder");
    g_ui.btn_cancel = make_button(hwnd, hInst, IDC_BTN_CANCEL, L"Close");
    update_button_states();

    if (!finished) ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    if (auto_start) {
        start_setup_worker();
    }

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_RETURN && !g_ui.busy && g_ui.ready_to_play) {
            SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(IDC_BTN_PLAY, 0), 0);
            continue;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    if (g_ui.worker_thread) {
        WaitForSingleObject(g_ui.worker_thread, INFINITE);
        CloseHandle(g_ui.worker_thread);
        g_ui.worker_thread = NULL;
    }
cleanup:
    release_buffers();
    delete_fonts();
    DeleteObject(g_ui.brush_input);
    if (g_ui.icon_big) DestroyIcon(g_ui.icon_big);
    if (g_ui.icon_small) DestroyIcon(g_ui.icon_small);
    g_ui.hwnd = NULL;
    CoUninitialize();
    if (g_ui.ver_switch_relaunch) {
        relaunch_self_after_update();
    }
    return g_ui.launch_after_ui;
}

static void relaunch_self_after_update(void) {
    wchar_t self[PATH_CAP];
    if (!join_path(self, PATH_CAP, g_cfg.here_dir, L"Halo3ODST.exe")) return;

    // Preserve quoting, relative paths, and every original CLI option.
    const wchar_t *original = GetCommandLineW();
    size_t bytes = (wcslen(original) + 1) * sizeof(*original);
    wchar_t *relaunch = malloc(bytes);
    if (!relaunch) return;
    memcpy(relaunch, original, bytes);
    STARTUPINFOW rsi;
    ZeroMemory(&rsi, sizeof(rsi));
    rsi.cb = sizeof(rsi);
    PROCESS_INFORMATION rpi;
    ZeroMemory(&rpi, sizeof(rpi));
    BOOL started = FALSE;
    if (SetEnvironmentVariableW(L"ODST_UPDATE_RELAUNCHED", L"1")) {
        started = CreateProcessW(self, relaunch, NULL, NULL, FALSE, 0, NULL, NULL, &rsi, &rpi);
        SetEnvironmentVariableW(L"ODST_UPDATE_RELAUNCHED", NULL);
    }
    free(relaunch);
    if (started) {
        CloseHandle(rpi.hProcess);
        CloseHandle(rpi.hThread);
        ExitProcess(0);
    }
}

static void maybe_auto_update(void) {
    wchar_t managed[2];
    if (GetEnvironmentVariableW(L"RECOMPLAUNCHER", managed, 2) == 1 && managed[0] == L'1') return;
    wchar_t relaunched[2];
    if (GetEnvironmentVariableW(L"ODST_UPDATE_RELAUNCHED", relaunched, 2) == 1 && relaunched[0] == L'1') {
        SetEnvironmentVariableW(L"ODST_UPDATE_RELAUNCHED", NULL);
        return;
    }
    if (g_cfg.do_update < 0) return;
    wchar_t env_buf[32] = {0};
    if (g_cfg.do_update == 0 && GetEnvironmentVariableW(L"ODST_NO_UPDATE", env_buf, 32) > 0 && wcscmp(env_buf, L"1") == 0) {
        return;
    }
    if (g_cfg.headless && g_cfg.do_update == 0) return;

    wchar_t ps1[PATH_CAP];
    join_path(ps1, PATH_CAP, g_cfg.bin_dir, L"update.ps1");
    if (!file_exists(ps1)) return;

    wchar_t system_dir[PATH_CAP], powershell[PATH_CAP];
    UINT system_len = GetSystemDirectoryW(system_dir, PATH_CAP);
    if (!system_len || system_len >= PATH_CAP ||
        !join_path(powershell, PATH_CAP, system_dir, L"WindowsPowerShell\\v1.0\\powershell.exe")) return;

    wchar_t pin_path[PATH_CAP];
    join_path(pin_path, PATH_CAP, g_cfg.data_dir, L"pinned_version.txt");

    wchar_t cmd[CMD_CAP];
    const wchar_t *argv[20];
    int narg = 0;
    argv[narg++] = powershell;
    argv[narg++] = L"-NoProfile";
    argv[narg++] = L"-NonInteractive";
    argv[narg++] = L"-WindowStyle";
    argv[narg++] = L"Hidden";
    argv[narg++] = L"-ExecutionPolicy";
    argv[narg++] = L"Bypass";
    argv[narg++] = L"-File";
    argv[narg++] = ps1;
    argv[narg++] = L"-InstallDir";
    argv[narg++] = g_cfg.here_dir;
    argv[narg++] = L"-CurrentVersion";
    argv[narg++] = g_cfg.local_version;
    argv[narg++] = L"-PinnedVersionFile";
    argv[narg++] = pin_path;
    if (g_cfg.include_prereleases) argv[narg++] = L"-IncludePrereleases";
    if (g_cfg.do_update > 0) argv[narg++] = L"-Force";
    argv[narg] = NULL;
    if (!build_command_line(cmd, CMD_CAP, argv)) return;

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(powershell, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, g_cfg.here_dir, &si, &pi)) {
        return;
    }
    // The script bounds the release check. Wait for any file replacement to finish.
    DWORD code = 0;
    if (WaitForSingleObject(pi.hProcess, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    if (code == 10) {
        relaunch_self_after_update();
    }
}

static int launch_game(void) {
    ensure_dir_recursive(g_cfg.data_dir);

    set_graphics_environment();
    wchar_t wprof[64] = {0};
    MultiByteToWideChar(CP_UTF8, 0, g_cfg.profile_name, -1, wprof, 63);
    SetEnvironmentVariableW(L"ODST_PROFILE_NAME", NULL);
    SetEnvironmentVariableW(L"ODST_STARTUP_PROFILE", wprof);
    if (g_cfg.profile_name[0] && !gamertag_ieq(g_cfg.profile_name, "Player 1")) {
        SetEnvironmentVariableW(L"ODST_GAMERTAG", wprof);
    } else if (!g_cfg.profile_from_cli) {
        SetEnvironmentVariableW(L"ODST_GAMERTAG", NULL);
    }

    wchar_t tmp[64];
    if (GetEnvironmentVariableW(L"PORT_STUB_CONTINUE", tmp, 64) == 0)
        SetEnvironmentVariableW(L"PORT_STUB_CONTINUE", L"1");
    wchar_t game_exe[PATH_CAP];
    join_path(game_exe, PATH_CAP, g_cfg.bin_dir, L"halo3-odst.exe");
    if (!file_exists(game_exe)) {
        launcher_error(L"bin\\halo3-odst.exe was not found next to Halo3ODST.exe.", L"Halo 3: ODST - Missing Binary");
        return 1;
    }

    if (!g_ui.prewarming) {
        start_prewarm();
        HANDLE events[] = {g_ui.worker_thread, g_ui.prewarm_progress};
        if (g_ui.worker_thread && g_ui.prewarm_progress && !g_cfg.headless &&
            WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
            run_setup_gui(GetModuleHandleW(NULL), 0);
        if (g_ui.worker_thread) {
            WaitForSingleObject(g_ui.worker_thread, INFINITE);
            CloseHandle(g_ui.worker_thread);
            g_ui.worker_thread = NULL;
        }
    }
    if (g_ui.prewarm_progress) CloseHandle(g_ui.prewarm_progress);
    if (g_ui.cancel_requested) return 0;
    SetEnvironmentVariableW(L"ODST_PREWARM_ONLY", NULL);

    wchar_t cmd[CMD_CAP];
    const wchar_t *argv[] = { game_exe, NULL };
    if (!build_command_line(cmd, CMD_CAP, argv)) return 1;

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    HANDLE log_file = INVALID_HANDLE_VALUE;
    DWORD flags = 0;

    wchar_t log_path[PATH_CAP];
    log_path[0] = 0;

    if (!g_cfg.headless) {
        join_path(log_path, PATH_CAP, g_cfg.data_dir, L"halo3-odst.log");
        // Preserve the previous session's log before truncating so a relaunch never wipes a crash trace.
        if (file_exists(log_path)) {
            wchar_t prev_path[PATH_CAP];
            if (join_path(prev_path, PATH_CAP, g_cfg.data_dir, L"halo3-odst.prev.log"))
                MoveFileExW(log_path, prev_path, MOVEFILE_REPLACE_EXISTING);
        }
        SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
        log_file = CreateFileW(log_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (log_file != INVALID_HANDLE_VALUE) {
            // No STARTF_USESHOWWINDOW: Windows would apply its wShowWindow to the game's first ShowWindow call
            // and hide the game window. CREATE_NO_WINDOW alone keeps a console from appearing.
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdOutput = log_file;
            si.hStdError = log_file;
            si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        }
        flags = CREATE_NO_WINDOW;
    }

    ULONGLONG t0 = GetTickCount64();
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(game_exe, cmd, NULL, NULL, (log_file != INVALID_HANDLE_VALUE),
                        flags, NULL, g_cfg.here_dir, &si, &pi)) {
        DWORD err = GetLastError();
        if (log_file != INVALID_HANDLE_VALUE) CloseHandle(log_file);
        wchar_t msg[512];
        format_wide(msg, 512, L"Failed to start Halo 3: ODST (Windows error %lu).", err);
        launcher_error(msg, L"Halo 3: ODST - Launch Failed");
        return 1;
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (log_file != INVALID_HANDLE_VALUE) CloseHandle(log_file);

    int saved_crash_log = 0;
    if (!g_cfg.headless && exit_code != 0 && log_path[0] && file_exists(log_path)) {
        wchar_t crash_path[PATH_CAP];
        if (join_path(crash_path, PATH_CAP, g_cfg.data_dir, L"halo3-odst-crash.log")) {
            // Do not let a manual Task Manager kill (exit_code == 1) overwrite an existing real crash log.
            int is_real_crash = (exit_code == 6 || exit_code == 8 || (exit_code & 0xC0000000u) == 0xC0000000u);
            if (is_real_crash || !file_exists(crash_path)) {
                if (CopyFileW(log_path, crash_path, FALSE))
                    saved_crash_log = 1;
            }
        }
    }

    ULONGLONG elapsed = GetTickCount64() - t0;
    if (!g_cfg.headless && exit_code != 0 && elapsed < 5000) {
        wchar_t msg[PATH_CAP + 256];
        format_wide(msg, PATH_CAP + 256,
                   L"Halo 3: ODST exited immediately (code %lu).\n\n"
                   L"If this is your first launch, ensure your GPU drivers support Vulkan 1.3.\n\n"
                   L"Log file:\n%ls\\%ls",
                   exit_code, g_cfg.data_dir,
                   saved_crash_log ? L"halo3-odst-crash.log" : L"halo3-odst.log");
        launcher_error(msg, L"Halo 3: ODST - Launch Error");
    }
    return (int)exit_code;
}

static int portable_folder(const wchar_t *folder) {
    static const wchar_t *const markers[] = { L"portable.txt", L"halo3_odst.ini" };
    wchar_t path[PATH_CAP], h100[PATH_CAP];
    for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); ++i)
        if (join_path(path, PATH_CAP, folder, markers[i]) && file_exists(path)) return 1;
    return join_path(path, PATH_CAP, folder, L"maps\\mainmenu.map") && file_exists(path) &&
           join_path(h100, PATH_CAP, folder, L"maps\\h100.map") && file_exists(h100);
}

static DWORD user_data_directory(wchar_t path[PATH_CAP]) {
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", path, PATH_CAP);
    return len ? len : GetEnvironmentVariableW(L"APPDATA", path, PATH_CAP);
}

static int init_defaults(void) {
    ZeroMemory(&g_cfg, sizeof(g_cfg));
    wchar_t self[PATH_CAP];
    DWORD len = GetModuleFileNameW(NULL, self, PATH_CAP);
    if (!len || len >= PATH_CAP) return 0;
    parent_dir(self, g_cfg.here_dir, PATH_CAP);
    if (!join_path(g_cfg.bin_dir, PATH_CAP, g_cfg.here_dir, L"bin")) return 0;

    wchar_t f[PATH_CAP];
    join_path(f, PATH_CAP, g_cfg.here_dir, L"VERSION");
    read_small_text_file(f, g_cfg.local_version, 128);
    if (!g_cfg.local_version[0]) wcscpy(g_cfg.local_version, L"unknown");

    join_path(f, PATH_CAP, g_cfg.here_dir, L"SHADER_ABI");
    read_small_text_file(f, g_cfg.shader_abi, 64);

    g_cfg.portable_mode = portable_folder(g_cfg.here_dir);

    len = GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", g_cfg.data_dir, PATH_CAP);
    if (!len) len = GetEnvironmentVariableW(L"ODST_DATA", g_cfg.data_dir, PATH_CAP);
    if (len >= PATH_CAP) return 0;
    g_cfg.data_scoped = len != 0 || g_cfg.portable_mode;
    if (!len) {
        wchar_t local_app[PATH_CAP];
        len = g_cfg.portable_mode ? 0 : user_data_directory(local_app);
        const wchar_t *fallback = g_cfg.portable_mode ? g_cfg.here_dir : g_cfg.bin_dir;
        if (len >= PATH_CAP ||
            !join_path(g_cfg.data_dir, PATH_CAP, len ? local_app : fallback, len ? L"halo3-odst" : L"userdata"))
            return 0;
    }

    if (GetEnvironmentVariableW(L"ODST_DISC", g_cfg.disc_path, PATH_CAP) >= PATH_CAP) return 0;
    len = GetEnvironmentVariableW(L"ODST_SHADER_PACK", g_cfg.shader_pack, PATH_CAP);
    if (len >= PATH_CAP) return 0;
    g_cfg.custom_shader_pack = len != 0;

    wchar_t win_env[16] = {0};
    if (GetEnvironmentVariableW(L"ODST_WINDOW", win_env, 16) > 0 && wcscmp(win_env, L"0") == 0) {
        g_cfg.headless = 1;
    }

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    g_cfg.jobs = (int)(si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 8);
    return 1;
}

static int parse_args(int argc, wchar_t **argv) {
    for (int i = 1; i < argc; ++i) {
        const wchar_t *a = argv[i];
        const wchar_t *v = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (_wcsicmp(a, L"--help") == 0 || _wcsicmp(a, L"-h") == 0) {
            print_help();
            return 100;
        } else if (_wcsicmp(a, L"--version") == 0) {
            print_version();
            return 100;
        } else if (_wcsicmp(a, L"--prepare") == 0) {
            prepare_only = 1;
        } else if (_wcsicmp(a, L"--play") == 0) {
            direct_play = 1;
        } else if (_wcsicmp(a, L"--setup") == 0) {
            g_cfg.force_setup = 1;
        } else if (_wcsicmp(a, L"--iso") == 0 && v) {
            if (!absolute_path(g_cfg.iso_path, v)) goto path_error;
            i++;
        } else if (_wcsicmp(a, L"--disc") == 0 && v) {
            if (!absolute_path(g_cfg.disc_path, v)) goto path_error;
            i++;
        } else if (_wcsicmp(a, L"--data") == 0 && v) {
            if (!absolute_path(g_cfg.data_dir, v)) goto path_error;
            g_cfg.data_scoped = 1;
            i++;
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--shader-pack") == 0 && v) {
            if (!absolute_path(g_cfg.shader_pack, v)) goto path_error;
            g_cfg.custom_shader_pack = 1;
            i++;
#endif
        } else if (_wcsicmp(a, L"--config") == 0 && v) {
            if (!SetEnvironmentVariableW(L"ODST_CONFIG", v)) goto path_error;
            i++;
        } else if (_wcsicmp(a, L"--res") == 0 && v) { SetEnvironmentVariableW(L"ODST_RES", v); i++;
        } else if (_wcsicmp(a, L"--window-mode") == 0 && v) { SetEnvironmentVariableW(L"ODST_WINDOW_MODE", v); i++;
        } else if (_wcsicmp(a, L"--renderer") == 0 && v) { SetEnvironmentVariableW(L"ODST_RENDERER", v); i++;
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--scale") == 0 && v) { SetEnvironmentVariableW(L"ODST_RES_SCALE", v); i++;
#endif
        } else if (_wcsicmp(a, L"--fps") == 0 && v) { SetEnvironmentVariableW(L"ODST_FPS", v); i++;
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--interpolate") == 0 && v) { SetEnvironmentVariableW(L"ODST_INTERPOLATE", v); i++;
        } else if (_wcsicmp(a, L"--no-interpolate") == 0) { SetEnvironmentVariableW(L"ODST_INTERPOLATE", L"0");
#endif
        } else if (_wcsicmp(a, L"--vsync") == 0 && v) { SetEnvironmentVariableW(L"ODST_VSYNC", v); i++;
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--gamma") == 0 && v) { SetEnvironmentVariableW(L"ODST_DISPLAY_GAMMA", v); i++;
        } else if (_wcsicmp(a, L"--gpu") == 0 && v) { SetEnvironmentVariableW(L"ODST_VULKAN_DEVICE", v); i++;
#endif
        } else if (_wcsicmp(a, L"--hd-text") == 0 && v) {
#ifndef ODST_RELEASE_BUILD
            if (_wcsicmp(v, L"sdf") == 0) {
                SetEnvironmentVariableW(L"ODST_GUIDE_HD_TEXT", L"sdf");
            } else
#endif
            {
                SetEnvironmentVariableW(L"ODST_HD_TEXT", v);
                SetEnvironmentVariableW(L"ODST_GUIDE_HD_TEXT", v);
            }
            i++;
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--raw-mouse") == 0) { SetEnvironmentVariableW(L"ODST_RAW_MOUSE", L"1");
        } else if (_wcsicmp(a, L"--mouse-capture") == 0) { SetEnvironmentVariableW(L"ODST_MOUSE_CAPTURE", L"1");
#endif
        } else if (_wcsicmp(a, L"--mouse-sens") == 0 && v) { SetEnvironmentVariableW(L"ODST_MOUSE_SENS", v); i++;
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--players") == 0 && v) { SetEnvironmentVariableW(L"ODST_LOCAL_PLAYERS", v); i++;
        } else if (_wcsicmp(a, L"--guests") == 0 && v) { SetEnvironmentVariableW(L"ODST_LOCAL_GUESTS", v); i++;
        } else if (_wcsicmp(a, L"--coop-4p") == 0) { SetEnvironmentVariableW(L"ODST_COOP_4P", L"1");
#endif
        } else if ((_wcsicmp(a, L"--gamertag") == 0 || _wcsicmp(a, L"--profile") == 0) && v) {
            SetEnvironmentVariableW(L"ODST_PROFILE_NAME", v);
            SetEnvironmentVariableW(L"ODST_GAMERTAG", v);
            WideCharToMultiByte(CP_UTF8, 0, v, -1, g_cfg.profile_name, sizeof(g_cfg.profile_name), NULL, NULL);
            g_cfg.profile_from_cli = 1;
            i++;
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--guide") == 0 && v) { SetEnvironmentVariableW(L"ODST_GUIDE", v); i++;
        } else if (_wcsicmp(a, L"--guide-render") == 0 && v) { SetEnvironmentVariableW(L"ODST_GUIDE_RENDER", v); i++;
        } else if (_wcsicmp(a, L"--audio-backend") == 0 && v) { SetEnvironmentVariableW(L"ODST_AUDIO_BACKEND", v); i++;
        } else if (_wcsicmp(a, L"--audio-channels") == 0 && v) { SetEnvironmentVariableW(L"ODST_AUDIO_CHANNELS", v); i++;
        } else if (_wcsicmp(a, L"--no-audio") == 0) { SetEnvironmentVariableW(L"ODST_NO_AUDIO", L"1");
#endif
        } else if (_wcsicmp(a, L"--voice") == 0) { SetEnvironmentVariableW(L"ODST_VOICE", L"1");
        } else if (_wcsicmp(a, L"--no-voice") == 0) { SetEnvironmentVariableW(L"ODST_VOICE", L"0");
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--lan") == 0) { SetEnvironmentVariableW(L"ODST_LAN", L"1");
        } else if (_wcsicmp(a, L"--lan-port") == 0 && v) { SetEnvironmentVariableW(L"ODST_LAN_PORT", v); i++;
        } else if (_wcsicmp(a, L"--lan-addr") == 0 && v) { SetEnvironmentVariableW(L"ODST_LAN_ADDRESS", v); i++;
        } else if (_wcsicmp(a, L"--lan-slots") == 0 && v) { SetEnvironmentVariableW(L"ODST_LAN_SLOTS", v); i++;
        } else if (_wcsicmp(a, L"--lan-peer") == 0 && v) { SetEnvironmentVariableW(L"ODST_LAN_PEER", v); i++;
#endif
        } else if (_wcsicmp(a, L"--live") == 0 && v) { SetEnvironmentVariableW(L"ODST_LIVE_SERVER", v); i++;
#ifndef ODST_RELEASE_BUILD
        } else if (_wcsicmp(a, L"--live-account") == 0 && v) { SetEnvironmentVariableW(L"ODST_LIVE_ACCOUNT", v); i++;
        } else if (_wcsicmp(a, L"--map") == 0 && v) { SetEnvironmentVariableW(L"ODST_PROBE_MAP", v); i++;
        } else if (_wcsicmp(a, L"--frame-stats") == 0 && v) { SetEnvironmentVariableW(L"ODST_FRAME_STATS", v); i++;
#endif
        } else if (_wcsicmp(a, L"--reextract") == 0) { g_cfg.reextract = 1;
        } else if (_wcsicmp(a, L"--original-shaders") == 0) { g_cfg.original_shaders = 1; g_cfg.original_shaders_from_cli = 1;
        } else if (_wcsicmp(a, L"--rebuild-shaders") == 0) { g_cfg.original_shaders = 1; g_cfg.original_shaders_from_cli = 1; g_cfg.rebuild_shaders = 1;
        } else if (_wcsicmp(a, L"--update") == 0) { g_cfg.do_update = 1;
        } else if (_wcsicmp(a, L"--no-update") == 0) { g_cfg.do_update = -1;
        } else if (_wcsicmp(a, L"--prerelease") == 0) { g_cfg.include_prereleases = 1;
        } else if ((_wcsicmp(a, L"-j") == 0 || _wcsicmp(a, L"--jobs") == 0) && v) {
            int j = _wtoi(v);
            if (j > 0) g_cfg.jobs = j;
            i++;
        } else if (a[0] != L'-') {
            if (dir_exists(a)) {
                if (!absolute_path(g_cfg.disc_path, a)) goto path_error;
            } else if (file_exists(a)) {
                if (!absolute_path(g_cfg.iso_path, a)) goto path_error;
            } else {
                wchar_t msg[PATH_CAP + 64];
                format_wide(msg, PATH_CAP + 64, L"Path not found:\n%ls", a);
                launcher_error(msg, L"Halo 3: ODST - Path Not Found");
                return 1;
            }
        }
    }

    if (!absolute_path(g_cfg.data_dir, g_cfg.data_dir) ||
        (g_cfg.disc_path[0] && !absolute_path(g_cfg.disc_path, g_cfg.disc_path)))
        goto path_error;
    if (!game_path_supported(g_cfg.data_dir, sizeof("\\shaders\\odst_shaders.abi6.pack") - 1))
        goto game_path_error;
    if (prepare_only || direct_play) g_cfg.custom_shader_pack = 0;
    if (g_cfg.custom_shader_pack) {
        if (!absolute_path(g_cfg.shader_pack, g_cfg.shader_pack)) goto path_error;
        if (!game_path_supported(g_cfg.shader_pack, 0)) goto game_path_error;
    } else if (!join_path(g_cfg.shader_pack, PATH_CAP, g_cfg.data_dir, L"shaders\\odst_shaders.pack")) {
        goto path_error;
    }
    if ((g_cfg.portable_mode || GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", NULL, 0)) &&
        GetEnvironmentVariableW(L"ODST_CONFIG", NULL, 0) == 0) {
        wchar_t portable_cfg[PATH_CAP];
        const wchar_t *cfg_root = GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", NULL, 0) ? g_cfg.data_dir : g_cfg.here_dir;
        if (!join_path(portable_cfg, PATH_CAP, cfg_root, L"halo3_odst.ini") ||
            !SetEnvironmentVariableW(L"ODST_CONFIG", portable_cfg))
            goto path_error;
    }
    const wchar_t *relative_vars[] = { L"ODST_CONFIG", L"ODST_PROFILES" };
    for (size_t i = 0; i < sizeof(relative_vars) / sizeof(relative_vars[0]); ++i) {
        wchar_t path[PATH_CAP];
        DWORD len = GetEnvironmentVariableW(relative_vars[i], path, PATH_CAP);
        if (len >= PATH_CAP) goto path_error;
        if (len && !(i == 0 && wcscmp(path, L"0") == 0) &&
            (!absolute_path(path, path) || !SetEnvironmentVariableW(relative_vars[i], path)))
            goto path_error;
    }
    DWORD profile_len = GetEnvironmentVariableW(L"ODST_PROFILES", g_cfg.profiles_dir, PATH_CAP);
    if (profile_len >= PATH_CAP) goto path_error;
    if (!profile_len) {
        wchar_t local_app[PATH_CAP];
        DWORD len = g_cfg.data_scoped ? 0 : user_data_directory(local_app);
        if (len >= PATH_CAP ||
            !join_path(g_cfg.profiles_dir, PATH_CAP, len ? local_app : g_cfg.data_dir, len ? L"halo-profiles" : L"profiles"))
            goto path_error;
    }
    return 0;

path_error:
    launcher_error(L"An ODST path could not be resolved within the launcher’s path limit.", L"Halo 3: ODST - Path Error");
    return 1;

game_path_error:
    launcher_error(L"The game data or shader pack path is too long or uses characters outside the Windows system code page.",
                   L"Halo 3: ODST - Path Error");
    return 1;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nCmdShow) {
    (void)hPrev; (void)lpCmdLine; (void)nCmdShow;

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    // Easy Setup passes the mode first. Initialization errors must be windowless too.
    prepare_only = argc > 1 && _wcsicmp(argv[1], L"--prepare") == 0;
    direct_play = argc > 1 && _wcsicmp(argv[1], L"--play") == 0;
    if (!init_defaults()) {
        if (argv) LocalFree(argv);
        launcher_error(L"The installation path or an ODST environment path is too long.", L"Halo 3: ODST - Path Error");
        return 1;
    }

    int pr = parse_args(argc, argv);
    if (argv) LocalFree(argv);
    if (pr == 100) return 0;
    if (pr != 0) return pr;

    InitializeCriticalSection(&g_ui.lock);
    load_launcher_prefs();
    if (prepare_only) {
        DWORD rc = setup_worker_proc(NULL);
        DeleteCriticalSection(&g_ui.lock);
        return (int)rc;
    }
    if (direct_play) {
        wchar_t reason[256];
        if (!prepared_version_current()) wcscpy(reason, L"Run Easy Setup to prepare Halo 3: ODST.");
        else if (check_setup_ready(reason, 256)) return launch_game();
        launcher_error(reason, L"Halo 3: ODST Setup Required");
        return 78;
    }

    // Hold Shift on launch to reopen launcher even when "Skip launcher" is checked
    if (!g_cfg.headless && (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) {
        g_cfg.force_setup = 1;
    }

    maybe_auto_update();

    int ready = check_setup_ready(NULL, 0);

    if (g_cfg.headless) {
        if (!ready) {
            DWORD rc = setup_worker_proc(NULL);
            if (rc != 0) return (int)rc;
        }
        return launch_game();
    }

    if (!ready || g_cfg.force_setup || !g_cfg.skip_launcher) {
        // Auto-start setup if we already have an ISO or valid disc
        int auto_start = !ready && (g_cfg.iso_path[0] || select_setup_disc());
        if (!run_setup_gui(hInst, auto_start)) {
            return 0;
        }
        if (!check_setup_ready(NULL, 0)) {
            return 1;
        }
    }

    return launch_game();
}
