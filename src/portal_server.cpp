#include "portal_server.hpp"
#include "json.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

namespace luka
{
namespace
{

constexpr const char *kMobileHtml = R"HTML(<!DOCTYPE html><html lang="en"><head><meta charset="UTF-8"/>
<meta name="viewport" content="width=device-width,initial-scale=1.0,maximum-scale=1.0"/>
<title>LukaTV PS5 — Add Account</title><style>
*{box-sizing:border-box}body{margin:0;padding:18px;background:#0a0d12;color:#eef2f8;font-family:-apple-system,Segoe UI,Roboto,Arial,sans-serif}
.card{max-width:460px;margin:0 auto;background:#121722;border:1px solid #138FA5;border-radius:16px;padding:20px}
h1{margin:0 0 4px;font-size:24px;color:#fff}.sub{color:#8a98b0;font-size:13px;margin-bottom:16px}
.tabs{display:flex;margin-bottom:14px}.tab{flex:1;padding:10px 6px;margin-right:6px;border-radius:10px;border:1px solid #2b3548;background:#18202d;color:#cfd8e8;font-weight:700;font-size:13px;cursor:pointer}
.tab:last-child{margin-right:0}.tab.active{background:#138FA5;border-color:#1AB3CE;color:#fff}
label{display:block;font-size:13px;color:#a9b6cb;margin:10px 0 4px}
input{width:100%;padding:12px;border-radius:10px;border:1px solid #2b3548;background:#171d28;color:#fff;font-size:15px}
.btn{width:100%;padding:14px;margin-top:16px;border:0;border-radius:12px;background:#138FA5;color:#fff;font-size:16px;font-weight:800;cursor:pointer}
.btn-sm{padding:9px 12px;margin-top:8px;border:1px solid #2b3548;border-radius:10px;background:#18202d;color:#1AB3CE;font-size:13px;font-weight:700;cursor:pointer}
.paste-box{background:#0f141f;border:1px dashed #2b3548;border-radius:10px;padding:10px;margin-bottom:12px}
.msg{margin-top:12px;padding:12px;border-radius:10px;font-size:14px;font-weight:700;display:none}
.msg.ok{display:block;background:#0e2e1c;border:1px solid #27c26c;color:#66f2a0}
.msg.err{display:block;background:#3a1a20;border:1px solid #ff5f77;color:#ff9aa8}.hidden{display:none}
</style></head><body><div class="card"><h1>LukaTV PS5</h1>
<div class="sub">Send IPTV accounts or API keys straight to your PlayStation 5</div>
<div class="tabs"><button type="button" class="tab active" data-t="XTREAM">Xtream</button>
<button type="button" class="tab" data-t="STALKER">Stalker</button>
<button type="button" class="tab" data-t="M3U">M3U</button>
<button type="button" class="tab" data-t="KEYS">API Keys</button></div>
<div id="grp-acc-common"><div id="paste-wrap" class="paste-box">
<label style="margin-top:0">Quick Paste (get.php URL)</label>
<input id="quick-url" placeholder="http://host:port/get.php?username=...&password=..."/>
<button type="button" id="parse-btn" class="btn-sm">Parse URL into fields</button></div>
<label>Account Name</label><input id="name" placeholder="My IPTV"/>
<label>Host / Portal / M3U URL</label><input id="host" placeholder="http://server:8080"/>
<div id="grp-xt"><label>Username</label><input id="user"/>
<label>Password</label><div style="display:flex;align-items:center">
<input id="pass" type="password" style="flex:1;min-width:0"/>
<button type="button" id="pass-toggle" class="btn-sm" style="margin-top:0;margin-left:8px;padding:12px 14px;white-space:nowrap">Show</button></div></div>
<div id="grp-st" class="hidden"><label>MAC Address</label><input id="mac" placeholder="00:1A:79:XX:XX:XX"/></div></div>
<div id="grp-keys" class="hidden"><label>TMDB API Key</label><input id="tmdb"/>
<label>SubDL API Key</label><input id="subdl"/></div>
<button type="button" id="send-btn" class="btn">Send to LukaTV PS5</button><div id="msg" class="msg"></div></div>
<script>var curType='XTREAM',tabs=document.querySelectorAll('.tab'),msg=document.getElementById('msg');
function setType(t){curType=t;for(var i=0;i<tabs.length;i++)tabs[i].classList.toggle('active',tabs[i].getAttribute('data-t')===t);
var k=(t==='KEYS');document.getElementById('grp-acc-common').className=k?'hidden':'';
document.getElementById('grp-keys').className=k?'':'hidden';
document.getElementById('grp-xt').className=(t==='XTREAM')?'':'hidden';
document.getElementById('paste-wrap').className=(t==='XTREAM')?'paste-box':'paste-box hidden';
document.getElementById('grp-st').className=(t==='STALKER')?'':'hidden';}
for(var i=0;i<tabs.length;i++)tabs[i].onclick=function(){setType(this.getAttribute('data-t'));};
if(location.search&&location.search.indexOf('tab=keys')>=0)setType('KEYS');
document.getElementById('pass-toggle').onclick=function(){var p=document.getElementById('pass'),s=p.type==='text';p.type=s?'password':'text';this.textContent=s?'Show':'Hide';};
document.getElementById('parse-btn').onclick=function(){var r=document.getElementById('quick-url').value.trim();if(!r)return;
try{var u=new URL(r),p=u.searchParams;document.getElementById('host').value=u.origin;
if(p.get('username'))document.getElementById('user').value=p.get('username');
if(p.get('password'))document.getElementById('pass').value=p.get('password');
if(!document.getElementById('name').value)document.getElementById('name').value=u.hostname;
msg.className='msg ok';msg.textContent='Parsed! Tap Send to LukaTV PS5.';}catch(e){msg.className='msg err';msg.textContent='Invalid URL.';}};
document.getElementById('send-btn').onclick=function(){var payload='';
if(curType==='KEYS'){var t=document.getElementById('tmdb').value.trim(),s=document.getElementById('subdl').value.trim();
if(!t&&!s){msg.className='msg err';msg.textContent='Enter at least one key.';return;}
payload=JSON.stringify({kind:'keys',tmdbApiKey:t,subdlApiKey:s});}else{
var h=document.getElementById('host').value.trim();if(!h){msg.className='msg err';msg.textContent='Host required.';return;}
payload=JSON.stringify({type:curType,name:document.getElementById('name').value.trim(),host:h,
username:document.getElementById('user').value.trim(),password:document.getElementById('pass').value.trim(),
mac:document.getElementById('mac').value.trim()});}
var x=new XMLHttpRequest();x.open('POST','/submit',true);x.setRequestHeader('Content-Type','application/json');
x.onload=function(){if(x.status===200){msg.className='msg ok';msg.textContent='\u2713 Sent to LukaTV PS5!';}
else{msg.className='msg err';msg.textContent='Failed HTTP '+x.status;}};x.send(payload);};</script></body></html>)HTML";

void send_all(int fd, const char *data, std::size_t len)
{
    std::size_t off = 0;
    while (off < len)
    {
        ssize_t n = send(fd, data + off, len - off, 0);
        if (n <= 0) break;
        off += static_cast<std::size_t>(n);
    }
}

void send_response(int fd, int status, const char *status_text, const char *ctype, const std::string &body)
{
    char hdr[512];
    int hlen = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
        status, status_text, ctype, body.size());
    if (hlen > 0) send_all(fd, hdr, static_cast<std::size_t>(hlen));
    if (!body.empty()) send_all(fd, body.data(), body.size());
}

std::string to_upper(std::string s)
{
    for (char &c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

PortalServer::~PortalServer()
{
    stop();
}

bool PortalServer::start()
{
    if (running_.load()) return true;
    const int ports[3] = {8787, 8788, 8789};
    for (int p : ports)
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) continue;
        int yes = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(static_cast<std::uint16_t>(p));
        if (bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0 && listen(fd, 8) == 0)
        {
            listen_fd_ = fd;
            port_ = p;
            running_.store(true);
            accept_thread_ = std::thread(&PortalServer::accept_loop, this);
            return true;
        }
        close(fd);
    }
    return false;
}

void PortalServer::stop()
{
    bool was = running_.exchange(false);
    if (listen_fd_ >= 0)
    {
        shutdown(listen_fd_, SHUT_RDWR);
        close(listen_fd_);
        listen_fd_ = -1;
    }
    if (was && accept_thread_.joinable())
    {
        accept_thread_.join();
    }
}

void PortalServer::accept_loop()
{
    while (running_.load())
    {
        sockaddr_in cli{};
        socklen_t clen = sizeof(cli);
        int fd = accept(listen_fd_, reinterpret_cast<sockaddr *>(&cli), &clen);
        if (fd < 0)
        {
            if (!running_.load()) break;
            continue;
        }
        handle_client(fd);
        close(fd);
    }
}

void PortalServer::handle_client(int fd)
{
    timeval tv{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::string req;
    req.reserve(2048);
    char buf[2048];
    std::size_t header_end = std::string::npos;
    int content_len = 0;

    while (req.size() < 65536)
    {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<std::size_t>(n));
        if (header_end == std::string::npos)
        {
            header_end = req.find("\r\n\r\n");
            if (header_end != std::string::npos)
            {
                std::string hdrs = req.substr(0, header_end);
                std::string low = hdrs;
                for (char &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                std::size_t cl = low.find("content-length:");
                if (cl != std::string::npos)
                {
                    content_len = std::atoi(low.c_str() + cl + 15);
                }
            }
        }
        if (header_end != std::string::npos &&
            static_cast<int>(req.size() - (header_end + 4)) >= content_len)
        {
            break;
        }
    }

    if (req.empty()) return;
    std::size_t sp1 = req.find(' ');
    std::size_t sp2 = (sp1 != std::string::npos) ? req.find(' ', sp1 + 1) : std::string::npos;
    if (sp1 == std::string::npos || sp2 == std::string::npos) return;
    std::string method = req.substr(0, sp1);
    std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);
    std::size_t qpos = path.find('?');
    if (qpos != std::string::npos) path.resize(qpos);

    if (method == "OPTIONS")
    {
        send_response(fd, 204, "No Content", "text/plain", "");
        return;
    }

    if (method == "GET" && (path == "/" || path == "/qr"))
    {
        send_response(fd, 200, "OK", "text/html; charset=utf-8", kMobileHtml);
        return;
    }

    if (method == "POST" && path == "/submit" && header_end != std::string::npos)
    {
        std::string body = req.substr(header_end + 4);
        Json parsed;
        if (!Json::parse(body, parsed, true) || !parsed.is_object())
        {
            send_response(fd, 400, "Bad Request", "application/json", "{\"ok\":false}");
            return;
        }
        if (parsed.get_str("kind") == "keys")
        {
            PairingKeys k;
            k.tmdb_api_key = parsed.get_str("tmdbApiKey");
            k.subdl_api_key = parsed.get_str("subdlApiKey");
            if (k.tmdb_api_key.empty() && k.subdl_api_key.empty())
            {
                send_response(fd, 400, "Bad Request", "application/json", "{\"ok\":false}");
                return;
            }
            {
                std::lock_guard<std::mutex> lk(mutex_);
                keys_.push(std::move(k));
            }
            send_response(fd, 200, "OK", "application/json", "{\"ok\":true}");
            return;
        }
        PairingAccount a;
        a.type = to_upper(parsed.get_str("type", "XTREAM"));
        if (a.type != "XTREAM" && a.type != "STALKER" && a.type != "M3U") a.type = "XTREAM";
        a.host = parsed.get_str("host");
        if (a.host.empty())
        {
            send_response(fd, 400, "Bad Request", "application/json", "{\"ok\":false}");
            return;
        }
        if (a.host.rfind("http://", 0) != 0 && a.host.rfind("https://", 0) != 0)
            a.host = "http://" + a.host;
        a.name = parsed.get_str("name");
        if (a.name.empty()) a.name = a.type + " Account";
        a.username = parsed.get_str("username");
        a.password = parsed.get_str("password");
        a.mac = parsed.get_str("mac");
        {
            std::lock_guard<std::mutex> lk(mutex_);
            accounts_.push(std::move(a));
        }
        send_response(fd, 200, "OK", "application/json", "{\"ok\":true}");
        return;
    }

    send_response(fd, 404, "Not Found", "text/plain", "Not found");
}

bool PortalServer::pop_account(PairingAccount &out)
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (accounts_.empty()) return false;
    out = std::move(accounts_.front());
    accounts_.pop();
    return true;
}

bool PortalServer::pop_keys(PairingKeys &out)
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (keys_.empty()) return false;
    out = std::move(keys_.front());
    keys_.pop();
    return true;
}

} // namespace luka
