#pragma once
#include "vision.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
namespace heritage {
struct Record {
    int id;
    std::string name,type,cover,location,history,description,source,url;
};
struct Hit {
    int id;
    double score=0,cosine=0,bm25=0;
    int visual_rank=0,text_rank=0;
    bool priority=false; // high-confidence visual duplicate, always subject to review
};
class Engine {
    struct Impl;
    std::unique_ptr<Impl> p;
public:
    explicit Engine(Path root=".",int threads=4);
    ~Engine();
    const std::vector<Record>& records() const;
    const Record& get(int id) const;
    Feature embed(const Path& file);
    ImageFeatures analyze(const Path& file);
    std::vector<Hit> search(const std::string& text="",const Path& photo={},size_t k=8);
    std::vector<Hit> rank(const std::string& text,const Feature* query,size_t k=8,bool protectDuplicate=true) const;
    size_t indexed() const;
};
std::string utf8(std::wstring_view s);
std::wstring wide(std::string_view s);
}
