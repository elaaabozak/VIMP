#pragma once
#include <wincodec.h>
#include <wrl/client.h>
#include <vector>

// Decode each packaged illustration once.
class MenuArt
{
    BITMAPINFO info{};
    std::vector<DWORD> pixels;
public:
    explicit MenuArt(int id)
    {
        using Microsoft::WRL::ComPtr;
        auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
        if (!resource) return;
        auto bytes = static_cast<BYTE*>(LockResource(LoadResource(nullptr,resource)));
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> converter;
        UINT width=0, height=0;
        if (!bytes || FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromMemory(bytes,SizeofResource(nullptr,resource))) ||
            FAILED(factory->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnLoad,&decoder)) ||
            FAILED(decoder->GetFrame(0,&frame)) || FAILED(frame->GetSize(&width,&height)) ||
            !width || !height || width>4096 || height>4096 || FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(frame.Get(),GUID_WICPixelFormat32bppBGR,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom))) return;
        pixels.resize(width*height);
        if (FAILED(converter->CopyPixels(nullptr,4*width,4*width*height,reinterpret_cast<BYTE*>(pixels.data()))))
            pixels.clear();
        auto& h=info.bmiHeader;
        h.biSize=sizeof(h);
        h.biWidth=static_cast<LONG>(width);
        h.biHeight=-static_cast<LONG>(height);
        h.biPlanes=1;
        h.biBitCount=32;
        h.biCompression=BI_RGB;
    }
    bool draw(HDC dc,RECT dst) const
    {
        if (pixels.empty()) return false;
        const int saved=SaveDC(dc);
        SetStretchBltMode(dc,HALFTONE);
        SetBrushOrgEx(dc,0,0,nullptr);
        const int rows=StretchDIBits(dc,dst.left,dst.top,dst.right-dst.left,dst.bottom-dst.top,
            0,0,info.bmiHeader.biWidth,-info.bmiHeader.biHeight,pixels.data(),&info,DIB_RGB_COLORS,SRCCOPY);
        RestoreDC(dc,saved);
        return rows!=0 && rows!=-1;
    }
};
