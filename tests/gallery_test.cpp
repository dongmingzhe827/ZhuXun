#include "engine.hpp"
#include "visual_tags.hpp"
#include "geo.hpp"
#ifdef _WIN32
#include <windows.h>
#endif
#include <iostream>
#include <iomanip>
#include <stdexcept>

using namespace heritage;
int main() try {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    Engine archive;
    if(archive.indexed()!=4)throw std::runtime_error("Expected the four bundled gallery images.");
    Tagger tags;
    int top1=0,top3=0,located=0,marked=0;
    std::cout<<std::fixed<<std::setprecision(6);
    for(int expected:{1,2,3,5}){
        Path file=Path("data/photos")/(std::to_string(expected)+".jpg");
        auto features=archive.analyze(file);
        auto hits=archive.rank("",&features.cls,8,false);
        auto matches=tags.detect(features);
        auto location=gps(file);
        std::cout<<"query="<<expected<<".jpg";
        int target=0;
        for(const auto& hit:hits){
            if(hit.id==expected)target=hit.visual_rank;
            std::cout<<"\t"<<archive.get(hit.id).name<<" "<<hit.cosine;
        }
        if(target!=1 || hits.size()!=4 || hits.front().cosine<.9999)throw std::runtime_error("gallery self-retrieval mismatch");
        top1+=target==1;
        top3+=target<=3;
        std::cout<<"\nrank="<<target<<"\nGPS=";
        if(location){++located;std::cout<<location->lat<<","<<location->lon;}else std::cout<<"none";
        std::cout<<"\ntags=";
        if(matches.empty())std::cout<<"none";else ++marked;
        for(const auto& t:matches)std::cout<<t.label<<" "<<t.score<<" @"<<t.x<<","<<t.y<<" ";
        std::cout<<"\n";
    }
    std::cout<<"top1="<<top1<<"/4  top3="<<top3<<"/4  with_tags="<<marked<<"/4  with_gps="<<located<<"/4\n";
    return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
