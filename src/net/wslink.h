// 官方联网代码需要的 WebSocket 和图片用的 HTTPS，都交给 libcurl（代理、TLS、证书校验由它负责）。
#pragma once
#include <string>

namespace wslink {
void install(const std::string &proxy); // 接到官方联网代码上；proxy 为空时用环境变量里的代理
// 发一个 HTTPS 请求，成功（2xx）返回 true。put 为空指针时是 GET；响应超过 max 字节算失败
bool https(const std::string &url, const std::string *put, std::string &body, size_t max);
} // namespace wslink
