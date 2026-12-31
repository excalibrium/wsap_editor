#define COBJMACROS

#include "platform/win32/shell.h"
#include "platform/win32/utf.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <limits.h>
#include <shlwapi.h>
#include <stdlib.h>

static wchar_t *shell_path(const char *path)
{
    wchar_t *wide = wsap_wide(path);
    if (wide) {
        for (wchar_t *p = wide; *p; ++p)
            if (*p == L'/') *p = L'\\';
    }
    return wide;
}

bool wsap_win_open(const char *target)
{
    if (!target || !*target) return false;
    wchar_t *wide = strstr(target, "://") ? wsap_wide(target) : shell_path(target);
    if (!wide) return false;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    SHELLEXECUTEINFOW info = {.cbSize = sizeof(info), .fMask = SEE_MASK_FLAG_NO_UI,
                             .lpFile = wide, .nShow = SW_SHOWNORMAL};
    bool ok = ShellExecuteExW(&info) != 0;
    if (SUCCEEDED(init)) CoUninitialize();
    free(wide);
    return ok;
}

bool wsap_win_reveal(const char *path)
{
    wchar_t *wide = shell_path(path);
    if (!wide) return false;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    PIDLIST_ABSOLUTE item = NULL;
    HRESULT hr = SHParseDisplayName(wide, NULL, &item, 0, NULL);
    if (SUCCEEDED(hr)) hr = SHOpenFolderAndSelectItems(item, 0, NULL, 0);
    CoTaskMemFree(item);
    if (SUCCEEDED(init)) CoUninitialize();
    free(wide);
    return SUCCEEDED(hr);
}

bool wsap_win_recycle(const char *path)
{
    wchar_t *wide = shell_path(path);
    if (!wide) return false;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IShellItem *item = NULL;
    IFileOperation *op = NULL;
    HRESULT hr = SHCreateItemFromParsingName(wide, NULL, &IID_IShellItem, (void **)&item);
    if (SUCCEEDED(hr))
        hr = CoCreateInstance(&CLSID_FileOperation, NULL, CLSCTX_INPROC_SERVER,
                              &IID_IFileOperation, (void **)&op);
    if (SUCCEEDED(hr))
        hr = IFileOperation_SetOperationFlags(op, FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE |
                                                   FOF_ALLOWUNDO | FOF_NOERRORUI | FOF_SILENT);
    if (SUCCEEDED(hr)) hr = IFileOperation_DeleteItem(op, item, NULL);
    if (SUCCEEDED(hr)) hr = IFileOperation_PerformOperations(op);
    BOOL aborted = TRUE;
    if (SUCCEEDED(hr)) hr = IFileOperation_GetAnyOperationsAborted(op, &aborted);
    if (op) IFileOperation_Release(op);
    if (item) IShellItem_Release(item);
    if (SUCCEEDED(init)) CoUninitialize();
    free(wide);
    return SUCCEEDED(hr) && !aborted;
}

bool wsap_win_match(const char *pattern, const char *path)
{
    wchar_t *text = wsap_wide(path), *spec = wsap_wide(pattern);
    bool match = text && spec && PathMatchSpecExW(text, spec, PMSF_NORMAL) == S_OK;
    free(text);
    free(spec);
    return match;
}

int wsap_win_hostname(char *buf, size_t n)
{
    if (!buf || !n || n > INT_MAX) return -1;
    wchar_t host[256];
    DWORD size = ARRAYSIZE(host);
    if (!GetComputerNameExW(ComputerNameDnsHostname, host, &size)) return -1;
    return WideCharToMultiByte(CP_UTF8, 0, host, -1, buf, (int)n, NULL, NULL) ? 0 : -1;
}
