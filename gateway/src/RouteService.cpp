#include "RouteRpc.h"
#include <nlohmann/json.hpp>
#include <ctime>
#include <cstring>

namespace dais {
using json=nlohmann::json;
using rpc::RouteRequest;
using rpc::RouteReply;

bool socket_address(const std::string& path, sockaddr_un& addr) {
    if (path.empty() || path.front()!='/' || path.size()>=sizeof(addr.sun_path)) return false;
    addr={};
    addr.sun_family=AF_UNIX;
    std::memcpy(addr.sun_path,path.c_str(),path.size()+1);
    return true;
}

static bool address(const std::string& key) {
    return !key.empty() && key.size()<=40 &&
        key.find_first_not_of("0123456789-")==std::string::npos;
}

RouteReply dispatch(RedisClient& store, const RouteRequest& req) {
    RouteReply reply;
    reply.set_call_id(req.call_id());
    reply.set_message_id(req.message_id());
    reply.set_status(RouteReply::INVALID);
    const auto& id=req.message_id();
    if (id.size()!=32 || id.find_first_not_of("0123456789abcdef")!=std::string::npos ||
        !address(req.sender()) || req.nickname().empty() || req.nickname().size()>80 ||
        req.nickname().find('\0')!=std::string::npos || req.lease().empty() ||
        req.lease().size()>96 || req.lease().find('\0')!=std::string::npos) return reply;

    const auto now=std::time(nullptr);
    char timestamp[32]{};
    std::strftime(timestamp,sizeof(timestamp),"%Y-%m-%d %H:%M:%S",std::localtime(&now));
    json msg={{"type","mail"},{"id",id},{"sender",req.sender()},
              {"nickname",req.nickname()},{"node",req.node()},{"time",timestamp}};
    // Persist the actual transport with the original entry, including on replay.
    msg["via"]=req.call_id() ? "rpc" : "embedded";
    switch (req.op()) {
    case RouteRequest::CREATE:
        if (req.invite_size()<2 || req.invite_size()>7 ||
            req.title().empty() || req.title().size()>80) return reply;
        msg["op"]="create";
        msg["title"]=req.title();
        for(const auto& uid:req.invite()) {
            if (!address(uid)) return reply;
            msg["invite"].push_back(uid);
        }
        break;
    case RouteRequest::DIRECT:
    case RouteRequest::GROUP:
    case RouteRequest::LEAVE:
        if (!address(req.target())) return reply;
        msg["to"]=req.target();
        if (req.op()==RouteRequest::LEAVE) msg["op"]="leave";
        else {
            if (req.content().empty() || req.content().size()>1600) return reply;
            msg["op"]=req.op()==RouteRequest::DIRECT ? "dm":"group";
            msg["content"]=req.content();
        }
        break;
    default:
        return reply;
    }
    const auto result=store.route(req.nickname(),req.lease(),req.sender()+":"+id,msg.dump());
    if (result=="expired") reply.set_status(RouteReply::EXPIRED);
    else if (result=="limit") reply.set_status(RouteReply::LIMIT);
    else if (result=="forbidden") reply.set_status(RouteReply::FORBIDDEN);
    else if (result=="unavailable") reply.set_status(RouteReply::UNAVAILABLE);
    else {
        const auto value=json::parse(result);
        if (value.at("id")!=id || value.at("type")!="routed") throw StoreFailure("Invalid route reply");
        reply.set_target(value.at("to").get<std::string>());
        reply.set_status(RouteReply::ACCEPTED);
    }
    return reply;
}
}
