#pragma once
// loopback HTTP+SSE server for CrossWalk Protocol v1.
// Game thread publishes deep-copied snapshots; a helper thread serves the last good copy and must never block the sim.
// Asset GETs are answered by an optional callback that reads the live VFS / engine tables (no shipped companion assets).
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "crosswalk/snapshot.h"

namespace oc::crosswalk {

struct AssetResponse {
  int status = 404;
  std::string content_type = "application/json; charset=utf-8";
  std::vector<std::uint8_t> body;
  std::string cache_control = "no-store";
};

using AssetHandler = std::function<AssetResponse(std::string_view path, std::string_view query)>;

// Companion → engine writeback. HTTP thread enqueues; game thread drains via take_commands().
// Domain is implied by `op` (element / equip / party / key / combat). Unknown ops are ignored.
struct ElementCommand {
  // element: place|remove|clear|fill|autofill|swap; equip: equip|unequip_accessories; party: party_swap; key: use_key_item;
  // combat: attack|defend|run|element_cast|battle_swap|focus|element_menu
  std::string op;
  int char_id = -1;
  // element row, OR equip slot (0 weapon..4 accessory), OR combat actor fallback
  int row = -1;
  // element col
  int col = -1;
  // element swap second cell / unused
  int row_b = -1;
  int col_b = -1;
  // element id OR gear/item id for equip OR key-item id
  int element_id = 0;
  // party_swap: incoming roster char id
  int target_char = -1;
  // combat: unit index (-1 = auto)
  int target = -1;
  // combat Element: grid cell 0..79
  int cell = -1;
  // combat Swap: character id entering the actor's slot
  int swap_in = -1;
  // combat Form: Dopplegang pool slot (-1 = character)
  int form = -1;
  // combat Attack: hit strengths 0..2
  std::vector<int> chain;
  // autofill: true = recommended layout (clear first)
  bool reset = false;
  // set_option / set_cheat: enable/disable
  bool on = false;
  // set_cheat: cheat key (no_encounters, god_mode, …)
  std::string name;
  // optional string payload (e.g. battle_ui mode)
  std::string value;
  // set_feature: one setting of the feature instead of its switch
  std::string setting;
  // Astral dual-FMV lab (commands.movie play_fmv / pause_fmv / stop_fmv). defaults.
  bool lab = false;
  bool restart = false;
  bool fade_both = true;
  // blank top at handoff; companion continues
  bool dual_screen = true;
  bool has_offset_hundredths = false;
  bool has_transition_ms = false;
  bool has_fade_ms = false;
  bool has_handoff_sec = false;
  // ± hundredths of a ms (predictive offset)
  int offset_hundredths = 0;
  // short lead-in only (ms); never the 8s handoff
  int transition_ms = 0;
  int fade_ms = 600;
  // top→bottom visual handoff (default 8.00 ±0.05 from companion)
  double handoff_sec = 8.0;
  // Dialogue log: companion-owned bottom log (do not open top-screen window).
  bool companion = false;
  bool top = true;
  bool has_top = false;
  std::uint64_t client_id = 0;
};

// Whether a request's Host and Origin headers name a local client: a loopback host, and no origin, a file page or a loopback page.
bool local_request(std::string_view host, std::string_view origin);

class Server {
 public:
  Server() = default;
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  ~Server() { stop(); }

  bool start(int port);
  void stop();

  bool running() const { return running_.load(std::memory_order_relaxed); }
  std::string bind_string() const;

  void publish(CompanionSnapshot snap);
  CompanionSnapshot latest() const;
  // The newest published sequence, without copying the snapshot.
  std::uint64_t latest_sequence() const;
  // Blocks until a snapshot newer than `after` is published (or `timeout`); true when one is.
  bool wait_for_snapshot(std::uint64_t after, std::chrono::milliseconds timeout) const;
  bool enabled_flag() const { return enabled_.load(std::memory_order_relaxed); }
  void set_enabled_flag(bool on) { enabled_.store(on, std::memory_order_relaxed); }

  // Companion is talking: SSE /events, GET /state, or POST /command. GET /health alone does not count.
  void note_companion_contact();
  void note_sse_open();
  void note_sse_close();
  bool companion_connected() const;

  // Optional: live portraits / parchment / colour icons from the running game. Called on worker threads.
  void set_asset_handler(AssetHandler handler) {
    std::lock_guard lock(mu_);
    asset_handler_ = std::move(handler);
  }

  // Enqueue a companion writeback command. Returns assigned queue id (0 on reject).
  std::uint64_t enqueue_command(ElementCommand cmd);
  // Drain pending commands for the game thread (empty if none).
  std::vector<ElementCommand> take_commands();

 private:
  void thread_main(int port);
  void serve_client(std::uintptr_t client_socket);
  AssetHandler asset_handler_copy() const;

  mutable std::mutex mu_;
  mutable std::condition_variable published_cv_;
  CompanionSnapshot latest_{};
  std::string bind_;
  AssetHandler asset_handler_;
  std::vector<ElementCommand> pending_commands_;
  std::uint64_t next_command_id_{1};
  std::atomic<bool> enabled_{false};
  std::atomic<bool> running_{false};
  std::atomic<bool> stop_{false};
  std::atomic<int> sse_clients_{0};
  std::atomic<std::int64_t> last_companion_ms_{0};
  std::thread thread_;
  std::uintptr_t listen_socket_ = 0;
};

}  // namespace oc::crosswalk
