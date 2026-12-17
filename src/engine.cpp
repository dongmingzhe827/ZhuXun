#include "engine.hpp"
#include "sql.hpp"
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <codecvt>
#include <locale>
#include <openssl/evp.h>
#endif
#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <numeric>
#include <sstream>
#include <memory>

namespace heritage {
using namespace std;
namespace fs=std::filesystem;
#ifdef _WIN32
wstring wide(string_view s) {
    if(s.empty()) return {};
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0);
    require(n>0,"需要 UTF-8 字符集");
    wstring out(n,0);
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),out.data(),n);
    return out;
}
string utf8(wstring_view s) {
    if(s.empty()) return {};
    int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0,nullptr,nullptr);
    require(n>0,"无效的 Unicode 字符");
    string out(n,0);
    WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,s.data(),int(s.size()),out.data(),n,nullptr,nullptr);
    return out;
}
#else
// Linux wchar_t stores Unicode scalars. Do not depend on the process locale
// (the target may boot with LANG=C). Reject partial sequences and surrogates.
using Utf8Converter=wstring_convert<codecvt_utf8<wchar_t>>;
static bool scalar(wchar_t ch){
    auto cp=static_cast<uint32_t>(ch);
    return cp<=0x10ffff && (cp<0xd800 || cp>0xdfff);
}
wstring wide(string_view s) {
    if(s.empty())return {};
    Utf8Converter converter;
    try {
        auto text=converter.from_bytes(s.data(),s.data()+s.size());
        require(converter.converted()==s.size() && all_of(text.begin(),text.end(),scalar),"需要 UTF-8 字符集");
        return text;
    }catch(const range_error&){throw runtime_error("需要 UTF-8 字符集");}
}
string utf8(wstring_view s) {
    if(s.empty())return {};
    require(all_of(s.begin(),s.end(),scalar),"无效的 Unicode 字符");
    return Utf8Converter{}.to_bytes(s.data(),s.data()+s.size());
}
#endif
namespace {
// On Linux filesystem paths already contain UTF-8 bytes. Constructing a
// path from wchar_t there invokes locale-dependent conversions in libstdc++.
string pathBytes(const Path& path) {
#ifdef _WIN32
    return utf8(path.native());
#else
    return path.native();
#endif
}
Path coverPath(const string& name) {
    require(name.find('\0')==string::npos,"无效的封面路径");
#ifdef _WIN32
    return Path(wide(name));
#else
    (void)wide(name);
    return Path(name);
#endif
}
using Database=unique_ptr<sqlite3,decltype(&sqlite3_close)>;
Database connect(const Path& file) {
    sqlite3* raw=nullptr;
    int rc=sqlite3_open(pathBytes(file).c_str(),&raw);
    Database db(raw,sqlite3_close);
    require(rc==SQLITE_OK,"无法打开索引缓存，请先将程序解压到本地可写目录");
    sqlite3_busy_timeout(raw,2000);
    return db;
}
string readAll(const Path& path,size_t limit) {
    ifstream f(path,ios::binary|ios::ate);
    require(bool(f) && uint64_t(f.tellg())<=limit,"文件缺失或过大 "+pathBytes(path.filename()));
    string s(size_t(f.tellg()),0);
    f.seekg(0); require(bool(f.read(s.data(),s.size())),"文件读取失败");
    return s;
}
string digest(const Path& path) {
    auto data=readAll(path,96ull<<20);
    array<unsigned char,32> hash;
#ifdef _WIN32
    require(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,(PUCHAR)data.data(),ULONG(data.size()),hash.data(),32)==0,"SHA-256 计算失败");
#else
    unsigned size=0;
    require(EVP_Digest(data.data(),data.size(),hash.data(),&size,EVP_sha256(),nullptr)==1
            && size==hash.size(),"SHA-256 计算失败");
#endif
    static const char hex[]="0123456789abcdef";
    string result;
    for(auto n:hash){result+=hex[n/16];result+=hex[n%16];}
    return result;
}
vector<Record> parse(sqlite3* db,const Path& root) {
    const char* query=R"SQL(
        SELECT value->>'$.id', coalesce(value->>'$.name',value->>'$.buildingname',value->>'$.building'),
            coalesce(value->>'$.type',value->>'$.buildingtype'),value->>'$.cover',
            coalesce(value->>'$.location',value->>'$.fulladdress'),value->>'$.history',
            coalesce(value->>'$.description',value->>'$.intro'),value->>'$.source',value->>'$.url',
            value->>'$.build_time'
        FROM json_each(?1) WHERE json_type(?1)='array'
    )SQL";
    auto json=readAll(root/"data/catalog.json",16ull<<20);
    if(json.starts_with("\xEF\xBB\xBF")) json.erase(0,3);
    Statement s(db,query); s.bind(1,json);
    vector<Record> result;
    unordered_set<int> seen;
    while(s.row()){
        Record r{s.integer(0),s.str(1),s.str(2),s.str(3),s.str(4),s.str(5),s.str(6),s.str(7),s.str(8)};
        require(s.type(0)==SQLITE_INTEGER && r.id>0 && s.real(0)==r.id && seen.insert(r.id).second,"档案编号必须为正整数且不能重复");
        require(!r.name.empty(),"档案缺少名称");
        if(!s.str(9).empty()) r.history="建造时间为"+s.str(9)+"。"+r.history;
        if(r.source.empty()) r.source="本地导入档案 #"+to_string(r.id);
        if(!r.url.starts_with("https://") && !r.url.starts_with("http://"))r.url.clear();
        if(!r.cover.empty()){
            auto path=coverPath(r.cover);
            require(!path.has_root_path() && r.cover.find(':')==string::npos,"请将图片放入 data/photos 并使用相对路径");
            for(auto& part:path)require(part!="..","封面路径不可越过 data 目录");
            auto relative=fs::canonical(root/"data"/path).lexically_relative(fs::canonical(root/"data"));
            require(!relative.empty() && *relative.begin()!="..","封面不在数据目录");
        }
        result.push_back(std::move(r));
    }
    require(!result.empty(),"catalog.json 必须包含至少一条档案记录");
    return result;
}

// Chinese single characters preserve short names; adjacent pairs retain local
// word order. Latin/digit runs are whole tokens. No pairs cross field boundaries.
vector<wstring> tokenize(string_view raw) {
    vector<wstring> out;
    wchar_t prev=0;
    wstring ascii;
    auto flush=[&]{ if(!ascii.empty()){out.push_back(ascii);ascii.clear();} };
    for(wchar_t c:wide(raw)){
        if((c>=L'0'&&c<=L'9')||(c>=L'a'&&c<=L'z')||(c>=L'A'&&c<=L'Z')){
            ascii+=wchar_t(c>=L'A'&&c<=L'Z'?c+32:c);prev=0;continue;
        }
        flush();
        if(c<0x3400 || c>0x9fff){prev=0;continue;}
        if(prev)out.push_back(wstring{prev,c});
        if(wstring_view(L"的是有个我在和哪了着请问吗里").find(c)==wstring_view::npos)out.emplace_back(1,c);
        prev=c;
    }
    flush();
    return out;
}
struct TextIndex{
    struct Posting{size_t doc;double tf;};
    unordered_map<wstring,vector<Posting>> posting;
    vector<double> lengths;
    double avg=1;
    explicit TextIndex(const vector<Record>& records){
        for(auto& r:records){
            unordered_map<wstring,double> freq;
            size_t length=0;
            auto field=[&](const string& value,double boost){
                auto terms=tokenize(value);length+=terms.size();
                for(auto& t:terms)freq[t]+=boost;
            };
            field(r.name,6);field(r.type,3);field(r.location,2);field(r.description,1.5);field(r.history,1);
            for(auto& [term,count]:freq)posting[term].push_back({lengths.size(),count});
            lengths.push_back(double(length));
        }
        avg=max(1.,accumulate(lengths.begin(),lengths.end(),0.)/lengths.size());
    }
    void score(const string& q,const vector<Record>& all,vector<Hit>& hits)const{
        auto tokens=tokenize(q);
        unordered_set<wstring> unique(tokens.begin(),tokens.end());
        for(auto& term:unique){
            auto it=posting.find(term);if(it==posting.end())continue;
            auto& list=it->second;
            double idf=log1p((all.size()-list.size()+.5)/(list.size()+.5));
            double weight=term.size()>=2?2.5:1;
            for(auto [i,tf]:list){
                constexpr double k=1.2,b=.55;
                hits[i].bm25+=weight*idf*tf*(k+1)/(tf+k*(1-b+b*lengths[i]/avg));
            }
        }
        for(size_t i=0;i<all.size();++i)
            if(q.find(all[i].name)!=string::npos)hits[i].bm25+=15;
    }
};
} // namespace

struct Engine::Impl{
    Database db;
    vector<Record> docs;
    TextIndex index;
    vector<optional<Feature>> gallery;
    unordered_map<int,size_t> pos;
    Encoder model;
    size_t cached=0;
    Impl(const Path& root,int threads):db(connect(root/"features.sqlite3")),
        docs(parse(db.get(),root)),index(docs),gallery(docs.size()),model(root/"models/vits14.f32",threads){
        auto version="v1-"+digest(root/"models/vits14.f32")+"-";
        exec(db.get(),"CREATE TABLE IF NOT EXISTS features(key TEXT PRIMARY KEY,vector BLOB NOT NULL)");
        Statement fetch(db.get(),"SELECT vector FROM features WHERE key=?");
        Statement save(db.get(),"INSERT OR REPLACE INTO features VALUES(?,?)");
        for(size_t i=0;i<docs.size();++i){
            auto& r=docs[i];pos.emplace(r.id,i);
            if(r.cover.empty())continue;
            auto path=root/"data"/coverPath(r.cover);
            auto key=version+digest(path);
            fetch.bind(1,key);
            string bytes;
            if(fetch.row())bytes=fetch.bytes(0);
            fetch.reset();
            Feature vec;
            if(bytes.size()==sizeof(vec)){
                memcpy(vec.data(),bytes.data(),sizeof(vec));
                if(abs(similarity(vec,vec)-1.f)<1e-4f){ gallery[i]=vec;++cached;continue; }
            }
            vec=model.image(path);gallery[i]=vec;
            save.bind(1,key);save.blob(2,vec.data(),int(sizeof(vec)));save.run();
        }
    }
};
Engine::Engine(Path root,int threads):p(make_unique<Impl>(root,threads)){}
Engine::~Engine()=default;
const vector<Record>& Engine::records()const{return p->docs;}
const Record& Engine::get(int id)const{
    auto it=p->pos.find(id);require(it!=p->pos.end(),"档案编号不存在");return p->docs[it->second];
}
size_t Engine::indexed()const{return count_if(p->gallery.begin(),p->gallery.end(),[](auto& f){return f.has_value();});}
ImageFeatures Engine::analyze(const Path& file){return p->model.analyze(file);}
Feature Engine::embed(const Path& file){return p->model.image(file);}
vector<Hit> Engine::search(const string& q,const Path& path,size_t k){
    if(path.empty())return rank(q,nullptr,k);
    auto f=embed(path);return rank(q,&f,k);
}
vector<Hit> Engine::rank(const string& q,const Feature* query,size_t k,bool protectDuplicate)const{
    require(q.size()<=4096,"检索文本过长");
    const auto n=p->docs.size();
    vector<Hit> hits(n);vector<size_t> byImage,byText;
    for(size_t i=0;i<n;++i){
        hits[i].id=p->docs[i].id;
        if(query && p->gallery[i]){
            hits[i].cosine=similarity(*query,*p->gallery[i]);byImage.push_back(i);
        }
    }
    if(!q.empty()){
        p->index.score(q,p->docs,hits);
        for(size_t i=0;i<n;++i)if(hits[i].bm25>0)byText.push_back(i);
    }
    auto order=[&](vector<size_t>& indices,auto metric,auto rank){
        sort(indices.begin(),indices.end(),[&](size_t a,size_t b){
            auto x=hits[a].*metric,y=hits[b].*metric;
            return x==y?hits[a].id<hits[b].id:x>y;
        });
        for(size_t i=0;i<indices.size();++i)hits[indices[i]].*rank=int(i+1);
    };
    order(byImage,&Hit::cosine,&Hit::visual_rank);
    order(byText,&Hit::bm25,&Hit::text_rank);
    // In archive reconciliation, a likely duplicate should not be hidden by a
    // generic hint. Keep both lane ranks and the unmodified RRF score visible.
    if(protectDuplicate && !byText.empty() && !byImage.empty()){
        auto& best=hits[byImage.front()];
        best.priority=best.cosine>=.90 && (byImage.size()==1 || best.cosine-hits[byImage[1]].cosine>=.10);
    }
    if(query || !q.empty()){
        erase_if(hits,[](const Hit& h){return !h.visual_rank&&!h.text_rank;});
        for(auto& h:hits){
            if(!query) h.score=h.bm25;
            else if(byText.empty()) h.score=h.cosine;
            else {
                // Absence of an ambiguous text clue is not a hard exclusion.
                // The small collection uses a short RRF horizon and visual prior.
                h.score=(h.visual_rank ? 2.0/(3+h.visual_rank):0)
                       +(h.text_rank ? 1.0/(3+h.text_rank):0);
            }
        }
        sort(hits.begin(),hits.end(),[](const Hit& a,const Hit& b){
            if(a.priority!=b.priority)return a.priority;
            return a.score==b.score?a.id<b.id:a.score>b.score;
        });
    }
    if(hits.size()>k)hits.resize(k);
    return hits;
}
} // namespace heritage
