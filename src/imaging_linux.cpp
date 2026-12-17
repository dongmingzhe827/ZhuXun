#include "vision.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <csetjmp>
#include <memory>
#include <stdexcept>
#include <utility>
#include <jpeglib.h>
#include <libexif/exif-data.h>
#include <libexif/exif-utils.h>
#include <png.h>

namespace heritage {
namespace {
void dimensions(unsigned w, unsigned h) {
    if (!w || !h || std::uint64_t(w)*h > 50000000)
        throw std::runtime_error("图像尺寸不符合要求，最多支持 5000 万像素");
}
Image pixels(unsigned w, unsigned h) {
    dimensions(w,h);
    return {w,h,RGB(std::size_t(w)*h*3)};
}

Image readPng(std::FILE* f) {
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    auto release = [](png_image* p){ png_image_free(p); };
    std::unique_ptr<png_image,decltype(release)> state(&png,release);
    if (!png_image_begin_read_from_stdio(&png,f)) throw std::runtime_error("PNG 文件头无效");
    Image result = pixels(png.width,png.height);
    png.format = PNG_FORMAT_RGB;
    png_color background{};
    if (!png_image_finish_read(&png,&background,result.rgb.data(),0,nullptr))
        throw std::runtime_error("PNG 解码失败");
    return result;
}

// libjpeg's error handler must never exit the server on a bad upload. Mutable
// state lives on the heap and every owning automatic object precedes setjmp.
struct JpegError {
    jpeg_error_mgr handler{};
    std::jmp_buf recovery;
};
struct Decoder {
    jpeg_decompress_struct decoder{};
    JpegError error{};
    Image result;
    ~Decoder(){ if (decoder.mem) jpeg_destroy_decompress(&decoder); }
};
Image readJpeg(std::FILE* f) {
    auto state = std::make_unique<Decoder>();
    auto& j = state->decoder;
    j.err = jpeg_std_error(&state->error.handler);
    j.err->error_exit = [](j_common_ptr c) {
        auto* e = reinterpret_cast<JpegError*>(c->err);
        std::longjmp(e->recovery,1);
    };
    if (setjmp(state->error.recovery)) throw std::runtime_error("JPEG 解码失败");
    jpeg_create_decompress(&j);
    jpeg_stdio_src(&j,f);
    if (jpeg_read_header(&j,TRUE) != JPEG_HEADER_OK) throw std::runtime_error("JPEG 文件头无效");
    dimensions(j.image_width,j.image_height);
    j.out_color_space = JCS_RGB;
    if (!jpeg_start_decompress(&j) || j.output_components != 3)
        throw std::runtime_error("不支持此 JPEG 色彩空间");
    state->result = pixels(j.output_width,j.output_height);
    while (j.output_scanline < j.output_height) {
        JSAMPROW row = state->result.rgb.data()+std::size_t(j.output_scanline)*j.output_width*3;
        if (jpeg_read_scanlines(&j,&row,1) != 1) throw std::runtime_error("JPEG 数据不完整");
    }
    if (!jpeg_finish_decompress(&j)) throw std::runtime_error("JPEG 数据不完整");
    return std::move(state->result);
}

Image readBmp(std::FILE* f) {
    unsigned char header[54];
    if (std::fread(header,1,sizeof header,f) != sizeof header) throw std::runtime_error("BMP 文件头无效");
    auto le16 = [&](int k) { return unsigned(header[k]) | (unsigned(header[k+1])<<8); };
    auto le32 = [&](int k) { return le16(k) | (le16(k+2)<<16); };
    const unsigned offset=le32(10), dib=le32(14), depth=le16(28);
    if (dib<40 || offset<14ull+dib || offset>64*1024*1024 || le16(26)!=1 ||
        (depth!=24 && depth!=32) || le32(30)!=0 || std::fseek(f,long(offset),SEEK_SET)!=0)
        throw std::runtime_error("仅支持未压缩的 24 或 32 位 BMP");
    const auto w=le32(18);
    const auto signedHeight=static_cast<std::int32_t>(le32(22));
    const unsigned h=unsigned(std::abs(std::int64_t(signedHeight)));
    auto image=pixels(w,h);
    RGB row((std::size_t(w)*(depth/8)+3)/4*4);
    for (unsigned i=0; i<h; ++i) {
        if (std::fread(row.data(),1,row.size(),f)!=row.size()) throw std::runtime_error("BMP 数据不完整");
        auto* dst=image.rgb.data()+std::size_t(signedHeight<0 ? i : h-1-i)*w*3;
        for (unsigned x=0; x<w; ++x) {
            auto* src=row.data()+x*(depth/8);
            dst[3*x]=src[2]; dst[3*x+1]=src[1]; dst[3*x+2]=src[0];
        }
    }
    return image;
}

unsigned orientation(const Path& file) {
    std::unique_ptr<ExifData,decltype(&exif_data_unref)> metadata(
        exif_data_new_from_file(file.c_str()),exif_data_unref);
    if (!metadata || !metadata->ifd[EXIF_IFD_0]) return 1;
    auto* entry=exif_content_get_entry(metadata->ifd[EXIF_IFD_0],EXIF_TAG_ORIENTATION);
    if (!entry || !entry->data || entry->format!=EXIF_FORMAT_SHORT || entry->size<2) return 1;
    const unsigned tag=exif_get_short(entry->data,exif_data_get_byte_order(metadata.get()));
    return tag>=1 && tag<=8 ? tag : 1;
}

// Convert coordinates from the upright image back to the encoded source. A
// region therefore means the same thing before and after a camera rotation.
Image orientedCrop(Image raw, unsigned tag, Region r) {
    const unsigned w=tag>=5 ? raw.h : raw.w, h=tag>=5 ? raw.w : raw.h;
    if (!r.w && !r.h) r={0,0,int(w),int(h)};
    if (r.x<0 || r.y<0 || r.w<=0 || r.h<=0 ||
        std::int64_t(r.x)+r.w>w || std::int64_t(r.y)+r.h>h)
        throw std::runtime_error("图片区域越界");
    if (tag==1 && unsigned(r.w)==w && unsigned(r.h)==h) return raw;
    auto out=pixels(unsigned(r.w),unsigned(r.h));
    for (unsigned j=0; j<out.h; ++j) for (unsigned i=0; i<out.w; ++i) {
        unsigned x=i+r.x, y=j+r.y;
        if (tag>=5) std::swap(x,y);
        if (tag==2 || tag==3 || tag==7 || tag==8) x=raw.w-1-x;
        if (tag==3 || tag==4 || tag==6 || tag==7) y=raw.h-1-y;
        std::copy_n(raw.rgb.data()+3*(std::size_t(y)*raw.w+x),3,
                    out.rgb.data()+3*(std::size_t(j)*out.w+i));
    }
    return out;
}
} // namespace

Image decode(const Path& path, Region region) {
    if (std::filesystem::file_size(path)>64*1024*1024) throw std::runtime_error("文件超过 64 MiB");
    std::unique_ptr<std::FILE,decltype(&std::fclose)> f(std::fopen(path.c_str(),"rb"),std::fclose);
    unsigned char header[8];
    if (!f || std::fread(header,1,8,f.get())!=8) throw std::runtime_error("图像文件不可读");
    std::rewind(f.get());
    if (!png_sig_cmp(header,0,8)) return orientedCrop(readPng(f.get()),1,region);
    if (header[0]==0xff && header[1]==0xd8)
        return orientedCrop(readJpeg(f.get()),orientation(path),region);
    if (header[0]=='B' && header[1]=='M') return orientedCrop(readBmp(f.get()),1,region);
    throw std::runtime_error("请使用有效的 JPEG、PNG 或 BMP 文件");
}

void save_png(const Path& path, const Image& image) {
    dimensions(image.w,image.h);
    if (image.rgb.size()!=std::size_t(image.w)*image.h*3) throw std::runtime_error("RGB 数据长度错误");
    png_image png{};
    png.version=PNG_IMAGE_VERSION;
    png.format=PNG_FORMAT_RGB;
    png.width=image.w;
    png.height=image.h;
    const auto ok=png_image_write_to_file(&png,path.c_str(),0,image.rgb.data(),0,nullptr);
    png_image_free(&png);
    if (!ok) throw std::runtime_error("PNG 保存失败");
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
