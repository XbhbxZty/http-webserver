#include "../../include/http/HttpResponse.h"

#include <cstdio>

namespace http
{

void HttpResponse::appendToBuffer(muduo::net::Buffer* outputBuf) const
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%s %d ", httpVersion_.c_str(), statusCode_);

    outputBuf->append(buf);
    outputBuf->append(statusMessage_);
    outputBuf->append("\r\n");

    if (closeConnection_)
    {
        outputBuf->append("Connection: close\r\n");
    }
    else
    {
        outputBuf->append("Connection: Keep-Alive\r\n");
    }

    if (headers_.find("Content-Length") == headers_.end())
    {
        std::snprintf(buf, sizeof buf, "%zu", body_.size());
        outputBuf->append("Content-Length: ");
        outputBuf->append(buf);
        outputBuf->append("\r\n");
    }

    for (const auto& header : headers_)
    {
        outputBuf->append(header.first);
        outputBuf->append(": ");
        outputBuf->append(header.second);
        outputBuf->append("\r\n");
    }

    outputBuf->append("\r\n");
    outputBuf->append(body_);
}

void HttpResponse::setStatusLine(const std::string& version,
                                 HttpStatusCode statusCode,
                                 const std::string& statusMessage)
{
    httpVersion_ = version.empty() ? "HTTP/1.1" : version;
    statusCode_ = statusCode;
    statusMessage_ = statusMessage;
}

} // namespace http
