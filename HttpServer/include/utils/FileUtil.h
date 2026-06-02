#pragma once

#include <fstream>
#include <string>
#include <vector>

#include <muduo/base/Logging.h>

class FileUtil
{
public:
    FileUtil(std::string filePath)
        : filePath_(filePath)
        , file_(filePath, std::ios::binary)
        , fileSize_(0)
    {
        updateFileSize();
    }

    ~FileUtil()
    {
        file_.close();
    }

    bool isValid() const
    { return file_.is_open(); }
    
    void resetDefaultFile()
    {
        file_.close();
        file_.open("/Gomoku/GomokuServer/resource/NotFound.html", std::ios::binary);
        updateFileSize();
    }

    uint64_t size()
    { return fileSize_; }
    
    void readFile(std::vector<char>& buffer)
    {
        if (buffer.empty())
        {
            return;
        }

        if (file_.read(buffer.data(), static_cast<std::streamsize>(buffer.size())))
        {
            LOG_INFO << "File content load into memory (" << buffer.size() << " bytes)";
        }
        else
        {
            LOG_ERROR << "File read failed";
        }
    }

private:
    void updateFileSize()
    {
        fileSize_ = 0;
        if (!file_.is_open())
        {
            return;
        }

        file_.seekg(0, std::ios::end);
        fileSize_ = static_cast<uint64_t>(file_.tellg());
        file_.seekg(0, std::ios::beg);
    }

    std::string     filePath_;
    std::ifstream   file_;
    uint64_t        fileSize_;
};
