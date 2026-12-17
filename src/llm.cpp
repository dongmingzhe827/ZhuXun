#include "llm.hpp"
#if !defined(ZHUXUN_EVIDENCE_ONLY) || !ZHUXUN_EVIDENCE_ONLY
#include "llama.h"
#include <memory>
#include <vector>
#include <stdexcept>
#include <mutex>
namespace heritage {
namespace {
struct Model {
    std::unique_ptr<llama_model,decltype(&llama_model_free)> weights{nullptr,llama_model_free};
    std::unique_ptr<llama_context,decltype(&llama_free)> context{nullptr,llama_free};
    std::mutex serial;
    Model(){
        llama_log_set([](ggml_log_level,const char*,void*){},nullptr);
        llama_backend_init();
        auto params=llama_model_default_params();
        params.n_gpu_layers=0;
        weights.reset(llama_model_load_from_file("models/qwen.gguf",params));
        if(!weights)throw std::runtime_error("缺少 Qwen2.5 权重");
        auto cfg=llama_context_default_params();
        cfg.n_threads=4;cfg.n_threads_batch=4;cfg.n_ctx=1536;cfg.n_batch=1024;cfg.n_ubatch=256;
        context.reset(llama_init_from_model(weights.get(),cfg));
        if(!context) throw std::runtime_error("无法初始化本地生成模型");
    }
    Generation reply(const std::string& prompt){
        std::lock_guard lock(serial);
        auto vocab=llama_model_get_vocab(weights.get());
        std::vector<llama_token> ids(1024);
        int n=llama_tokenize(vocab,prompt.data(),int(prompt.size()),ids.data(),int(ids.size()),false,true);
        if(n<=0 || n>int(ids.size()))throw std::runtime_error("问题或证据过长");
        auto ctx=context.get();
        llama_memory_clear(llama_get_memory(ctx),true);
        auto batch=llama_batch_get_one(ids.data(),n);
        std::unique_ptr<llama_sampler,decltype(&llama_sampler_free)> sampler(llama_sampler_init_greedy(),llama_sampler_free);
        Generation out;
        llama_token id{};
        while(out.tokens<128){
            if(llama_decode(ctx,batch)!=0)throw std::runtime_error("本地解码失败");
            id=llama_sampler_sample(sampler.get(),ctx,-1);
            if(llama_vocab_is_eog(vocab,id))break;
            char buf[512]{};
            int len=llama_token_to_piece(vocab,id,buf,int(sizeof(buf)),0,false);
            if(len<=0)break;
            out.text.append(buf,len);
            ++out.tokens;
            batch=llama_batch_get_one(&id,1);
        }
        return out;
    }
};
}
Generation generate(const std::string& subject,const std::string& question,const std::string& evidence){
    static Model local;
    std::string prompt="<|im_start|>system\n你是中文建筑导览员。只依据下列文献，用一两句中文直接回答。保留具体的结构、时间和限定条件，不猜测，不添加资料外的知识。<|im_end|>\n<|im_start|>user\n建筑："+subject+
        "\n游客问题："+question+"\n可信资料：\n"+evidence+"\n只从上述资料回答问题，写出资料中给出的时代、建筑部件和具体特点。直接写答案，不要解释推理过程。<|im_end|>\n<|im_start|>assistant\n";
    return local.reply(prompt);
}
}
#endif
