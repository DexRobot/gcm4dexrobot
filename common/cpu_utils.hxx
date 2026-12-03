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

#pragma once

#include <atomic>

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#elif defined(_M_ARM64)
#include <intrin.h>
#endif

namespace DexRobot
{

// Architecture hint for a spin-wait loop. It does not yield to the
// scheduler: x86 emits PAUSE, AArch64 emits YIELD.
inline void cpuRelax() noexcept
{
#if defined(_M_X64) || defined(__x86_64__)
    _mm_pause();
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#elif defined(_M_ARM64)
    __yield();
#else
    std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

}
