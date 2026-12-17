#include "engine.hpp"
#include "visual_tags.hpp"
#include <windows.h>
#include <array>
#include <algorithm>
#include <fstream>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <cmath>
using namespace heritage;
using namespace std;
int wmain(int argc,wchar_t** argv)try{
    SetConsoleOutputCP(CP_UTF8);
    auto root=filesystem::canonical(argv[0]).parent_path();
    if(root.filename()==L"build")root=root.parent_path();
    filesystem::current_path(root);
    Path dir=argc>1?Path(argv[1]):Path("vision-results");
    if(!filesystem::create_directories(dir))throw runtime_error("Please specify a fresh relative directory");
    ofstream log(dir/"photo.tsv");
    log<<"round\tfile\tfirst_threads\tone_ms\tfour_ms\ttop3_agree\tfirst_id\n";
    vector<Path> files;
    for(string folder:{"data/photos"})
        for(auto& e:filesystem::directory_iterator(folder)){
            auto ext=e.path().extension();
            if(ext==".png"||ext==".jpg")files.push_back(e.path());
        }
    sort(files.begin(),files.end());
    Engine one(".",1),four(".",4);Tagger tagger;
    Engine* modes[]={&one,&four};
    auto run=[&](Engine& e,Path path){
        auto vec=e.analyze(path);
        auto tags=tagger.detect(vec);
        auto hits=e.rank("",&vec.cls,3);
        if(hits.size()<3)throw runtime_error("expected three hits");
        return array<int,3>{hits[0].id,hits[1].id,hits[2].id};
    };
    for(auto mode:modes)for(int i=0;i<2;++i)run(*mode,files.at(i));
    vector<double> latency[2];int same=0;
    for(int pass=0;pass<3;++pass){
        int i=0;
        for(auto& file:files){
            array<int,3> ids[2];int first=(i++ + pass)%2;
            for(int j=0;j<2;++j){
                int m=(first+j)%2;
                auto begin=chrono::steady_clock::now();
                ids[m]=run(*modes[m],file);
                latency[m].push_back(chrono::duration<double,milli>(chrono::steady_clock::now()-begin).count());
            }
            same+=ids[0]==ids[1];
            log<<pass+1<<'\t'<<file.generic_string()<<'\t'<<(first?4:1)<<'\t'<<latency[0].back()<<'\t'<<latency[1].back()<<'\t'<<(ids[0]==ids[1])<<'\t'<<ids[0][0]<<'\n';
        }
    }
    auto pct=[](auto a,double p){sort(a.begin(),a.end());return a.at(size_t(ceil(a.size()*p))-1);};
    ofstream out(dir/"vision.json");
    out<<"{\"inputs\":"<<files.size()<<",\"repeats\":3,\"n\":"<<latency[0].size()<<",\"top3_identical\":"<<same
       <<",\"one_p95\":"<<pct(latency[0],.95)<<",\"four_p95\":"<<pct(latency[1],.95)
       <<",\"one_p50\":"<<pct(latency[0],.5)<<",\"four_p50\":"<<pct(latency[1],.5)<<"}\n";
    if(!log||!out)return 2;
    return 0;
}catch(exception& e){cerr<<e.what()<<endl;return 1;}
