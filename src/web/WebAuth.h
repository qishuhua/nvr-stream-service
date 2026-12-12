#pragma once
#include <string>

// 提供唯一的管理首页及所需资源，并禁止响应缓存。
void configureWebResponses(const std::string &webRoot);
