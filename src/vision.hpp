#pragma once
#include <array>
#include <filesystem>
#include <memory>
#include <vector>
#include <string>

namespace heritage {
using Path=std::filesystem::path;
using Feature=std::array<float,384>;
struct ImageFeatures {
    Feature cls;
    // Row-major, L2-normalized 14x14-pixel patch tokens, allocated off-stack.
    std::vector<Feature> local;
};
using Floats=std::vector<float>;
using RGB=std::vector<unsigned char>;
struct Region { int x=0,y=0,w=0,h=0; };
struct Image {
    unsigned w=0,h=0;
    RGB rgb;
};
Image decode(const Path& path, Region region={});
void save_png(const Path& path,const Image& image);
Floats patches(const Image& image);
float similarity(const Feature& a,const Feature& b);

class Encoder {
public:
    explicit Encoder(const Path& model,int threads=4);
    ~Encoder();
    Feature encode(const Floats& input);
    Feature image(const Path& file);
    ImageFeatures analyze(const Path& file);
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
}  // namespace heritage
