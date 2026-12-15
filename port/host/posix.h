// POSIX / libc layer (posix.c, cstdio.c).
#pragma once
#include "rt_host.h"
void posix_init(void);                 // bind thread/time/file/misc imports
void cstdio_init(void);                // bind stdio and printf/scanf family
void posix_set_root(const char *root); // host folder that holds the guest's absolute paths
int posix_pipe_readable(int fd);
u32 posix_tid(void);
void posix_host_path(const char *guest_path, char *out, size_t n);     // writable (upper) path
// Read-only lower layer under the root (the Switch title's RomFS: seeded content). Reads fall back to it when
// the upper layer lacks a path; writes stay in the upper layer (files are copied up first when modified).
void posix_set_lower(const char *root);
void posix_read_path(const char *guest_path, char *out, size_t n);     // upper if it exists there, else lower
void posix_copy_up(const char *guest_path);                            // lower-only file -> upper copy
void posix_mkdirs_for(const char *host_path);
void posix_note_fd(int fd, const char *host_path);   // remember an fd's file (read-only mmap cache); NULL forgets
void posix_map_invalidate(const char *host_path);
void posix_note_read(u64 ns, u32 bytes);
void posix_upper_added(const char *host_path);     // a file or directory was created in the writable layer             // a file read, for ABGO_TRACE_HITCH    // the file changes: drop its cached mappings
