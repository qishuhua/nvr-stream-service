#pragma once
#include <curl/curl.h>
#include <openssl/evp.h>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <cctype>
#include <regex>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace hkmedia::plan {
inline std::string escaped_key(const std::string& key) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : key) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~' || c == '/') out += c;
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}

inline void put_payload(const nlohmann::json& cfg, const std::string& key,
                       const std::vector<uint8_t>& bytes, std::FILE* file=nullptr,
                       curl_off_t file_size=0,const std::string& hash={}) {
    const auto endpoint = cfg.value("endpoint", std::string());
    const auto bucket = cfg.value("bucket", std::string());
    const auto region = cfg.value("region", std::string());
    const auto access = cfg.value("access_key_id", std::string());
    const auto secret = cfg.value("secret_access_key", std::string());
    if (endpoint.empty() || bucket.empty() || region.empty() || access.empty() || secret.empty())
        throw std::runtime_error("尚未完整配置 OSS/S3");
    const bool path_style = cfg.value("force_path_style", false);
    const auto base = path_style ? endpoint + "/" + bucket
                                 : "https://" + bucket + "." + endpoint.substr(8);
    const auto url = base + "/" + escaped_key(key);
    const auto scope = "aws:amz:" + region + ":s3";
    const auto auth = access + ":" + secret;
    const auto token = cfg.value("session_token", std::string());
    auto* curl = curl_easy_init();
    if (!curl) throw std::runtime_error("无法初始化 OSS 请求");
    struct Guard { CURL* c; curl_slist* h = nullptr; ~Guard(){ curl_slist_free_all(h); curl_easy_cleanup(c); } } g{curl};
    auto header = [&](const std::string& h) {
        auto* next = curl_slist_append(g.h, h.c_str());
        if (!next) throw std::bad_alloc();
        g.h = next;
    };
    header(file ? "Content-Type: video/mp4" : "Content-Type: image/jpeg");
    if(file) header("x-amz-content-sha256: "+hash);
    header("Expect:");
    if (!token.empty()) header("x-amz-security-token: " + token);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, g.h);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PUT");
    if(file) {
        curl_easy_setopt(curl,CURLOPT_UPLOAD,1L);
        curl_easy_setopt(curl,CURLOPT_READDATA,file);
        curl_easy_setopt(curl,CURLOPT_INFILESIZE_LARGE,file_size);
    } else {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, reinterpret_cast<const char*>(bytes.data()));
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(bytes.size()));
    }
    curl_easy_setopt(curl, CURLOPT_AWS_SIGV4, scope.c_str());
    curl_easy_setopt(curl, CURLOPT_USERPWD, auth.c_str());
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, file ? 120000L : 15000L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_PATH_AS_IS, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char*, size_t size, size_t n, void*){ return size*n; });
    const auto rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (rc != CURLE_OK) throw std::runtime_error(std::string("OSS 上传失败: ") + curl_easy_strerror(rc));
    if (status < 200 || status >= 300) throw std::runtime_error("OSS 上传失败: HTTP " + std::to_string(status));
}
inline void put_object(const nlohmann::json& cfg,const std::string& key,const std::vector<uint8_t>& bytes) {
    put_payload(cfg,key,bytes);
}
inline void put_mp4(const nlohmann::json& cfg,const std::string& key,const std::filesystem::path& path) {
    struct Close { void operator()(std::FILE* f) const { std::fclose(f); } };
    std::unique_ptr<std::FILE,Close> file(std::fopen(path.c_str(),"rb"));
    if(!file)throw std::runtime_error("无法读取待上传的 MP4");
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> digest(EVP_MD_CTX_new(),&EVP_MD_CTX_free);
    if(!digest||EVP_DigestInit_ex(digest.get(),EVP_sha256(),nullptr)!=1)throw std::runtime_error("初始化 OSS 内容签名失败");
    unsigned char buf[65536];
    curl_off_t size=0;
    for(size_t n;(n=std::fread(buf,1,sizeof(buf),file.get()))>0;) {
        size+=n;
        if(EVP_DigestUpdate(digest.get(),buf,n)!=1)throw std::runtime_error("计算 OSS 内容签名失败");
    }
    if(std::ferror(file.get())||size<=0||std::fseek(file.get(),0,SEEK_SET)!=0)throw std::runtime_error("读取 MP4 失败");
    unsigned char hash[32];unsigned len=0;
    if(EVP_DigestFinal_ex(digest.get(),hash,&len)!=1||len!=sizeof(hash))throw std::runtime_error("生成 OSS 内容签名失败");
    static constexpr char hex[]="0123456789abcdef";
    std::string value;value.reserve(64);
    for(auto c:hash){value+=hex[c>>4];value+=hex[c&15];}
    put_payload(cfg,key,{},file.get(),size,value);
}
} // namespace hkmedia::plan
