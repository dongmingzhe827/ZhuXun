#pragma once

#include "server.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace http {
inline constexpr std::size_t maxHeader=32768;
inline constexpr std::size_t maxBody=33554432;

struct Request {
    std::string method,path,body;
    std::map<std::string,std::string> params;
    std::size_t length=0;
    bool expectContinue=false;
};
struct HttpError { std::string status,message; };

namespace detail {
using std::string;
using std::string_view;
namespace fs=std::filesystem;
inline constexpr std::size_t maxAsset=48u*1024*1024;
inline constexpr char jsonType[]="application/json; charset=utf-8";

[[noreturn]] inline void badRequest(){throw HttpError{"400 Bad Request","请求格式有误"};}
[[noreturn]] inline void missing(){throw HttpError{"404 Not Found","未找到资源"};}
[[noreturn]] inline void denied(){throw HttpError{"403 Forbidden","只允许此本机站点的请求"};}
[[noreturn]] inline void tooLarge(){throw HttpError{"413 Payload Too Large","图片最大支持 32 MiB，请压缩后重试"};}

inline string lowercase(string_view s) {
    string out(s);
    for(auto& c:out)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
    return out;
}
inline int digit(char c){
    if(c>='0'&&c<='9')return c-'0';
    if(c>='A'&&c<='F')return c-'A'+10;
    if(c>='a'&&c<='f')return c-'a'+10;
    badRequest();
}
// Validate UTF-8 without depending on the host locale, disk or the model.
inline void validateUtf8(string_view s){
    for(std::size_t i=0;i<s.size();){
        const auto c=static_cast<unsigned char>(s[i++]);
        if(c<0x80)continue;
        if(c<0xc2 || c>0xf4)badRequest();
        const unsigned n=c<0xe0?1:c<0xf0?2:3;
        if(s.size()-i<n)badRequest();
        const auto first=static_cast<unsigned char>(s[i]);
        if((c==0xe0&&first<0xa0)||(c==0xed&&first>0x9f)||
           (c==0xf0&&first<0x90)||(c==0xf4&&first>0x8f))badRequest();
        for(unsigned j=0;j<n;++j)
            if((static_cast<unsigned char>(s[i++])&0xc0)!=0x80)badRequest();
    }
}
inline string decode(string_view in,bool form=false) {
    string out;
    out.reserve(in.size());
    for(std::size_t i=0;i<in.size();++i){
        char c=in[i];
        if(c=='%'){
            if(i+2>=in.size())badRequest();
            c=char(digit(in[i+1])*16+digit(in[i+2]));
            i+=2;
        }else if(form&&c=='+')c=' ';
        if(static_cast<unsigned char>(c)<32 || c==127)badRequest();
        out+=c;
    }
    validateUtf8(out);
    return out;
}
inline std::map<string,string> queryParams(string_view args) {
    std::map<string,string> out;
    while(!args.empty()){
        auto split=args.find('&');
        auto item=args.substr(0,split);
        auto pos=item.find('=');
        if(!item.empty()){
            auto key=decode(item.substr(0,pos),true);
            if(key.empty()||out.size()>=64||out.contains(key))badRequest();
            out.emplace(std::move(key),pos==string_view::npos?string{}:decode(item.substr(pos+1),true));
        }
        if(split==string_view::npos)break;
        args.remove_prefix(split+1);
    }
    return out;
}
inline string header(const string& status,const string& type,std::size_t length){
    return "HTTP/1.1 "+status+"\r\nContent-Type: "+type+
        "\r\nContent-Length: "+std::to_string(length)+
        "\r\nConnection: close\r\nCache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
        "Cross-Origin-Resource-Policy: same-origin\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: frame-ancestors 'none'; base-uri 'self'; object-src 'none'\r\n\r\n";
}
inline string jsonResponse(const string& status,const string& content,bool head){
    string result=header(status,jsonType,content.size());
    if(!head)result+=content;
    return result;
}
inline string failure(const HttpError& e,bool head){
    string json="{\"error\":\"";
    for(unsigned char c:e.message){
        if(c=='"'||c=='\\')json+='\\';
        json+=c<32?' ':char(c);
    }
    return jsonResponse(e.status,json+"\"}",head);
}
inline string asset(const Request& r){
    static const std::map<string,string> mime={
        {".html","text/html; charset=utf-8"},{".css","text/css; charset=utf-8"},
        {".js","text/javascript; charset=utf-8"},{".mjs","text/javascript; charset=utf-8"},
        {".json",jsonType},{".webmanifest","application/manifest+json"},
        {".ico","image/x-icon"},{".svg","image/svg+xml"},{".png","image/png"},
        {".jpg","image/jpeg"},{".jpeg","image/jpeg"},{".gif","image/gif"},
        {".webp","image/webp"},{".avif","image/avif"},{".bmp","image/bmp"},
        {".woff","font/woff"},{".woff2","font/woff2"},{".ttf","font/ttf"},{".otf","font/otf"},
        {".txt","text/plain; charset=utf-8"}
    };
    constexpr string_view prefix="/data/photos/";
    const bool photo=r.path.starts_with(prefix);
    auto file=r.path=="/"?string("index.html"):r.path.substr(photo?prefix.size():1);
    if(file.empty()||file.find_first_of("\\:")!=string::npos||file.front()=='/')missing();
    fs::path relative(file);
    if(relative.has_root_path())missing();
    for(const auto& part:relative){
        const auto& s=part.native();
        if(s.empty()||s.front()=='.'||s.back()==' '||s.back()=='.')missing();
    }
    string ext=lowercase(relative.extension().string());
    auto it=mime.find(ext);
    if(it==mime.end()||(photo&&(!it->second.starts_with("image/")||ext==".svg")))missing();
    std::error_code error;
    const auto root=fs::canonical(photo?"data/photos":"web",error);
    if(error)missing();
    const auto path=fs::canonical(root/relative,error);
    if(error||!fs::is_regular_file(path,error))missing();
    const auto inner=path.lexically_relative(root);
    if(inner.empty()||*inner.begin()=="..")missing();
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    if(!f)missing();
    const auto size=static_cast<std::uint64_t>(f.tellg());
    if(size>maxAsset)missing();
    string result=header("200 OK",it->second,size);
    if(r.method=="HEAD")return result;
    const auto offset=result.size();
    result.resize(offset+size);
    f.seekg(0);
    if(!f.read(result.data()+offset,static_cast<std::streamsize>(size)))missing();
    return result;
}
} // namespace detail

// Called by the event loop on a complete header only. Request owns all data
// when the connection's input buffer is consumed or reused.
inline Request parseHead(std::string_view head,const std::string& host){
    using namespace detail;
    if(head.size()>maxHeader||!head.ends_with("\r\n\r\n"))badRequest();
    head.remove_suffix(2);
    auto nextLine=[&]{
        const auto end=head.find("\r\n");
        if(end==string_view::npos)badRequest();
        const auto line=head.substr(0,end);
        for(unsigned char c:line)
            if((c<32&&c!='\t')||c==127)badRequest();
        head.remove_prefix(end+2);
        return line;
    };
    const auto line=nextLine();
    const auto first=line.find(' '),last=line.rfind(' ');
    if(first==string_view::npos||first>=last||
       (line.substr(last+1)!="HTTP/1.1"&&line.substr(last+1)!="HTTP/1.0"))badRequest();
    Request r;
    r.method=line.substr(0,first);
    if(r.method!="GET"&&r.method!="POST"&&r.method!="HEAD")
        throw HttpError{"405 Method Not Allowed","仅支持 GET、HEAD 和 POST"};
    const auto target=line.substr(first+1,last-first-1);
    if(!target.starts_with('/')||target.find_first_of("# \t")!=string_view::npos)badRequest();
    const auto q=target.find('?');
    r.path=decode(target.substr(0,q));
    if(q!=string_view::npos)r.params=queryParams(target.substr(q+1));
    std::map<string,string> fields;
    while(!head.empty()){
        const auto row=nextLine();
        const auto sep=row.find(':');
        if(!sep||sep==string_view::npos)badRequest();
        const auto key=lowercase(row.substr(0,sep));
        if(key.find_first_of(" \t")!=string::npos)badRequest();
        auto value=row.substr(sep+1);
        while(!value.empty()&&(value.front()==' '||value.front()=='\t'))value.remove_prefix(1);
        while(!value.empty()&&(value.back()==' '||value.back()=='\t'))value.remove_suffix(1);
        if(!fields.emplace(key,value).second && (key=="host"||key=="origin"||
            key=="content-length"||key=="sec-fetch-site"||key=="expect"))badRequest();
    }
    if(fields["host"]!=host||(fields.contains("origin")&&fields["origin"]!="http://"+host))denied();
    const auto site=lowercase(fields["sec-fetch-site"]);
    if(site=="cross-site"||site=="same-site")denied();
    if(fields.contains("transfer-encoding"))badRequest();
    if(fields.contains("content-length")){
        const auto& value=fields.at("content-length");
        const auto end=value.data()+value.size();
        auto [p,ec]=std::from_chars(value.data(),end,r.length);
        if(ec!=std::errc{}||p!=end)badRequest();
    }
    if(r.length>maxBody)tooLarge();
    if(r.length&&r.method!="POST")badRequest();
    r.expectContinue=r.length&&lowercase(fields["expect"])=="100-continue";
    return r;
}

inline std::string errorResponse(const HttpError& e){
    return detail::failure(e,false);
}

// Called on a worker. Only the host serializes access to the business API.
inline std::string handle(const Request& r){
    using namespace detail;
    const bool head=r.method=="HEAD";
    try{
        if(r.length>maxBody)tooLarge();
        if(r.body.size()!=r.length)badRequest();
        if(!r.path.starts_with("/api/")){
            if(r.method=="POST")throw HttpError{"405 Method Not Allowed","请向 API 提交请求"};
            return asset(r);
        }
        const auto action=r.path.substr(5);
        if(action.empty()||action.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=string::npos)missing();
        if(action=="health")return jsonResponse("200 OK","{\"ok\":true}",head);
        if(head)throw HttpError{"405 Method Not Allowed","API 需要 GET 或 POST"};
        return jsonResponse("200 OK",heritage::guideApi(action,r.params,r.body),false);
    }catch(const HttpError& e){
        return failure(e,head);
    }catch(const fs::filesystem_error&){
        return failure({"400 Bad Request","无法读取本地资源，请检查数据文件"},head);
    }catch(const std::exception& e){
        return failure({"400 Bad Request",e.what()},head);
    }catch(...){
        return failure({"500 Internal Server Error","服务暂时不可用"},head);
    }
}
} // namespace http
