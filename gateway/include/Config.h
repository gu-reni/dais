#pragma once
#include "RedisClient.h"
#include <nlohmann/json.hpp>
#include <arpa/inet.h>
#include <set>
#include <fstream>
#include <sstream>

struct Config {
    int port = 8084;
    std::string redis_host = "localhost";
    int redis_port = 6379;
    std::vector<RedisClient::Endpoint> sentinels;
};

inline bool load_config(const std::string& config_file, Config& config) {
    std::ifstream file(config_file);
    if (!file.is_open()) {
        return false;
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string content = buffer.str();

    try {
        nlohmann::json root = nlohmann::json::parse(content);
        if (root.contains("port")) config.port = root["port"];
        if (root.contains("redis_host")) config.redis_host = root["redis_host"];
        if (root.contains("redis_port")) config.redis_port = root["redis_port"];
        if (root.contains("redis_sentinels")) {
            const auto& list=root.at("redis_sentinels");
            if (!list.is_array() || list.size()!=3) return false;
            std::set<RedisClient::Endpoint> unique;
            for (const auto& entry : list) {
                auto host=entry.at("host").get<std::string>();
                int port=entry.at("port").get<int>();
                in_addr ip{};
                if (port<1 || port>65535 || inet_pton(AF_INET,host.c_str(),&ip)!=1 ||
                    !unique.emplace(host,port).second) return false;
                config.sentinels.emplace_back(host,port);
            }
        }
    } catch (const nlohmann::json::exception&) {
        return false;
    }
    return true;
}
