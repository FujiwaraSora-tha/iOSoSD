// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Small files read without stdio (sd680). bionic's fopen and fclose take one process-wide
// lock (__stdio_mutex) for the list of open FILEs. A guest fork copies only the forking
// thread: when another thread of the parent was between fopen and fclose (a Mach host
// statistics call reading /proc/meminfo, say), the child inherits that lock held, and its
// first fopen waits forever. On a Snapdragon 680 launchd's children (mobile_obliteration,
// xpcproxy) hung there at boot. open, read and close take no lock of the process.

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>

namespace idroid::rawfile {

// Reads at most cap - 1 bytes of path into buf and ends them with a NUL. Returns the count,
// or -1 when the file cannot be opened (buf is then the empty string).
inline long read(const char* path, char* buf, size_t cap) {
  if (cap) buf[0] = 0;
  const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  size_t got = 0;
  while (got + 1 < cap) {
    const ssize_t n = ::read(fd, buf + got, cap - 1 - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    got += static_cast<size_t>(n);
  }
  ::close(fd);
  if (cap) buf[got] = 0;
  return static_cast<long>(got);
}

// The next line of a NUL-ended buffer, as fgets gives it: copied into line (at most cap - 1
// bytes, the newline kept), *pos advanced past it. False at the end.
inline bool next_line(const char* buf, size_t* pos, char* line, size_t cap) {
  if (!buf[*pos] || !cap) return false;
  const char* start = buf + *pos;
  const char* nl = strchr(start, '\n');
  size_t len = nl ? static_cast<size_t>(nl - start) + 1 : strlen(start);
  *pos += len;
  if (len > cap - 1) len = cap - 1;
  memcpy(line, start, len);
  line[len] = 0;
  return true;
}

// Writes len bytes to path, created or truncated. False when not all were written.
inline bool write(const char* path, const char* data, size_t len) {
  const int fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) return false;
  size_t done = 0;
  while (done < len) {
    const ssize_t n = ::write(fd, data + done, len - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    done += static_cast<size_t>(n);
  }
  const bool ok = ::close(fd) == 0 && done == len;
  return ok;
}

}  // namespace idroid::rawfile
