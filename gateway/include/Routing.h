#pragma once

// All keys live on one Redis primary. Only the gateway supplies identity, lease
// and node. User-controlled fields are selected by ChatRoom::route.
namespace routing {
inline constexpr auto bind = R"lua(
    if redis.call('GET',KEYS[1]) ~= ARGV[1] then return '' end
    local uid = redis.call('GET',KEYS[2]) or ARGV[2]
    redis.call('SET',KEYS[2],uid,'EX',1800)
    local addr = cjson.encode({uid=uid,name=ARGV[3],node=ARGV[4]})
    redis.call('SET',KEYS[3],addr,'EX',30)
    redis.call('SET','dais:addr:'..uid,addr,'EX',1800)
    return uid
)lua";

inline constexpr auto directory = R"lua(
    local rows = {}
    for _,name in ipairs(redis.call('ZRANGE','dais:users',0,-1)) do
        local addr = redis.call('GET','dais:where:'..name)
        if addr then table.insert(rows,addr) end
    end
    return rows
)lua";

// Each envelope goes to its audience's inboxes, never to the public stream.
// Return the old result on retry, even after the sender has left the group.
inline constexpr auto publish = R"lua(
    redis.replicate_commands()
    if redis.call('GET',KEYS[1]) ~= ARGV[1] then return 'expired' end
    local msg = cjson.decode(ARGV[2])
    local active = redis.call('GET','dais:where:'..msg.nickname)
    if not active then return 'expired' end
    local origin = cjson.decode(active)
    if origin.uid ~= msg.sender or origin.node ~= msg.node then return 'expired' end
    local cached = redis.call('GET',KEYS[2])
    if cached then return cached end
    local function lookup(uid)
        local value = redis.call('GET','dais:addr:'..uid)
        if value then return cjson.decode(value) end
    end
    local sender = lookup(msg.sender)
    if not sender then return 'expired' end
    local audience,group,room = {},nil,nil
    local function add(addr)
        table.insert(audience,{uid=addr.uid,name=addr.name})
    end
    if msg.op == 'dm' then
        local dest = lookup(msg.to)
        if not dest or dest.uid == msg.sender then return 'unavailable' end
        add(sender)
        add(dest)
    elseif msg.op == 'create' then
        local seen = {[msg.sender]=true}
        add(sender)
        for _,uid in ipairs(msg.invite) do
            local member = lookup(uid)
            local current = member and redis.call('GET','dais:where:'..member.name)
            if not current or seen[uid] or cjson.decode(current).uid ~= uid then
                return 'unavailable'
            end
            seen[uid]=true
            add(member)
        end
        msg.invite=nil
        room=ARGV[3]
        group={title=msg.title,members=audience}
    else
        room=msg.to
        local value=redis.call('GET','dais:group:'..room)
        if not value then return 'forbidden' end
        group=cjson.decode(value)
        audience=group.members
        local found=false
        local remaining={}
        for _,member in ipairs(audience) do
            if member.uid==msg.sender then found=true
            else table.insert(remaining,member) end
        end
        if not found then return 'forbidden' end
        if msg.op=='leave' then group.members=remaining end
    end
    -- Bound work and retention for this anonymous demo, including new groups.
    local quota='dais:quota:'..msg.sender..':'..(msg.op=='create' and 'groups' or 'mail')
    local used=redis.call('INCR',quota)
    if used==1 then redis.call('EXPIRE',quota,60) end
    if used>(msg.op=='create' and 6 or 120) then return 'limit' end
    if room then
        msg.to=room
        msg.title=group.title
        if #group.members==0 then redis.call('DEL','dais:group:'..room)
        else redis.call('SET','dais:group:'..room,cjson.encode(group),'EX',1800) end
        msg.members=group.members
    else
        msg.members=audience
    end
    local body=cjson.encode(msg)
    local nodes={}
    for _,member in ipairs(audience) do
        local user=member.uid
        local box='dais:box:'..user
        local counter='dais:mailseq:'..user
        local seq=redis.call('INCR',counter)
        redis.call('EXPIRE',counter,3600)
        redis.call('XADD',box,'MAXLEN',32,seq..'-0','body',body)
        redis.call('EXPIRE',box,1800)
        local addr=lookup(user)
        if addr then nodes[addr.node]=true end
    end
    for node in pairs(nodes) do
        redis.call('INCR','dais:wake:'..node)
        redis.pcall('PUBLISH','dais:notify:mail:'..node,'1')
    end
    local reply=cjson.encode({type='routed',id=msg.id,to=msg.to})
    redis.call('SET',KEYS[2],reply,'EX',120)
    return reply
)lua";

// Hints and fallback counters are per gateway. A batch checks the current
// leases and reads at most eight entries per local user. No foreign payloads.
inline constexpr auto pull = R"lua(
    local result={}
    for _,client in ipairs(cjson.decode(ARGV[1])) do
        if redis.call('GET','dais:owner:'..client.name)==client.lease then
            local entries=redis.call('XRANGE','dais:box:'..client.uid,
                (client.after+1)..'-0','+','COUNT',8)
            if #entries>0 then table.insert(result,{client.fd,entries}) end
        end
    end
    return result
)lua";
}
