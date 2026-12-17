#include "geo.hpp"
#ifdef _WIN32
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#else
#include <cstdio>
#include <cstdlib>
#include <jpeglib.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace heritage;
#ifdef _WIN32
using Microsoft::WRL::ComPtr;
#endif
using Bytes = std::vector<unsigned char>;
int checks=0;
void check(bool ok,const char* label) {
    if (!ok) throw std::runtime_error(label);
    ++checks;
}
#ifdef _WIN32
void win(HRESULT hr) {
    if (FAILED(hr)) throw std::runtime_error("Unable to prepare temporary WIC JPEG sample");
}
#endif
struct Temp {
    Path file;
    Temp(){
#ifdef _WIN32
        wchar_t path[MAX_PATH]{};
        if(!GetTempFileNameW(std::filesystem::temp_directory_path().c_str(),L"gps",0,path))
            throw std::runtime_error("tempfile");
        file=path;
#else
        auto path=(std::filesystem::temp_directory_path()/"guide-geo-XXXXXX").string();
        int fd=mkstemp(path.data());
        if(fd<0)throw std::runtime_error("tempfile");
        ::close(fd);
        file=path;
#endif
    }
    ~Temp(){std::error_code ec;std::filesystem::remove(file,ec);}
};
Bytes blankJpeg(){
#ifdef _WIN32
    Bytes buf(8192);
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    win(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)));
    win(factory->CreateStream(&stream));
    win(stream->InitializeFromMemory(buf.data(),DWORD(buf.size())));
    win(factory->CreateEncoder(GUID_ContainerFormatJpeg,nullptr,&encoder));
    win(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache));
    win(encoder->CreateNewFrame(&frame,nullptr));win(frame->Initialize(nullptr));
    win(frame->SetSize(1,1));
    auto fmt=GUID_WICPixelFormat24bppBGR;
    win(frame->SetPixelFormat(&fmt));
    BYTE pixel[3]{};win(frame->WritePixels(1,3,3,pixel));win(frame->Commit());win(encoder->Commit());
    ULARGE_INTEGER used{};
    win(stream->Seek({},STREAM_SEEK_CUR,&used));
    buf.resize(size_t(used.QuadPart));return buf;
#else
    jpeg_compress_struct c{};
    jpeg_error_mgr errors{};
    c.err=jpeg_std_error(&errors);
    jpeg_create_compress(&c);
    unsigned char* bytes=nullptr;
    unsigned long count=0;
    jpeg_mem_dest(&c,&bytes,&count);
    c.image_width=2; c.image_height=1;
    c.input_components=3; c.in_color_space=JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_start_compress(&c,TRUE);
    unsigned char rgb[6]{};
    JSAMPROW row=rgb;
    jpeg_write_scanlines(&c,&row,1);
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    Bytes result(bytes,bytes+count);
    std::free(bytes);
    return result;
#endif
}
// Exercise the platform metadata reader on synthetic, camera-independent JPEGs.
// All TIFF offsets start after "Exif\0\0".
struct Tags {
    char lat='N',lon='E';
    unsigned deg=25,minute=49,den=1000;
    bool little=true,missing=false;
};
Bytes app1(Tags t) {
    Bytes b;
    auto number=[&](unsigned value,int n) {
        for(int k=0;k<n;++k)b.push_back(static_cast<unsigned char>(value>>(8*(t.little?k:n-1-k))));
    };
    auto entry=[&](unsigned key,unsigned type,unsigned count,unsigned value) {
        number(key,2);number(type,2);number(count,4);number(value,4);
    };
    number(t.little?0x4949:0x4d4d,2);number(42,2);number(8,4);
    number(1,2);entry(0x8825,4,1,26);number(0,4);
    number(4,2);
    auto ref=[&](unsigned key,char dir){entry(key,2,2,unsigned(dir)<<(t.little?0:24));};
    ref(1,t.lat);entry(2,5,3,80);ref(3,t.lon);entry(t.missing?7:4,5,3,104);number(0,4);
    for(auto n:{t.deg,1u,t.minute,1u,12400u,t.den,116u,1u,21u,1u,0u,1u})number(n,4);
    Bytes segment{0xff,0xe1,0,static_cast<unsigned char>(b.size()+8),'E','x','i','f',0,0};
    segment.insert(segment.end(),b.begin(),b.end());return segment;
}
void metadata(){
    Temp sample;
    auto jpeg=blankJpeg();
    auto write=[&](const Bytes& exif){
        std::ofstream out(sample.file,std::ios::binary|std::ios::trunc);
        out.write((char*)jpeg.data(),2);
        if(!exif.empty())out.write((char*)exif.data(),exif.size());
        out.write((char*)jpeg.data()+2,jpeg.size()-2);
        out.close();if(!out)throw std::runtime_error("Write sample");
        return gps(sample.file);
    };
    check(!write({}),"missing metadata");
#ifndef _WIN32
    auto plain=decode(sample.file);
    check(plain.w==2 && plain.h==1,"JPEG decode");
    // Little-endian TIFF IFD0, orientation 6 (rotate 90 degrees clockwise).
    write({0xff,0xe1,0,34,'E','x','i','f',0,0,0x49,0x49,42,0,8,0,0,0,
           1,0,0x12,1,3,0,1,0,0,0,6,0,0,0,0,0,0,0});
    const auto rotated=decode(sample.file);
    check(rotated.w==1 && rotated.h==2,"JPEG EXIF rotation");
    const Image image{2,1,{24,50,90,200,10,17}};
    save_png(sample.file,image);
    check(decode(sample.file).rgb==image.rgb,"PNG round trip");
    check(decode(sample.file,{1,0,1,1}).rgb==RGB{200,10,17},"crop on RGB pixels");
    check(patches(image).size()==256*588,"patch dimensions");
    bool rejected=false;
    try { decode(sample.file,{1,0,2,1}); } catch(const std::runtime_error&){rejected=true;}
    check(rejected,"crop must reject out-of-bounds coordinates");
    auto binary=[&](const Bytes& bytes) {
        std::ofstream out(sample.file,std::ios::binary|std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
        out.close();
        if(!out)throw std::runtime_error("Write sample");
    };
    Bytes bmp(62,0);
    bmp[0]='B'; bmp[1]='M'; bmp[2]=62; bmp[10]=54; bmp[14]=40;
    bmp[18]=1; bmp[22]=2; bmp[26]=1; bmp[28]=24;
    // One blue row followed by one red row. BMP stores BGR bottom-up with padding.
    bmp[54]=255; bmp[60]=255;
    binary(bmp);
    check(decode(sample.file).rgb==RGB{255,0,0,0,0,255},"BMP row order and padding");
    binary({0xff,0xd8,0xff,0xd9,0,0,0,0});
    rejected=false;
    try { decode(sample.file); } catch(const std::runtime_error&){rejected=true;}
    check(rejected,"malformed JPEG must return an error instead of exiting");
#endif
    for(bool little:{true,false}) for(char lat:{'N','S'}) for(char lon:{'E','W'}){
        Tags t{lat,lon};t.little=little;
        auto c=write(app1(t));
        check(c.has_value(),"EXIF reading");
        check(std::abs(c->lat-(lat=='N'?1:-1)*(25+49/60.+12.4/3600.))<1e-9 &&
              std::abs(c->lon-(lon=='E'?1:-1)*116.35)<1e-9,"EXIF sign or DMS");
    }
    Tags t; t.deg=90;check(!write(app1(t)),"EXIF invalid latitude");
    t={};t.den=0;check(!write(app1(t)),"EXIF zero denominator");
    t={};t.minute=60;check(!write(app1(t)),"EXIF invalid minute");
    t={};t.lat='W';check(!write(app1(t)),"EXIF invalid hemisphere");
    t={};t.missing=true;check(!write(app1(t)),"EXIF missing longitude");
}
void geo() {
    check(valid({0,0}) && valid({90,-180}) && valid({-90,180}),"valid coordinates");
    check(!valid({NAN,0}) && !valid({0,INFINITY}) && !valid({-91,0}) && !valid({0,-181}),"invalid coordinates");
    check(distanceKm({90,0},{90,20})==0,"pole");
    check(std::abs(distanceKm({0,0},{1,0})-111.19508)<.001,"equator");
    check(std::abs(distanceKm({0,179.99},{0,-179.99})-2.2239)<.001,"dateline wrap");
    check(std::abs(distanceKm({0,0},{0,180})-20015.1144)<.001,"antipodes");
    bool rejected=false;
    try {nearby({},{0,0},-1);}catch(const std::invalid_argument&){rejected=true;}
    check(rejected,"negative radius");
    const Coord origin{25,116},next{25.01,116};
    const std::vector<Place> catalog{
        {3,"惠吉门","城楼","长汀",origin},{6,"广储门","城楼","长汀",next},
        {5,"三元阁","城楼","长汀",next},{7,"城墙","城墙","长汀",next},
        {11,"远处城楼","城楼","外地",Coord{25.02,116}},
        {12,"缺坐标","城楼","",{}},{13,"非法点","城楼","",Coord{100,200}}};
    double edge=distanceKm(origin,next);
    auto inside=nearby(catalog,origin,edge);
    check(inside.size()==4 && inside[0].id==3 && inside[1].id==5 && inside[2].id==6,"inclusive radius and tie ordering");
    check(nearby(catalog,origin,std::nextafter(edge,0.)).size()==1,"radius outside");
    check(nearby(catalog,origin,0).size()==1,"zero radius");
    auto rec=recommend(catalog,3,edge,10);
    check(rec.size()==2 && rec[0].id==5 && rec[1].id==7,"type boost and alias collapse");
    check(recommend(catalog,3,edge,1).size()==1 && recommend(catalog,3,edge,0).empty(),"limits");
    check(recommend(catalog,6,0,50).size()==1 && recommend(catalog,6,0,50)[0].id==7,"exclude own alias");
    check(recommend(catalog,3,edge-.001,50).empty(),"no recommendations beyond radius");
    check(recommend(catalog,999,100,10).empty(),"unknown record");
    auto sameType=recommend(catalog,12,1,20);
    check(!sameType.empty() && std::all_of(sameType.begin(),sameType.end(),[](const Nearby& r){
        return r.km==-1 && r.id!=7 && r.id!=12 && r.reason.find("无法判断远近")!=std::string::npos;
    }),"missing location labelled");
}
}
int main()try{
    geo();
#ifdef _WIN32
    win(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED));
    metadata();CoUninitialize();
#else
    metadata();
#endif
    std::cout<<"Geo and EXIF checks passed: "<<checks<<"\n";
    return 0;
}catch(const std::exception& e){
    std::cerr<<"Geo test failed after "<<checks<<" checks: "<<e.what()<<"\n";return 1;
}
