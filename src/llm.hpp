#pragma once
#include <string>
namespace heritage {
struct Generation { std::string text; int tokens=0; };
Generation generate(const std::string& subject,const std::string& question,const std::string& evidence);
}
