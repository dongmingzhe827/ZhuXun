#include "visual_tags.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <stdexcept>

namespace heritage {
namespace {
constexpr int side=16;
// Coordinates refer to the 16 by 16 patch grid of the four gallery JPEGs.
struct Mark {int photo,x,y; const char* label;};
constexpr Mark marks[]={
    {1,5,5,"飞檐"},{1,7,7,"拱形门洞"},{1,10,7,"砖石城墙"},
    {2,9,6,"钟盘"},{2,7,7,"镂空金属支架"},
    {3,7,12,"拱形门洞"},{3,7,10,"门额石匾"},{3,2,5,"飞檐"},{3,3,8,"砖石城墙"},
    {5,5,12,"拱形门洞"},{5,5,9,"门额石匾"},{5,11,4,"飞檐"},{5,10,11,"砖石城墙"}
};
constexpr int crossOffsets[]{0,-1,1,-side,side};
using Cross=std::array<Feature,5>;
struct Prototype { std::string name; Cross patch; };

std::vector<VisualTag> match(const std::vector<Prototype>& prototypes,const std::vector<Feature>& query) {
    std::vector<VisualTag> tags;
    for (const auto& proto:prototypes) {
        VisualTag best{proto.name,0.,-1,-1};
        for(int y=1;y<side-1;++y)for(int x=1;x<side-1;++x) {
            const auto i=y*side+x;
            double center=similarity(query[i],proto.patch[0]);
            if (center < .80) continue;
            double score=.6*center;
            for(int j=1;j<5;++j)score+=.10*similarity(query[i+crossOffsets[j]],proto.patch[j]);
            if(score>best.score)best={proto.name,std::min(score,1.),x,y};
        }
        if(best.score>=.85)tags.push_back(best);
    }
    std::stable_sort(tags.begin(),tags.end(),[](const VisualTag& a,const VisualTag& b){return a.score>b.score;});
    std::vector<VisualTag> result;
    for(auto& t:tags) {
        // One observation per label and per patch. A match does not imply the
        // history, period or exact identity of the building in its photograph.
        bool repeated=std::any_of(result.begin(),result.end(),[&](const VisualTag& r){
            return t.label==r.label || (t.x==r.x && t.y==r.y);
        });
        if(!repeated)result.push_back(t);
    }
    return result;
}
} // namespace

struct Tagger::Impl {
    std::once_flag once;
    std::unique_ptr<Encoder> encoder;
    std::vector<Prototype> prototypes;
    void load(){
        std::call_once(once,[this] {
            auto extractor=std::make_unique<Encoder>("models/vits14.f32");
            std::vector<Prototype> tmp;
            for(int id:{1,2,3,5}) {
                auto reference=extractor->analyze(Path("data/photos")/(std::to_string(id)+".jpg"));
                for(auto& m:marks) if(m.photo==id){
                    Prototype item;
                    item.name=m.label;
                    for(int j=0;j<5;++j)item.patch[j]=reference.local[m.y*side+m.x+crossOffsets[j]];
                    tmp.push_back(std::move(item));
                }
            }
            encoder=std::move(extractor);
            prototypes=std::move(tmp);
        });
    }
};
Tagger::Tagger():p(std::make_unique<Impl>()) {}
Tagger::~Tagger()=default;
std::vector<VisualTag> Tagger::detect(const Path& photo){
    p->load();
    return match(p->prototypes,p->encoder->analyze(photo).local);
}
std::vector<VisualTag> Tagger::detect(const ImageFeatures& photo){
    if(photo.local.size()!=side*side)throw std::invalid_argument("请提供 16 × 16 个局部向量");
    p->load();
    return match(p->prototypes,photo.local);
}
} // namespace heritage
