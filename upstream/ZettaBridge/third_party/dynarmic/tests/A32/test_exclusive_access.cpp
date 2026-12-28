/* This file is part of the dynarmic project.
 * SPDX-License-Identifier: 0BSD
 */

// Exclusive accesses made inline (UserConfig::fastmem_exclusive_access), against guest memory whose
// pages can be taken away to send an access to the callbacks instead.

#include <atomic>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <mcl/stdint.hpp>
#include <sys/mman.h>
#include <unistd.h>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/exclusive_monitor.h"

using namespace Dynarmic;

namespace {

constexpr u32 data_address = 0x10000;
constexpr u32 memory_size = 0x20000;

// Guest memory, mapped twice: at the bottom of a 4 GiB reservation for fastmem, and once more for
// the callbacks, which still see it when the fastmem page is protected.
class GuestMemory {
public:
    GuestMemory() {
        fd = memfd_create("guest", 0);
        REQUIRE(fd >= 0);
        REQUIRE(ftruncate(fd, memory_size) == 0);
        fastmem = static_cast<u8*>(mmap(nullptr, reservation, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
        REQUIRE(fastmem != MAP_FAILED);
        REQUIRE(mmap(fastmem, memory_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0) != MAP_FAILED);
        backing = static_cast<u8*>(mmap(nullptr, memory_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0));
        REQUIRE(backing != MAP_FAILED);
    }
    ~GuestMemory() {
        munmap(fastmem, reservation);
        munmap(backing, memory_size);
        close(fd);
    }

    void ProtectData(int prot) {
        REQUIRE(mprotect(fastmem + data_address, memory_size - data_address, prot) == 0);
    }

    template<typename T>
    T Read(u32 vaddr) const {
        T value;
        std::memcpy(&value, backing + vaddr, sizeof value);
        return value;
    }
    template<typename T>
    void Write(u32 vaddr, T value) {
        std::memcpy(backing + vaddr, &value, sizeof value);
    }

    static constexpr size_t reservation = (size_t{1} << 32) + 0x10000;
    int fd;
    u8* fastmem;
    u8* backing;
};

class Env final : public A32::UserCallbacks {
public:
    Env(GuestMemory& memory, ExclusiveMonitor& monitor, size_t processor_id, bool recompile = true, bool precise_aborts = false)
            : memory(memory) {
        A32::UserConfig config{};
        config.callbacks = this;
        config.global_monitor = &monitor;
        config.processor_id = processor_id;
        config.fastmem_pointer = reinterpret_cast<uintptr_t>(memory.fastmem);
        config.fastmem_exclusive_access = true;
        config.recompile_on_fastmem_failure = recompile;
        config.recompile_on_exclusive_fastmem_failure = recompile;
        config.check_halt_on_memory_access = precise_aborts;
        config.enable_cycle_counting = false;
        config.code_cache_size = 8 * 1024 * 1024;
        jit = std::make_unique<A32::Jit>(config);
    }

    void Run(u32 pc) {
        jit->Regs()[15] = pc;
        jit->SetCpsr(0x000001d0);
        jit->Run();
        jit->ClearHalt(HaltReason::UserDefined1);
        jit->ClearHalt(HaltReason::MemoryAbort);
    }

    void Called() {
        ++callbacks;
        if (abort) {
            jit->HaltExecution(HaltReason::MemoryAbort);
        }
    }

    std::optional<u32> MemoryReadCode(u32 vaddr) override { return memory.Read<u32>(vaddr); }
    u8 MemoryRead8(u32 vaddr) override { return Called(), memory.Read<u8>(vaddr); }
    u16 MemoryRead16(u32 vaddr) override { return Called(), memory.Read<u16>(vaddr); }
    u32 MemoryRead32(u32 vaddr) override { return Called(), memory.Read<u32>(vaddr); }
    u64 MemoryRead64(u32 vaddr) override { return Called(), memory.Read<u64>(vaddr); }
    void MemoryWrite8(u32 vaddr, u8 value) override { Called(), memory.Write(vaddr, value); }
    void MemoryWrite16(u32 vaddr, u16 value) override { Called(), memory.Write(vaddr, value); }
    void MemoryWrite32(u32 vaddr, u32 value) override { Called(), memory.Write(vaddr, value); }
    void MemoryWrite64(u32 vaddr, u64 value) override { Called(), memory.Write(vaddr, value); }

    template<typename T>
    bool CompareExchange(u32 vaddr, T value, T expected) {
        Called();
        if (abort) {
            return false;
        }
        if (vaddr % sizeof(T) != 0) {
            if (memory.Read<T>(vaddr) != expected) {
                return false;
            }
            memory.Write(vaddr, value);
            return true;
        }
        return __atomic_compare_exchange_n(reinterpret_cast<T*>(memory.backing + vaddr), &expected, value, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    }
    bool MemoryWriteExclusive8(u32 vaddr, u8 value, u8 expected) override { return CompareExchange(vaddr, value, expected); }
    bool MemoryWriteExclusive16(u32 vaddr, u16 value, u16 expected) override { return CompareExchange(vaddr, value, expected); }
    bool MemoryWriteExclusive32(u32 vaddr, u32 value, u32 expected) override { return CompareExchange(vaddr, value, expected); }
    bool MemoryWriteExclusive64(u32 vaddr, u64 value, u64 expected) override { return CompareExchange(vaddr, value, expected); }

    void InterpreterFallback(u32, size_t) override { FAIL("InterpreterFallback"); }
    void ExceptionRaised(u32, A32::Exception) override { FAIL("ExceptionRaised"); }
    void CallSVC(u32) override { jit->HaltExecution(HaltReason::UserDefined1); }
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return 0; }

    GuestMemory& memory;
    std::unique_ptr<A32::Jit> jit;
    int callbacks = 0;
    bool abort = false;  // Halt at every access that reaches a callback.
};

void Assemble(GuestMemory& memory, u32 address, std::initializer_list<u32> code) {
    for (const u32 instruction : code) {
        memory.Write(address, instruction);
        address += 4;
    }
}

struct Pair {
    const char* name;
    size_t size;
    std::initializer_list<u32> code;  // r4 = status of storing [r0] + 1
};

const std::initializer_list<Pair> pairs{
    {"ldrexb", 1, {0xe1d02f9f, 0xe2823001, 0xe1c04f93, 0xef000000}},
    {"ldrexh", 2, {0xe1f02f9f, 0xe2823001, 0xe1e04f93, 0xef000000}},
    {"ldrex", 4, {0xe1902f9f, 0xe2823001, 0xe1804f93, 0xef000000}},
    // Adds one to each half.
    {"ldrexd", 8, {0xe1b02f9f, 0xe2826001, 0xe2837001, 0xe1a04f96, 0xef000000}},
    {"ldaex", 4, {0xe1902e9f, 0xe2823001, 0xe1804e93, 0xef000000}},
    {"ldaexd", 8, {0xe1b02e9f, 0xe2826001, 0xe2837001, 0xe1a04e96, 0xef000000}},
};

u64 Incremented(size_t size, u64 old) {
    switch (size) {
    case 1:
        return (old & ~u64{0xff}) | u8(old + 1);
    case 2:
        return (old & ~u64{0xffff}) | u16(old + 1);
    case 4:
        return (old & ~u64{0xffffffff}) | u32(old + 1);
    default:
        return u64(u32(old) + 1) | u64(u32(old >> 32) + 1) << 32;
    }
}

constexpr u64 initial = 0x8899'aabb'ccdd'eeffull;

}  // namespace

TEST_CASE("A32 inline exclusives: a pair stores", "[a32][exclusive]") {
    for (const auto& pair : pairs) {
        INFO(pair.name);
        GuestMemory memory;
        ExclusiveMonitor monitor{1};
        Env env{memory, monitor, 0};
        Assemble(memory, 0, pair.code);

        u64 expected = initial;
        memory.Write(data_address, expected);
        for (int i = 0; i < 3; ++i) {
            env.jit->Regs()[0] = data_address;
            env.Run(0);
            expected = Incremented(pair.size, expected);
            REQUIRE(env.jit->Regs()[4] == 0);
            REQUIRE(memory.Read<u64>(data_address) == expected);
        }
#if defined(__aarch64__)
        REQUIRE(env.callbacks == 0);
#endif
    }
}

TEST_CASE("A32 inline exclusives: faults go to the callbacks", "[a32][exclusive]") {
    for (const bool recompile : {false, true}) {
        for (const int prot : {PROT_NONE, PROT_READ}) {
            for (const auto& pair : pairs) {
                INFO(pair.name << " prot " << prot << " recompile " << recompile);
                GuestMemory memory;
                ExclusiveMonitor monitor{1};
                Env env{memory, monitor, 0, recompile};
                Assemble(memory, 0, pair.code);
                memory.ProtectData(prot);

                // The second and third time the block may be a new one without the inline access.
                u64 expected = initial;
                memory.Write(data_address, expected);
                for (int i = 0; i < 3; ++i) {
                    env.jit->Regs()[0] = data_address;
                    env.Run(0);
                    expected = Incremented(pair.size, expected);
                    REQUIRE(env.jit->Regs()[4] == 0);
                    REQUIRE(memory.Read<u64>(data_address) == expected);
                }
                REQUIRE(env.callbacks >= 3);

                memory.ProtectData(PROT_READ | PROT_WRITE);
                env.jit->Regs()[0] = data_address;
                env.Run(0);
                REQUIRE(env.jit->Regs()[4] == 0);
                REQUIRE(memory.Read<u64>(data_address) == Incremented(pair.size, expected));
            }
        }
    }
}

TEST_CASE("A32 inline exclusives: an abort stops at the access", "[a32][exclusive]") {
    for (const auto& pair : pairs) {
        for (const int prot : {PROT_NONE, PROT_READ}) {
            INFO(pair.name << " prot " << prot);
            GuestMemory memory;
            ExclusiveMonitor monitor{1};
            Env env{memory, monitor, 0, true, true};
            Assemble(memory, 0, pair.code);
            memory.Write(data_address, initial);
            memory.ProtectData(prot);

#if defined(__aarch64__)
            // A readable page stops only the store, which is the last instruction but one.
            const u32 stops_at = prot == PROT_NONE ? 0 : static_cast<u32>(pair.code.size() - 2) * 4;
#else
            const u32 stops_at = 0;
#endif
            env.abort = true;
            for (int i = 0; i < 2; ++i) {
                env.jit->Regs()[0] = data_address;
                env.jit->Regs()[4] = 0x1234;
                env.Run(0);
                REQUIRE(env.jit->Regs()[15] == stops_at);
                REQUIRE(env.jit->Regs()[4] == 0x1234);
                REQUIRE(memory.Read<u64>(data_address) == initial);
            }

            // With the cause gone, the pair starts over and succeeds.
            env.abort = false;
            memory.ProtectData(PROT_READ | PROT_WRITE);
            env.Run(0);
            REQUIRE(env.jit->Regs()[4] == 0);
            REQUIRE(memory.Read<u64>(data_address) == Incremented(pair.size, initial));
        }
    }
}

#if defined(__aarch64__)
TEST_CASE("A32 inline exclusives: misaligned", "[a32][exclusive]") {
    for (const auto& pair : pairs) {
        if (pair.size == 1) {
            continue;
        }
        INFO(pair.name);
        GuestMemory memory;
        ExclusiveMonitor monitor{1};
        Env env{memory, monitor, 0};
        Assemble(memory, 0, pair.code);

        memory.Write(data_address + 1, initial);
        env.jit->Regs()[0] = data_address + 1;
        env.Run(0);
        REQUIRE(env.jit->Regs()[4] == 0);
        REQUIRE(memory.Read<u64>(data_address + 1) == Incremented(pair.size, initial));
    }
}
#endif

TEST_CASE("A32 inline exclusives: stores that must fail", "[a32][exclusive]") {
    // With the page there, and with the callbacks used instead.
    for (const int prot : {PROT_READ | PROT_WRITE, PROT_NONE}) {
        INFO("prot " << prot);
        GuestMemory memory;
        ExclusiveMonitor monitor{1};
        Env env{memory, monitor, 0};
        memory.ProtectData(prot);
        auto& regs = env.jit->Regs();

        const auto reset = [&] {
            memory.Write<u32>(data_address, 0x1234);
            memory.Write<u32>(data_address + 8, 0x1234);
            regs[0] = data_address;
            regs[1] = data_address + 8;
            regs[3] = 0x5678;
            regs[4] = regs[5] = 0xffff'ffff;
        };

        // strex r4, r3, [r0]
        Assemble(memory, 0x000, {0xe1804f93, 0xef000000});
        reset();
        env.Run(0x000);
        REQUIRE(regs[4] == 1);
        REQUIRE(memory.Read<u32>(data_address) == 0x1234);

#if defined(__aarch64__)
        // Not on x64, whose inline store to another address leaves the reservation in place.
        // ldrex r2, [r0]; strex r4, r3, [r1]; strex r5, r3, [r0]
        Assemble(memory, 0x100, {0xe1902f9f, 0xe1814f93, 0xe1805f93, 0xef000000});
        reset();
        env.Run(0x100);
        REQUIRE(regs[4] == 1);
        REQUIRE(regs[5] == 1);
        REQUIRE(memory.Read<u32>(data_address) == 0x1234);
        REQUIRE(memory.Read<u32>(data_address + 8) == 0x1234);
#endif

        // ldrex r2, [r0]; clrex; strex r4, r3, [r0]
        Assemble(memory, 0x200, {0xe1902f9f, 0xf57ff01f, 0xe1804f93, 0xef000000});
        reset();
        env.Run(0x200);
        REQUIRE(regs[4] == 1);
        REQUIRE(memory.Read<u32>(data_address) == 0x1234);

        // ldrex r2, [r0]; strex r4, r3, [r0]; strex r5, r2, [r0]
        Assemble(memory, 0x300, {0xe1902f9f, 0xe1804f93, 0xe1805f92, 0xef000000});
        reset();
        env.Run(0x300);
        REQUIRE(regs[4] == 0);
        REQUIRE(regs[5] == 1);
        REQUIRE(memory.Read<u32>(data_address) == 0x5678);

#if defined(__aarch64__)
        // ldrex r2, [r0]; str r3, [r0]; strex r4, r2, [r0]
        Assemble(memory, 0x400, {0xe1902f9f, 0xe5803000, 0xe1804f92, 0xef000000});
        reset();
        env.Run(0x400);
        REQUIRE(regs[4] == 1);
        REQUIRE(memory.Read<u32>(data_address) == 0x5678);
#endif

        // The host forgets the reservation on request, as for a signal handler.
        Assemble(memory, 0x500, {0xe1902f9f, 0xef000000, 0xe1804f93, 0xef000000});
        reset();
        env.Run(0x500);
        env.jit->ClearExclusiveState();
        env.Run(0x508);
        REQUIRE(regs[4] == 1);
        REQUIRE(memory.Read<u32>(data_address) == 0x1234);
    }
}

TEST_CASE("A32 inline exclusives: guest flags survive", "[a32][exclusive]") {
    for (const int prot : {PROT_READ | PROT_WRITE, PROT_NONE}) {
        for (const u32 other : {5u, 6u}) {
            GuestMemory memory;
            ExclusiveMonitor monitor{1};
            Env env{memory, monitor, 0};
            memory.ProtectData(prot);
            // cmp r5, r6; ldrex r2, [r0]; strex r4, r3, [r0]; moveq r7, #1; movne r7, #2
            Assemble(memory, 0, {0xe1550006, 0xe1902f9f, 0xe1804f93, 0x03a07001, 0x13a07002, 0xef000000});
            env.jit->Regs()[0] = data_address;
            env.jit->Regs()[5] = 5;
            env.jit->Regs()[6] = other;
            env.Run(0);
            REQUIRE(env.jit->Regs()[4] == 0);
            REQUIRE(env.jit->Regs()[7] == (other == 5 ? 1 : 2));
        }
    }
}

namespace {

void RunOnThreads(GuestMemory& memory, u32 iterations, bool one_thread_faults) {
    constexpr size_t thread_count = 4;
    ExclusiveMonitor monitor{thread_count, true};
    std::atomic<size_t> ready{0};
    std::vector<std::thread> threads;
    std::vector<std::unique_ptr<Env>> envs;
    for (size_t i = 0; i < thread_count; ++i) {
        envs.push_back(std::make_unique<Env>(memory, monitor, i));
    }
    if (one_thread_faults) {
        // Its accesses go to the callbacks from here on; the others' stay inline.
        memory.ProtectData(PROT_NONE);
        envs[0]->jit->Regs()[0] = data_address;
        envs[0]->jit->Regs()[1] = 1;
        envs[0]->jit->Regs()[5] = 1;
        envs[0]->Run(0);
        memory.ProtectData(PROT_READ | PROT_WRITE);
        memory.Write<u64>(data_address, 0);
        memory.Write<u64>(data_address + 64, 0);
    }
    for (auto& env : envs) {
        threads.emplace_back([&, env = env.get()] {
            env->jit->Regs()[0] = data_address;
            env->jit->Regs()[1] = iterations;
            env->jit->Regs()[5] = 1;
            ++ready;
            while (ready != thread_count) {
            }
            env->Run(0);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
}

}  // namespace

#if defined(__aarch64__)
TEST_CASE("A32 inline exclusives: atomic between threads", "[a32][exclusive]") {
    constexpr u32 iterations = 20000;
    for (const bool one_thread_faults : {false, true}) {
        INFO("one_thread_faults " << one_thread_faults);
        {
            // An atomic increment, r1 times.
            GuestMemory memory;
            Assemble(memory, 0, {0xe1902f9f, 0xe2822001, 0xe1803f92, 0xe3530000, 0x1afffffa, 0xf57ff05b, 0xe2511001, 0x1afffff7, 0xef000000});
            RunOnThreads(memory, iterations, one_thread_faults);
            REQUIRE(memory.Read<u32>(data_address) == 4 * iterations);
        }
        {
            // A spin lock around a plain increment, r1 times.
            GuestMemory memory;
            Assemble(memory, 0, {0xe1902f9f, 0xe3520000, 0x1afffffc, 0xe1803f95, 0xe3530000, 0x1afffff9, 0xf57ff05b, 0xe5902040, 0xe2822001, 0xe5802040, 0xf57ff05b, 0xe3a02000, 0xe5802000, 0xe2511001, 0x1afffff0, 0xef000000});
            RunOnThreads(memory, iterations / 10, one_thread_faults);
            REQUIRE(memory.Read<u32>(data_address + 64) == 4 * (iterations / 10));
        }
        {
            // The same with Bionic's lock: Thumb, ordered by LDAEXH and STLEXH alone, with no barrier.
            GuestMemory memory;
            Assemble(memory, 0, {0xe3a06000, 0xe28f7005, 0xe12fff17, 0xe320f000, 0x2fdfe8d0, 0xd1fb2a00, 0x5f53e8c0, 0xd1f72b00, 0x32016c02, 0xe8d06402, 0xe8c02f5f, 0x2b006fd3, 0x3901d1f9, 0xdf00d1ec, 0xbf00bf00});
            RunOnThreads(memory, 10 * iterations, one_thread_faults);
            REQUIRE(memory.Read<u32>(data_address + 64) == 4 * 10 * iterations);
        }
    }
}
#endif
