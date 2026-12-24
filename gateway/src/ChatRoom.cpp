#include "ChatRoom.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <sstream>

using json = nlohmann::json;
namespace {
bool token(const std::string& s) {
    return s.size() == 32 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}
constexpr auto expired = R"({"type":"error","msg":"Session expired"})";
}

ChatRoom::ChatRoom(RedisClient& redis, dais::RouteClient& router) : redis_(redis), router_(router) {
    node_ = std::getenv("DAIS_NODE") ? std::getenv("DAIS_NODE") : "A";
}

void ChatRoom::handle_join(const std::string& name, int fd, const Send& send,
                           const std::string& resume, const std::string& session, bool reconnect, long long after_mail) {
    if (clients_.count(fd) || name.empty() || name.size() > 80 ||
        name.find_first_of("\r\n\t\0", 0, 4) != std::string::npos ||
        (!session.empty() && (!token(session) || !token(resume)))) {
        send(fd, R"({"type":"error","msg":"Invalid join"})");
        return;
    }
    const auto lease = redis_.lease(session);
    if (!redis_.claim(name, lease, reconnect && token(session))) {
        send(fd, R"({"type":"error","msg":"Nickname already in use"})");
        return;
    }
    const auto end = redis_.sequence();
    const auto key = token(resume) ? resume + ":" + name : std::string{};
    const auto cursor = key.empty() ? end : std::min(end, redis_.resume(key, end));
    // Store the initial position even before the first message. A hard crash
    // cannot run handle_disconnect, so recovery must never depend on it.
    if (!key.empty() && !redis_.remember(name, lease, key, cursor)) {
        send(fd, expired);
        return;
    }
    const auto uid=session.empty() ? std::string{} : redis_.bind_mail(name,lease,node_);
    if(!session.empty() && uid.empty()) return send(fd,expired);
    const auto backlog=uid.empty() ? 0 : redis_.mail_end(uid);
    clients_.emplace(fd, Client{name, lease, key, !session.empty(), end, cursor, uid,
                                after_mail>=0 && after_mail<=backlog ? after_mail : 0,backlog});
    drain_=true;
    directory_.clear();
    auto users = redis_.get_all_online_users();
    send(fd, json{{"type","welcome"},{"nickname",name},{"node",node_},{"protocol",2},{"uid",uid},
                  {"epoch",redis_.epoch()},{"online_users",users}}.dump());
    json history = json::array();
    auto previous = cursor;
    bool gap = false;
    for (const auto& [seq, raw] : redis_.read_after(std::max(cursor, end - 16), end)) {
        auto msg = json::parse(raw);
        msg["seq"] = seq;
        history.push_back(msg);
        if (previous+1 != seq) gap = true;
        previous = seq;
    }
    if (gap || previous != end) send(fd, R"({"type":"gap"})");
    if (!history.empty()) send(fd, json{{"type","offline_messages"},{"messages",history}}.dump());
    broadcast(json{{"type","user_join"},{"nickname",name},{"online_users",users}}.dump(), send);
}

void ChatRoom::handle_chat(int fd, const std::string& content, const std::string& id, const Send& send) {
    const auto it = clients_.find(fd);
    if (it == clients_.end()) return;
    const auto& c = it->second;
    const auto msg = json{{"type","message"},{"nickname",c.name},{"content",content},
                          {"published",std::time(nullptr)},{"time",get_timestamp()},{"node",node_}}.dump();
    if (content.empty() || content.size() > 3200 || msg.size() > 6000 ||
        (c.receipts && !token(id))) {
        send(fd, R"({"type":"rejected"})");
        return;
    }
    // ACK means accepted by Redis, never read by another person.
    auto seq = redis_.publish(c.name, c.lease, msg, c.receipts ? c.resume+":"+id : "");
    if (!seq) send(fd, expired);
    else if (c.receipts) send(fd, json{{"type","ack"},{"id",id},{"seq",seq}}.dump());
}

void ChatRoom::received(int fd, long long seq, const Send& send) {
    auto it = clients_.find(fd);
    if (it == clients_.end()) return;
    auto& c = it->second;
    if (!c.receipts || seq <= c.confirmed || seq > c.queued) return;
    if (redis_.remember(c.name, c.lease, c.resume, seq)) c.confirmed = seq;
    else send(fd, expired);
}

void ChatRoom::handle_disconnect(int fd, const Send& send) {
    auto it = clients_.find(fd);
    if (it == clients_.end()) return;
    const auto c = it->second;
    clients_.erase(it);
    // Older pages lack receipts. Only those pages keep the old cursor policy.
    if (!c.receipts && !c.resume.empty()) redis_.remember(c.name,c.lease,c.resume,c.queued);
    redis_.release(c.name, c.lease);
    auto users = redis_.get_all_online_users();
    if (!users.count(c.name))
        broadcast(json{{"type","user_leave"},{"nickname",c.name},{"online_users",users}}.dump(), send);
}

void ChatRoom::broadcast(const std::string& message, const Send& send) {
    for (const auto& entry : clients_) send(entry.first, message);
}

std::string ChatRoom::get_timestamp() {
    auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::stringstream ss;
    ss << std::put_time(std::localtime(&now), "%Y-%m-%d %H:%M:%S");
    return ss.str();
}

void ChatRoom::on_notice(bool broadcast, bool mail, const Send& send) {
    if (clients_.empty()) return;
    if (broadcast) sync_public(send);
    if (mail) sync_mail(send,true);
}

void ChatRoom::sync_public(const Send& send) {
    if (clients_.empty()) return;
    const auto end = redis_.sequence();
    auto from = end;
    for (const auto& entry : clients_) from = std::min(from, entry.second.queued);
    for (const auto& [id, raw] : redis_.read_after(from, end)) {
        auto msg = json::parse(raw);
        msg["seq"] = id;
        const auto encoded = msg.dump();
        for (auto& [fd, c] : clients_) {
            if (c.queued >= id) continue;
            if (c.queued+1 < id) send(fd, R"({"type":"gap"})");
            send(fd, encoded);
            c.queued = id;
        }
    }
}

// Only timed passes run maintenance. Busy rooms must not renew every lease
// or refresh the directory once per notification.
void ChatRoom::sync(const Send& send) {
    if (clients_.empty()) return;
    sync_public(send);
    sync_mail(send,false);
    if (tick_ % 100 == 0) {
        for (const auto& [fd,c] : clients_)
            if (!redis_.renew(c.name, c.lease)) send(fd, expired);
    }
    if (tick_++ % 5 == 0) {
        auto users = redis_.get_all_online_users();
        if (members_ != users) {
            members_ = users;
            broadcast(json{{"type","roster"},{"online_users",members_}}.dump(), send);
        }
    }
}

// Read-only, independent from both queued and confirmed positions.
void ChatRoom::history(int fd, long long before, const Send& send) {
    if (!clients_.count(fd)) return;
    const auto now=std::time(nullptr);
    auto items=json::array();
    bool more=false;
    if (before==0) before=redis_.sequence()+1;
    for (const auto& [seq,raw] : redis_.history(before)) {
        const auto row=json::parse(raw);
        // Entries predating the public-history notice stay private to their original audience.
        if (row.value("published",0LL) <= now-7*86400) continue;
        if (items.size()==16) { more=true; break; }
        items.push_back({{"seq",seq},{"time",row.at("time")},{"nickname",row.at("nickname")},
                         {"content",row.at("content")},{"node",row.at("node")}});
    }
    send(fd,json{{"type","history"},{"messages",items},{"more",more}}.dump());
}

void ChatRoom::route(int fd, const std::string& raw, const Send& send) {
    const auto it=clients_.find(fd);
    if (it==clients_.end()) return;
    const auto& c=it->second;
    const auto cmd=json::parse(raw);
    const auto id=cmd.value("id",std::string{});
    auto invalid=[&]{
        send(fd,json{{"type","route_error"},{"id",id},{"reason","invalid"}}.dump());
    };
    if (c.uid.empty() || !token(id)) return invalid();
    using Request=dais::rpc::RouteRequest;
    Request req;
    req.set_message_id(id);
    req.set_sender(c.uid);
    req.set_nickname(c.name);
    req.set_lease(c.lease);
    req.set_node(node_);
    const auto op=cmd.value("op",std::string{});
    if (op=="create") {
        req.set_op(Request::CREATE);
        const auto invite=cmd.value("invite",json::array());
        if (!invite.is_array() || invite.size()>7) return invalid();
        for (const auto& item:invite) {
            if (!item.is_string()) return invalid();
            req.add_invite(item.get<std::string>());
        }
        req.set_title(cmd.value("title",std::string{}));
    } else {
        if (op=="dm") req.set_op(Request::DIRECT);
        else if (op=="group") req.set_op(Request::GROUP);
        else if (op=="leave") req.set_op(Request::LEAVE);
        else return invalid();
        req.set_target(cmd.value("to",std::string{}));
        if (op!="leave") req.set_content(cmd.value("content",std::string{}));
    }
    if (!router_.remote()) {
        route_done(fd,c.lease,dais::dispatch(redis_,req),send);
    } else if (!router_.submit(fd,req)) {
        send(fd,json{{"type","busy"},{"id",id}}.dump());
    }
}

void ChatRoom::route_done(int fd, const std::string& lease, const dais::rpc::RouteReply& reply,
                          const Send& send) {
    const auto it=clients_.find(fd);
    if (it==clients_.end() || it->second.lease!=lease) return;
    using Reply=dais::rpc::RouteReply;
    const auto& id=reply.message_id();
    std::string reason;
    switch (reply.status()) {
    case Reply::ACCEPTED:
        return send(fd,json{{"type","routed"},{"id",id},{"to",reply.target()}}.dump());
    case Reply::EXPIRED: return send(fd,expired);
    case Reply::UNAVAILABLE: reason="unavailable";break;
    case Reply::FORBIDDEN: reason="forbidden";break;
    case Reply::LIMIT: reason="limit";break;
    case Reply::INVALID: reason="invalid";break;
    default: return send(fd,json{{"type","busy"},{"id",id}}.dump());
    }
    send(fd,json{{"type","route_error"},{"id",id},{"reason",reason}}.dump());
}

void ChatRoom::sync_mail(const Send& send, bool notified) {
    if(!notified && (tick_%5==0 || directory_.empty())) {
        auto entries=redis_.directory();
        if(entries!=directory_) {
            directory_=entries;
            auto people=json::array();
            for(const auto& item:entries) people.push_back(json::parse(item));
            broadcast(json{{"type","directory"},{"people",people}}.dump(),send);
        }
    }
    const auto wake=redis_.wake(node_);
    if(!notified && !drain_ && wake==wake_ && tick_%20!=0) return;
    wake_=wake;
    drain_=false;
    auto batch=json::array();
    for(const auto& [fd,c]:clients_) {
        if(c.uid.empty()) continue;
        batch.push_back({{"fd",fd},{"uid",c.uid},{"name",c.name},{"lease",c.lease},{"after",c.mail}});
    }
    if(batch.empty()) return;
    for(const auto& row:redis_.pull(batch.dump())) {
        auto& c=clients_.at(row.fd);
        auto msg=json::parse(row.body);
        msg["seq"]=row.seq;
        msg["gap"]=row.seq!=c.mail+1;
        msg["replay"]=row.seq<=c.backlog;
        send(row.fd,msg.dump());
        c.mail=row.seq;
        drain_=true;
    }
}
