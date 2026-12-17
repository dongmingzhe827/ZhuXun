#include "engine.hpp"
#include "sql.hpp"
#include "geo.hpp"
#include "llm.hpp"
#include "server.hpp"
#include "visual_tags.hpp"
#include <nlohmann/json.hpp>
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>
#endif
#include <fstream>
#include <algorithm>
#include <set>
#include <memory>
#include <charconv>
namespace heritage {
namespace {
using namespace std;
using J=nlohmann::json;
using Params=map<string,string>;
string param(const Params& p,const string& k,const string& def=""){auto it=p.find(k);return it==p.end()?def:it->second;}
double number(const Params& p,const string& k,const string& def=""){
    auto raw=param(p,k,def);double d=0;
    auto res=from_chars(raw.data(),raw.data()+raw.size(),d);
    require(res.ec==errc{}&&res.ptr==raw.data()+raw.size()&&isfinite(d),"请输入有效的数值");
    return d;
}
bool anyOf(const string& q,initializer_list<const char*> words){
    for(auto w:words)if(q.find(w)!=string::npos)return true;
    return false;
}
struct TempPhoto {
    Path path;
    TempPhoto(const TempPhoto&)=delete;
    TempPhoto& operator=(const TempPhoto&)=delete;
    TempPhoto(const string& data){
#ifdef _WIN32
        wchar_t folder[MAX_PATH+1]{},file[MAX_PATH+1]{};
        DWORD count=GetTempPathW(MAX_PATH,folder);
        require(count && count<MAX_PATH && GetTempFileNameW(folder,L"ZXG",0,file),"无法创建临时文件");
        path=file;
        ofstream out(path,ios::binary);
        out.write(data.data(),data.size());out.close();
        if(!out){DeleteFileW(file);throw runtime_error("照片写入失败");}
#else
        // mkostemp creates a private 0600 file. Write using the original
        // descriptor instead of reopening the path for truncation.
        string file=(filesystem::temp_directory_path()/"zhuxun-XXXXXX").native();
        int fd=mkostemp(file.data(),O_CLOEXEC);
        require(fd>=0,"无法创建临时文件");
        try{
            size_t offset=0;
            while(offset<data.size()){
                auto n=::write(fd,data.data()+offset,data.size()-offset);
                if(n<0 && errno==EINTR)continue;
                require(n>0,"照片写入失败");
                offset+=static_cast<size_t>(n);
            }
            const int rc=::close(fd);
            fd=-1;
            require(rc==0,"照片写入失败");
            path=file;
        }catch(...){
            if(fd>=0)::close(fd);
            ::unlink(file.c_str());
            throw;
        }
#endif
    }
    ~TempPhoto(){
        if(path.empty())return;
#ifdef _WIN32
        DeleteFileW(path.c_str());
#else
        ::unlink(path.c_str());
#endif
    }
};
// Scope passage retrieval to the selected building so another gate's date
// cannot be mistaken for this one. Rank each facet using Chinese FTS5 BM25.
set<string> words(const string& input){
    auto s=wide(input);set<string> result;
    for(size_t i=0;i<s.size();++i){
        if(s[i]<0x3400 || s[i]>0x9fff)continue;
        result.insert(utf8(s.substr(i,1)));
        if(i+1<s.size() && s[i+1]>=0x3400 && s[i+1]<=0x9fff)result.insert(utf8(s.substr(i,2)));
    }
    return result;
}
string terms(string input,string sep){
    string result;for(auto& term:words(input)){if(!result.empty())result+=sep;result+=term;}return result;
}
struct Knowledge {
    unique_ptr<sqlite3,decltype(&sqlite3_close)> db{nullptr,sqlite3_close};
    map<int,J> info;
    vector<Place> places;
    Knowledge(const Engine& engine){
        sqlite3* raw=nullptr;int rc=sqlite3_open(":memory:",&raw);
        db.reset(raw);check(raw,rc);
        exec(raw,"CREATE VIRTUAL TABLE passages USING fts5(terms, entity UNINDEXED, topic UNINDEXED, ordinal UNINDEXED)");
        ifstream in("data/knowledge.json",ios::binary);require(bool(in),"缺少文献索引");
        J rows=J::parse(in);
        for(auto& r:rows)info.emplace(r.at("id").get<int>(),r);
        Statement insert(raw,"INSERT INTO passages VALUES(?,?,?,?)");
        for(auto& r:engine.records()){
            auto& m=info[r.id];
            if(m.is_null())m={{"id",r.id},{"name",r.name},{"city",""},{"lat",nullptr},{"lon",nullptr},{"precision",""},{"geoSource",""},{"facts",J::array()}};
            require(m.at("name")==r.name,"档案与文献编号不一致");
            Place p{r.id,r.name,r.type,m.at("city").get<string>(),{}};
            if(m.at("lat").is_number() && m.at("lon").is_number()){
                Coord pos{m["lat"].get<double>(),m["lon"].get<double>()};
                require(valid(pos),"文献库坐标错误");p.coord=pos;
            }
            places.push_back(p);
            if(!r.cover.empty())m["facts"].push_back({{"topic","外观"},{"text",r.description},{"source","Wikimedia Commons · "+r.name+"（见 data/photos/ATTRIBUTION.md）"},{"url",""}});
            int j=0;
            for(auto& f:m.at("facts")){
                auto topic=f.at("topic").get<string>();
                insert.bind(1,terms(topic+f.at("text").get<string>()," "));insert.bind(2,r.id);insert.bind(3,topic);insert.bind(4,j++);insert.run();
            }
        }
    }
    J retrieve(int id,const string& question,const vector<string>& topics){
        J out=J::array();
        for(auto& topic:topics){
            Statement query(db.get(),"SELECT ordinal FROM passages WHERE passages MATCH ? AND entity=? AND topic=? ORDER BY bm25(passages),rowid LIMIT 2");
            query.bind(1,terms(topic+" "+question," OR "));query.bind(2,id);query.bind(3,topic);
            while(query.row())out.push_back(info.at(id).at("facts").at(query.integer(0)));
        }
        return out;
    }
};
bool unsupported(const string& q){
    return anyOf(q,{"门票","营业","停车","开放","预约","票价","电话","多少钱","几元","几点","天气",
                    "门牌号","高度","多高","创建者","设计师","住宿","餐厅","排名","客流","价格","面积",
                    "酒店","公交","地铁"});
}
vector<string> intents(const string& q){
    vector<string> topics;
    if(anyOf(q,{"别名","异名","又称","关系","同一","又叫","是不是一个"}))topics.push_back("别名");
    if(anyOf(q,{"建于","建造","重建","哪一年","哪年","年代","始建","何时","朝代","年间","建成","什么时候","多久","哪朝","哪代","多少年"}))topics.push_back("年代");
    if(anyOf(q,{"风格","结构","样式","形制","屋顶","建筑特点","材料","工艺","檐","建筑特色","怎么建","构造","建筑特征"}))topics.push_back("风格");
    if(anyOf(q,{"文化","背景","意义","作用","用途","功能","寓意","典故","故事","为何","为什么","象征","研学","习俗","由来","传说","价值","人文"}))topics.push_back("文化");
    if(anyOf(q,{"位置","地址","在哪","哪里","位于","地处","何处","怎么去","坐落"}))topics.push_back("位置");
    if(topics.empty()&&anyOf(q,{"外观","看起来","长什么样","画面","什么特点","特征","照片","看到"}))topics={"外观","风格"};
    if(topics.empty()&&anyOf(q,{"历史","介绍","了解","讲讲","简介","解说","讲解","沿革","资料","概况","看点"}))topics={"年代","风格","文化"};
    if(topics.size()>3)topics.resize(3);
    return topics;
}
#if !defined(ZHUXUN_EVIDENCE_ONLY) || !ZHUXUN_EVIDENCE_ONLY
// Reject new numeric claims and weak lexical overlap. A heuristic only.
bool grounded(const string& text,const string& notes){
    if(text.empty()||text.size()>600||anyOf(text,{"<|","http","无法回答","未提供","根据您","没有提到","抱歉"}))return false;
    auto digits=[](const string& s){
        set<string> n; string buf;
        for(char c:s+" "){
            if(c>='0'&&c<='9')buf+=c;
            else if(!buf.empty()){n.insert(buf);buf.clear();}
        }
        return n;
    };
    auto validNums=digits(notes);for(auto& n:digits(text))if(!validNums.contains(n))return false;
    int total=0,match=0;
    try{for(auto& w:words(text))if(w.size()==6){++total;match+=int(notes.find(w)!=string::npos);}}
    catch(...){return false;}
    return total>=4&&match*100>=total*78;
}
#endif

struct App{
    Engine engine;
    Knowledge kb{engine};
    Tagger tags;
    J item(int id,double km=-1,double cosine=0,string reason={})const{
        auto& r=engine.get(id);auto& m=kb.info.at(id);
        return {{"id",id},{"name",r.name},{"type",r.type},{"city",m.at("city")},
            {"cover",r.cover.empty()?"":"/data/"+r.cover},{"description",r.description},{"location",r.location},
            {"precision",m.at("precision")},{"geoSource",m.at("geoSource")},{"lat",m.at("lat")},{"lon",m.at("lon")},
            {"km",km>=0?J(km):J(nullptr)},{"cosine",cosine},{"reason",reason}};
    }
    J search(const Params& args,const string& body,const string& q,double radius){
        optional<Coord> center;
        string origin="指定位置",notice;
        if(args.contains("lat")||args.contains("lon")){
            center=Coord{number(args,"lat"),number(args,"lon")};require(valid(*center),"经纬度超出范围");
        }
        optional<ImageFeatures> vec;
        J tagList=J::array();
        if(!body.empty()){
            TempPhoto tmp(body);
            if(!center&&param(args,"gps","1")!="0"){
                center=gps(tmp.path);
                if(center)origin="照片 GPS";
            }
            vec=engine.analyze(tmp.path);
            for(auto& tag:tags.detect(*vec))
                tagList.push_back({{"label",tag.label},{"score",tag.score},{"x",tag.x},{"y",tag.y}});
        }
        map<int,double> range;
        if(center)for(auto& n:nearby(kb.places,*center,radius))range.emplace(n.id,n.km);
        auto found=engine.rank(q,vec?&vec->cls:nullptr,engine.records().size());
        erase_if(found,[&](auto& hit){return (center&&!range.contains(hit.id)) || (vec&&!hit.visual_rank);});
        if(center && !vec && q.empty())stable_sort(found.begin(),found.end(),[&](auto& a,auto& b){return range.at(a.id)<range.at(b.id);});
        // Use a soft proximity prior only within the chosen radius. On a
        // streetscape a nearby similar gate is a plausible disambiguator.
        if(center && vec && q.empty()){
            for(auto& h:found)h.score=.8*h.cosine+.2*exp(-range.at(h.id)/.25);
            stable_sort(found.begin(),found.end(),[](auto& a,auto& b){return a.score>b.score;});
        }
        if(found.empty())notice=center?"附近没有符合条件的档案，可扩大范围或移除位置。":"没有找到相关建筑。";
        else if(vec){
            if(found.front().cosine<.35)notice="照片与图库的相似度偏低，无法确认建筑身份。以下仅为候选。";
            else if(found.front().id==6)notice="该夜景的拍摄地尚未核实。所列位置按文献中的建筑名称确定。";
            else notice=center?"已结合拍摄位置和图像相似度筛选。距离为直线距离。":"请结合所在位置及建筑细节判断候选。";
        }
        J hits=J::array();
        for(auto& h:found)hits.push_back(item(h.id,center?range.at(h.id):-1,h.cosine));
        J src=nullptr;
        if(center)src={{"lat",center->lat},{"lon",center->lon},{"source",origin}};
        return {{"items",hits},{"origin",src},{"tags",tagList},{"notice",notice}};
    }
    J handle(const string& action,const Params& args,const string& body){
        string q=param(args,"q");
        require(q.find("<|")==string::npos,"请简短描述问题");
        const auto text=wide(q);
        if(action=="ask"){
            // Match the browser's maxlength in UTF-16 code units on both OSes.
            size_t units=text.size();
            if constexpr(sizeof(wchar_t)>2)
                for(auto c:text)if(static_cast<uint32_t>(c)>0xffff)++units;
            require(units<=180,"问题最多可输入 180 个字符");
        }else require(q.size()<=512,"请简短描述问题");
        double radius=number(args,"radius","2");require(radius>=0 && radius<=20000,"搜索半径无效");
        if(action=="search")return search(args,body,q,radius);
        require(action=="detail"||action=="ask","未知接口");
        double key=number(args,"id");require(key>0 && key<2147483647 && floor(key)==key,"请选择建筑");
        int id=int(key);auto& r=engine.get(id);auto& meta=kb.info.at(id);
        J related=J::array();string names;
        bool style=action=="ask"&&anyOf(q,{"同风格","类似风格","相同风格","风格相近","相似风格","风格相似"});
        auto construction=[&](int index){
            string result;
            for(auto& fact:kb.info.at(index).at("facts"))
                if(fact.at("topic")=="风格")result+=fact.at("text").get<string>();
            return result;
        };
        auto local=construction(id);
        for(auto& it:recommend(kb.places,id,radius,kb.places.size())){
            if(style){
                auto other=construction(it.id);string common;
                for(auto token:{"重檐歇山","砖木结构","抬梁式","拱券","砖石结构","斗拱","木构架"})
                    if(local.find(token)!=string::npos&&other.find(token)!=string::npos){common=token;break;}
                if(common.empty())continue;
                it.reason="文献中的共同特征 · "+common;
            }
            if(related.size()==5)break;
            related.push_back(item(it.id,it.km,0,it.reason));
            if(!names.empty())names+="、";
            names+=engine.get(it.id).name;
            if(it.km>=0)names+="（直线约"+to_string(int(round(it.km*1000)))+"米）";
        }
        if(action=="detail")return {{"item",item(id)},{"facts",meta.at("facts")},{"related",related}};
        require(!q.empty(),"请先输入问题");
        J sources=J::array();int tokens=0;
        auto respond=[&](const string& mode,const string& answer)->J{
            return {{"answer",answer},{"mode",mode},{"tokens",tokens},{"sources",sources},{"related",related}};
        };
        if(unsupported(q))return respond("refused","现有文献无法核实这个问题。可以换问建筑年代、形制或文化背景。");
        if(anyOf(q,{"附近","周边","周围","推荐","下一站","顺路"})){
            if(style && names.empty())return respond("recommend","附近资料中暂未找到建筑形制相同的明确证据，可改查附近建筑。");
            string lead=meta.at("lat").is_number()?"从"+r.name+"出发，可继续参观":"该建筑的具体位置未确认，仅推荐同类建筑";
            return respond("recommend",names.empty()?"当前范围内无可推荐的建筑，可扩大搜索半径。":lead+" "+names+"。");
        }
        for(auto& p:kb.places)
            if(p.id!=id&&q.find(p.name)!=string::npos && !((id==5||id==6)&&(p.id==5||p.id==6)))return respond("refused","请先选择所问建筑，以免引用其他景点的历史。");
        auto intent=intents(q);
        sources=kb.retrieve(id,q,intent);
        if(sources.empty())return respond("refused","现有文献无法核实这个问题。可以换问建筑年代、形制或文化背景。");
        string notes;
        for(auto& f:sources){if(!notes.empty())notes+="\n";notes+=f.at("text").get<string>();}
        // Ambiguous dates and disputed image identities need exact wording.
        bool year=find(intent.begin(),intent.end(),"年代")!=intent.end();
        bool sensitive=year && (id==2 || id==3 || id==7 || id==11 || (id==1&&anyOf(q,{"初","哪年","哪一年","始建"})));
        if(sensitive)return respond("evidence",string(id==2?"现有资料不能确定竣工年份。":"现有资料未能确定该建筑的初建年份。")+notes);
        if(id==6)return respond("evidence","以下按文献名称解读，夜景照片的拍摄地点待核。"+notes);
#if !defined(ZHUXUN_EVIDENCE_ONLY) || !ZHUXUN_EVIDENCE_ONLY
        try{
            auto g=heritage::generate(r.name,q,notes);tokens=g.tokens;
            bool complete=true;
            for(auto key:{"弘治","砖木结构","两层","重檐歇山","南诏","1998","魁星","抬梁式","镂空","修葺","重建","旧址"})
                if(notes.find(key)!=string::npos && g.text.find(key)==string::npos)complete=false;
            if(complete&&tokens<128&&grounded(g.text,r.name+notes))return respond("rag",g.text);
        }catch(const exception&){ /* display explicitly attributed passages below */ }
#endif
        return respond("evidence",notes);
    }
};
unique_ptr<App> app;
}
void initGuide(){app=make_unique<App>();}
string guideApi(const string& action,const Params& params,const string& body){return app->handle(action,params,body).dump();}
} // namespace heritage
