// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include <fcntl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#ifdef __FreeBSD__
#include <sys/ucred.h>
#endif  // __FreeBSD__
#ifdef __sun
#include <ucred.h>
#endif  // __sun

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/strings/str_format.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "base/file_util.h"
#include "base/vlog.h"
#include "ipc/ipc.h"
#include "ipc/ipc_path_manager.h"

#ifndef UNIX_PATH_MAX
#define UNIX_PATH_MAX 108
#endif  // UNIX_PATH_MAX

namespace mozc {
namespace {

constexpr int kInvalidSocket = -1;

absl::Status mkdir_p(absl::string_view dirname) {
  const std::string parent_dir(FileUtil::Dirname(dirname));
  struct stat st;
  if (!parent_dir.empty() && ::stat(parent_dir.c_str(), &st) < 0) {
    if (absl::Status s = mkdir_p(parent_dir); !s.ok()) {
      return s;
    }
  }
  return FileUtil::CreateDirectory(dirname);
}

bool IsReadTimeout(int socket, absl::Duration timeout) {
  if (timeout < absl::ZeroDuration()) {
    return false;
  }
  fd_set fds;
  struct timeval tv = absl::ToTimeval(timeout);
  FD_ZERO(&fds);
  FD_SET(socket, &fds);
  if (select(socket + 1, &fds, nullptr, nullptr, &tv) < 0) {
    // Mac OS X and glibc implementations of strerror() return a pointer to a
    // string literal whenever errno is in a valid range, and thus thread-safe.
    // Probably we don't have to use the cumbersome strerror_r() function.
    LOG(WARNING) << "select() failed: " << strerror(errno);
    return true;
  }
  if (FD_ISSET(socket, &fds)) {
    return false;
  }

  LOG(ERROR) << "FD_ISSET failed";
  return true;
}

bool IsWriteTimeout(int socket, absl::Duration timeout) {
  if (timeout < absl::ZeroDuration()) {
    return false;
  }
  fd_set fds;
  struct timeval tv = absl::ToTimeval(timeout);
  FD_ZERO(&fds);
  FD_SET(socket, &fds);
  if (select(socket + 1, nullptr, &fds, nullptr, &tv) < 0) {
    LOG(WARNING) << "select() failed: " << strerror(errno);
    return true;
  }
  if (FD_ISSET(socket, &fds)) {
    return false;
  }

  LOG(ERROR) << "FD_ISSET failed";
  return true;
}

bool IsPeerValid(int socket, pid_t *pid) {
  *pid = 0;

  // How to learn who is on the other end of a unix domain socket differs on
  // every system.  Where the pid cannot be had it stays 0, which
  // IPCPathManager::IsValidServer() takes as "do not check the server path";
  // the uid is checked everywhere.
#if defined(__NetBSD__)
  // NetBSD has no SO_PEERCRED.  The equivalent is LOCAL_PEEREID on the
  // unix domain protocol level, which fills in struct unpcbid.
  struct unpcbid peer_cred;
  socklen_t peer_cred_len = sizeof(peer_cred);
  if (getsockopt(socket, 0, LOCAL_PEEREID, &peer_cred, &peer_cred_len) < 0) {
    LOG(ERROR) << "cannot get peer credential. Not a Unix socket?";
    return false;
  }
  const uid_t peer_uid = peer_cred.unp_euid;
  const pid_t peer_pid = peer_cred.unp_pid;
#elif defined(__FreeBSD__)
  // FreeBSD has no SO_PEERCRED either.  LOCAL_PEERCRED fills in struct
  // xucred, which carries the peer's pid.
  struct xucred peer_cred;
  socklen_t peer_cred_len = sizeof(peer_cred);
  if (getsockopt(socket, 0, LOCAL_PEERCRED, &peer_cred, &peer_cred_len) < 0) {
    LOG(ERROR) << "cannot get peer credential. Not a Unix socket?";
    return false;
  }
  if (peer_cred.cr_version != XUCRED_VERSION) {
    LOG(ERROR) << "unexpected xucred version " << peer_cred.cr_version;
    return false;
  }
  const uid_t peer_uid = peer_cred.cr_uid;
  const pid_t peer_pid = peer_cred.cr_pid;
#elif defined(__sun)
  // Solaris and illumos have getpeerucred() instead of a socket option.
  ucred_t *peer_cred = nullptr;
  if (getpeerucred(socket, &peer_cred) < 0) {
    LOG(ERROR) << "cannot get peer credential. Not a Unix socket?";
    return false;
  }
  const uid_t peer_uid = ucred_geteuid(peer_cred);
  const pid_t peer_pid = ucred_getpid(peer_cred);
  ucred_free(peer_cred);
#elif defined(__linux__) || defined(__CYGWIN__) || defined(__OpenBSD__)
#ifdef __OpenBSD__
  struct sockpeercred peer_cred;
#else   // __OpenBSD__
  struct ucred peer_cred;
#endif  // !__OpenBSD__
  socklen_t peer_cred_len = sizeof(peer_cred);
  if (getsockopt(socket, SOL_SOCKET, SO_PEERCRED, &peer_cred,
                 &peer_cred_len) < 0) {
    LOG(ERROR) << "cannot get peer credential. Not a Unix socket?";
    return false;
  }
  const uid_t peer_uid = peer_cred.uid;
  const pid_t peer_pid = peer_cred.pid;
#else   // __linux__ || __CYGWIN__ || __OpenBSD__
  // getpeereid() gives the uid but not the pid.
  uid_t peer_uid;
  gid_t peer_gid;
  if (getpeereid(socket, &peer_uid, &peer_gid) < 0) {
    LOG(ERROR) << "cannot get peer credential. Not a Unix socket?";
    return false;
  }
  const pid_t peer_pid = 0;
#endif  // !__linux__ && !__CYGWIN__ && !__OpenBSD__

  if (peer_uid != ::geteuid()) {
    LOG(WARNING) << "uid mismatch." << peer_uid << "!=" << ::geteuid();
    return false;
  }

  *pid = peer_pid;
  return true;
}

IPCErrorType SendMessage(int socket, absl::string_view msg,
                         absl::Duration timeout) {
  int offset = 0;
  while (msg.size() != offset) {
    if (IsWriteTimeout(socket, timeout)) {
      LOG(WARNING) << "Write timeout " << timeout;
      return IPC_TIMEOUT_ERROR;
    }
    const ssize_t l =
        ::send(socket, msg.data() + offset, msg.size() - offset, MSG_NOSIGNAL);
    if (l < 0) {
      // An error occurs.
      LOG(ERROR) << "an error occurred during sending \"" << msg.substr(offset)
                 << "\": " << strerror(errno);
      return IPC_WRITE_ERROR;
    }
    offset += l;
  }
  MOZC_VLOG(1) << offset << " bytes sent";
  return IPC_NO_ERROR;
}

IPCErrorType RecvMessage(int socket, std::string *msg, absl::Duration timeout) {
  if (!msg) {
    LOG(WARNING) << "msg is nullptr";
    return IPC_UNKNOWN_ERROR;
  }
  msg->resize(IPC_INITIAL_READ_BUFFER_SIZE);
  ssize_t read_length = 0;
  int offset = 0;
  do {
    if (IsReadTimeout(socket, timeout)) {
      LOG(WARNING) << "Read timeout " << timeout;
      msg->clear();
      return IPC_TIMEOUT_ERROR;
    }
    read_length = ::recv(socket, msg->data() + offset, msg->size() - offset,
                         /* flags */ 0);
    if (read_length < 0) {
      LOG(ERROR) << "an error occurred during recv(): " << strerror(errno);
      msg->clear();
      return IPC_READ_ERROR;
    }
    offset += read_length;
    if (msg->size() == offset) {
      msg->resize(msg->size() * 2);
    }
  } while (read_length != 0);
  MOZC_VLOG(1) << offset << " bytes received";
  msg->resize(offset);
  return IPC_NO_ERROR;
}

void SetCloseOnExecFlag(int fd) {
  int flags = ::fcntl(fd, F_GETFD, 0);
  if (flags < 0) {
    LOG(WARNING) << "fcntl(F_GETFD) for fd " << fd
                 << " failed: " << strerror(errno);
    return;
  }
  flags |= FD_CLOEXEC;
  if (::fcntl(fd, F_SETFD, flags) != 0) {
    LOG(WARNING) << "fcntl(F_SETFD) for fd " << fd
                 << " failed: " << strerror(errno);
  }
}

// Returns true if address is in abstract namespace. See unix(7) on Linux for
// details.
bool IsAbstractSocket(absl::string_view address) {
  return (!address.empty()) && (address[0] == '\0');
}
}  // namespace

// Client
IPCClient::IPCClient(absl::string_view name)
    : socket_(kInvalidSocket),
      connected_(false),
      ipc_path_manager_(nullptr),
      last_ipc_error_(IPC_NO_ERROR) {
  Init(name, "");
}

IPCClient::IPCClient(absl::string_view name,
                     absl::string_view server_path)
    : socket_(kInvalidSocket),
      connected_(false),
      ipc_path_manager_(nullptr),
      last_ipc_error_(IPC_NO_ERROR) {
  Init(name, server_path);
}

void IPCClient::Init(absl::string_view name,
                     absl::string_view server_path) {
  last_ipc_error_ = IPC_NO_CONNECTION;

  // Try twice, because key may be changed.
  IPCPathManager *manager = IPCPathManager::GetIPCPathManager(name);
  if (manager == nullptr) {
    LOG(ERROR) << "IPCPathManager::GetIPCPathManager failed";
    return;
  }

  ipc_path_manager_ = manager;

  for (size_t trial = 0; trial < 2; ++trial) {
    std::string server_address;
    if (!manager->LoadPathName() || !manager->GetPathName(&server_address)) {
      continue;
    }
    sockaddr_un address = {};
    const size_t server_address_length =
        (server_address.size() >= UNIX_PATH_MAX) ? UNIX_PATH_MAX - 1
                                                 : server_address.size();
    if (server_address.size() >= UNIX_PATH_MAX) {
      LOG(WARNING) << "too long path: " << server_address;
    }
    socket_ = socket(PF_UNIX, SOCK_STREAM, 0);
    if (socket_ < 0) {
      LOG(WARNING) << "socket failed: " << strerror(errno);
      continue;
    }
    SetCloseOnExecFlag(socket_);
    address.sun_family = AF_UNIX;
    absl::SNPrintF(address.sun_path, sizeof(address.sun_path), "%s",
                   server_address);
    // sizeof(sun_family) is not the offset of sun_path.  NetBSD's
    // sockaddr_un leads with a one byte sun_len and has a one byte
    // sa_family_t, so adding sizeof(sun_family) is one short there and the
    // last character of the path is cut off.
    const size_t sun_len =
        offsetof(struct sockaddr_un, sun_path) + server_address_length;
    pid_t pid = 0;
    if (::connect(socket_, reinterpret_cast<const sockaddr *>(&address),
                  sun_len) != 0 ||
        !IsPeerValid(socket_, &pid)) {
      if ((errno == ENOTSOCK || errno == ECONNREFUSED) &&
          !IsAbstractSocket(server_address)) {
        // If abstract namepace is not enabled, recreate server_addresss path.
        ::unlink(server_address.c_str());
      }
      LOG(WARNING) << "connect failed: " << strerror(errno);
      connected_ = false;
      manager->Clear();
      continue;
    } else {
      if (!manager->IsValidServer(static_cast<uint32_t>(pid), server_path)) {
        LOG(ERROR) << "Connecting to invalid server";
        last_ipc_error_ = IPC_INVALID_SERVER;
        break;
      }
      last_ipc_error_ = IPC_NO_ERROR;
      connected_ = true;
      break;
    }
  }
}

IPCClient::~IPCClient() {
  if (socket_ != kInvalidSocket) {
    if (::close(socket_) < 0) {
      LOG(WARNING) << "close failed: " << strerror(errno);
    }
    socket_ = kInvalidSocket;
  }
  connected_ = false;
  MOZC_VLOG(1) << "connection closed (IPCClient destructed)";
}

// RPC call
bool IPCClient::Call(absl::string_view request, std::string *response,
                     absl::Duration timeout) {
  if (!connected_) {
    LOG(ERROR) << "Call failed: not connected";
    return false;
  }
  last_ipc_error_ = SendMessage(socket_, request, timeout);
  if (last_ipc_error_ != IPC_NO_ERROR) {
    LOG(ERROR) << "SendMessage failed";
    return false;
  }

  // Half-close the socket so that mozc_server could know the length of the
  // request data. Without this, RecvMessage() in mozc_server would fail with
  // timeout.
  // TODO(yusukes): It would be also possible to modify Send and RecvMessage()
  // so that they send/recv the payload size explicitly together with the actual
  // data. Will revisit later.
  ::shutdown(socket_, SHUT_WR);

  last_ipc_error_ = RecvMessage(socket_, response, timeout);
  if (last_ipc_error_ != IPC_NO_ERROR) {
    LOG(ERROR) << "RecvMessage failed";
    return false;
  }
  MOZC_VLOG(1) << "Call succeeded";
  return true;
}

bool IPCClient::Connected() const { return connected_; }

// Server
IPCServer::IPCServer(absl::string_view name, int32_t num_connections,
                     absl::Duration timeout)
    : name_(name),
      connected_(false),
      socket_(kInvalidSocket),
      timeout_(timeout) {
  IPCPathManager *manager = IPCPathManager::GetIPCPathManager(name);
  if (!manager->CreateNewPathName() && !manager->LoadPathName()) {
    LOG(ERROR) << "Cannot prepare IPC path name";
    return;
  }

  if (!manager->GetPathName(&server_address_)) {
    LOG(ERROR) << "Cannot make IPC path name";
    return;
  }
  DCHECK(!server_address_.empty());
  if (server_address_.size() >= UNIX_PATH_MAX) {
    LOG(WARNING) << "server address is too long";
    return;
  }

  const bool is_file_socket = !IsAbstractSocket(server_address_);
  if (is_file_socket) {
    // Linux does not use files for IPC.
    const std::string dirname = FileUtil::Dirname(server_address_);
    if (absl::Status s = mkdir_p(dirname); !s.ok()) {
      LOG(ERROR) << s << ": Cannot create " << dirname;
    }
  }

  socket_ = ::socket(PF_UNIX, SOCK_STREAM, 0);
  if (socket_ < 0) {
    LOG(WARNING) << "socket failed: " << strerror(errno);
    return;
  }
  SetCloseOnExecFlag(socket_);

  sockaddr_un addr = {};
  addr.sun_family = AF_UNIX;
  absl::SNPrintF(addr.sun_path, sizeof(addr.sun_path), "%s", server_address_);

  int on = 1;
  ::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char *>(&on),
               sizeof(on));
  const size_t sun_len =
      offsetof(struct sockaddr_un, sun_path) + server_address_.size();
  if (is_file_socket) {
    // Linux does not use files for IPC.
    ::chmod(server_address_.c_str(), 0600);
  }
  if (::bind(socket_, reinterpret_cast<sockaddr *>(&addr), sun_len) != 0) {
    // The UNIX domain socket file (server_address_) already exists?
    LOG(FATAL) << "bind() failed: " << strerror(errno);
    return;
  }

  if (::listen(socket_, num_connections) < 0) {
    LOG(FATAL) << "listen() failed: " << strerror(errno);
    return;
  }

  if (!manager->SavePathName()) {
    LOG(ERROR) << "Cannot save IPC path name";
    return;
  }

  connected_ = true;
  MOZC_VLOG(1) << "IPCServer ready";
}

IPCServer::~IPCServer() {
  Terminate();
  ::shutdown(socket_, SHUT_RDWR);
  ::close(socket_);
  if (!IsAbstractSocket(server_address_)) {
    // When abstract namespace is used, unlink() is not necessary.
    ::unlink(server_address_.c_str());
  }
  connected_ = false;
  socket_ = kInvalidSocket;
  MOZC_VLOG(1) << "IPCServer destructed";
}

bool IPCServer::Connected() const { return connected_; }

void IPCServer::Loop() {
  // The most portable and straightforward single-thread server
  bool error = false;
  pid_t pid = 0;
  std::string request;
  std::string response;
  while (!error && !terminate_.HasBeenNotified()) {
    const int new_sock = ::accept(socket_, nullptr, nullptr);
    if (new_sock < 0) {
      LOG(FATAL) << "accept() failed: " << strerror(errno);
      return;
    }
    if (!IsPeerValid(new_sock, &pid)) {
      continue;
    }

    if (RecvMessage(new_sock, &request, timeout_) != IPC_NO_ERROR) {
      LOG(WARNING) << "RecvMessage() failed";
      ::close(new_sock);
      continue;
    }

    if (!Process(request, &response)) {
      LOG(WARNING) << "Process() failed";
      ::close(new_sock);
      error = true;
      continue;
    }

    if (response.empty()) {
      LOG(WARNING) << "response is empty";
      ::close(new_sock);
      continue;
    }

    if (SendMessage(new_sock, response, timeout_) != IPC_NO_ERROR) {
      LOG(WARNING) << "SendMessage() failed";
    }
    ::close(new_sock);
  }

  ::shutdown(socket_, SHUT_RDWR);
  ::close(socket_);
  if (!IsAbstractSocket(server_address_)) {
    // When abstract namespace is used, unlink() is not necessary.
    ::unlink(server_address_.c_str());
  }
  connected_ = false;
  socket_ = kInvalidSocket;
}

void IPCServer::Terminate() {
  if (server_thread_ != nullptr) {
    terminate_.Notify();
    server_thread_->Join();
  }
}

}  // namespace mozc
