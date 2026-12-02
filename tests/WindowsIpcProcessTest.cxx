/**
* This software is dual-licensed under GPLv3 and a commercial
* license. See the file LICENSE.md distributed with this software for
* full license information.
*
* Date: Dec 1st, 2026
* Author: Zuo, Ruoyu
*
**/

#include "GCMServerRWMem.hxx"
#include "GrcmRegistry.hxx"
#include "grcm_ipc.h"

#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {
constexpr key_t key = 0x57545043;
constexpr key_t mutexKey = 0x57544d58;

bool child(const char *mode) {
    char executable[MAX_PATH]{};
    GetModuleFileNameA(nullptr, executable, MAX_PATH);
    std::string command = std::string("\"") + executable + "\" " + mode;
    STARTUPINFOA startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return false;
    CloseHandle(process.hThread);
    const DWORD wait = WaitForSingleObject(process.hProcess, 15000);
    if (wait != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 99);
    DWORD code = 99; GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    return wait == WAIT_OBJECT_0 && code == 0;
}
}

int main(int argc, char **argv) {
    using DexRobot::GCMServerRWMem;
    if (argc > 1 && std::strcmp(argv[1], "abandon") == 0) {
        int id = shmget(mutexKey, 0, 0);
        if (id < 0) return 1;
        auto *mutex = static_cast<pthread_mutex_t *>(shmat(id, nullptr, 0));
        if (mutex == reinterpret_cast<void *>(-1) || pthread_mutex_lock(mutex) != 0) return 2;
        // Deliberately exit while owning the kernel mutex.
        ExitProcess(0);
    }
    if (argc > 1) {
        grcm_group_info groups[4]{}; size_t count = 0;
        if (grcm_client_list_groups(groups, 4, &count) != GRCM_OK || count != 1 ||
            std::strcmp(groups[0].name, "WindowsTest") != 0) return 3;
        grcm_client_t *client = nullptr;
        if (grcm_client_open_group(&client, "WindowsTest") != GRCM_OK) return 4;
        if (std::strcmp(argv[1], "foe") == 0) {
            const char image[] = "Windows firmware transport test";
            const auto rc = grcm_client_foe_write(client, 1, 0, nullptr, image, sizeof(image),
                                                   5000, nullptr, nullptr, nullptr);
            grcm_client_close(client);
            return rc == GRCM_OK ? 0 : 15;
        }
        DWORD before = 0, after = 0;
        GetProcessHandleCount(GetCurrentProcess(), &before);
        for (int i = 0; i < 200; ++i)
            if (grcm_client_list_groups(groups, 4, &count) != GRCM_OK) return 16;
        GetProcessHandleCount(GetCurrentProcess(), &after);
        if (after > before + 2) return 17;
        grcm_pdo_frame frame{};
        bool ok = grcm_client_pdo_latest(client, &frame) == GRCM_OK &&
                  frame.input_length == 1 && frame.inputs[0] == 42;
        grcm_pdo_output output{}; output.output_length = 1; output.outputs[0] = 77;
        ok = ok && grcm_client_pdo_write(client, &output) == GRCM_OK;
        grcm_client_close(client);
        return ok ? 0 : 5;
    }

    GCMServerRWMem::Config config;
    config.pdoQueueDepth = config.pdoOutputQueueDepth = 8;
    config.sdoQueueDepth = config.sdoResponseQueueDepth = 8;
    GCMServerRWMem owner(key, config);
    DexRobot::GrcmRegistry registry;
    if (!owner.open(true) || !registry.open(true)) return 6;
    const uint8_t input = 42;
    if (!owner.publishPdo(1, 1, &input, 1, nullptr, 0) ||
        !registry.publish("WindowsTest", key, owner.segmentSize(), GCMServerRWMem::LAYOUT_VERSION)) return 7;
    for (int i = 0; i < 3; ++i) {
        if (!child("client")) return 8;
        GCMServerRWMem::PdoOutputFrame output{};
        if (!owner.readPdoOutput(output) || output.outputLength != 1 || output.outputs[0] != 77) return 9;
    }
    bool imageOk = false;
    std::thread firmwareWorker([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        while (std::chrono::steady_clock::now() < deadline) {
            GCMServerRWMem::FoeRequest request{}; uint64_t sequence = 0;
            if (!owner.peekFoe(request, sequence)) { Sleep(1); continue; }
            HANDLE file = CreateFileA(request.source_path, GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, 0, nullptr);
            char data[64]{}; DWORD length = 0;
            imageOk = file != INVALID_HANDLE_VALUE &&
                ReadFile(file, data, sizeof(data), &length, nullptr) &&
                length == request.data_length && std::strcmp(data, "Windows firmware transport test") == 0;
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
            owner.completeFoe(sequence, imageOk ? GRCM_FOE_STATE_DONE : GRCM_FOE_STATE_FAILED,
                              imageOk ? 1 : -1, 0, "test transport");
            return;
        }
    });
    const bool foeOk = child("foe");
    firmwareWorker.join();
    if (!foeOk || !imageOk) return 18;

    GCMServerRWMem contender(key, config);
    if (contender.open(true)) return 10;

    int id = shmget(mutexKey, sizeof(pthread_mutex_t), IPC_CREAT | IPC_EXCL);
    if (id < 0) return 11;
    auto *mutex = static_cast<pthread_mutex_t *>(shmat(id, nullptr, 0));
    if (mutex == reinterpret_cast<void *>(-1) || pthread_mutex_init(mutex, nullptr) != 0) return 12;
    if (!child("abandon") || pthread_mutex_lock(mutex) != EOWNERDEAD) return 13;
    pthread_mutex_consistent(mutex);
    pthread_mutex_unlock(mutex);
    pthread_mutex_destroy(mutex);
    shmdt(mutex); shmctl(id, IPC_RMID, nullptr);
    registry.close(); owner.close();
    GCMServerRWMem restarted(key, config);
    if (!restarted.open(true)) return 14;
    std::puts("Windows IPC: process discovery, PDO exchange, ownership, abandoned mutex and restart passed");
    return 0;
}
