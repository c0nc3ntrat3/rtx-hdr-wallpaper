// TrueHDR (NVIDIA NGX) D3D11 wrapper
#pragma once
#include <windows.h>
#include <d3d11.h>

struct NgxHdrContext;

// Create a TrueHDR evaluation context for the given D3D11 device and resolution.
NgxHdrContext* NgxHdrCreate(ID3D11Device* dev, UINT width, UINT height);
void NgxHdrDestroy(NgxHdrContext* ctx);

// Evaluate TrueHDR: input R8G8B8A8_UNORM (SDR) -> output R16G16B16A16_FLOAT (scRGB).
bool NgxHdrEvaluate(NgxHdrContext* ctx, ID3D11DeviceContext* dc,
                    ID3D11Texture2D* in, ID3D11Texture2D* out,
                    UINT contrast, UINT saturation, UINT middleGray, UINT maxLuminance);

bool NgxHdrAvailable();
