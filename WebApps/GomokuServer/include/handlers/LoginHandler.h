#pragma once
#include "../../../../HttpServer/include/router/RouterHandler.h"
#include "../../../HttpServer/include/utils/MysqlUtil.h"
#include "../GomokuServer.h"
#include "../../../HttpServer/include/utils/JsonUtil.h"


class LoginHandler : public http::router::RouterHandler 
{
public:
    explicit LoginHandler(GomokuServer* server) : server_(server) {}
    
    void handle(const http::HttpRequest& req, http::HttpResponse* resp) override;

private:
    int queryUserId(const std::string& username, const std::string& password);

private:
    GomokuServer*       server_;//构造时传入服务器的this指针来构造，如httpServer_.Post("/login", std::make_shared<LoginHandler>(this))，使其可以访问服务器资源
    http::MysqlUtil     mysqlUtil_;
};