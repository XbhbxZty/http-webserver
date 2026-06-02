#include "../include/handlers/GameBackendHandler.h"

void GameBackendHandler::handle(const http::HttpRequest& req, http::HttpResponse* resp)
{
    std::string htmlContent = server_->getStaticPage("backend");

    resp->setStatusLine(req.getVersion(), http::HttpResponse::k200Ok, "OK");
    resp->setCloseConnection(false);
    resp->setContentType("text/html");
    resp->setContentLength(htmlContent.size());
    resp->setBody(htmlContent);
}

