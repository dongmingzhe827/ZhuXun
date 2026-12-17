#include "vision.hpp"
#include <algorithm>
#include <barrier>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#if defined(__AVX2__) && (defined(__FMA__) || defined(_MSC_VER))
#define HERITAGE_AVX2_FMA
#include <immintrin.h>
#endif
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <thread>

namespace heritage {
namespace {
constexpr int D=384, N=257, Patch=588, Head=64;
constexpr size_t WeightBytes=86513672;
#ifdef HERITAGE_AVX2_FMA
using Vec=__m256;
constexpr int lanes=8;
#endif

float dot(const float* a,const float* b,int n) {
#ifdef HERITAGE_AVX2_FMA
    Vec total=_mm256_setzero_ps();
    for(int i=0;i<n;i+=lanes)
        total=_mm256_fmadd_ps(_mm256_loadu_ps(a+i),_mm256_loadu_ps(b+i),total);
    auto v=_mm_add_ps(_mm256_castps256_ps128(total),_mm256_extractf128_ps(total,1));
    v=_mm_hadd_ps(v,v);
    return _mm_cvtss_f32(_mm_hadd_ps(v,v));
#else
    return std::inner_product(a,a+n,b,0.f);
#endif
}

// A fixed worker group shares one image. One barrier publishes the job and one
// protects the next layer from reading a partially computed activation matrix.
class WorkerGroup {
    int count;
    std::barrier<> stage;
    std::function<void(int,int)> job;
    std::vector<std::jthread> workers;
    int length=0;
    bool stop=false;
    void slice(int t) {
        job(length*t/count,length*(t+1)/count);
    }
public:
    explicit WorkerGroup(int threads):count(std::clamp(threads,1,8)),stage(count) {
        for (int i=1;i<count;++i) workers.emplace_back([this,i] {
            for (;;) {
                stage.arrive_and_wait();
                if (stop) break;
                slice(i);
                stage.arrive_and_wait();
            }
        });
    }
    ~WorkerGroup() {
        stop=true;
        stage.arrive_and_wait();
        workers.clear();
    }
    void run(int n,std::function<void(int,int)> work) {
        if (count==1) {work(0,n);return;}
        length=n;
        job=std::move(work);
        stage.arrive_and_wait();
        slice(0);
        stage.arrive_and_wait();
    }
};

// The exporter packs the output channels into tiles of 16. Each pair of AVX
// registers is reused for six tokens, limiting the bandwidth spent on weights.
template<int R> void tile(const float* x,const float* w,const float* bias,
                          float* out,int inputs,int outputs) {
#ifdef HERITAGE_AVX2_FMA
    Vec a[R],b[R];
    for(int r=0;r<R;++r) {
        a[r]=_mm256_loadu_ps(bias);
        b[r]=_mm256_loadu_ps(bias+8);
    }
    for(int j=0;j<inputs;++j,w+=16) {
        const auto u=_mm256_loadu_ps(w),v=_mm256_loadu_ps(w+8);
        for(int r=0;r<R;++r) {
            Vec f=_mm256_set1_ps(x[r*inputs+j]);
            a[r]=_mm256_fmadd_ps(f,u,a[r]);
            b[r]=_mm256_fmadd_ps(f,v,b[r]);
        }
    }
    for(int r=0;r<R;++r) {
        _mm256_storeu_ps(out+r*outputs,a[r]);
        _mm256_storeu_ps(out+r*outputs+8,b[r]);
    }
#else
    // Retain the packed weight layout even on VMs without AVX2.
    float acc[R][16];
    for (int r=0; r<R; ++r) std::copy_n(bias,16,acc[r]);
    for (int j=0; j<inputs; ++j,w+=16)
        for (int r=0; r<R; ++r)
            for (int m=0; m<16; ++m) acc[r][m]+=x[r*inputs+j]*w[m];
    for (int r=0; r<R; ++r) std::copy_n(acc[r],16,out+r*outputs);
#endif
}

void affine_norm(const float* x,float* out,const float* g,int rows) {
    for(int i=0;i<rows;++i,x+=D,out+=D) {
        float avg=std::accumulate(x,x+D,0.0f)/D;
        for(int j=0;j<D;++j) out[j]=x[j]-avg;
        float inv=1.f/std::sqrt(dot(out,out,D)/D+1e-6f);
        for(int j=0;j<D;++j) out[j]=out[j]*inv*g[j]+g[D+j];
    }
}

void residual(float* x,const float* update,const float* gamma) {
    for(int i=0;i<N;++i)
        for(int j=0;j<D;++j) x[i*D+j]+=update[i*D+j]*gamma[j];
}

void attention(const float* qkv,float* target,int start,int end) {
    float scores[N];
    for(int task=start;task<end;++task) {
        const int head=task/N, row=task%N;
        const auto q=qkv+row*3*D+head*Head;
        const auto k=qkv+D+head*Head;
        float best=-INFINITY;
        for(int j=0;j<N;++j) {
            scores[j]=dot(q,k+3*D*j,Head)/8;
            best=std::max(best,scores[j]);
        }
        float sum=0;
        for(auto& a:scores) { a=std::exp(a-best); sum+=a; }
        float* out=target+row*D+head*Head;
        std::fill_n(out,Head,0.f);
        for(int j=0;j<N;++j) {
            auto value=k+D+3*D*j;
#ifdef HERITAGE_AVX2_FMA
            auto factor=_mm256_set1_ps(scores[j]/sum);
            for(int m=0;m<Head;m+=8) {
                auto old=_mm256_loadu_ps(out+m);
                _mm256_storeu_ps(out+m,_mm256_fmadd_ps(factor,_mm256_loadu_ps(value+m),old));
            }
#else
            const float factor=scores[j]/sum;
            for (int m=0; m<Head; ++m) out[m]+=factor*value[m];
#endif
        }
    }
}
}  // namespace

float similarity(const Feature& a,const Feature& b) { return dot(a.data(),b.data(),D); }

struct Encoder::Impl {
    Floats weights,x,normalized,merged,projected,buffer;
    std::mutex single_image;
    WorkerGroup group;
    Impl(const Path& path,int threads)
       : weights((WeightBytes-8)/4),x(N*D),normalized(N*D),merged(N*D),projected(N*D),
         buffer(N*4*D),group(threads) {
        std::ifstream f(path,std::ios::binary);
        char sig[8]{};
        if (!f.read(sig,8) || std::memcmp(sig,"DINO14V1",8) ||
            !f.read(reinterpret_cast<char*>(weights.data()),WeightBytes-8) || f.peek()!=EOF)
            throw std::runtime_error("找不到完整的 ViT-S/14 权重，请检查 models 目录");
    }

    const float* linear(const float* inp,float* out,int rows,int in,int cols,const float* packed) {
        auto bias=packed+in*cols;
        group.run(cols/16,[=](int start,int end){
            for(int block=start;block<end;++block) {
                int col=block*16;
                auto w=packed+col*in;
                int i=0;
                for(;i+6<=rows;i+=6)
                    tile<6>(inp+i*in,w,bias+col,out+i*cols+col,in,cols);
                for(;i<rows;++i) tile<1>(inp+i*in,w,bias+col,out+i*cols+col,in,cols);
            }
        });
        return bias+cols;
    }
    Feature forward(const Floats& inp,std::vector<Feature>* local=nullptr) {
        if(inp.size()!=(N-1)*Patch) throw std::runtime_error("视觉输入形状错误");
        std::lock_guard lock(single_image);
        const auto position=weights.data();
        std::fill_n(x.data(),D,0.f);
        auto w=linear(inp.data(),x.data()+D,N-1,Patch,D,position+N*D);
        for(int i=0;i<N*D;++i) x[i]+=position[i];
        for(int layer=0;layer<12;++layer) {
            affine_norm(x.data(),normalized.data(),w,N);
            w=linear(normalized.data(),buffer.data(),N,D,3*D,w+2*D);
            group.run(6*N,[&](int a,int b) {attention(buffer.data(),merged.data(),a,b);});
            w=linear(merged.data(),projected.data(),N,D,D,w);
            residual(x.data(),projected.data(),w);
            affine_norm(x.data(),normalized.data(),w+D,N);
            w=linear(normalized.data(),buffer.data(),N,D,4*D,w+3*D);
            group.run(N*4*D,[&](int a,int b) {
                for (int j=a;j<b;++j) {
                    float v=buffer[j];
                    buffer[j]=v*.5f*(1+std::erf(v*.70710678118f));
                }
            });
            w=linear(buffer.data(),projected.data(),N,4*D,D,w);
            residual(x.data(),projected.data(),w);
            w+=D;
        }
        if(w+2*D!=weights.data()+weights.size()) throw std::runtime_error("视觉模型参数长度异常");
        Feature cls;
        affine_norm(x.data(),cls.data(),w,1);
        const float norm=std::sqrt(similarity(cls,cls));
        if(!(norm>0 && std::isfinite(norm))) throw std::runtime_error("无效的图像特征");
        for (auto& v:cls) v/=norm;
        if(local) {
            local->resize(N-1);
            // Use the same final normalization as the CLS token. The caller
            // receives all 256 descriptors from one forward pass.
            for(int i=0;i<N-1;++i) {
                auto& f=(*local)[i];
                affine_norm(x.data()+(i+1)*D,f.data(),w,1);
                const auto s=std::sqrt(similarity(f,f));
                if(!(s>0 && std::isfinite(s))) throw std::runtime_error("无效的局部图像特征");
                for(auto& v:f)v/=s;
            }
        }
        return cls;
    }
};
Encoder::Encoder(const Path& path,int threads):p(std::make_unique<Impl>(path,threads)) {}
Encoder::~Encoder()=default;
Feature Encoder::encode(const Floats& input) { return p->forward(input); }
Feature Encoder::image(const Path& file) { return encode(patches(decode(file))); }
ImageFeatures Encoder::analyze(const Path& file) {
    ImageFeatures out;
    out.cls=p->forward(patches(decode(file)),&out.local);
    return out;
}
}  // namespace heritage
