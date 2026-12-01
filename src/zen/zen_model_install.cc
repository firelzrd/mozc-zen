// Copyright 2026, Masahito Suzuki.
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
//     * Neither the name of the copyright holder nor the names of its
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



#include "zen/zen_model_install.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

#include "zen/zen_downloads.h"

#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#pragma comment(lib, "advapi32.lib")
#else  // _WIN32
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <random>
#endif  // _WIN32

namespace mozc {
namespace zen {

// SHA-256 ---------------------------------------------------------------

namespace {

constexpr uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

inline uint32_t Rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

}  // namespace

Sha256::Sha256()
    : state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f,
             0x9b05688c, 0x1f83d9ab, 0x5be0cd19} {}

void Sha256::Block(const uint8_t* p) {
  uint32_t w[64];
  for (int i = 0; i < 16; ++i) {
    w[i] = (uint32_t{p[4 * i]} << 24) | (uint32_t{p[4 * i + 1]} << 16) |
           (uint32_t{p[4 * i + 2]} << 8) | uint32_t{p[4 * i + 3]};
  }
  for (int i = 16; i < 64; ++i) {
    const uint32_t s0 =
        Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 =
        Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3],
           e = state_[4], f = state_[5], g = state_[6], h = state_[7];
  for (int i = 0; i < 64; ++i) {
    const uint32_t t1 = h + (Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25)) +
                        ((e & f) ^ (~e & g)) + kSha256K[i] + w[i];
    const uint32_t t2 = (Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22)) +
                        ((a & b) ^ (a & c) ^ (b & c));
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  state_[0] += a;
  state_[1] += b;
  state_[2] += c;
  state_[3] += d;
  state_[4] += e;
  state_[5] += f;
  state_[6] += g;
  state_[7] += h;
}

void Sha256::Update(const void* data, size_t size) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  length_ += size;
  if (buffered_ > 0) {
    const size_t n = std::min(size, sizeof(buffer_) - buffered_);
    std::memcpy(buffer_ + buffered_, p, n);
    buffered_ += n;
    p += n;
    size -= n;
    if (buffered_ < sizeof(buffer_)) return;
    Block(buffer_);
    buffered_ = 0;
  }
  for (; size >= 64; p += 64, size -= 64) Block(p);
  std::memcpy(buffer_, p, size);
  buffered_ = size;
}

std::string Sha256::HexDigest() {
  const uint64_t bits = length_ * 8;
  const uint8_t pad = 0x80;
  Update(&pad, 1);
  const uint8_t zero = 0;
  while (buffered_ != 56) Update(&zero, 1);
  uint8_t tail[8];
  for (int i = 0; i < 8; ++i) tail[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
  Update(tail, 8);
  std::string hex;
  char digits[9];
  for (uint32_t s : state_) {
    std::snprintf(digits, sizeof(digits), "%08x", s);
    hex += digits;
  }
  return hex;
}

// Installing and removing ---------------------------------------------

namespace {

constexpr size_t kCopyBuffer = 1 << 20;

// Leftovers of an interrupted install: ".<name>.<suffix>.tmp".
std::string TempPrefix(const ZenModelFile& model) {
  return std::string(".") + model.name + ".";
}

bool IsTempName(const std::string& file, const ZenModelFile& model) {
  const std::string prefix = TempPrefix(model);
  return file.size() > prefix.size() + 4 && file.starts_with(prefix) &&
         file.ends_with(".tmp");
}

ModelHelperResult Fail(ModelHelperResult result, std::string* error,
                       const std::string& message) {
  if (error) *error = message;
  return result;
}

}  // namespace

#ifdef _WIN32

namespace {

std::wstring Wide(const std::string& utf8) {
  if (utf8.empty()) return std::wstring();
  const int size = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                         static_cast<int>(utf8.size()),
                                         nullptr, 0);
  std::wstring wide(size, L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                        wide.data(), size);
  return wide;
}

std::string Narrow(const std::wstring& wide) {
  if (wide.empty()) return std::string();
  const int size = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                         static_cast<int>(wide.size()),
                                         nullptr, 0, nullptr, nullptr);
  std::string utf8(size, '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        utf8.data(), size, nullptr, nullptr);
  return utf8;
}

std::string LastError(const std::string& what) {
  return what + " (error " + std::to_string(::GetLastError()) + ")";
}

// SYSTEM and the administrators: full control; the users: read and execute.
// Protected: nothing inherited from ProgramData, where every user may create
// files.
constexpr wchar_t kDirSddl[] =
    L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)";

bool IsLinkOrNotDirectory(const std::wstring& path) {
  const DWORD attributes = ::GetFileAttributesW(path.c_str());
  return attributes == INVALID_FILE_ATTRIBUTES ||
         !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
         (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

// Creates the directory (privileged: with kDirSddl), or checks the existing
// one: a real directory, owned (privileged) by the administrators or SYSTEM,
// whose permissions are then set to kDirSddl's.
ModelHelperResult EnsureDir(const std::wstring& dir, std::string* error) {
  const bool privileged = ModelHelperIsPrivileged();
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (privileged && !::ConvertStringSecurityDescriptorToSecurityDescriptorW(
                        kDirSddl, SDDL_REVISION_1, &sd, nullptr)) {
    return Fail(kModelHelperIoError, error, LastError("security descriptor"));
  }
  SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
  ModelHelperResult result = kModelHelperOk;
  if (!::CreateDirectoryW(dir.c_str(), privileged ? &sa : nullptr)) {
    if (::GetLastError() != ERROR_ALREADY_EXISTS) {
      result = Fail(kModelHelperIoError, error, LastError("create directory"));
    } else if (IsLinkOrNotDirectory(dir)) {
      result = Fail(kModelHelperUnsafeDirectory, error,
                    "not a directory, or a link");
    } else if (privileged) {
      PSID owner = nullptr;
      PSECURITY_DESCRIPTOR existing = nullptr;
      if (::GetNamedSecurityInfoW(dir.c_str(), SE_FILE_OBJECT,
                                  OWNER_SECURITY_INFORMATION, &owner, nullptr,
                                  nullptr, nullptr,
                                  &existing) != ERROR_SUCCESS ||
          !(::IsWellKnownSid(owner, WinBuiltinAdministratorsSid) ||
            ::IsWellKnownSid(owner, WinLocalSystemSid))) {
        result = Fail(kModelHelperUnsafeDirectory, error,
                      "the directory is not owned by the administrators");
      } else {
        PACL dacl = nullptr;
        BOOL present = FALSE, defaulted = FALSE;
        if (!::GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) ||
            ::SetNamedSecurityInfoW(
                const_cast<wchar_t*>(dir.c_str()), SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                nullptr, nullptr, dacl, nullptr) != ERROR_SUCCESS) {
          result = Fail(kModelHelperIoError, error, "set the permissions");
        }
      }
      ::LocalFree(existing);
    }
  }
  ::LocalFree(sd);
  return result;
}

void RemoveTemps(const std::wstring& dir, const ZenModelFile& model) {
  WIN32_FIND_DATAW found;
  const std::wstring pattern = dir + L"\\" + Wide(TempPrefix(model)) + L"*";
  HANDLE find = ::FindFirstFileW(pattern.c_str(), &found);
  if (find == INVALID_HANDLE_VALUE) return;
  do {
    if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
        IsTempName(Narrow(found.cFileName), model)) {
      ::DeleteFileW((dir + L"\\" + found.cFileName).c_str());
    }
  } while (::FindNextFileW(find, &found));
  ::FindClose(find);
}

}  // namespace

bool ModelHelperIsPrivileged() {
  BYTE sid[SECURITY_MAX_SID_SIZE];
  DWORD size = sizeof(sid);
  BOOL member = FALSE;
  return ::CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid,
                              &size) &&
         ::CheckTokenMembership(nullptr, sid, &member) && member;
}

ModelHelperResult InstallModel(const std::string& dir_utf8,
                               const ZenModelFile& model,
                               const std::string& source, std::string* error) {
  const std::wstring dir = Wide(dir_utf8);
  if (const ModelHelperResult r = EnsureDir(dir, error); r != kModelHelperOk) {
    return r;
  }
  HANDLE in = ::CreateFileW(Wide(source).c_str(), GENERIC_READ,
                            FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (in == INVALID_HANDLE_VALUE) {
    return Fail(kModelHelperIoError, error, LastError("open the source"));
  }
  LARGE_INTEGER size;
  if (::GetFileType(in) != FILE_TYPE_DISK || !::GetFileSizeEx(in, &size) ||
      static_cast<uint64_t>(size.QuadPart) != model.size) {
    ::CloseHandle(in);
    return Fail(kModelHelperVerificationFailed, error, "unexpected size");
  }
  const std::wstring temp =
      dir + L"\\" + Wide(TempPrefix(model)) +
      std::to_wstring(::GetCurrentProcessId()) + L"-" +
      std::to_wstring(::GetTickCount64()) + L".tmp";
  HANDLE out = ::CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (out == INVALID_HANDLE_VALUE) {
    ::CloseHandle(in);
    return Fail(kModelHelperIoError, error, LastError("create a file"));
  }
  // The copy is what gets checked (the source may change meanwhile).
  Sha256 sha;
  uint64_t copied = 0;
  std::string buffer(kCopyBuffer, '\0');
  ModelHelperResult result = kModelHelperOk;
  for (;;) {
    DWORD read = 0;
    if (!::ReadFile(in, buffer.data(), static_cast<DWORD>(buffer.size()),
                    &read, nullptr)) {
      result = Fail(kModelHelperIoError, error, LastError("read"));
      break;
    }
    if (read == 0) break;
    copied += read;
    if (copied > model.size) break;
    sha.Update(buffer.data(), read);
    DWORD written = 0;
    if (!::WriteFile(out, buffer.data(), read, &written, nullptr) ||
        written != read) {
      result = Fail(kModelHelperIoError, error, LastError("write"));
      break;
    }
  }
  ::CloseHandle(in);
  if (result == kModelHelperOk &&
      (copied != model.size || sha.HexDigest() != model.sha256)) {
    result = Fail(kModelHelperVerificationFailed, error,
                  "the file is not the expected one (SHA-256)");
  }
  if (result == kModelHelperOk && !::FlushFileBuffers(out)) {
    result = Fail(kModelHelperIoError, error, LastError("flush"));
  }
  ::CloseHandle(out);
  const std::wstring target = dir + L"\\" + Wide(model.name);
  if (result == kModelHelperOk &&
      !::MoveFileExW(temp.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    result = Fail(kModelHelperIoError, error, LastError("put in place"));
  }
  if (result != kModelHelperOk) ::DeleteFileW(temp.c_str());
  return result;
}

ModelHelperResult RemoveModel(const std::string& dir_utf8,
                              const ZenModelFile& model, std::string* error) {
  const std::wstring dir = Wide(dir_utf8);
  const DWORD attributes = ::GetFileAttributesW(dir.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) return kModelHelperOk;
  if (IsLinkOrNotDirectory(dir)) {
    return Fail(kModelHelperUnsafeDirectory, error,
                "not a directory, or a link");
  }
  ModelHelperResult result = kModelHelperOk;
  const std::wstring target = dir + L"\\" + Wide(model.name);
  if (!::DeleteFileW(target.c_str())) {
    const DWORD e = ::GetLastError();
    if (e == ERROR_ACCESS_DENIED || e == ERROR_SHARING_VIOLATION) {
      // Mapped by the input method: deleted when Windows restarts.
      result = ::MoveFileExW(target.c_str(), nullptr,
                             MOVEFILE_DELAY_UNTIL_REBOOT)
                   ? kModelHelperRemovedAtRestart
                   : Fail(kModelHelperIoError, error, LastError("delete"));
    } else if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) {
      result = Fail(kModelHelperIoError, error, LastError("delete"));
    }
  }
  RemoveTemps(dir, model);
  ::RemoveDirectoryW(dir.c_str());  // only when empty
  return result;
}

ModelHelperResult PurgeDownloads(const std::string& dir_utf8,
                                 std::string* error) {
  const std::wstring dir = Wide(dir_utf8);
  const DWORD attributes = ::GetFileAttributesW(dir.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES) return kModelHelperOk;
  if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
    // A link: removed, not followed.
    return ::RemoveDirectoryW(dir.c_str()) || ::DeleteFileW(dir.c_str())
               ? kModelHelperOk
               : Fail(kModelHelperIoError, error, LastError("remove"));
  }
  std::error_code ec;
  std::filesystem::remove_all(std::filesystem::path(dir), ec);
  return ec ? Fail(kModelHelperIoError, error, ec.message()) : kModelHelperOk;
}

#else  // _WIN32

namespace {

std::string Errno(const std::string& what) {
  return what + ": " + std::strerror(errno);
}

class Fd {
 public:
  explicit Fd(int fd) : fd_(fd) {}
  ~Fd() {
    if (fd_ >= 0) ::close(fd_);
  }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  int get() const { return fd_; }
  int release() {
    const int fd = fd_;
    fd_ = -1;
    return fd;
  }

 private:
  int fd_;
};

// Opens the directory without following a link, and checks that it is
// owned by this user (root, when privileged) and writable by nobody else.
int OpenDir(const std::string& dir, ModelHelperResult* result,
            std::string* error) {
  const int fd =
      ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    *result = errno == ELOOP || errno == ENOTDIR
                  ? Fail(kModelHelperUnsafeDirectory, error,
                         "not a directory, or a link")
                  : Fail(kModelHelperIoError, error, Errno("open " + dir));
    return -1;
  }
  struct stat st;
  if (::fstat(fd, &st) != 0 || st.st_uid != ::geteuid() ||
      (st.st_mode & (S_IWGRP | S_IWOTH))) {
    ::close(fd);
    *result = Fail(kModelHelperUnsafeDirectory, error,
                   dir + " is not owned by " +
                       (::geteuid() == 0 ? "root" : "this user") +
                       " or is writable by others");
    return -1;
  }
  *result = kModelHelperOk;
  return fd;
}

void RemoveTemps(int dir_fd, const ZenModelFile& model) {
  const int fd = ::dup(dir_fd);
  if (fd < 0) return;
  DIR* d = ::fdopendir(fd);
  if (d == nullptr) {
    ::close(fd);
    return;
  }
  while (const dirent* entry = ::readdir(d)) {
    if (IsTempName(entry->d_name, model)) {
      ::unlinkat(dir_fd, entry->d_name, 0);
    }
  }
  ::closedir(d);
}

}  // namespace

bool ModelHelperIsPrivileged() { return ::geteuid() == 0; }

ModelHelperResult InstallModel(const std::string& dir,
                               const ZenModelFile& model,
                               const std::string& source, std::string* error) {
  if (::mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
    return Fail(kModelHelperIoError, error, Errno("create " + dir));
  }
  ModelHelperResult result;
  Fd dir_fd(OpenDir(dir, &result, error));
  if (dir_fd.get() < 0) return result;
  // Readable by everyone, whatever the umask was.
  if (::fchmod(dir_fd.get(), 0755) != 0) {
    return Fail(kModelHelperIoError, error, Errno("chmod " + dir));
  }

  // Not blocking on a FIFO; only a regular file of the right size.
  Fd in(::open(source.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
  if (in.get() < 0) {
    return Fail(kModelHelperIoError, error, Errno("open " + source));
  }
  struct stat st;
  if (::fstat(in.get(), &st) != 0 || !S_ISREG(st.st_mode) ||
      static_cast<uint64_t>(st.st_size) != model.size) {
    return Fail(kModelHelperVerificationFailed, error,
                "not a regular file of the expected size");
  }
  std::string temp;
  int out_fd = -1;
  std::random_device random;
  for (int i = 0; i < 100 && out_fd < 0; ++i) {
    temp = TempPrefix(model) + std::to_string(random()) + ".tmp";
    out_fd = ::openat(dir_fd.get(), temp.c_str(),
                      O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                      0600);
    if (out_fd < 0 && errno != EEXIST) break;
  }
  if (out_fd < 0) return Fail(kModelHelperIoError, error, Errno("create"));
  Fd out(out_fd);

  // The copy is what gets checked (the source may change meanwhile).
  Sha256 sha;
  uint64_t copied = 0;
  std::string buffer(kCopyBuffer, '\0');
  result = kModelHelperOk;
  for (;;) {
    const ssize_t n = ::read(in.get(), buffer.data(), buffer.size());
    if (n < 0) {
      if (errno == EINTR) continue;
      result = Fail(kModelHelperIoError, error, Errno("read"));
      break;
    }
    if (n == 0) break;
    copied += n;
    if (copied > model.size) break;
    sha.Update(buffer.data(), n);
    for (ssize_t done = 0; done < n;) {
      const ssize_t w = ::write(out.get(), buffer.data() + done, n - done);
      if (w < 0 && errno == EINTR) continue;
      if (w <= 0) {
        result = Fail(kModelHelperIoError, error, Errno("write"));
        break;
      }
      done += w;
    }
    if (result != kModelHelperOk) break;
  }
  if (result == kModelHelperOk &&
      (copied != model.size || sha.HexDigest() != model.sha256)) {
    result = Fail(kModelHelperVerificationFailed, error,
                  "the file is not the expected one (SHA-256)");
  }
  if (result == kModelHelperOk &&
      (::fchmod(out.get(), 0644) != 0 || ::fsync(out.get()) != 0)) {
    result = Fail(kModelHelperIoError, error, Errno("finish"));
  }
  if (result == kModelHelperOk &&
      ::renameat(dir_fd.get(), temp.c_str(), dir_fd.get(), model.name) != 0) {
    result = Fail(kModelHelperIoError, error, Errno("put in place"));
  }
  if (result != kModelHelperOk) {
    ::unlinkat(dir_fd.get(), temp.c_str(), 0);
    return result;
  }
  ::fsync(dir_fd.get());
  return kModelHelperOk;
}

ModelHelperResult RemoveModel(const std::string& dir,
                              const ZenModelFile& model, std::string* error) {
  struct stat st;
  if (::lstat(dir.c_str(), &st) != 0 && errno == ENOENT) return kModelHelperOk;
  ModelHelperResult result;
  Fd dir_fd(OpenDir(dir, &result, error));
  if (dir_fd.get() < 0) return result;
  if (::unlinkat(dir_fd.get(), model.name, 0) != 0 && errno != ENOENT) {
    result = Fail(kModelHelperIoError, error, Errno("delete"));
  }
  RemoveTemps(dir_fd.get(), model);
  ::rmdir(dir.c_str());  // only when empty
  return result;
}

ModelHelperResult PurgeDownloads(const std::string& dir, std::string* error) {
  // remove_all removes a link itself, and does not follow links inside.
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  return ec ? Fail(kModelHelperIoError, error, ec.message()) : kModelHelperOk;
}

#endif  // _WIN32

std::string ModelHelperDir() {
  return ModelHelperIsPrivileged() ? ZenSystemDownloadDir() : ZenDownloadDir();
}

}  // namespace zen
}  // namespace mozc
