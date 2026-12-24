// 抓取 WE 壁纸窗口的实验：PrintWindow(PW_RENDERFULLCONTENT) 是否有效、耗时多少、画面是否全黑
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

struct Found { HWND hwnd; std::wstring cls; int w, h; };

static std::vector<Found> g_found;

static BOOL CALLBACK EnumChild(HWND h, LPARAM) {
    wchar_t cls[256] = {0};
    GetClassNameW(h, cls, 255);
    std::wstring s = cls;
    if (s.size() > 9 && s.rfind(L"Wallpaper") == s.size() - 9 && s.rfind(L"WPE", 0) == 0) {
        RECT r{};
        GetWindowRect(h, &r);
        g_found.push_back({h, s, r.right - r.left, r.bottom - r.top});
    }
    return TRUE;
}

static BOOL CALLBACK EnumTop(HWND h, LPARAM) {
    EnumChildWindows(h, EnumChild, 0);
    return TRUE;
}

static void SaveBmp(const wchar_t* path, const void* bits, int w, int h, int pitch) {
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(ih);
    ih.biWidth = w;
    ih.biHeight = -h;  // top-down
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    ih.biSizeImage = pitch * h;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(f, &fh, sizeof(fh), &wrote, nullptr);
    WriteFile(f, &ih, sizeof(ih), &wrote, nullptr);
    WriteFile(f, bits, ih.biSizeImage, &wrote, nullptr);
    CloseHandle(f);
}

int wmain() {
    EnumWindows(EnumTop, 0);
    if (g_found.empty()) { wprintf(L"no WPE*Wallpaper window\n"); return 1; }

    for (auto& f : g_found) {
        wprintf(L"window %p class=%ls size=%dx%d\n", f.hwnd, f.cls.c_str(), f.w, f.h);
    }

    Found f = g_found[0];
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = f.w;
    bi.bmiHeader.biHeight = -f.h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, dib);

    SetLastError(0);
    BOOL ok = PrintWindow(f.hwnd, mem, 2);  // PW_RENDERFULLCONTENT
    wprintf(L"PrintWindow(child, RENDERFULLCONTENT) ok=%d err=%lu\n", ok, ok ? 0 : GetLastError());

    // 再试：父窗口 + 普通 BitBlt(GetWindowDC)
    HWND parent = GetParent(f.hwnd);
    RECT pr{}; if (parent) GetWindowRect(parent, &pr);
    wprintf(L"parent=%p rect=%dx%d\n", parent, pr.right - pr.left, pr.bottom - pr.top);

    if (parent) {
        SetLastError(0);
        BOOL ok2 = PrintWindow(parent, mem, 2);
        wprintf(L"PrintWindow(parent,RENDERFULLCONTENT) ok=%d err=%lu\n", ok2, ok2 ? 0 : GetLastError());
    }

    HDC wdc = GetWindowDC(f.hwnd);
    SetLastError(0);
    BOOL ok3 = BitBlt(mem, 0, 0, f.w, f.h, wdc, 0, 0, SRCCOPY);
    wprintf(L"BitBlt(GetWindowDC) ok=%d err=%lu\n", ok3, ok3 ? 0 : GetLastError());
    if (wdc) ReleaseDC(f.hwnd, wdc);

    // 采样亮度
    unsigned char* px = (unsigned char*)bits;
    long long sum = 0;
    int n = 0;
    for (int y = 50; y < f.h; y += f.h / 8) {
        for (int x = 50; x < f.w; x += f.w / 8) {
            unsigned char* p = px + (size_t)y * f.w * 4 + (size_t)x * 4;
            sum += p[0] + p[1] + p[2];
            n++;
        }
    }
    wprintf(L"sample brightness avg=%.1f over %d points (0 = black)\n", n ? (double)sum / n / 3.0 : 0.0, n);

    // 计时 10 帧
    LARGE_INTEGER freq, a, b;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&a);
    for (int i = 0; i < 10; i++) PrintWindow(f.hwnd, mem, 2);
    QueryPerformanceCounter(&b);
    wprintf(L"avg %.1f ms/frame over 10 frames\n", (double)(b.QuadPart - a.QuadPart) * 1000.0 / freq.QuadPart / 10.0);

    wchar_t out[MAX_PATH] = {0};
    GetCurrentDirectoryW(MAX_PATH, out);
    std::wstring path = std::wstring(out) + L"\\capture-test.bmp";
    SaveBmp(path.c_str(), bits, f.w, f.h, f.w * 4);
    wprintf(L"saved %ls\n", path.c_str());

    SelectObject(mem, old);
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return 0;
}
