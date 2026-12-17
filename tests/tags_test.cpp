#include "visual_tags.hpp"
#ifdef _WIN32
#include <windows.h>
#endif
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>

using namespace heritage;
namespace {
// These are gallery self-checks, not an independent accuracy estimate.
const std::map<int,std::set<std::string>> targets{
    {1,{"飞檐","拱形门洞","砖石城墙"}},
    {2,{"钟盘","镂空金属支架"}},
    {3,{"拱形门洞","门额石匾","飞檐","砖石城墙"}},
    {5,{"拱形门洞","门额石匾","飞檐","砖石城墙"}}
};
void require(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
}
int main() try {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    Tagger tagger;
    const Path probes="data/photos";
    for(auto& [id,labels]:targets){
        auto result=tagger.detect(probes/(std::to_string(id)+".jpg"));
        std::set<std::string> seen;
        for(auto& t:result){
            require(t.score>=0 && t.score<=1 && t.x>=0 && t.y>=0 && t.x<16 && t.y<16,"range");
            require(seen.insert(t.label).second,"duplicate detection");
            std::cout<<id<<" "<<t.label<<" "<<t.score<<" @"<<t.x<<","<<t.y<<"\n";
        }
        require(seen==labels,"gallery label mismatch");
    }
    ImageFeatures f;
    {
        Encoder e("models/vits14.f32");
        auto file=probes/"3.jpg";
        f=e.analyze(file);
        require(f.local.size()==256 && similarity(f.cls,e.image(file))>.99999f,"global feature changed");
        for(auto& v:f.local)require(std::abs(similarity(v,v)-1.)<1e-4f,"unnormalized patch");
    }
    auto detections=tagger.detect(f);
    require(!detections.empty(),"patch features");
    f.cls.fill(0.f);
    require(tagger.detect(f).size()==detections.size(),"unexpected CLS dependence");
    // Translate the features without consulting a building or filename.
    // A genuine local detection moves together with its patch neighborhood.
    auto shifted=f;
    shifted.local.assign(256,{});
    for(int y=0;y<16;++y)for(int x=0;x<15;++x)shifted.local[y*16+x+1]=f.local[y*16+x];
    auto moved=tagger.detect(shifted);
    bool followed=false;
    for(auto& a:detections)for(auto& b:moved)if(a.label=="门额石匾" && a.label==b.label && b.x==a.x+1 && b.y==a.y)
        followed=true;
    require(followed,"localization should follow patch translation");
    f.local.assign(256,{});
    require(tagger.detect(f).empty(),"empty patches produced labels");
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
