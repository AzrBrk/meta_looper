#undef UNICODE
#define WIN32_LEAN_AND_MEAN

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

#include "meta_execution_context.hpp"

#ifdef _MSC_VER
#pragma comment(lib, "Ws2_32.lib")
#endif

namespace {

constexpr int kDefaultBufLen = 512;
constexpr char kDefaultPort[] = "27015";
constexpr std::size_t kMaxConnections = 8;
constexpr std::size_t kPendingCapacity = 16;
constexpr std::size_t kStackBytes = 64 * 1024;
constexpr std::size_t kArenaBytes = 1024 * 1024;

class my_socket {
 public:
  my_socket() = default;
  explicit my_socket(SOCKET socket) noexcept : socket_(socket) {}

  ~my_socket() { close(); }

  my_socket(my_socket const&) = delete;
  my_socket& operator=(my_socket const&) = delete;

  my_socket(my_socket&& other) noexcept
      : socket_(std::exchange(other.socket_, INVALID_SOCKET)) {}
  my_socket& operator=(my_socket&& other) noexcept {
    if (this != &other) {
      close();
      socket_ = std::exchange(other.socket_, INVALID_SOCKET);
    }
    return *this;
  }

  SOCKET native() const noexcept { return socket_; }
  explicit operator bool() const noexcept { return socket_ != INVALID_SOCKET; }

  bool set_nonblocking() noexcept {
    u_long mode = 1;
    return socket_ != INVALID_SOCKET &&
           ::ioctlsocket(socket_, FIONBIO, &mode) == 0;
  }

  void close() noexcept {
    if (socket_ != INVALID_SOCKET) {
      ::closesocket(socket_);
      socket_ = INVALID_SOCKET;
    }
  }

 private:
  SOCKET socket_ = INVALID_SOCKET;
};

using fiber_type = meta_execution::fiber<kStackBytes>;

enum class io_wait : std::uint8_t { none, read, write };

struct conn_slot {
  my_socket socket;
  io_wait wait = io_wait::none;
  std::optional<fiber_type> fiber;
  std::uint32_t generation = 0;
};

my_socket make_listener(char const* service) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;
  hints.ai_flags = AI_PASSIVE;

  addrinfo* result = nullptr;
  const int rc = ::getaddrinfo(nullptr, service, &hints, &result);
  if (rc != 0) throw std::runtime_error("getaddrinfo failed");

  my_socket listener;
  for (addrinfo* item = result; item != nullptr; item = item->ai_next) {
    my_socket candidate{
        ::socket(item->ai_family, item->ai_socktype, item->ai_protocol)};
    if (!candidate) continue;

    int reuse = 1;
    ::setsockopt(candidate.native(), SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<char const*>(&reuse), sizeof(reuse));
    if (::bind(candidate.native(), item->ai_addr,
               static_cast<int>(item->ai_addrlen)) == 0 &&
        ::listen(candidate.native(), SOMAXCONN) == 0) {
      listener = std::move(candidate);
      break;
    }
  }
  ::freeaddrinfo(result);

  if (!listener) throw std::runtime_error("bind/listen failed");
  if (!listener.set_nonblocking()) throw std::runtime_error("listen FIONBIO");
  return listener;
}

std::uint16_t local_port(SOCKET socket) {
  sockaddr_in address{};
  int length = sizeof(address);
  if (::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) != 0)
    throw std::runtime_error("getsockname failed");
  return ::ntohs(address.sin_port);
}

class winsock_reactor {
 public:
  explicit winsock_reactor(char const* service)
      : arena_(kArenaBytes), listen_(make_listener(service)) {
    port_ = local_port(listen_.native());
    for (std::size_t i = 0; i < kMaxConnections; ++i) {
      free_slots_[i] = static_cast<std::uint16_t>(kMaxConnections - 1 - i);
    }
  }

  ~winsock_reactor() { close_all(); }

  winsock_reactor(winsock_reactor const&) = delete;
  winsock_reactor& operator=(winsock_reactor const&) = delete;

  std::uint16_t port() const noexcept { return port_; }

  void run() {
    accept_fiber_.emplace(arena_, [this](fiber_type& self) { accept_entry(self); });
    resume_accept();

    while (!stop_.load(std::memory_order_relaxed)) {
      drain_pending();

      fd_set readfds;
      fd_set writefds;
      FD_ZERO(&readfds);
      FD_ZERO(&writefds);
      bool watching = false;

      if (accept_waiting_) {
        FD_SET(listen_.native(), &readfds);
        watching = true;
      }
      for (conn_slot const& slot : slots_) {
        if (!slot.fiber || !slot.socket) continue;
        if (slot.wait == io_wait::read) {
          FD_SET(slot.socket.native(), &readfds);
          watching = true;
        } else if (slot.wait == io_wait::write) {
          FD_SET(slot.socket.native(), &writefds);
          watching = true;
        }
      }

      if (!watching) {
        ::Sleep(20);
        continue;
      }

      timeval timeout{};
      timeout.tv_usec = 20 * 1000;
      const int ready =
          ::select(0, &readfds, &writefds, nullptr, &timeout);
      if (ready == SOCKET_ERROR) {
        std::fprintf(stderr, "select failed: WSA error %d\n",
                     ::WSAGetLastError());
        break;
      }
      if (ready == 0) continue;

      std::array<std::uint32_t, kMaxConnections> ready_slots{};
      std::array<std::uint32_t, kMaxConnections> ready_generations{};
      std::size_t ready_count = 0;
      for (std::size_t i = 0; i < kMaxConnections; ++i) {
        conn_slot const& slot = slots_[i];
        if (!slot.fiber || !slot.socket) continue;
        const bool readable =
            slot.wait == io_wait::read && FD_ISSET(slot.socket.native(), &readfds);
        const bool writable =
            slot.wait == io_wait::write && FD_ISSET(slot.socket.native(), &writefds);
        if (readable || writable) {
          ready_slots[ready_count] = static_cast<std::uint32_t>(i);
          ready_generations[ready_count] = slot.generation;
          ++ready_count;
        }
      }

      const bool listen_ready =
          accept_waiting_ && FD_ISSET(listen_.native(), &readfds);
      if (listen_ready) resume_accept();
      for (std::size_t i = 0; i < ready_count; ++i) {
        resume_connection(ready_slots[i], ready_generations[i]);
      }
      drain_pending();
    }

    close_all();
  }

  void stop() noexcept { stop_.store(true, std::memory_order_relaxed); }

 private:
  void close_all() noexcept {
    while (pending_count_ > 0) {
      (void)pending_pop();
    }
    for (conn_slot& slot : slots_) slot.socket.close();
    listen_.close();
  }

  bool pending_full() const noexcept {
    return pending_count_ == kPendingCapacity;
  }

  bool pending_push(my_socket socket) {
    if (pending_full()) return false;
    pending_[(pending_head_ + pending_count_) % kPendingCapacity] =
        std::move(socket);
    ++pending_count_;
    return true;
  }

  my_socket pending_pop() {
    my_socket socket = std::move(pending_[pending_head_]);
    pending_head_ = (pending_head_ + 1) % kPendingCapacity;
    --pending_count_;
    return socket;
  }

  void resume_accept() {
    if (!accept_fiber_ || accept_fiber_->finished()) return;
    try {
      accept_fiber_->resume();
    } catch (...) {
      std::fprintf(stderr, "acceptor fiber threw\n");
    }
  }

  void resume_connection(std::uint32_t index, std::uint32_t generation) {
    conn_slot& slot = slots_[index];
    if (slot.generation != generation || !slot.fiber ||
        slot.fiber->finished()) {
      return;
    }
    try {
      slot.fiber->resume();
    } catch (...) {
      retire(index);
      return;
    }
    if (slot.fiber->finished()) retire(index);
  }

  void retire(std::uint32_t index) {
    conn_slot& slot = slots_[index];
    slot.socket.close();
    slot.wait = io_wait::none;
    ++slot.generation;
    free_slots_[free_count_++] = static_cast<std::uint16_t>(index);
  }

  bool spawn(my_socket socket) {
    if (free_count_ == 0) return false;
    const std::uint32_t index = free_slots_[--free_count_];
    conn_slot& slot = slots_[index];
    slot.socket = std::move(socket);
    slot.wait = io_wait::none;
    ++slot.generation;

    auto entry = [this, index](fiber_type& self) {
      echo_entry(self, slots_[index]);
    };
    try {
      if (!slot.fiber) {
        slot.fiber.emplace(arena_, entry);
      } else {
        slot.fiber->restart_with(entry);
      }
    } catch (...) {
      slot.socket.close();
      ++slot.generation;
      free_slots_[free_count_++] = static_cast<std::uint16_t>(index);
      return false;
    }

    resume_connection(index, slot.generation);
    return true;
  }

  void drain_pending() {
    for (;;) {
      bool progressed = false;
      while (pending_count_ > 0 && free_count_ > 0) {
        my_socket socket = pending_pop();
        (void)spawn(std::move(socket));
        progressed = true;
      }
      if (accept_blocked_ && !pending_full() && accept_fiber_ &&
          !accept_fiber_->finished()) {
        resume_accept();
        progressed = true;
      }
      if (!progressed) break;
    }
  }

  // Non-blocking accept: accept until WSAEWOULDBLOCK, then yield to the
  // reactor. The reactor selects on the listening socket and resumes us.
  void accept_entry(fiber_type& self) {
    for (;;) {
      if (stop_.load(std::memory_order_relaxed)) return;
      if (pending_full()) {
        accept_blocked_ = true;
        self.yield();
        accept_blocked_ = false;
        continue;
      }

      SOCKET accepted = ::accept(listen_.native(), nullptr, nullptr);
      if (accepted != INVALID_SOCKET) {
        my_socket client{accepted};
        if (client.set_nonblocking()) {
          (void)pending_push(std::move(client));
        }
        continue;
      }

      const int error = ::WSAGetLastError();
      if (error == WSAEINTR) continue;
      if (error == WSAEWOULDBLOCK) {
        accept_waiting_ = true;
        self.yield();
        accept_waiting_ = false;
        continue;
      }
      std::fprintf(stderr, "accept failed: WSA error %d\n", error);
      return;
    }
  }

  // Blocking-style recv/send on non-blocking sockets: yield on WSAEWOULDBLOCK
  // and let the reactor wake us for the right direction.
  void echo_entry(fiber_type& self, conn_slot& slot) {
    std::array<char, kDefaultBufLen> buffer{};
    for (;;) {
      if (stop_.load(std::memory_order_relaxed)) return;
      slot.wait = io_wait::none;
      const int received = ::recv(slot.socket.native(), buffer.data(),
                                  static_cast<int>(buffer.size()), 0);
      if (received == 0) return;
      if (received == SOCKET_ERROR) {
        const int error = ::WSAGetLastError();
        if (error == WSAEWOULDBLOCK) {
          slot.wait = io_wait::read;
          self.yield();
          continue;
        }
        if (error == WSAEINTR) continue;
        return;
      }

      int offset = 0;
      while (offset < received) {
        slot.wait = io_wait::none;
        const int sent = ::send(slot.socket.native(), buffer.data() + offset,
                                received - offset, 0);
        if (sent == SOCKET_ERROR) {
          const int error = ::WSAGetLastError();
          if (error == WSAEWOULDBLOCK) {
            slot.wait = io_wait::write;
            self.yield();
            continue;
          }
          if (error == WSAEINTR) continue;
          return;
        }
        if (sent == 0) return;
        offset += sent;
      }
    }
  }

  meta_execution::stack_arena arena_;
  my_socket listen_;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::optional<fiber_type> accept_fiber_;
  std::array<conn_slot, kMaxConnections> slots_{};
  std::array<std::uint16_t, kMaxConnections> free_slots_{};
  std::size_t free_count_ = kMaxConnections;
  std::array<my_socket, kPendingCapacity> pending_{};
  std::size_t pending_head_ = 0;
  std::size_t pending_count_ = 0;
  bool accept_waiting_ = false;
  bool accept_blocked_ = false;
};

bool send_all(SOCKET socket, char const* data, int size) {
  int offset = 0;
  while (offset < size) {
    const int sent = ::send(socket, data + offset, size - offset, 0);
    if (sent == SOCKET_ERROR || sent == 0) return false;
    offset += sent;
  }
  return true;
}

bool recv_all(SOCKET socket, char* data, int size) {
  int offset = 0;
  while (offset < size) {
    const int received = ::recv(socket, data + offset, size - offset, 0);
    if (received == SOCKET_ERROR || received == 0) return false;
    offset += received;
  }
  return true;
}

bool client_echo(std::uint16_t port) {
  my_socket client{::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
  if (!client) {
    std::fprintf(stderr, "client socket failed: WSA error %d\n",
                 ::WSAGetLastError());
    return false;
  }

  DWORD timeout_ms = 2000;
  ::setsockopt(client.native(), SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<char const*>(&timeout_ms), sizeof(timeout_ms));

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = ::htons(port);
  address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
  if (::connect(client.native(), reinterpret_cast<sockaddr*>(&address),
                sizeof(address)) != 0) {
    std::fprintf(stderr, "connect failed: WSA error %d\n", ::WSAGetLastError());
    return false;
  }

  char const message[] = "hello winsock fiber";
  const int length = static_cast<int>(sizeof(message) - 1);
  std::array<char, sizeof(message)> reply{};
  if (!send_all(client.native(), message, length) ||
      !recv_all(client.native(), reply.data(), length)) {
    std::fprintf(stderr, "echo I/O failed: WSA error %d\n", ::WSAGetLastError());
    return false;
  }
  if (std::memcmp(message, reply.data(), static_cast<std::size_t>(length)) != 0) {
    std::fprintf(stderr, "echo mismatch\n");
    return false;
  }
  return true;
}

}  // namespace

int main() {
  WSADATA wsaData{};
  const int startup = ::WSAStartup(MAKEWORD(2, 2), &wsaData);
  if (startup != 0) {
    std::fprintf(stderr, "WSAStartup failed with error %d\n", startup);
    return 1;
  }

  bool ok = false;
  try {
    winsock_reactor server{kDefaultPort};
    std::printf("server listening on 127.0.0.1:%u\n",
                static_cast<unsigned>(server.port()));

    std::thread server_thread([&server] { server.run(); });
    ok = client_echo(server.port());
    server.stop();
    server_thread.join();
  } catch (std::exception const& error) {
    std::fprintf(stderr, "winsock_fiber failed: %s\n", error.what());
  }

  ::WSACleanup();
  if (ok) std::puts("winsock_fiber: echo ok");
  return ok ? 0 : 1;
}
