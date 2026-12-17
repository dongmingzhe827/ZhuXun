#pragma once

#include <map>
#include <string>

namespace heritage {
// The host initializes once, then serializes API calls across HTTP workers.
// action excludes "/api/"; params are URL-decoded UTF-8; body is binary-safe.
// Return JSON, or throw std::exception with a UTF-8 message for the client.
void initGuide();
std::string guideApi(const std::string& action,
                     const std::map<std::string,std::string>& params,
                     const std::string& body);
} // namespace heritage
