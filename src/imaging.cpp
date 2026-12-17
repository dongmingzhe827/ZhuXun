#include "vision.hpp"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <cstring>
namespace heritage {
using Microsoft::WRL::ComPtr;
namespace {
void check(HRESULT result) {
    if (FAILED(result)) throw std::runtime_error("无法读写图像，请使用有效的本地 JPEG、PNG、BMP 或 TIFF 文件");
}
struct Codec {
    ComPtr<IWICImagingFactory> factory;
    HRESULT init=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    Codec() {
        if(init!=RPC_E_CHANGED_MODE) check(init);
        check(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)));
    }
    ~Codec() {factory.Reset(); if(SUCCEEDED(init)) CoUninitialize();}
};
IWICImagingFactory* codec() {
    thread_local Codec instance;
    return instance.factory.Get();
}
}
Image decode(const Path& path,Region region) {
    ComPtr<IWICBitmapDecoder> file;
    if (std::filesystem::file_size(path)>64*1024*1024) throw std::runtime_error("文件超过 64 MiB");
    check(codec()->CreateDecoderFromFilename(path.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnDemand,&file));
    ComPtr<IWICBitmapFrameDecode> frame;
    check(file->GetFrame(0,&frame));
    ComPtr<IWICBitmapSource> src=frame;
    ComPtr<IWICMetadataQueryReader> meta;
    if (SUCCEEDED(frame->GetMetadataQueryReader(&meta))) {
        PROPVARIANT value{};
        if (SUCCEEDED(meta->GetMetadataByName(L"/app1/ifd/{ushort=274}",&value)) && value.vt==VT_UI2 &&
            value.uiVal>=2 && value.uiVal<=8) {
            constexpr unsigned transforms[]={0,0,8,2,16,9,1,17,3};
            ComPtr<IWICBitmapFlipRotator> rotated;
            check(codec()->CreateBitmapFlipRotator(&rotated));
            check(rotated->Initialize(frame.Get(),static_cast<WICBitmapTransformOptions>(transforms[value.uiVal])));
            src=rotated;
        }
        PropVariantClear(&value);
    }
    unsigned width,height;
    check(src->GetSize(&width,&height));
    if (!width || !height || uint64_t(width)*height>50000000)
        throw std::runtime_error("图像尺寸不符合要求，最多支持 5000 万像素");
    if(!region.w && !region.h) region={0,0,int(width),int(height)};
    if (region.x<0 || region.y<0 || region.w<=0 || region.h<=0 ||
        int64_t(region.x)+region.w>width || int64_t(region.y)+region.h>height)
        throw std::runtime_error("图片区域越界");
    ComPtr<IWICFormatConverter> convert;
    check(codec()->CreateFormatConverter(&convert));
    check(convert->Initialize(src.Get(),GUID_WICPixelFormat24bppRGB,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom));
    WICRect r{region.x,region.y,region.w,region.h};
    Image result{unsigned(region.w),unsigned(region.h),std::vector<unsigned char>(size_t(region.w)*region.h*3)};
    check(convert->CopyPixels(&r,result.w*3,UINT(result.rgb.size()),result.rgb.data()));
    return result;
}

void save_png(const Path& path,const Image& image) {
    ComPtr<IWICStream> stream;
    check(codec()->CreateStream(&stream));
    check(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE));
    ComPtr<IWICBitmapEncoder> encoder;
    check(codec()->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder));
    check(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache));
    ComPtr<IWICBitmapFrameEncode> frame;
    check(encoder->CreateNewFrame(&frame,nullptr));
    check(frame->Initialize(nullptr));
    check(frame->SetSize(image.w,image.h));
    auto fmt=GUID_WICPixelFormat24bppBGR;
    check(frame->SetPixelFormat(&fmt));
    auto bgr=image.rgb;
    for(size_t i=0;i<bgr.size();i+=3) std::swap(bgr[i],bgr[i+2]);
    check(frame->WritePixels(image.h,image.w*3,UINT(bgr.size()),bgr.data()));
    check(frame->Commit());
    check(encoder->Commit());
}

Floats patches(const Image& image) {
    constexpr float mean[]={.485f,.456f,.406f},sd[]={.229f,.224f,.225f};
    Floats result(224*224*3);
    for(int y=0;y<224;++y) {
        float v=std::clamp((y+.5f)*image.h/224-.5f,0.f,float(image.h-1));
        auto y0=unsigned(v),y1=std::min(y0+1,image.h-1);
        for(int x=0;x<224;++x) {
            float u=std::clamp((x+.5f)*image.w/224-.5f,0.f,float(image.w-1));
            auto x0=unsigned(u),x1=std::min(x0+1,image.w-1);
            int offset=((y/14*16+x/14)*196+y%14*14+x%14)*3;
            for(int c=0;c<3;++c) {
                auto sample=[&](unsigned row) {
                    auto p=image.rgb.data()+row*image.w*3+c;
                    return std::lerp(float(p[x0*3]),float(p[x1*3]),u-x0);
                };
                auto pixel=std::lerp(sample(y0),sample(y1),v-y0);
                result[offset+c]=(pixel/255-mean[c])/sd[c];
            }
        }
    }
    return result;
}
}  // namespace heritage
