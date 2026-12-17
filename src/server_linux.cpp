// Linux reactor. Only this thread owns epoll registrations and client fds.
// Workers receive values, never fds or references into the connection table.
#include "http_linux.hpp"
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/resource.h>
#include <netinet/in.h>
#include <unistd.h>
#include <signal.h>
#include <cerrno>
#include <chrono>
#include <algorithm>
#include <array>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <vector>
#include <stdexcept>

namespace {
using namespace std;
using Id=uint64_t;
using Clock=chrono::steady_clock;
using Time=Clock::time_point;
using namespace chrono_literals;
constexpr Id Listener=1, Wake=2, Alarm=3, Stop=4;
constexpr size_t queueLimit=16, memoryLimit=128u<<20;
[[noreturn]] void fail(const char* op) { throw system_error(errno,generic_category(),op); }
struct Fd {
    int n;
    explicit Fd(int v):n(v) { if(v<0)fail("open fd"); }
    ~Fd(){ if(n>=0)::close(n); }
    Fd(Fd&& other) noexcept:n(exchange(other.n,-1)){}
    Fd(const Fd&)=delete;
    Fd& operator=(const Fd&)=delete;
};
struct Config {
    int port=18761, timeout=12000, connections=512;
    Config(int argc,char** argv){
        for(int i=1;i<argc;++i){
            string_view opt=argv[i];
            if(opt=="--no-browser")continue;
            if(++i>=argc)throw invalid_argument("missing option value");
            string_view raw=argv[i];
            int value=0;
            auto [p,e]=from_chars(raw.data(),raw.data()+raw.size(),value);
            if(e!=errc{} || p!=raw.data()+raw.size())throw invalid_argument("invalid number");
            if(opt=="--port"&&value>=1024&&value<=65535)port=value;
            else if(opt=="--max-connections"&&value>=1&&value<=16384)connections=value;
            else if(opt=="--timeout-ms"&&value>=50&&value<=120000)timeout=value;
            else throw invalid_argument("Guide [--port 18761] [--timeout-ms 12000] [--max-connections 512]");
        }
    }
};
struct Job { Id id; http::Request request; };
struct Result { Id id; size_t input; string bytes; };
struct Lane { condition_variable ready; deque<Job> jobs; };
class Workers {
    int notify;
    mutex mu;
    Lane assets,api;
    deque<Result> results;
    vector<thread> threads;
    bool stopping=false;
    void work(Lane& lane) {
        while(true){
            unique_lock lock(mu);
            lane.ready.wait(lock,[&]{return stopping || !lane.jobs.empty();});
            if(stopping)return;
            auto job=move(lane.jobs.front());
            lane.jobs.pop_front();
            lock.unlock();
            auto output=http::handle(job.request);
            lock.lock();
            results.push_back({job.id,job.request.length,move(output)});
            lock.unlock();
            uint64_t one=1;
            while(write(notify,&one,sizeof(one))<0 && errno==EINTR){}
        }
    }
    void finish(){
        {lock_guard lock(mu); stopping=true;}
        api.ready.notify_all(); assets.ready.notify_all();
        for(auto& t:threads)if(t.joinable())t.join();
    }
public:
    explicit Workers(int fd):notify(fd) {
        try{
            // The model and its SQLite statements have a single owner.
            threads.emplace_back([this]{work(api);});
            for(int i=0;i<2;i++)threads.emplace_back([this]{work(assets);});
        }catch(...){finish(); throw;}
    }
    ~Workers(){finish();}
    bool offer(Id id,http::Request& request){
        auto& lane=request.path.starts_with("/api/") && request.path!="/api/health"?api:assets;
        lock_guard lock(mu);
        if(lane.jobs.size()>=queueLimit)return false;
        lane.jobs.push_back({id,move(request)});
        lane.ready.notify_one();
        return true;
    }
    deque<Result> collect(){
        deque<Result> batch;
        lock_guard lock(mu);
        batch.swap(results);
        return batch;
    }
};
enum class State { Head, Body, Continue, Running, Reply };
struct Client {
    Fd fd;
    State state=State::Head;
    http::Request req;
    string head,output;
    size_t offset=0,charged=0;
    Time deadline{},absolute=Clock::now()+30s;
    explicit Client(Fd socket):fd(move(socket)){}
};
class Reactor {
    Config cfg;
    const string host;
    Fd events{epoll_create1(EPOLL_CLOEXEC)};
    Fd listener{socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0)};
    Fd wake{eventfd(0,EFD_CLOEXEC|EFD_NONBLOCK)};
    Fd timer{timerfd_create(CLOCK_MONOTONIC,TFD_CLOEXEC|TFD_NONBLOCK)};
    Fd signals;
    Workers pool{wake.n};
    Id next=Stop;
    unordered_map<Id,Client> clients;
    set<pair<Time,Id>> deadlines;
    size_t memory=0;
    Time acceptAfter=Time::max();
    void interest(int op,int fd,Id id,uint32_t mask){
        epoll_event event{};
        event.data.u64=id; event.events=mask;
        if(epoll_ctl(events.n,op,fd,&event)<0)fail("epoll_ctl");
    }
    void expires(Id id,Client& c,Time when){
        deadlines.erase({c.deadline,id});
        c.deadline=when;
        deadlines.emplace(when,id);
    }
    void touch(Id id,Client& c){
        expires(id,c,min(c.absolute,Clock::now()+chrono::milliseconds(cfg.timeout)));
    }
    void release(Client& c){
        memory-=c.charged;
        c.charged=0;
    }
    void drop(Id id){
        auto it=clients.find(id);
        if(it==clients.end())return;
        auto& c=it->second;
        deadlines.erase({c.deadline,id});
        release(c);
        clients.erase(it); // close automatically detaches the socket from epoll
    }
    void arm(){
        const auto now=Clock::now();
        while(!deadlines.empty() && deadlines.begin()->first<=now)drop(deadlines.begin()->second);
        if(acceptAfter<=now){
            interest(EPOLL_CTL_ADD,listener.n,Listener,EPOLLIN);
            acceptAfter=Time::max();
        }
        itimerspec ts{};
        auto first=deadlines.empty()?acceptAfter:min(acceptAfter,deadlines.begin()->first);
        if(first!=Time::max()){
            auto ns=chrono::duration_cast<chrono::nanoseconds>(first-now).count();
            ts.it_value.tv_sec=ns/1000000000;
            ts.it_value.tv_nsec=ns%1000000000;
        }
        if(timerfd_settime(timer.n,0,&ts,nullptr)<0)fail("timerfd_settime");
    }
    void acceptReady(){
        for(int i=0;i<64;i++){
            int fd=accept4(listener.n,nullptr,nullptr,SOCK_NONBLOCK|SOCK_CLOEXEC);
            if(fd<0){
                if(errno==EINTR||errno==ECONNABORTED)continue;
                if(errno==EAGAIN||errno==EWOULDBLOCK)return;
                if(errno==EMFILE||errno==ENFILE||errno==ENOMEM||errno==ENOBUFS){
                    // Avoid spinning on a readable listener when the host is out of fds.
                    interest(EPOLL_CTL_DEL,listener.n,Listener,0);
                    acceptAfter=Clock::now()+250ms;
                    return;
                }
                fail("accept4");
            }
            Fd socket(fd);
            if(clients.size()>=size_t(cfg.connections))continue;
            auto id=++next;
            auto& c=clients.try_emplace(id,move(socket)).first->second;
            interest(EPOLL_CTL_ADD,fd,id,EPOLLIN|EPOLLRDHUP);
            touch(id,c);
        }
    }
    void reply(Id id,Client& c,string content){
        release(c);
        c.req=http::Request{};
        if(content.size()>memoryLimit-memory){drop(id);return;}
        memory+=(c.charged=content.size());
        c.state=State::Reply;
        c.output=move(content);
        c.offset=0;
        c.absolute=Clock::now()+60s;
        touch(id,c);
        interest(EPOLL_CTL_MOD,c.fd.n,id,EPOLLOUT);
    }
    void dispatch(Id id,Client& c){
        if(!pool.offer(id,c.req)){
            reply(id,c,http::errorResponse({"503 Service Unavailable","任务队列已满"}));
            return;
        }
        // Charge the body until its result arrives, even if this client leaves.
        c.charged=0;
        c.state=State::Running;
        interest(EPOLL_CTL_MOD,c.fd.n,id,0);
        expires(id,c,Clock::now()+180s);
    }
    bool ingest(Id id,Client& c,string_view bytes){
        if(c.state==State::Head){
            c.head.append(bytes);
            auto end=c.head.find("\r\n\r\n");
            if(end==string::npos){
                if(c.head.size()>=http::maxHeader)throw http::HttpError{"431 Request Header Fields Too Large","请求头过大"};
                return false;
            }
            end+=4;
            c.req=http::parseHead(string_view(c.head).substr(0,end),host);
            if(c.req.length>memoryLimit-memory)throw http::HttpError{"503 Service Unavailable","上传繁忙"};
            memory+=(c.charged=c.req.length);
            bytes=string_view(c.head).substr(end);
            c.state=State::Body;
        }
        if(bytes.size()>c.req.length-c.req.body.size())throw http::HttpError{"400 Bad Request","请求长度不匹配"};
        c.req.body.append(bytes);
        c.head.clear();
        if(c.req.body.size()==c.req.length){dispatch(id,c);return true;}
        if(exchange(c.req.expectContinue,false)){
            c.output="HTTP/1.1 100 Continue\r\n\r\n";
            c.offset=0;
            c.state=State::Continue;
            interest(EPOLL_CTL_MOD,c.fd.n,id,EPOLLOUT);
            return true;
        }
        return false;
    }
    void readReady(Id id,Client& c){
        // Level-triggered epoll: cap the amount of work in one event for fairness.
        char buf[16384];
        for(int i=0;i<16;++i){
            auto n=recv(c.fd.n,buf,sizeof(buf),0);
            if(n<0 && errno==EINTR)continue;
            if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK))return;
            if(n<=0){drop(id);return;}
            touch(id,c);
            try{if(ingest(id,c,{buf,size_t(n)}))return;}
            catch(const http::HttpError& e){reply(id,c,http::errorResponse(e));return;}
        }
    }
    void writeReady(Id id,Client& c){
        size_t quota=256*1024;
        while(quota && c.offset<c.output.size()){
            auto n=send(c.fd.n,c.output.data()+c.offset,min(quota,c.output.size()-c.offset),MSG_NOSIGNAL);
            if(n<0 && errno==EINTR)continue;
            if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK))return;
            if(n<=0){drop(id);return;}
            c.offset+=n; quota-=n;
            touch(id,c);
        }
        if(c.offset!=c.output.size())return;
        if(c.state==State::Reply){drop(id);return;}
        c.output.clear();c.offset=0;c.state=State::Body;
        interest(EPOLL_CTL_MOD,c.fd.n,id,EPOLLIN|EPOLLRDHUP);
    }
    static void drain(int fd){
        uint64_t count;
        while(read(fd,&count,sizeof(count))<0 && errno==EINTR){}
    }
    void complete(){
        drain(wake.n);
        auto batch=pool.collect();
        for(auto& r:batch){
            memory-=r.input;
            auto it=clients.find(r.id);
            if(it==clients.end())continue;
            reply(r.id,it->second,move(r.bytes));
        }
    }
public:
    Reactor(Config config,const sigset_t& mask):
        cfg(config),host("127.0.0.1:"+to_string(cfg.port)),
        signals(signalfd(-1,&mask,SFD_NONBLOCK|SFD_CLOEXEC)){
        rlimit files{};
        if(getrlimit(RLIMIT_NOFILE,&files)<0)fail("getrlimit");
        if(files.rlim_cur<=32)throw runtime_error("raise the open-file limit above 32");
        cfg.connections=int(min<rlim_t>(cfg.connections,files.rlim_cur-32));
        int one=1;
        setsockopt(listener.n,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
        sockaddr_in addr{};
        addr.sin_family=AF_INET;
        addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        addr.sin_port=htons(cfg.port);
        if(::bind(listener.n,reinterpret_cast<sockaddr*>(&addr),sizeof(addr)) || listen(listener.n,256))fail("listen");
        interest(EPOLL_CTL_ADD,listener.n,Listener,EPOLLIN);
        interest(EPOLL_CTL_ADD,wake.n,Wake,EPOLLIN);
        interest(EPOLL_CTL_ADD,timer.n,Alarm,EPOLLIN);
        interest(EPOLL_CTL_ADD,signals.n,Stop,EPOLLIN);
    }
    void run(){
        cout<<"筑寻 · Linux  http://"<<host<<"/"<<endl;
        array<epoll_event,128> buffer{};
        while(true){
            arm();
            int n=epoll_wait(events.n,buffer.data(),int(buffer.size()),-1);
            if(n<0){if(errno==EINTR)continue;fail("epoll_wait");}
            for(int i=0;i<n;++i){
                const auto id=buffer[i].data.u64;
                const auto mask=buffer[i].events;
                if(id==Stop)return;
                if(id==Listener){acceptReady();continue;}
                if(id==Wake){complete();continue;}
                if(id==Alarm){drain(timer.n);continue;}
                auto it=clients.find(id);
                if(it==clients.end())continue;
                auto& c=it->second;
                if(mask&(EPOLLERR|EPOLLHUP) || c.deadline<=Clock::now()){drop(id);continue;}
                if((mask&(EPOLLIN|EPOLLRDHUP))&&(c.state==State::Head||c.state==State::Body))readReady(id,c);
                else if((mask&EPOLLOUT)&&(c.state==State::Continue||c.state==State::Reply))writeReady(id,c);
            }
        }
    }
};
}
int main(int argc,char** argv)try{
    Config cfg(argc,argv);
    sigset_t mask;
    sigemptyset(&mask);sigaddset(&mask,SIGINT);sigaddset(&mask,SIGTERM);
    if(pthread_sigmask(SIG_BLOCK,&mask,nullptr)!=0)throw runtime_error("signal mask");
    namespace fs=std::filesystem;
    if(!fs::exists("web/index.html")){
        auto base=fs::canonical("/proc/self/exe").parent_path();
        if(!fs::exists(base/"web/index.html"))base=base.parent_path();
        fs::current_path(base);
    }
    heritage::initGuide();
    Reactor(cfg,mask).run();
    return 0;
}catch(const exception& e){
    cerr<<e.what()<<endl;
    return 1;
}
