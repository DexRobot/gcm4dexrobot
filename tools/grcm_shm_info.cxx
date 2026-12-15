/**
 * Copyright (C) 2025 - 2027 DexRobot CO., LTD. China
 *
 * This software is dual-licensed under GPLv3 and a commercial
 * license. See the file LICENSE.md distributed with this software for
 * full license information.
 *
 * Date: Oct 23rd, 2026
 * Author: Zuo, Ruoyu
 *
 **/

// Prints the SysV key and shmid of the running GRCM shared-memory segment.
//
// It either scans the kernel's shared memory table (/proc/sysvipc/shm) and
// validates each segment by its public prefix, or looks up the fixed key
// with shmget().
//
// Usage:
//   grcm_shm_info                 scan all GRCM segments
//   grcm_shm_info --key 0x6E406BC0
//   grcm_shm_info --verbose

#include "GCMServerRWMem.hxx"

#include <sys/ipc.h>
#include <sys/shm.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace
{

void printEntry(const key_t key, const int shmid, const bool verbose)
{
    std::printf("key=0x%08X shmid=%d", static_cast<unsigned>(key), shmid);

    if (verbose)
    {
        shmid_ds status{};
        if (::shmctl(shmid, IPC_STAT, &status) == 0)
        {
            std::printf(" size=%zu owner=%u nattch=%lu mode=%03o",
                        static_cast<size_t>(status.shm_segsz),
                        static_cast<unsigned>(status.shm_perm.uid),
                        static_cast<unsigned long>(status.shm_nattch),
                        static_cast<unsigned>(status.shm_perm.mode & 0777));
        }

    }

    std::printf("\n");
}

bool scanSegments(const bool verbose)
{
    std::ifstream table("/proc/sysvipc/shm");
    if (!table)
    {
        std::fprintf(stderr, "cannot open /proc/sysvipc/shm: %s\n", std::strerror(errno));
        return false;
    }

    std::string line;
    std::getline(table, line); // column header

    bool found = false;

    while (std::getline(table, line))
    {
        std::istringstream row(line);

        unsigned long key = 0;
        int shmid = 0;

        if (!(row >> key >> shmid))
        {
            continue;
        }

        if (!DexRobot::GCMServerRWMem::probeSegment(shmid))
        {
            continue;
        }

        printEntry(static_cast<key_t>(key), shmid, verbose);
        found = true;
    }

    return found;
}

bool lookupKey(const unsigned long keyValue, const bool verbose)
{
    const key_t key = static_cast<key_t>(keyValue);

    const int shmid = ::shmget(key, 0, 0);
    if (shmid < 0)
    {
        return false;
    }

    if (!DexRobot::GCMServerRWMem::probeSegment(shmid))
    {
        return false;
    }

    printEntry(key, shmid, verbose);
    return true;
}

void printUsage(const char *program)
{
    std::printf("Usage: %s [options]\n"
                "  --key <key>   look up a specific SysV key (decimal or 0x...);\n"
                "                default is to scan /proc/sysvipc/shm\n"
                "  --verbose     also print size, owner, attach count and mode\n"
                "  -h, --help    show this help\n",
                program);
}

} // namespace

int main(int argc, char **argv)
{
    bool verbose = false;
    bool haveKey = false;
    unsigned long key = static_cast<unsigned>(DexRobot::GCMServerRWMem::DEFAULT_KEY);

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];

        if (arg == "--key" && i + 1 < argc)
        {
            char *end = nullptr;
            key = std::strtoul(argv[++i], &end, 0);
            if (end == argv[i] || *end != '\0')
            {
                std::fprintf(stderr, "invalid key '%s'\n", argv[i]);
                return 2;
            }

            haveKey = true;
        }
        else if (arg == "--verbose")
        {
            verbose = true;
        }
        else if (arg == "-h" || arg == "--help")
        {
            printUsage(argv[0]);
            return 0;
        }
        else
        {
            printUsage(argv[0]);
            return 2;
        }

    }

    const bool found = haveKey ? lookupKey(key, verbose) : scanSegments(verbose);

    if (!found)
    {
        std::fprintf(stderr, "no GCM shared-memory segment found\n");
        return 1;
    }

    return 0;
}
