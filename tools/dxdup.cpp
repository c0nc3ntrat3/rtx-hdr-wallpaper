// 用 DXGI Desktop Duplication 抓一帧桌面（GDI 抓屏在这台机器上会阻塞，这个不会）
// 输出 BMP，便于确认 WE 壁纸在 HDR 交换链下是否正常显示
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <vector>

int wmain(int argc, wchar_t** argv) {
    const wchar_t* out = (argc > 1) ? argv[1] : L"desktop.bmp";

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx);
    if (FAILED(hr)) { wprintf(L"D3D11CreateDevice hr=0x%08lX\n", (unsigned long)hr); return 1; }

    IDXGIDevice* dxgiDev = nullptr;
    dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev);
    IDXGIAdapter* adapter = nullptr;
    dxgiDev->GetAdapter(&adapter);
    IDXGIOutput* output = nullptr;
    adapter->EnumOutputs(0, &output);
    IDXGIOutput1* out1 = nullptr;
    if (output) output->QueryInterface(__uuidof(IDXGIOutput1), (void**)&out1);

    IDXGIOutputDuplication* dup = nullptr;
    hr = out1 ? out1->DuplicateOutput(dev, &dup) : E_FAIL;
    if (FAILED(hr)) { wprintf(L"DuplicateOutput hr=0x%08lX\n", (unsigned long)hr); return 1; }

    DXGI_OUTDUPL_DESC dd{};
    dup->GetDesc(&dd);
    wprintf(L"mode %ux%u format=%d\n", dd.ModeDesc.Width, dd.ModeDesc.Height, (int)dd.ModeDesc.Format);

    // 丢掉前几帧（首帧常为空白），直到拿到真正 present 过的帧
    IDXGIResource* res = nullptr;
    DXGI_OUTDUPL_FRAME_INFO info{};
    for (int i = 0; i < 12; i++) {
        if (res) { res->Release(); res = nullptr; }
        dup->ReleaseFrame();
        hr = dup->AcquireNextFrame(1500, &info, &res);
        if (FAILED(hr)) { wprintf(L"AcquireNextFrame hr=0x%08lX (try %d)\n", (unsigned long)hr, i); Sleep(200); continue; }
        if (info.LastPresentTime.QuadPart != 0) break;
        wprintf(L"  frame %d: no present yet\n", i);
        Sleep(150);
    }
    if (!res) { wprintf(L"no frame\n"); return 1; }
    wprintf(L"got frame, LastPresentTime=%lld\n", (long long)info.LastPresentTime.QuadPart);

    ID3D11Texture2D* tex = nullptr;
    res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex);

    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.BindFlags = 0;
    td.MiscFlags = 0;
    td.SampleDesc.Count = 1;
    ID3D11Texture2D* staging = nullptr;
    dev->CreateTexture2D(&td, nullptr, &staging);
    ctx->CopyResource(staging, tex);

    D3D11_MAPPED_SUBRESOURCE map{};
    ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map);

    // 存成 32bpp BMP（把各种格式粗转成 BGRA8）
    const int w = (int)td.Width, h = (int)td.Height;
    const int pitch = w * 4;
    std::vector<unsigned char> rgb((size_t)pitch * h);
    for (int y = 0; y < h; y++) {
        const unsigned char* src = (const unsigned char*)map.pData + (size_t)y * map.RowPitch;
        unsigned char* dst = rgb.data() + (size_t)y * pitch;
        for (int x = 0; x < w; x++) {
            if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                const unsigned short* p = (const unsigned short*)(src + x * 8);
                // half -> 线性 -> sRGB 近似（这里只做粗略预览）
                auto h2f = [](unsigned short hv) {
                    unsigned int sign = (hv & 0x8000u) ? 0x80000000u : 0u;
                    unsigned int exp = (hv >> 10) & 0x1f, mant = hv & 0x3ff;
                    unsigned int bits;
                    if (exp == 0) bits = sign;
                    else if (exp == 0x1f) bits = sign | 0x7f800000u | (mant << 13);
                    else bits = sign | ((exp - 15 + 127) << 23) | (mant << 13);
                    float f; memcpy(&f, &bits, 4); return f;
                };
                for (int c = 0; c < 3; c++) {
                    float v = h2f(p[c]);
                    v = v < 0 ? 0 : (v > 1 ? 1 : v);
                    dst[x * 4 + c] = (unsigned char)(v * 255.0f);
                }
                dst[x * 4 + 3] = 255;
            } else if (td.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
                unsigned int v; memcpy(&v, src + x * 4, 4);
                dst[x * 4 + 0] = (unsigned char)((v >> 20) & 0x3ff) >> 2;
                dst[x * 4 + 1] = (unsigned char)((v >> 10) & 0x3ff) >> 2;
                dst[x * 4 + 2] = (unsigned char)(v & 0x3ff) >> 2;
                dst[x * 4 + 3] = 255;
            } else {
                dst[x * 4 + 0] = src[x * 4 + 0];
                dst[x * 4 + 1] = src[x * 4 + 1];
                dst[x * 4 + 2] = src[x * 4 + 2];
                dst[x * 4 + 3] = 255;
            }
        }
    }

    // 亮度统计（判断是不是全黑）
    auto regionAvg = [&](int x0, int y0, int x1, int y1, const char* name) {
        long long s = 0; int c = 0;
        for (int y = y0; y < y1; y += 8)
            for (int x = x0; x < x1; x += 8) { s += rgb[(size_t)y * pitch + x * 4]; c++; }
        wprintf(L"  %-12hs avg R=%.1f\n", name, c ? (double)s / c : 0.0);
    };
    wprintf(L"region stats:\n");
    regionAvg(0, 0, w, h, "whole");
    regionAvg(w / 2 - 200, h / 2 - 200, w / 2 + 200, h / 2 + 200, "center");
    regionAvg(0, h - 60, w, h, "taskbar");
    regionAvg(0, 0, w, 80, "top strip");

    // scRGB 统计：>1.0 的像素比例，能直接判断"有没有 HDR 内容"
    wprintf(L"backbuffer format=%d (10=R16F)\n", (int)td.Format);
    double fmax = 0; long long over = 0, total = 0;
    if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        auto h2f2 = [](unsigned short hv) {
            unsigned int sign = (hv & 0x8000u) ? 0x80000000u : 0u;
            unsigned int exp = (hv >> 10) & 0x1f, mant = hv & 0x3ff; unsigned int bits;
            if (exp == 0) bits = sign;
            else if (exp == 0x1f) bits = sign | 0x7f800000u | (mant << 13);
            else bits = sign | ((exp - 15 + 127) << 23) | (mant << 13);
            float f; memcpy(&f, &bits, 4); return f;
        };
        for (int y = 0; y < h; y += 4) {
            const unsigned char* s2 = (const unsigned char*)map.pData + (size_t)y * map.RowPitch;
            for (int x = 0; x < w; x += 4) {
                const unsigned short* pp = (const unsigned short*)(s2 + x * 8);
                for (int c = 0; c < 3; c++) { float v = h2f2(pp[c]); if (v > fmax) fmax = v; }
                float lg = (h2f2(pp[0]) + h2f2(pp[1]) + h2f2(pp[2])) / 3.0f;
                if (lg > 1.0f) over++;
                total++;
            }
        }
        wprintf(L"scRGB max=%.3f  pixels>1.0: %.3f%%  (SDR 内容通常 max<=1.0)\n", fmax, total ? 100.0 * over / total : 0.0);
    }

    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(ih); ih.biWidth = w; ih.biHeight = -h; ih.biPlanes = 1; ih.biBitCount = 32;
    ih.biCompression = BI_RGB; ih.biSizeImage = pitch * h;
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + ih.biSizeImage;
    HANDLE f = CreateFileW(out, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD wrote;
        WriteFile(f, &fh, sizeof(fh), &wrote, nullptr);
        WriteFile(f, &ih, sizeof(ih), &wrote, nullptr);
        WriteFile(f, rgb.data(), ih.biSizeImage, &wrote, nullptr);
        CloseHandle(f);
        wprintf(L"saved %ls\n", out);
    }

    ctx->Unmap(staging, 0);
    dup->ReleaseFrame();
    return 0;
}
