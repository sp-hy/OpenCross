#include "crosswalk/server.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#endif

#include "core/log.h"
#include "net/json.h"

namespace oc::crosswalk {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kInvalid = INVALID_SOCKET;

// The client workers still running. They use their Server, so stop() waits until none is left.
struct ClientWorkers {
  std::mutex mu;
  std::condition_variable idle;
  std::vector<Socket> sockets;
};
ClientWorkers& client_workers() {
  static ClientWorkers* workers = new ClientWorkers;
  return *workers;
}

bool send_all(Socket sock, const char* data, int len) {
  int sent = 0;
  while (sent < len) {
    const int got = ::send(sock, data + sent, len - sent, 0);
    if (got <= 0) return false;
    sent += got;
  }
  return true;
}

bool send_str(Socket sock, const std::string& text) { return send_all(sock, text.data(), static_cast<int>(text.size())); }

bool send_bytes(Socket sock, const std::vector<std::uint8_t>& bytes) {
  if (bytes.empty()) return true;
  return send_all(sock, reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()));
}

const char* status_text(int code) {
  switch (code) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Error";
  }
}

std::string http_header(int code, const char* content_type, size_t length, const std::string& cache_control) {
  std::ostringstream out;
  out << "HTTP/1.1 " << code << ' ' << status_text(code) << "\r\n"
      << "Content-Type: " << content_type << "\r\n"
      << "Content-Length: " << length << "\r\n"
      << "Connection: close\r\n"
      << "Cache-Control: " << (cache_control.empty() ? "no-store" : cache_control) << "\r\n"
      << "Access-Control-Allow-Origin: *\r\n"
      << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
      << "Access-Control-Allow-Headers: Content-Type\r\n\r\n";
  return out.str();
}

std::string http_response(int code, const char* content_type, const std::string& body, bool no_store = true) {
  return http_header(code, content_type, body.size(), no_store ? "no-store" : "public, max-age=30") + body;
}

bool send_asset(Socket sock, const AssetResponse& asset) {
  if (!send_str(sock, http_header(asset.status, asset.content_type.c_str(), asset.body.size(), asset.cache_control))) return false;
  return send_bytes(sock, asset.body);
}

std::string read_request(Socket sock) {
  std::string req;
  char buf[1024];
  DWORD timeout_ms = 5000;
  setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
  for (;;) {
    const int got = ::recv(sock, buf, sizeof(buf), 0);
    if (got <= 0) break;
    req.append(buf, buf + got);
    if (req.find("\r\n\r\n") != std::string::npos) break;
    if (req.size() > 65536) break;
  }
  // Read Content-Length body for POST (writeback commands).
  const size_t hdr_end = req.find("\r\n\r\n");
  if (hdr_end != std::string::npos) {
    int content_length = 0;
    const std::string headers = req.substr(0, hdr_end);
    const size_t cl = headers.find("Content-Length:");
    const size_t cl2 = cl == std::string::npos ? headers.find("content-length:") : cl;
    if (cl2 != std::string::npos) {
      content_length = std::atoi(headers.c_str() + cl2 + 15);
      if (content_length < 0) content_length = 0;
      if (content_length > 65536) content_length = 65536;
    }
    const size_t body_start = hdr_end + 4;
    while (static_cast<int>(req.size() - body_start) < content_length) {
      const int got = ::recv(sock, buf, sizeof(buf), 0);
      if (got <= 0) break;
      req.append(buf, buf + got);
      if (req.size() > 131072) break;
    }
  }
  return req;
}

std::string request_method(const std::string& req) {
  const size_t sp1 = req.find(' ');
  if (sp1 == std::string::npos) return {};
  return req.substr(0, sp1);
}

std::string request_target(const std::string& req) {
  const size_t sp1 = req.find(' ');
  if (sp1 == std::string::npos) return {};
  const size_t sp2 = req.find(' ', sp1 + 1);
  if (sp2 == std::string::npos) return {};
  return req.substr(sp1 + 1, sp2 - sp1 - 1);
}

std::string request_body(const std::string& req) {
  const size_t hdr_end = req.find("\r\n\r\n");
  if (hdr_end == std::string::npos) return {};
  return req.substr(hdr_end + 4);
}

std::string path_only(const std::string& target) {
  const size_t mark = target.find('?');
  return mark == std::string::npos ? target : target.substr(0, mark);
}

std::string query_only(const std::string& target) {
  const size_t mark = target.find('?');
  return mark == std::string::npos ? std::string() : target.substr(mark + 1);
}

std::string request_header(const std::string& req, std::string_view name) {
  const size_t end = req.find("\r\n\r\n");
  size_t at = req.find("\r\n");
  while (at != std::string::npos && at < end) {
    at += 2;
    const size_t next = req.find("\r\n", at);
    const std::string_view line(req.data() + at, (next == std::string::npos ? req.size() : next) - at);
    if (line.size() > name.size() && line[name.size()] == ':') {
      bool same = true;
      for (size_t i = 0; i < name.size(); ++i) {
        const char ch = line[i] >= 'A' && line[i] <= 'Z' ? static_cast<char>(line[i] + 32) : line[i];
        same = same && ch == name[i];
      }
      if (same) {
        std::string_view value = line.substr(name.size() + 1);
        while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
        while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
        return std::string(value);
      }
    }
    at = next;
  }
  return {};
}
#endif

bool loopback_authority(std::string_view authority) {
  const std::string_view host = authority.substr(0, authority.find(':'));
  return host == "127.0.0.1" || host == "localhost";
}

}  // namespace

bool local_request(std::string_view host, std::string_view origin) {
  if (!host.empty() && !loopback_authority(host)) return false;
  if (origin.empty() || origin == "null" || origin.starts_with("file://")) return true;
  for (const std::string_view scheme : {"http://", "https://"})
    if (origin.starts_with(scheme)) return loopback_authority(origin.substr(scheme.size()));
  return false;
}

bool Server::start(int port) {
  if (running_.load()) return true;
#ifdef _WIN32
  stop_.store(false);
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    log::warn("crosswalk: WSAStartup failed");
    return false;
  }
  try {
    thread_ = std::thread([this, port] { thread_main(port); });
  } catch (...) {
    WSACleanup();
    return false;
  }
  for (int i = 0; i < 50 && !running_.load() && !stop_.load(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  return running_.load();
#else
  (void)port;
  log::warn("crosswalk: server only implemented on Windows");
  return false;
#endif
}

void Server::stop() {
  stop_.store(true);
#ifdef _WIN32
  if (listen_socket_ && listen_socket_ != static_cast<std::uintptr_t>(kInvalid)) {
    closesocket(static_cast<Socket>(listen_socket_));
    listen_socket_ = 0;
  }
#endif
  if (thread_.joinable()) thread_.join();
  running_.store(false);
#ifdef _WIN32
  {
    ClientWorkers& workers = client_workers();
    std::unique_lock lock(workers.mu);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    while (!workers.sockets.empty() && std::chrono::steady_clock::now() < deadline) {
      for (const Socket client : workers.sockets) {
        ::shutdown(client, SD_BOTH);
        CancelIoEx(reinterpret_cast<HANDLE>(client), nullptr);
      }
      published_cv_.notify_all();
      workers.idle.wait_for(lock, std::chrono::milliseconds(20), [&] { return workers.sockets.empty(); });
    }
    if (!workers.sockets.empty()) log::warn("crosswalk: {} client(s) still open at shutdown", workers.sockets.size());
  }
  WSACleanup();
#endif
}

std::string Server::bind_string() const {
  std::lock_guard lock(mu_);
  return bind_;
}

void Server::publish(CompanionSnapshot snap) {
  {
    std::lock_guard lock(mu_);
    latest_ = std::move(snap);
  }
  published_cv_.notify_all();
}

void Server::note_companion_contact() {
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  last_companion_ms_.store(ms, std::memory_order_relaxed);
}

void Server::note_sse_open() {
  sse_clients_.fetch_add(1, std::memory_order_relaxed);
  note_companion_contact();
}

void Server::note_sse_close() {
  sse_clients_.fetch_sub(1, std::memory_order_relaxed);
}

bool Server::companion_connected() const {
  if (sse_clients_.load(std::memory_order_relaxed) > 0) return true;
  const std::int64_t last = last_companion_ms_.load(std::memory_order_relaxed);
  if (last <= 0) return false;
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  return now - last < 2500;
}

std::uint64_t Server::enqueue_command(ElementCommand cmd) {
  std::lock_guard lock(mu_);
  // drop under flood
  if (pending_commands_.size() > 256) return 0;
  const std::uint64_t id = next_command_id_++;
  cmd.client_id = cmd.client_id ? cmd.client_id : id;
  pending_commands_.push_back(std::move(cmd));
  return id;
}

std::vector<ElementCommand> Server::take_commands() {
  std::lock_guard lock(mu_);
  std::vector<ElementCommand> out;
  out.swap(pending_commands_);
  return out;
}

CompanionSnapshot Server::latest() const {
  std::lock_guard lock(mu_);
  return latest_;
}

std::uint64_t Server::latest_sequence() const {
  std::lock_guard lock(mu_);
  return latest_.sequence;
}

bool Server::wait_for_snapshot(std::uint64_t after, std::chrono::milliseconds timeout) const {
  std::unique_lock lock(mu_);
  return published_cv_.wait_for(lock, timeout, [&] { return latest_.sequence != after; });
}

AssetHandler Server::asset_handler_copy() const {
  std::lock_guard lock(mu_);
  return asset_handler_;
}

void Server::thread_main(int port) {
#ifdef _WIN32
  Socket listen_sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listen_sock == kInvalid) {
    log::warn("crosswalk: socket() failed");
    return;
  }
  BOOL yes = TRUE;
  setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<u_short>(port));
  inet_pton(AF_INET, kDefaultBindHost, &addr.sin_addr);

  if (bind(listen_sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    log::warn("crosswalk: bind {}:{} failed ({})", kDefaultBindHost, port, WSAGetLastError());
    closesocket(listen_sock);
    return;
  }
  if (listen(listen_sock, 32) != 0) {
    log::warn("crosswalk: listen failed ({})", WSAGetLastError());
    closesocket(listen_sock);
    return;
  }

  {
    std::lock_guard lock(mu_);
    bind_ = std::string(kDefaultBindHost) + ':' + std::to_string(port);
  }
  listen_socket_ = static_cast<std::uintptr_t>(listen_sock);
  running_.store(true);
  log::info("crosswalk: listening on {} (per-client workers)", bind_string());

  while (!stop_.load()) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(listen_sock, &fds);
    timeval tv{1, 0};
    const int sel = select(0, &fds, nullptr, nullptr, &tv);
    if (sel <= 0) continue;
    sockaddr_in client_addr{};
    int client_len = sizeof(client_addr);
    Socket client = accept(listen_sock, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
    if (client == kInvalid) continue;
    char ip[INET_ADDRSTRLEN]{};
    inet_ntop(AF_INET, &client_addr.sin_addr, ip, sizeof(ip));
    if (std::strcmp(ip, "127.0.0.1") != 0) {
      closesocket(client);
      continue;
    }
    {
      BOOL nodelay = TRUE;
      setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    }
    ClientWorkers& workers = client_workers();
    {
      std::lock_guard lock(workers.mu);
      workers.sockets.push_back(client);
    }
    const auto finish = [&workers, client] {
      std::lock_guard lock(workers.mu);
      closesocket(client);
      std::erase(workers.sockets, client);
      workers.idle.notify_all();
    };
    try {
      std::thread([this, client, finish] {
        try {
          serve_client(static_cast<std::uintptr_t>(client));
        } catch (...) {
        }
        finish();
      }).detach();
    } catch (...) {
      finish();
    }
  }

  closesocket(listen_sock);
  listen_socket_ = 0;
  running_.store(false);
  log::info("crosswalk: server stopped");
#else
  (void)port;
#endif
}

void Server::serve_client(std::uintptr_t client_socket) {
#ifdef _WIN32
  const Socket client = static_cast<Socket>(client_socket);
  const std::string req = read_request(client);
  if (req.empty() || stop_.load()) return;
  const std::string method = request_method(req);
  const std::string target = request_target(req);
  const std::string path = path_only(target);
  const std::string query = query_only(target);
  // A web page open in a browser on this machine is not a companion.
  if (!local_request(request_header(req, "host"), request_header(req, "origin"))) {
    send_str(client, http_response(403, "application/json; charset=utf-8", "{\"error\":\"forbidden\"}"));
    return;
  }
  const CompanionSnapshot snap = latest();
  const std::string bind = bind_string();
  const bool enabled = enabled_flag();

  if (method == "OPTIONS") {
    send_str(client, http_response(204, "text/plain; charset=utf-8", ""));
    return;
  }

  if (path == "/api/v1/command" && method == "POST") {
    note_companion_contact();
    const std::string body = request_body(req);
    const std::optional<oc::net::Json> parsed = oc::net::parse_json(body);
    if (!parsed || !parsed->is_object()) {
      send_str(client, http_response(400, "application/json; charset=utf-8",
                                     "{\"ok\":false,\"error\":\"bad_json\"}"));
      return;
    }
    ElementCommand cmd;
    cmd.op = parsed->string_of("op");
    if (cmd.op.empty()) cmd.op = parsed->string_of("type");
    cmd.char_id = static_cast<int>(parsed->int_of("charId", parsed->int_of("char_id", -1)));
    cmd.row = static_cast<int>(parsed->int_of(
        "row", parsed->int_of("slot", parsed->int_of("partySlot", parsed->int_of("party_slot", parsed->int_of("eslot", -1))))));
    cmd.col = static_cast<int>(parsed->int_of("col", -1));
    cmd.row_b = static_cast<int>(parsed->int_of("rowB", parsed->int_of("row_b", -1)));
    cmd.col_b = static_cast<int>(parsed->int_of("colB", parsed->int_of("col_b", -1)));
    cmd.element_id = static_cast<int>(
        parsed->int_of("elementId", parsed->int_of("element_id", parsed->int_of("itemId", parsed->int_of("item_id", 0)))));
    cmd.target_char =
        static_cast<int>(parsed->int_of("targetCharId", parsed->int_of("target_char_id", parsed->int_of("withCharId", -1))));
    cmd.target = static_cast<int>(parsed->int_of("target", parsed->int_of("targetUnit", cmd.target_char)));
    cmd.cell = static_cast<int>(parsed->int_of("cell", parsed->int_of("gridCell", -1)));
    cmd.swap_in = static_cast<int>(parsed->int_of("swapIn", parsed->int_of("swap_in", -1)));
    cmd.form = static_cast<int>(parsed->int_of("form", -1));
    {
      const oc::net::Json& chain = parsed->get("chain");
      for (const oc::net::Json& hit : chain.items()) {
        cmd.chain.push_back(static_cast<int>(hit.as_int(0)));
      }
      if (cmd.chain.empty()) {
        const int strength = static_cast<int>(parsed->int_of("strength", parsed->int_of("hit", -1)));
        if (strength >= 0) cmd.chain.push_back(strength);
      }
    }
    cmd.reset = parsed->get("reset").as_bool(false);
    cmd.on = parsed->get("on").as_bool(cmd.reset);
    cmd.name = parsed->string_of("cheat");
    if (cmd.name.empty()) cmd.name = parsed->string_of("name");
    if (cmd.name.empty()) cmd.name = parsed->string_of("key");
    // Movie / Astral lab id (e.g. "astral" → a08hanyo/b08hanyo). Prefer explicit movie id over numeric command id.
    if (cmd.name.empty()) cmd.name = parsed->string_of("movie");
    if (cmd.name.empty()) cmd.name = parsed->string_of("movieId");
    if (cmd.name.empty()) {
      const std::string id_str = parsed->string_of("id");
      if (!id_str.empty() && id_str.find_first_not_of("0123456789") != std::string::npos) cmd.name = id_str;
    }
    cmd.value = parsed->string_of("value");
    if (cmd.value.empty() && parsed->string_of("op") == "set_audio") {
      auto take = [&](const char* key, const char* cheat) {
        if (!cmd.name.empty()) return;
        const oc::net::Json& json = parsed->get(key);
        if (json.type() == oc::net::Json::Type::Int) {
          cmd.name = cheat;
          cmd.value = std::to_string(json.as_int());
        } else if (json.type() == oc::net::Json::Type::String && !json.as_string().empty()) {
          cmd.name = cheat;
          cmd.value = json.as_string();
        }
      };
      take("master", "master_volume");
      take("music", "music_volume");
      take("sfx", "sfx");
      take("ambience", "ambience");
      take("menuSfx", "menu_sfx");
      take("menu_sfx", "menu_sfx");
      take("voice", "voice_volume");
      take("voiceVolume", "voice_volume");
      take("rumble", "rumble_intensity");
    }
    if (cmd.value.empty()) cmd.value = parsed->string_of("mode");
    if (cmd.value.empty()) cmd.value = parsed->string_of("battleUi");
    if (cmd.value.empty()) cmd.value = parsed->string_of("battle_ui");
    // Companion often sends numeric value (music 0..1, rumble 0..3, stat_boosts 0..3); stringify so apply_cheat can parse it.
    if (cmd.value.empty()) {
      const oc::net::Json& v = parsed->get("value");
      if (v.type() == oc::net::Json::Type::Int) cmd.value = std::to_string(v.as_int());
    }
    cmd.setting = parsed->string_of("setting");
    cmd.lab = parsed->get("lab").as_bool(false);
    cmd.restart = parsed->get("restart").as_bool(false);
    cmd.companion = parsed->get("companion").as_bool(false);
    {
      const oc::net::Json& top = parsed->get("top");
      if (top.type() == oc::net::Json::Type::Bool || top.type() == oc::net::Json::Type::Int) {
        cmd.has_top = true;
        cmd.top = top.as_bool(true);
      }
    }
    {
      const oc::net::Json& fb = parsed->get("fadeBoth");
      if (fb.type() == oc::net::Json::Type::Bool) cmd.fade_both = fb.as_bool(true);
      else {
        const oc::net::Json& fb2 = parsed->get("fade_both");
        if (fb2.type() == oc::net::Json::Type::Bool) cmd.fade_both = fb2.as_bool(true);
      }
    }
    {
      const oc::net::Json& oh = parsed->get("offsetHundredths");
      if (oh.type() == oc::net::Json::Type::Int) {
        cmd.has_offset_hundredths = true;
        cmd.offset_hundredths = static_cast<int>(oh.as_int());
      } else {
        const oc::net::Json& oh2 = parsed->get("offset_hundredths");
        if (oh2.type() == oc::net::Json::Type::Int) {
          cmd.has_offset_hundredths = true;
          cmd.offset_hundredths = static_cast<int>(oh2.as_int());
        }
      }
    }
    {
      const oc::net::Json& tr = parsed->get("transitionMs");
      if (tr.type() == oc::net::Json::Type::Int) {
        cmd.has_transition_ms = true;
        cmd.transition_ms = static_cast<int>(tr.as_int());
      } else {
        const oc::net::Json& tr2 = parsed->get("transition_ms");
        if (tr2.type() == oc::net::Json::Type::Int) {
          cmd.has_transition_ms = true;
          cmd.transition_ms = static_cast<int>(tr2.as_int());
        }
      }
    }
    {
      const oc::net::Json& fd = parsed->get("fadeMs");
      if (fd.type() == oc::net::Json::Type::Int) {
        cmd.has_fade_ms = true;
        cmd.fade_ms = static_cast<int>(fd.as_int());
      } else {
        const oc::net::Json& fd2 = parsed->get("fade_ms");
        if (fd2.type() == oc::net::Json::Type::Int) {
          cmd.has_fade_ms = true;
          cmd.fade_ms = static_cast<int>(fd2.as_int());
        }
      }
    }
    {
      const oc::net::Json& ds = parsed->get("dualScreen");
      if (ds.type() == oc::net::Json::Type::Bool) cmd.dual_screen = ds.as_bool(true);
      else {
        const oc::net::Json& ds2 = parsed->get("dual_screen");
        if (ds2.type() == oc::net::Json::Type::Bool) cmd.dual_screen = ds2.as_bool(true);
      }
    }
    {
      // Handoff: prefer handoffMs (keeps ±0.05s); handoffSec int is accepted (JSON floats round to int).
      const oc::net::Json& hm = parsed->get("handoffMs");
      if (hm.type() == oc::net::Json::Type::Int) {
        cmd.has_handoff_sec = true;
        cmd.handoff_sec = static_cast<double>(hm.as_int()) / 1000.0;
      } else {
        const oc::net::Json& hm2 = parsed->get("handoff_ms");
        if (hm2.type() == oc::net::Json::Type::Int) {
          cmd.has_handoff_sec = true;
          cmd.handoff_sec = static_cast<double>(hm2.as_int()) / 1000.0;
        } else {
          const oc::net::Json& hs = parsed->get("handoffSec");
          if (hs.type() == oc::net::Json::Type::Int) {
            cmd.has_handoff_sec = true;
            cmd.handoff_sec = static_cast<double>(hs.as_int());
          } else {
            const oc::net::Json& hs2 = parsed->get("handoff_sec");
            if (hs2.type() == oc::net::Json::Type::Int) {
              cmd.has_handoff_sec = true;
              cmd.handoff_sec = static_cast<double>(hs2.as_int());
            }
          }
        }
      }
    }
    cmd.client_id = static_cast<std::uint64_t>(parsed->int_of("id", 0));
    if (cmd.op.empty()) {
      send_str(client, http_response(400, "application/json; charset=utf-8",
                                     "{\"ok\":false,\"error\":\"missing_op\"}"));
      return;
    }
    const std::uint64_t qid = enqueue_command(std::move(cmd));
    if (!qid) {
      // Flood / queue full — tell the client we dropped it; UI stays optimistic.
      send_str(client, http_response(200, "application/json; charset=utf-8",
                                     "{\"ok\":false,\"queued\":false,\"error\":\"queue_full\"}"));
      return;
    }
    send_str(client, http_response(200, "application/json; charset=utf-8",
                                   "{\"ok\":true,\"queued\":true,\"id\":" + std::to_string(qid) + "}"));
    return;
  }

  if (path == "/api/v1/command" && method != "POST") {
    send_str(client, http_response(405, "application/json; charset=utf-8",
                                   "{\"ok\":false,\"error\":\"method_not_allowed\"}"));
    return;
  }

  if (path.rfind("/api/v1/assets/", 0) == 0) {
    AssetHandler handler = asset_handler_copy();
    if (!handler || !snap.dual_screen_companion.value_or(false)) {
      send_str(client, http_response(503, "application/json; charset=utf-8",
                                     "{\"error\":\"assets_unavailable\",\"hint\":\"live VFS not ready\"}"));
      return;
    }
    AssetResponse asset;
    try {
      asset = handler(path, query);
    } catch (...) {
      asset.status = 500;
      asset.content_type = "application/json; charset=utf-8";
      const std::string err = "{\"error\":\"asset_handler_failed\"}";
      asset.body.assign(err.begin(), err.end());
    }
    send_asset(client, asset);
    return;
  }

  if (path == "/api/v1/health") {
    send_str(client, http_response(200, "application/json; charset=utf-8", health_json(snap, enabled, bind)));
    return;
  }
  if (path == "/api/v1/info") {
    send_str(client, http_response(200, "application/json; charset=utf-8", info_json(snap, bind)));
    return;
  }
  if (path == "/api/v1/state") {
    note_companion_contact();
    send_str(client, http_response(200, "application/json; charset=utf-8", snapshot_json(snap)));
    return;
  }
  if (path == "/api/v1/events") {
    note_sse_open();
    struct SseClose {
      Server* server;
      ~SseClose() { server->note_sse_close(); }
    } sse_close{this};
    std::ostringstream hdr;
    hdr << "HTTP/1.1 200 OK\r\n"
        << "Content-Type: text/event-stream\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: keep-alive\r\n"
        << "Access-Control-Allow-Origin: *\r\n\r\n";
    if (!send_str(client, hdr.str())) return;

    std::uint64_t last_seq = 0;
    auto send_snapshot = [&](const CompanionSnapshot& companion_snapshot) {
      const std::string data = snapshot_json(companion_snapshot);
      std::ostringstream ev;
      ev << "event: snapshot\n"
         << "id: " << companion_snapshot.sequence << '\n'
         << "data: " << data << "\n\n";
      return send_str(client, ev.str());
    };

    CompanionSnapshot first = latest();
    last_seq = first.sequence;
    if (!send_snapshot(first)) return;

    auto last_ping = std::chrono::steady_clock::now();
    while (!stop_.load()) {
      wait_for_snapshot(last_seq, std::chrono::milliseconds(100));
      if (latest_sequence() != last_seq) {
        CompanionSnapshot cur = latest();
        last_seq = cur.sequence;
        if (!send_snapshot(cur)) return;
      }
      const auto now = std::chrono::steady_clock::now();
      if (now - last_ping > std::chrono::seconds(15)) {
        last_ping = now;
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        if (!send_str(client, "event: ping\ndata: {\"t\":" + std::to_string(ms) + "}\n\n")) return;
      }
      fd_set rfds;
      FD_ZERO(&rfds);
      FD_SET(client, &rfds);
      timeval tv{0, 0};
      if (select(0, &rfds, nullptr, nullptr, &tv) > 0) {
        char tmp[64];
        const int got = recv(client, tmp, sizeof(tmp), 0);
        if (got <= 0) return;
      }
    }
    return;
  }

  send_str(client, http_response(404, "application/json; charset=utf-8",
                                 "{\"error\":\"not_found\",\"hint\":\"/api/v1/health|/info|/state|/events|/command|/assets/...\"}"));
#else
  (void)client_socket;
#endif
}

}  // namespace oc::crosswalk
