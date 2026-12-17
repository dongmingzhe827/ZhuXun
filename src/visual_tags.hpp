#pragma once
#include "vision.hpp"
namespace heritage {
struct VisualTag {
    std::string label;
    double score;
    int x,y; // grid cell 0..15, origin at top left of EXIF-corrected image
};
class Tagger {
public:
    Tagger();
    ~Tagger();
    std::vector<VisualTag> detect(const Path& photo);
    std::vector<VisualTag> detect(const ImageFeatures& photo);
private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
} // namespace heritage
