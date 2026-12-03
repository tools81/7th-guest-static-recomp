/* Update check: on start-up, ask GitHub for the latest release of this
   project. If it is newer than this build and has a portable zip, offer to
   install it: the zip is downloaded into saves/update, and a small PowerShell
   script waits for the game to exit, copies the new files over the program
   folder (leaving saves/, rom/ and the .ini alone) and starts the game again.

   Turned off by --no-update, by "update_check=0" in the .ini next to the
   executable, and in headless runs. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "game_config.h"

#pragma comment(lib, "winhttp.lib")

#ifndef APP_VERSION
#define APP_VERSION "0.0.0"
#endif
#ifndef UPDATE_REPO
#define UPDATE_REPO ""
#endif

const char *app_version(void) { return APP_VERSION; }
int g_update_yes;           /* --update-yes: install without asking */

/* GET an https URL (redirects are followed). With 'to' the body is written
   to that file and the result is 1 on success; otherwise the body is
   returned in *out (NUL-terminated, malloc'd). Returns 0 on failure. */
static int http_get(const wchar_t *url, const char *to, char **out) {
    URL_COMPONENTSW uc = {sizeof uc};
    wchar_t host[256], path[2048];
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url, 0, 0, &uc)) return 0;
    int ok = 0;
    char *body = NULL;
    size_t len = 0;
    FILE *f = NULL;
    HINTERNET s = WinHttpOpen(L"t7g-recomp-updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (!r) goto done;
    WinHttpSetTimeouts(r, 3000, 3000, 3000, to ? 60000 : 5000);
    if (!WinHttpSendRequest(r, L"Accept: application/vnd.github+json\r\n", (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(r, NULL))
        goto done;
    DWORD status = 0, sz = sizeof status;
    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &sz, NULL);
    if (status != 200) goto done;
    if (to && !(f = fopen(to, "wb"))) goto done;
    for (;;) {
        char chunk[65536];
        DWORD got = 0;
        if (!WinHttpReadData(r, chunk, sizeof chunk, &got)) goto done;
        if (!got) break;
        if (f) {
            if (fwrite(chunk, 1, got, f) != got) goto done;
        } else {
            if (len + got > (1u << 20)) goto done;      /* API answers are small */
            char *nb = (char *)realloc(body, len + got + 1);
            if (!nb) goto done;
            body = nb;
            memcpy(body + len, chunk, got);
            len += got;
        }
    }
    if (f) { ok = fclose(f) == 0; f = NULL; }
    else if (body) { body[len] = 0; *out = body; body = NULL; ok = 1; }
done:
    if (f) fclose(f);
    free(body);
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}

/* "1.2.3" or "v1.2.3" -> comparable number */
static long long ver_num(const char *v) {
    if (*v == 'v' || *v == 'V') v++;
    long long a = 0, b = 0, c = 0;
    sscanf(v, "%lld.%lld.%lld", &a, &b, &c);
    return a * 1000000 + b * 1000 + c;
}

/* the string value of "key": "..." after 'from' */
static int json_str(const char *from, const char *key, char *out, size_t n) {
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(from, pat);
    if (!p) return -1;
    p = strchr(p + strlen(pat), '"');
    if (!p) return -1;
    p++;
    size_t k = 0;
    while (*p && *p != '"' && k + 1 < n) out[k++] = *p++;
    out[k] = 0;
    return 0;
}

static int portable_zip_url(const char *json, char *out, size_t n) {
    const char *p = json;
    while ((p = strstr(p, "\"browser_download_url\"")) != NULL) {
        char u[1024];
        if (json_str(p, "browser_download_url", u, sizeof u)) return -1;
        size_t L = strlen(u);
        if (L > 13 && !_stricmp(u + L - 13, "-portable.zip")) { snprintf(out, n, "%s", u); return 0; }
        p++;
    }
    return -1;
}

void update_check(const char *exe_dir, const char *exe_path) {
    if (!UPDATE_REPO[0]) return;
    wchar_t api[512];
    swprintf(api, 512, L"https://api.github.com/repos/%hs/releases/latest", UPDATE_REPO);
    char *json = NULL;
    if (!http_get(api, NULL, &json)) { LOG("update check: no answer"); return; }
    char tag[64] = "", url[1024] = "";
    json_str(json, "tag_name", tag, sizeof tag);
    int have_zip = portable_zip_url(json, url, sizeof url) == 0;
    free(json);
    LOG("update check: latest %s, this build %s", tag[0] ? tag : "?", APP_VERSION);
    if (!tag[0] || ver_num(tag) <= ver_num(APP_VERSION) || !have_zip) return;

    char msg[512];
    snprintf(msg, sizeof msg,
             "Version %s of " GAME_TITLE " is available (this is %s).\n\n"
             "Download and install it now? The game restarts afterwards.\n"
             "Your saves and settings are kept.", tag, APP_VERSION);
    if (!g_update_yes && MessageBoxA(NULL, msg, GAME_TITLE " update", MB_YESNO | MB_ICONQUESTION) != IDYES) return;

    char dir[600], zip[700], ps1[700];
    snprintf(dir, sizeof dir, "%s\\update", g_data_dir);
    CreateDirectoryA(dir, NULL);
    snprintf(zip, sizeof zip, "%s\\update.zip", dir);
    snprintf(ps1, sizeof ps1, "%s\\apply_update.ps1", dir);
    wchar_t wurl[1024];
    MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 1024);
    if (!http_get(wurl, zip, NULL)) {
        MessageBoxA(NULL, "The update could not be downloaded. The game will start as it is.", GAME_TITLE " update", MB_ICONWARNING);
        return;
    }
    FILE *f = fopen(ps1, "w");
    if (!f) return;
    fputs("param([int]$ProcId, [string]$Zip, [string]$Dest, [string]$Exe)\n"
          "$ErrorActionPreference = 'Stop'\n"
          "try {\n"
          "  Wait-Process -Id $ProcId -ErrorAction SilentlyContinue\n"
          "  $tmp = Join-Path (Split-Path $Zip) 'unpacked'\n"
          "  if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }\n"
          "  Expand-Archive -LiteralPath $Zip -DestinationPath $tmp -Force\n"
          "  $src = $tmp\n"
          "  $top = @(Get-ChildItem $tmp)\n"
          "  if ($top.Count -eq 1 -and $top[0].PSIsContainer) { $src = $top[0].FullName }\n"
          "  $keep = @('saves', 'rom')\n"
          "  Get-ChildItem $src | Where-Object { $keep -notcontains $_.Name -and $_.Extension -ne '.ini' } |\n"
          "    Copy-Item -Destination $Dest -Recurse -Force\n"
          "  Remove-Item $tmp -Recurse -Force\n"
          "  Remove-Item $Zip -Force\n"
          "} catch {\n"
          "  Add-Type -AssemblyName PresentationFramework\n"
          "  [System.Windows.MessageBox]::Show(\"The update failed: $_\") | Out-Null\n"
          "}\n"
          "Start-Process -FilePath $Exe -WorkingDirectory $Dest\n", f);
    fclose(f);
    char cmd[3000];
    snprintf(cmd, sizeof cmd,
             "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"%s\" "
             "-ProcId %lu -Zip \"%s\" -Dest \"%s\" -Exe \"%s\"",
             ps1, GetCurrentProcessId(), zip, exe_dir, exe_path);
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        LOG("update %s: installing, exiting", tag);
        exit(0);
    }
    MessageBoxA(NULL, "The update could not be started. The game will start as it is.", GAME_TITLE " update", MB_ICONWARNING);
}
