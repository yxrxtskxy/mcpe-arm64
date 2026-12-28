// SPDX-FileCopyrightText: Copyright (c) 2022 merryhime <https://mary.rs>
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#elif defined(__APPLE__)
#    include <TargetConditionals.h>
#    include <libkern/OSCacheControl.h>
#    include <pthread.h>
#    include <sys/mman.h>
#    include <unistd.h>
#else
#    include <sys/mman.h>
#endif

namespace oaknut {

class CodeBlock {
public:
    explicit CodeBlock(std::size_t size)
        : m_size(size)
    {
#if defined(_WIN32)
        m_memory = (std::uint32_t*)VirtualAlloc(nullptr, size, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#elif defined(__APPLE__)
#    if TARGET_OS_IPHONE
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_READ | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
#    else
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE | MAP_JIT, -1, 0);
#    endif
#elif defined(__NetBSD__)
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_MPROTECT(PROT_READ | PROT_WRITE | PROT_EXEC), MAP_ANON | MAP_PRIVATE, -1, 0);
#elif defined(__OpenBSD__)
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_READ | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
#else
        m_memory = (std::uint32_t*)mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
#endif

        if (m_memory == nullptr)
            throw std::bad_alloc{};
    }

    ~CodeBlock()
    {
        if (m_memory == nullptr)
            return;

#if defined(_WIN32)
        VirtualFree((void*)m_memory, 0, MEM_RELEASE);
#else
        munmap(m_memory, m_size);
#endif
    }

    CodeBlock(const CodeBlock&) = delete;
    CodeBlock& operator=(const CodeBlock&) = delete;
    CodeBlock(CodeBlock&&) = delete;
    CodeBlock& operator=(CodeBlock&&) = delete;

    std::uint32_t* ptr() const
    {
        return m_memory;
    }

    void protect()
    {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
        pthread_jit_write_protect_np(1);
#elif defined(__APPLE__) || defined(__NetBSD__) || defined(__OpenBSD__)
        mprotect(m_memory, m_size, PROT_READ | PROT_EXEC);
#endif
    }

    void unprotect()
    {
#if defined(__APPLE__) && !TARGET_OS_IPHONE
        pthread_jit_write_protect_np(0);
#elif defined(__APPLE__) || defined(__NetBSD__) || defined(__OpenBSD__)
        mprotect(m_memory, m_size, PROT_READ | PROT_WRITE);
#endif
    }

    void invalidate(std::uint32_t* mem, std::size_t size)
    {
        const Range range{mem, size};
        invalidate(&range, 1);
    }

    struct Range {
        std::uint32_t* mem;
        std::size_t size;
    };

    // Any number of ranges for the price of one set of barriers.
    void invalidate(const Range* ranges, std::size_t count)
    {
#if defined(__APPLE__)
        for (std::size_t i = 0; i < count; ++i)
            sys_icache_invalidate(ranges[i].mem, ranges[i].size);
#elif defined(_WIN32)
        for (std::size_t i = 0; i < count; ++i)
            FlushInstructionCache(GetCurrentProcess(), ranges[i].mem, ranges[i].size);
#else
        static std::size_t icache_line_size = 0x10000, dcache_line_size = 0x10000;

        std::uint64_t ctr;
        __asm__ volatile("mrs %0, ctr_el0"
                         : "=r"(ctr));

        const std::size_t isize = icache_line_size = std::min<std::size_t>(icache_line_size, 4 << ((ctr >> 0) & 0xf));
        const std::size_t dsize = dcache_line_size = std::min<std::size_t>(dcache_line_size, 4 << ((ctr >> 16) & 0xf));

        // CTR_EL0.IDC and .DIC: the CPU needs no data cache clean, or no instruction cache
        // invalidate, for new code to be seen. Compiler runtimes skip them the same way.
        const bool clean_data = ((ctr >> 28) & 1) == 0;
        const bool invalidate_instructions = ((ctr >> 29) & 1) == 0;

        for (std::size_t i = 0; clean_data && i < count; ++i) {
            const std::uintptr_t end = (std::uintptr_t)ranges[i].mem + ranges[i].size;
            for (std::uintptr_t addr = ((std::uintptr_t)ranges[i].mem) & ~(dsize - 1); addr < end; addr += dsize) {
                __asm__ volatile("dc cvau, %0"
                                 :
                                 : "r"(addr)
                                 : "memory");
            }
        }
        __asm__ volatile("dsb ish\n"
                         :
                         :
                         : "memory");

        for (std::size_t i = 0; invalidate_instructions && i < count; ++i) {
            const std::uintptr_t end = (std::uintptr_t)ranges[i].mem + ranges[i].size;
            for (std::uintptr_t addr = ((std::uintptr_t)ranges[i].mem) & ~(isize - 1); addr < end; addr += isize) {
                __asm__ volatile("ic ivau, %0"
                                 :
                                 : "r"(addr)
                                 : "memory");
            }
        }
        __asm__ volatile("dsb ish\nisb\n"
                         :
                         :
                         : "memory");
#endif
    }

    void invalidate_all()
    {
        invalidate(m_memory, m_size);
    }

protected:
    std::uint32_t* m_memory;
    std::size_t m_size = 0;
};

}  // namespace oaknut
