/**
* SPDX-License-Identifier: Apache-2.0
* Licensing notice updated December 3, 2026: Apache-2.0 client SDK scope.
* Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
*     https://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*
* See LICENSE.md for project scope and LICENSES/Apache-2.0.txt for the text.
*
* Date: Dec 1st, 2026
* Author: Zuo, Ruoyu
*
**/

#pragma once

#ifndef _WIN32
#include <pthread.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#include <sddl.h>
#include <cstdlib>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <random>

using key_t = int32_t;
using pid_t = int;

inline int geteuid() { return 0; }
inline int kill(int pid, int) {
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (!p) { errno = GetLastError() == ERROR_ACCESS_DENIED ? EPERM : ESRCH; return -1; }
    const bool alive = WaitForSingleObject(p, 0) == WAIT_TIMEOUT;
    CloseHandle(p);
    if (!alive) errno = ESRCH;
    return alive ? 0 : -1;
}

// Store identifiers, never process-local HANDLEs, in shared memory.
struct pthread_mutex_t { uint64_t id[2]{}; };
using pthread_mutexattr_t = int;
constexpr int PTHREAD_PROCESS_SHARED = 1, PTHREAD_MUTEX_ROBUST = 2, PTHREAD_PRIO_INHERIT = 3;
inline int pthread_mutexattr_init(int *a) { *a = 0; return 0; }
inline int pthread_mutexattr_destroy(int *) { return 0; }
inline int pthread_mutexattr_setpshared(int *, int) { return 0; }
inline int pthread_mutexattr_setrobust(int *, int) { return 0; }
inline int pthread_mutexattr_setprotocol(int *, int) { return 0; }
namespace grcm_win {
inline SECURITY_ATTRIBUTES *objectSecurity() {
    static SECURITY_DESCRIPTOR *descriptor = [] {
        SECURITY_DESCRIPTOR *value = nullptr;
        ConvertStringSecurityDescriptorToSecurityDescriptorA(
            "D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;AU)", SDDL_REVISION_1,
            reinterpret_cast<PSECURITY_DESCRIPTOR *>(&value), nullptr);
        return value;
    }();
    static SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    return descriptor ? &attributes : nullptr;
}
inline std::mutex mutex;
inline std::map<std::string, HANDLE> locks;
inline std::string mutexName(const pthread_mutex_t *m) {
    return "Global\\DexRobot.Mutex." + std::to_string(m->id[0]) + "." + std::to_string(m->id[1]);
}
inline HANDLE mutexHandle(const pthread_mutex_t *m) {
    std::lock_guard guard(mutex);
    auto &h = locks[mutexName(m)];
    if (!h) h = CreateMutexA(objectSecurity(), FALSE, mutexName(m).c_str());
    return h;
}
}
inline int pthread_mutex_init(pthread_mutex_t *m, const int *) {
    // Random IDs remain unique across modules and rapid topology rebuilds.
    try {
        std::random_device random;
        for (auto &id : m->id) id = (uint64_t(random()) << 32) | random();
    } catch (...) { return EINVAL; }
    return grcm_win::mutexHandle(m) ? 0 : EINVAL;
}
inline int pthread_mutex_lock(pthread_mutex_t *m) {
    HANDLE h = grcm_win::mutexHandle(m);
    if (!h) return EINVAL;
    const DWORD rc = WaitForSingleObject(h, INFINITE);
    return rc == WAIT_OBJECT_0 ? 0 : rc == WAIT_ABANDONED ? EOWNERDEAD : EINVAL;
}
inline int pthread_mutex_unlock(pthread_mutex_t *m) { return ReleaseMutex(grcm_win::mutexHandle(m)) ? 0 : EINVAL; }
inline int pthread_mutex_consistent(pthread_mutex_t *) { return 0; }
inline int pthread_mutex_destroy(pthread_mutex_t *m) {
    std::lock_guard guard(grcm_win::mutex);
    auto it = grcm_win::locks.find(grcm_win::mutexName(m));
    if (it != grcm_win::locks.end()) { CloseHandle(it->second); grcm_win::locks.erase(it); }
    return 0;
}

constexpr int IPC_CREAT=01000, IPC_EXCL=02000, IPC_STAT=1, IPC_SET=2, IPC_RMID=3, SHM_RDONLY=010000;
struct shmid_ds { size_t shm_segsz{}; struct { int mode{}; } shm_perm; };
namespace grcm_win {
struct Segment { std::string name; HANDLE pending{}; };
inline std::map<int, Segment> segments;
struct View { void *base; HANDLE handle; };
inline std::map<const void *, View> views;
inline int nextId = 0;
struct Cleanup {
    ~Cleanup() {
        for (auto &[data, view] : views) { UnmapViewOfFile(view.base); CloseHandle(view.handle); }
        for (auto &[id, segment] : segments) if (segment.pending) CloseHandle(segment.pending);
        for (auto &[name, handle] : locks) if (handle) CloseHandle(handle);
    }
};
inline Cleanup cleanup;
inline std::string segmentName(key_t key) { return "Local\\DexRobot.Shm." + std::to_string(uint32_t(key)); }
}
inline int shmget(key_t key, size_t size, int flags) {
    std::lock_guard guard(grcm_win::mutex);
    auto name = grcm_win::segmentName(key);
    const char *scope = std::getenv("GCM4DR_SERVICE_IPC");
    if (scope && std::string(scope) == "1") name.replace(0, 5, "Global");
    else if (!(flags & IPC_CREAT)) {
        auto globalName = name; globalName.replace(0, 5, "Global");
        HANDLE global = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, globalName.c_str());
        if (global) { CloseHandle(global); name = globalName; }
    }
    HANDLE h;
    if (flags & IPC_CREAT) {
        const uint64_t total = size + 64;
        h = CreateFileMappingA(INVALID_HANDLE_VALUE, grcm_win::objectSecurity(), PAGE_READWRITE, DWORD(total >> 32), DWORD(total), name.c_str());
        const DWORD error = GetLastError();
        if (h && error == ERROR_ALREADY_EXISTS && (flags & IPC_EXCL)) { CloseHandle(h); errno=EEXIST; return -1; }
        if (h && error != ERROR_ALREADY_EXISTS) {
            void *v = MapViewOfFile(h, FILE_MAP_WRITE, 0, 0, 64);
            if (!v) { CloseHandle(h); errno=ENOMEM; return -1; }
            *static_cast<uint64_t *>(v) = size;
            UnmapViewOfFile(v);
        }
    } else h = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
    if (!h) { errno=ENOENT; return -1; }
    // Reuse metadata on repeated registry snapshots instead of growing forever.
    for (auto &[id, entry] : grcm_win::segments) {
        if (entry.name == name) {
            if (entry.pending) CloseHandle(h);
            else entry.pending = h;
            return id;
        }
    }
    const int id = ++grcm_win::nextId;
    grcm_win::segments.emplace(id, grcm_win::Segment{name,h});
    return id;
}
inline void *shmat(int id, const void *, int flags) {
    std::lock_guard guard(grcm_win::mutex);
    auto it = grcm_win::segments.find(id);
    if (it == grcm_win::segments.end()) { errno=EINVAL; return reinterpret_cast<void *>(-1); }
    auto &s = it->second;
    HANDLE h = s.pending ? s.pending : OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, s.name.c_str());
    void *v = h ? MapViewOfFile(h, (flags & SHM_RDONLY) ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS, 0, 0, 0) : nullptr;
    s.pending = nullptr;
    if (!v && h) CloseHandle(h);
    if (!v) { errno=EINVAL; return reinterpret_cast<void *>(-1); }
    void *data = static_cast<char *>(v)+64;
    grcm_win::views[data]={v,h};
    return data;
}
inline int shmdt(const void *data) {
    std::lock_guard guard(grcm_win::mutex);
    auto it=grcm_win::views.find(data);
    if (it==grcm_win::views.end()) { errno=EINVAL; return -1; }
    UnmapViewOfFile(it->second.base); CloseHandle(it->second.handle); grcm_win::views.erase(it); return 0;
}
inline int shmctl(int id, int command, shmid_ds *status) {
    std::lock_guard guard(grcm_win::mutex);
    auto it=grcm_win::segments.find(id);
    if (it==grcm_win::segments.end()) { errno=EINVAL; return -1; }
    if (command==IPC_RMID) {
        if (it->second.pending) CloseHandle(it->second.pending);
        grcm_win::segments.erase(it); return 0;
    }
    if (command==IPC_SET) return 0; // Access is controlled by Windows object ACLs.
    HANDLE h=it->second.pending ? it->second.pending : OpenFileMappingA(FILE_MAP_READ,FALSE,it->second.name.c_str());
    void *v=h ? MapViewOfFile(h,FILE_MAP_READ,0,0,64) : nullptr;
    if (h && h!=it->second.pending) CloseHandle(h);
    if (!v) { errno=EINVAL; return -1; }
    status->shm_segsz=*static_cast<const uint64_t *>(v); UnmapViewOfFile(v); return 0;
}
#endif
