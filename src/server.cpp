#include "server.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace std;
namespace fs=std::filesystem;
using Clock=chrono::steady_clock;
constexpr size_t maxHeader=32*1024;
constexpr size_t maxBody=32*1024*1024;
constexpr size_t maxAsset=48*1024*1024;
constexpr char jsonType[]="application/json; charset=utf-8";
atomic_bool stopping=false;
mutex inference;

BOOL WINAPI onSignal(DWORD code) {
    if(code==CTRL_C_EVENT || code==CTRL_BREAK_EVENT) {
        stopping.store(true);
        return TRUE;
    }
    return FALSE;
}

struct Socket {
    SOCKET value;
    explicit Socket(SOCKET s):value(s){}
    Socket(const Socket&)=delete;
    Socket& operator=(const Socket&)=delete;
    ~Socket(){ if(value!=INVALID_SOCKET)closesocket(value); }
};
struct Winsock {
    Winsock(){ WSADATA data{}; if(WSAStartup(MAKEWORD(2,2),&data))throw runtime_error("无法初始化 Winsock"); }
    ~Winsock(){ WSACleanup(); }
};
struct HttpError {
    string status,message;
};
[[noreturn]] void badRequest(){throw HttpError{"400 Bad Request","请求格式有误"};}
[[noreturn]] void missing(){throw HttpError{"404 Not Found","未找到资源"};}
[[noreturn]] void denied(){throw HttpError{"403 Forbidden","只允许此本机站点的请求"};}
[[noreturn]] void tooLarge(){throw HttpError{"413 Payload Too Large","图片最大支持 32 MiB，请压缩后重试"};}

string lowercase(string_view s) {
    string out(s);
    for(auto& c:out)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
    return out;
}
wstring fromUtf8(string_view s) {
    if(s.empty())return {};
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),nullptr,0);
    if(!n)badRequest();
    wstring out(n,0);
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s.data(),int(s.size()),out.data(),n);
    return out;
}
string errorJson(string_view message) {
    string s="{\"error\":\"";
    for(unsigned char c:message){
        if(c=='"'||c=='\\')s+='\\';
        s+=c<32?' ':char(c);
    }
    return s+"\"}";
}
int digit(char c) {
    if(c>='0'&&c<='9')return c-'0';
    if(c>='A'&&c<='F')return c-'A'+10;
    if(c>='a'&&c<='f')return c-'a'+10;
    badRequest();
}
string decode(string_view in,bool form=false) {
    string out;
    for(size_t i=0;i<in.size();++i){
        char c=in[i];
        if(c=='%'){
            if(i+2>=in.size())badRequest();
            c=char(digit(in[i+1])*16+digit(in[i+2]));
            i+=2;
        }else if(form&&c=='+')c=' ';
        if(static_cast<unsigned char>(c)<32||c==127)badRequest();
        out+=c;
    }
    (void)fromUtf8(out);
    return out;
}
map<string,string> queryParams(string_view args) {
    map<string,string> out;
    while(!args.empty()){
        auto split=args.find('&');
        auto item=args.substr(0,split);
        auto pos=item.find('=');
        if(!item.empty()){
            auto key=decode(item.substr(0,pos),true);
            if(key.empty() || out.size()>=64 || out.contains(key))badRequest();
            out.emplace(key,pos==string_view::npos?string{}:decode(item.substr(pos+1),true));
        }
        if(split==string_view::npos)break;
        args.remove_prefix(split+1);
    }
    return out;
}
bool sendAll(SOCKET socket,string_view data) {
    while(!data.empty()){
        int bytes=send(socket,data.data(),int(min<size_t>(data.size(),65536)),0);
        if(bytes<=0)return false;
        data.remove_prefix(size_t(bytes));
    }
    return true;
}
void respond(SOCKET socket,const string& status,const string& type,const string& content,bool head=false){
    string header="HTTP/1.1 "+status+"\r\nContent-Type: "+type+
        "\r\nContent-Length: "+to_string(content.size())+
        "\r\nConnection: close\r\nCache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
        "Cross-Origin-Resource-Policy: same-origin\r\nReferrer-Policy: no-referrer\r\n"
        "Content-Security-Policy: frame-ancestors 'none'; base-uri 'self'; object-src 'none'\r\n\r\n";
    if(sendAll(socket,header)&&!head)sendAll(socket,content);
}

struct Request {
    string method,path,body;
    map<string,string> params;
};
Request readRequest(SOCKET socket,const string& host){
    const auto deadline=Clock::now()+chrono::seconds(30);
    auto receive=[&](char* buf,int n){
        int count=recv(socket,buf,n,0);
        if(count<=0 || Clock::now()>deadline)throw HttpError{"408 Request Timeout","接收请求超时"};
        return size_t(count);
    };
    string buffer;
    size_t headerEnd;
    while((headerEnd=buffer.find("\r\n\r\n"))==string::npos){
        if(buffer.size()>=maxHeader)badRequest();
        char part[4096];
        buffer.append(part,receive(part,sizeof(part)));
    }
    if(headerEnd>maxHeader)badRequest();
    string_view headers(buffer.data(),headerEnd+2);
    auto nextLine=[&]{
        const auto end=headers.find("\r\n");
        if(end==string_view::npos)badRequest();
        auto line=headers.substr(0,end);
        headers.remove_prefix(end+2);
        return line;
    };
    auto line=nextLine();
    const auto first=line.find(' '), last=line.rfind(' ');
    if(first==string_view::npos || first>=last || (line.substr(last+1)!="HTTP/1.1"&&line.substr(last+1)!="HTTP/1.0"))badRequest();
    Request r;
    r.method=line.substr(0,first);
    if(r.method!="GET"&&r.method!="POST"&&r.method!="HEAD")throw HttpError{"405 Method Not Allowed","仅支持 GET、HEAD 和 POST"};
    auto target=line.substr(first+1,last-first-1);
    if(!target.starts_with('/')||target.find('#')!=string_view::npos)badRequest();
    auto q=target.find('?');
    r.path=decode(target.substr(0,q));
    if(q!=string_view::npos)r.params=queryParams(target.substr(q+1));
    map<string,string> fields;
    while(!headers.empty()){
        auto row=nextLine();
        auto sep=row.find(':');
        if(!sep || sep==string_view::npos)badRequest();
        auto key=lowercase(row.substr(0,sep));
        if(key.find_first_of(" \t")!=string::npos)badRequest();
        auto value=row.substr(sep+1);
        while(!value.empty()&&(value.front()==' '||value.front()=='\t'))value.remove_prefix(1);
        while(!value.empty()&&(value.back()==' '||value.back()=='\t'))value.remove_suffix(1);
        if(!fields.emplace(key,value).second && (key=="host"||key=="origin"||key=="content-length"))badRequest();
    }
    if(fields["host"]!=host || (fields.contains("origin")&&fields["origin"]!="http://"+host))denied();
    const auto& site=fields["sec-fetch-site"];
    if(site=="cross-site"||site=="same-site")denied();
    if(fields.contains("transfer-encoding"))badRequest();
    size_t length=0;
    if(fields.contains("content-length")){
        auto& value=fields["content-length"];
        auto end=value.data()+value.size();
        auto [p,ec]=from_chars(value.data(),end,length);
        if(ec!=errc{}||p!=end)badRequest();
    }
    if(length>maxBody)tooLarge();
    if(length&&r.method!="POST")badRequest();
    if(length && lowercase(fields["expect"])=="100-continue")sendAll(socket,"HTTP/1.1 100 Continue\r\n\r\n");
    r.body=buffer.substr(headerEnd+4);
    if(r.body.size()>length)badRequest();
    auto offset=r.body.size();
    r.body.resize(length);
    while(offset<length)offset+=receive(r.body.data()+offset,int(min<size_t>(length-offset,65536)));
    return r;
}

void asset(SOCKET socket,const Request& r) {
    static const map<string,string> mime={
        {".html","text/html; charset=utf-8"},{".css","text/css; charset=utf-8"},
        {".js","text/javascript; charset=utf-8"},{".mjs","text/javascript; charset=utf-8"},
        {".json",jsonType},{".webmanifest","application/manifest+json"},
        {".ico","image/x-icon"},{".svg","image/svg+xml"},{".png","image/png"},
        {".jpg","image/jpeg"},{".jpeg","image/jpeg"},{".gif","image/gif"},
        {".webp","image/webp"},{".avif","image/avif"},{".bmp","image/bmp"},
        {".woff","font/woff"},{".woff2","font/woff2"},{".ttf","font/ttf"},{".otf","font/otf"},
        {".txt","text/plain; charset=utf-8"}
    };
    const bool photo=r.path.starts_with("/data/photos/");
    auto file=r.path=="/"?string("index.html"):r.path.substr(photo?13:1);
    if(file.empty()||file.find_first_of("\\:")!=string::npos||file.front()=='/')missing();
    fs::path relative(fromUtf8(file));
    if(relative.has_root_path())missing();
    for(const auto& part:relative){
        auto& s=part.native();
        if(s.empty()||s.front()==L'.'||s.back()==L' '||s.back()==L'.')missing();
    }
    string ext=lowercase(relative.extension().string());
    auto it=mime.find(ext);
    if(it==mime.end()||(photo&&(!it->second.starts_with("image/")||ext==".svg")))missing();
    error_code error;
    const auto root=fs::canonical(photo?"data/photos":"web",error);
    if(error)missing();
    auto path=fs::canonical(root/relative,error);
    if(error||!fs::is_regular_file(path,error))missing();
    const auto inner=path.lexically_relative(root);
    if(inner.empty()||*inner.begin()==L"..")missing();
    ifstream f(path,ios::binary|ios::ate);
    if(!f||uint64_t(f.tellg())>maxAsset)missing();
    string content(size_t(f.tellg()),0);
    f.seekg(0);
    if(!f.read(content.data(),content.size()))missing();
    respond(socket,"200 OK",it->second,content,r.method=="HEAD");
}
void serve(SOCKET socket,const string& host) {
    DWORD timeout=12000;
    setsockopt(socket,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout));
    setsockopt(socket,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout));
    try {
        auto r=readRequest(socket,host);
        if(!r.path.starts_with("/api/")){
            if(r.method=="POST")throw HttpError{"405 Method Not Allowed","请向 API 提交请求"};
            asset(socket,r);
            return;
        }
        auto action=r.path.substr(5);
        if(action.empty()||action.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=string::npos)missing();
        string result;
        if(action=="health")result="{\"ok\":true}";
        else {
            if(r.method=="HEAD")throw HttpError{"405 Method Not Allowed","API 需要 GET 或 POST"};
            lock_guard guard(inference);
            result=heritage::guideApi(action,r.params,r.body);
        }
        respond(socket,"200 OK",jsonType,result,r.method=="HEAD");
    } catch(const HttpError& e) {
        respond(socket,e.status,jsonType,errorJson(e.message));
    } catch(const fs::filesystem_error&){
        respond(socket,"400 Bad Request",jsonType,errorJson("无法读取本地资源，请检查数据文件"));
    } catch(const exception& e) {
        respond(socket,"400 Bad Request",jsonType,errorJson(e.what()));
    } catch(...) {
        respond(socket,"500 Internal Server Error",jsonType,errorJson("服务暂时不可用"));
    }
}

// Limit concurrent reads so an idle browser connection cannot block the page.
// Only the application callback is serialized. Static assets and health remain live.
class Workers {
    mutex lock;
    condition_variable ready;
    deque<SOCKET> queue;
    bool done=false;
    vector<thread> pool;
    const string host;
    void worker(){
        while(true){
            unique_lock guard(lock);
            ready.wait(guard,[this]{return done||!queue.empty();});
            if(done)return;
            Socket client(queue.front());
            queue.pop_front();
            guard.unlock();
            serve(client.value,host);
            shutdown(client.value,SD_SEND);
        }
    }
    void finish(){
        {
            lock_guard guard(lock);
            done=true;
            for(auto s:queue)closesocket(s);
        }
        ready.notify_all();
        for(auto& worker:pool)worker.join();
    }
public:
    explicit Workers(string hostName):host(std::move(hostName)){
        try {for(int i=0;i<6;++i)pool.emplace_back([this]{worker();});}
        catch(...) {finish();throw;}
    }
    void push(SOCKET s){
        lock_guard guard(lock);
        if(queue.size()>=16){closesocket(s);return;}
        queue.push_back(s);
        ready.notify_one();
    }
    ~Workers(){finish();}
};

void setRoot(){
    wchar_t buf[32768]{};
    auto n=GetModuleFileNameW(nullptr,buf,DWORD(size(buf)));
    if(!n||n>=size(buf))throw runtime_error("无法确定安装目录");
    auto root=fs::path(buf).parent_path();
    if(root.filename()==L"build"&&!fs::exists(root/"web/index.html"))root=root.parent_path();
    fs::current_path(root);
    if(!fs::exists("web/index.html"))throw runtime_error("缺少 web/index.html，请先完整解压项目。");
}
} // namespace

int wmain(int argc,wchar_t** argv)try{
    SetConsoleOutputCP(CP_UTF8);
    bool openPage=true;
    int port=18761;
    for(int i=1;i<argc;++i){
        auto flag=wstring_view(argv[i]);
        if(flag==L"--no-browser")openPage=false;
        else if(flag==L"--port" && i+1<argc){
            wchar_t* end=nullptr;
            long x=wcstol(argv[++i],&end,10);
            if(*end||x<1024||x>65535)throw runtime_error("端口需为 1024 到 65535 之间的整数");
            port=int(x);
        }else throw runtime_error("Guide.exe [--port 18761] [--no-browser]");
    }
    setRoot();
    Winsock ws;
    Socket server(socket(AF_INET,SOCK_STREAM,IPPROTO_TCP));
    if(server.value==INVALID_SOCKET)throw runtime_error("无法创建本机服务");
    BOOL exclusive=TRUE;
    setsockopt(server.value,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<char*>(&exclusive),sizeof(exclusive));
    sockaddr_in local{};
    local.sin_family=AF_INET;local.sin_port=htons(static_cast<u_short>(port));
    local.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if(bind(server.value,reinterpret_cast<sockaddr*>(&local),sizeof(local))==SOCKET_ERROR)
        throw runtime_error("端口已占用，请关闭旧窗口，或运行 Guide.exe --port 18762");
    SetConsoleCtrlHandler(onSignal,TRUE);
    cout<<"正在准备建筑资料和图像索引…"<<endl;
    heritage::initGuide();
    if(listen(server.value,16)==SOCKET_ERROR)throw runtime_error("无法启动本机服务");
    const string host="127.0.0.1:"+to_string(port);
    const string url="http://"+host+"/";
    Workers workers(host);
    cout<<"筑寻 · 建筑导览    "<<url<<"\n使用时请保留此窗口，按 Ctrl+C 退出。"<<endl;
    if(openPage)ShellExecuteW(nullptr,L"open",fromUtf8(url).c_str(),nullptr,nullptr,SW_SHOWNORMAL);
    while(!stopping.load()){
        fd_set active; FD_ZERO(&active); FD_SET(server.value,&active);
        timeval wait{0,250000};
        int n=select(0,&active,nullptr,nullptr,&wait);
        if(n==SOCKET_ERROR)throw runtime_error("本机连接中断");
        if(!n)continue;
        auto s=accept(server.value,nullptr,nullptr);
        if(s!=INVALID_SOCKET)workers.push(s);
    }
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<std::endl;return 1;
}
