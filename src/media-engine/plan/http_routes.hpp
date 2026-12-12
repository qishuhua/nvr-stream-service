#pragma once

#include <functional>
#include <map>
#include <regex>
#include <string>
#include <vector>

namespace hkmedia::plan {
struct HttpRequest {
    std::string method, body;
    std::map<std::string,std::string> headers, query;
    std::vector<std::string> matches;
    std::string get_header_value(const std::string& name) const {
        auto it=headers.find(name); return it==headers.end()?"":it->second;
    }
    bool has_param(const std::string& name) const { return query.count(name)!=0; }
    std::string get_param_value(const std::string& name) const {
        auto it=query.find(name); return it==query.end()?"":it->second;
    }
};

struct HttpResponse {
    int status=200;
    std::string body, local_file;
    std::map<std::string,std::string> headers;
    void set_header(const std::string& name,const std::string& value) { headers[name]=value; }
    void set_content(std::string data,const std::string& mime) {
        body=std::move(data); set_header("Content-Type",mime);
    }
    void set_content(const char* ptr,size_t size,const std::string& mime) {
        set_content(std::string(ptr,size),mime);
    }
};

class HttpRoutes {
public:
    using Handler=std::function<void(const HttpRequest&,HttpResponse&)>;
    void Get(const std::string& p,Handler h){ add("GET",p,std::move(h)); }
    void Post(const std::string& p,Handler h){ add("POST",p,std::move(h)); }
    void Put(const std::string& p,Handler h){ add("PUT",p,std::move(h)); }
    void Delete(const std::string& p,Handler h){ add("DELETE",p,std::move(h)); }
    HttpResponse dispatch(const std::string& path,HttpRequest req) const {
        HttpResponse out;
        out.set_header("Cache-Control","no-store");
        out.set_header("X-Content-Type-Options","nosniff");
        std::smatch m;
        for(const auto& r:routes_) if(req.method==r.method && std::regex_match(path,m,r.path)) {
            req.matches.reserve(m.size());
            for(const auto& match:m) req.matches.push_back(match.str());
            r.handler(req,out); return out;
        }
        out.status=404; out.set_content(R"({"error":{"code":"not_found","message":"管理接口不存在"}})","application/json");
        return out;
    }
private:
    struct Route { std::string method;std::regex path;Handler handler; };
    void add(std::string method,const std::string& path,Handler handler) {
        routes_.push_back({std::move(method),std::regex(path),std::move(handler)});
    }
    std::vector<Route> routes_;
};
}
