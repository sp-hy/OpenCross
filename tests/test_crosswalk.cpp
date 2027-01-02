// CrossWalk: the snapshot JSON, the local-client check, the command queue, the loopback server and the [CrossWalk] ini keys.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

#include "crosswalk/json_escape.h"
#include "crosswalk/server.h"
#include "crosswalk/snapshot.h"
#include "net/json.h"
#include "platform/config.h"

using namespace oc;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL line %d: %s\n", __LINE__, #cond); ++g_fail; } } while (0)

static void test_json() {
  CHECK(crosswalk::json_escape("a\"b\\c\n") == "a\\\"b\\\\c\\n");
  crosswalk::CompanionSnapshot snap;
  snap.sequence = 7;
  snap.mode = "field";
  snap.health = crosswalk::Health::Ok;
  snap.capabilities = {"snapshot.mode", "commands.element"};
  crosswalk::PartyMemberSnap member;
  member.char_id = 1;
  member.name = "Kid";
  member.hp = 40;
  member.max_hp = 50;
  snap.party_members.push_back(member);
  const auto json = net::parse_json(crosswalk::snapshot_json(snap));
  CHECK(json && json->int_of("protocolVersion") == crosswalk::kProtocolVersion && json->int_of("sequence") == 7);
  CHECK(json && json->string_of("mode") == "field" && json->string_of("health") == "ok");
  CHECK(crosswalk::snapshot_json(snap).find("\"Kid\"") != std::string::npos);
  const auto info = net::parse_json(crosswalk::info_json(snap, "127.0.0.1:1"));
  CHECK(info && info->string_of("server") == "crosswalk");
  const auto health = net::parse_json(crosswalk::health_json(snap, true, "127.0.0.1:1"));
  CHECK(health && health->int_of("sequence") == 7);
}

static void test_local() {
  CHECK(crosswalk::local_request("127.0.0.1:18766", ""));
  CHECK(crosswalk::local_request("localhost:18766", "null"));
  CHECK(crosswalk::local_request("127.0.0.1:18766", "file://"));
  CHECK(crosswalk::local_request("127.0.0.1:18766", "http://127.0.0.1:18799"));
  CHECK(!crosswalk::local_request("example.com:18766", ""));
  CHECK(!crosswalk::local_request("127.0.0.1:18766", "https://example.com"));
  CHECK(!crosswalk::local_request("127.0.0.1:18766", "http://127.0.0.1.example.com"));
}

static void test_queue() {
  crosswalk::Server server;
  crosswalk::ElementCommand cmd;
  cmd.op = "place";
  CHECK(server.enqueue_command(cmd) != 0);
  const auto taken = server.take_commands();
  CHECK(taken.size() == 1 && taken[0].op == "place");
  CHECK(server.take_commands().empty());
  CHECK(!server.companion_connected());
  server.note_companion_contact();
  CHECK(server.companion_connected());
}

#ifdef _WIN32
static std::string request(int port, const std::string& text) {
  const SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<u_short>(port));
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  std::string out;
  if (::connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
    ::send(sock, text.data(), static_cast<int>(text.size()), 0);
    char buf[2048];
    for (int got; (got = ::recv(sock, buf, sizeof(buf), 0)) > 0;) out.append(buf, static_cast<size_t>(got));
  }
  closesocket(sock);
  return out;
}

static void test_server() {
  crosswalk::Server server;
  int port = 0;
  for (int candidate = 28766; candidate < 28786 && !port; ++candidate)
    if (server.start(candidate)) port = candidate;
    else server.stop();
  CHECK(port != 0);
  if (!port) return;
  crosswalk::CompanionSnapshot snap;
  snap.sequence = 3;
  snap.mode = "standby";
  server.publish(snap);
  const std::string host = "Host: 127.0.0.1:" + std::to_string(port) + "\r\n";
  const std::string state = request(port, "GET /api/v1/state HTTP/1.1\r\n" + host + "\r\n");
  CHECK(state.starts_with("HTTP/1.1 200") && state.find("\"standby\"") != std::string::npos);
  const std::string body = "{\"op\":\"dual_screen_power\",\"value\":\"1\"}";
  const std::string post = "POST /api/v1/command HTTP/1.1\r\n" + host + "Content-Length: " + std::to_string(body.size()) + "\r\n";
  CHECK(request(port, post + "Origin: https://example.com\r\n\r\n" + body).starts_with("HTTP/1.1 403"));
  CHECK(server.take_commands().empty());
  CHECK(request(port, post + "Origin: null\r\n\r\n" + body).starts_with("HTTP/1.1 200"));
  const auto taken = server.take_commands();
  CHECK(taken.size() == 1 && taken[0].op == "dual_screen_power" && taken[0].value == "1");
  CHECK(request(port, "GET /api/v1/assets/face?id=1 HTTP/1.1\r\n" + host + "\r\n").starts_with("HTTP/1.1 503"));
  server.stop();
}
#endif

static void test_config() {
  platform::Config config;
  CHECK(!config.crosswalk_enabled && config.crosswalk_port == 18766 && config.crosswalk_interval_ms == 250 && !config.dual_screen_handshake);
  const std::filesystem::path path = std::filesystem::temp_directory_path() / "oc_test_crosswalk.ini";
  std::ofstream(path) << "[CrossWalk]\nEnabled=1\nPort=19000\nIntervalMs=5\nDualScreenHandshake=1\n";
  CHECK(config.load(path));
  CHECK(config.crosswalk_enabled && config.crosswalk_port == 19000 && config.crosswalk_interval_ms == 50 && config.dual_screen_handshake);
  CHECK(config.save(path));
  platform::Config back;
  CHECK(back.load(path));
  CHECK(back.crosswalk_enabled && back.crosswalk_port == 19000 && back.crosswalk_interval_ms == 50 && back.dual_screen_handshake);
  std::filesystem::remove(path);
}

int main() {
  test_json();
  test_local();
  test_queue();
#ifdef _WIN32
  test_server();
#endif
  test_config();
  return g_fail ? 1 : 0;
}
