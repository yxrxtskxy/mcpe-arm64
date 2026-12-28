/* This file is part of the dynarmic project.
 * SPDX-License-Identifier: 0BSD
 */

// Guest state that translated code may keep in the host's own flag and mode registers.

#include <catch2/catch_test_macros.hpp>
#include <mcl/stdint.hpp>

#include "./testenv.h"
#include "dynarmic/interface/A32/a32.h"

using namespace Dynarmic;

namespace {

// Runs until an svc, without cycle counting, so that blocks link to each other.
class SvcTestEnv final : public A32TestEnv<u32, 0xEAFFFFFE> {
public:
    explicit SvcTestEnv(std::vector<u32> code, bool unoptimized = false) {
        code_mem = std::move(code);
        A32::UserConfig config{};
        config.callbacks = this;
        config.enable_cycle_counting = false;
        config.code_cache_size = 8 * 1024 * 1024;
        if (unoptimized) {
            config.optimizations = no_optimizations;
        }
        jit = std::make_unique<A32::Jit>(config);
    }

    void Run(u32 nzcv = 0) {
        jit->Regs()[15] = 0;
        jit->SetCpsr(nzcv | 0x000001d0);
        jit->Run();
        jit->ClearHalt(HaltReason::UserDefined1);
    }

    void CallSVC(u32) override { jit->HaltExecution(HaltReason::UserDefined1); }

    std::unique_ptr<A32::Jit> jit;
};

constexpr u32 flag_n = 1u << 31, flag_z = 1u << 30, flag_c = 1u << 29, flag_v = 1u << 28;

bool ConditionPassed(u32 cond, u32 nzcv) {
    const bool n = nzcv & flag_n, z = nzcv & flag_z, c = nzcv & flag_c, v = nzcv & flag_v;
    const bool base = [&] {
        switch (cond >> 1) {
        case 0:
            return z;
        case 1:
            return c;
        case 2:
            return n;
        case 3:
            return v;
        case 4:
            return c && !z;
        case 5:
            return n == v;
        default:
            return n == v && !z;
        }
    }();
    return base != bool(cond & 1);
}

// Puts `before` in front of a branch on each condition, and checks where it went against the flags
// that are in CPSR at the end.
void CheckBranches(const std::vector<u32>& before, std::initializer_list<std::pair<u32, u32>> operands) {
    for (const bool unoptimized : {false, true}) {
        for (u32 cond = 0; cond < 14; ++cond) {
            std::vector<u32> code = before;
            code.push_back((cond << 28) | 0x0a000001);  // b<cond> 2f
            code.push_back(0xe3a02001);                 // mov r2, #1
            code.push_back(0xef000000);                 // svc #0
            code.push_back(0xe3a02002);                 // 2: mov r2, #2
            code.push_back(0xef000000);                 // svc #0
            SvcTestEnv env{code, unoptimized};
            for (const auto& [r0, r1] : operands) {
                for (u32 nzcv = 0; nzcv < 16; ++nzcv) {
                    INFO("cond " << cond << " r0 " << r0 << " r1 " << r1 << " nzcv " << nzcv);
                    env.jit->Regs()[0] = r0;
                    env.jit->Regs()[1] = r1;
                    env.jit->Regs()[5] = 0x1000;
                    env.Run(nzcv << 28);
                    REQUIRE(env.jit->Regs()[2] == (ConditionPassed(cond, env.jit->Cpsr()) ? 2 : 1));
                }
            }
        }
    }
}

}  // namespace

TEST_CASE("A32: conditional branches", "[a32][flags]") {
    const std::initializer_list<std::pair<u32, u32>> operands{
        {0, 0}, {1, 0}, {0, 1}, {1, 2}, {0x80000000, 1}, {0x7fffffff, 0xffffffff}, {0x80000000, 0x80000000}, {0xffffffff, 1}};

    SECTION("on the flags there were") {
        CheckBranches({}, {{0, 0}});
    }
    SECTION("cmp") {
        CheckBranches({0xe1500001}, operands);  // cmp r0, r1
    }
    SECTION("cmp, then a register write") {
        CheckBranches({0xe1500001, 0xe1a03001}, operands);  // cmp r0, r1; mov r3, r1
    }
    SECTION("tst") {
        CheckBranches({0xe1100001}, operands);  // tst r0, r1
    }
    SECTION("movs with a shifter carry") {
        CheckBranches({0xe1b030a0}, operands);  // movs r3, r0, lsr #1
    }
    SECTION("adds, then a store") {
        CheckBranches({0xe0903001, 0xe5853000}, operands);  // adds r3, r0, r1; str r3, [r5]
    }
    SECTION("cmp, then instructions that use host flags") {
        // cmp r0, r1; qadd r3, r0, r1; clz r3, r3
        CheckBranches({0xe1500001, 0xe1013050, 0xe16f3f13}, operands);
    }
}

#if defined(__aarch64__)
// Not on x64, where a flag raised before the guest clears FPSCR can still be there afterwards.
TEST_CASE("A32: FPSCR cumulative flags", "[a32][flags]") {
    constexpr u32 ixc = 1 << 4, dzc = 1 << 1;
    SvcTestEnv env{{
        0xee801a20,  // vdiv.f32 s2, s0, s1
        0xe5801000,  // str r1, [r0]
        0xeef12a10,  // vmrs r2, fpscr
        0xeee13a10,  // vmsr fpscr, r3
        0xeef14a10,  // vmrs r4, fpscr
        0xee601a00,  // vmul.f32 s3, s0, s0
        0xef000000,  // svc #0
    }};
    auto& regs = env.jit->Regs();
    regs[0] = 0x1000;

    // 1 / 3 is inexact, and stays so over a memory access. 1 * 1 is exact.
    env.jit->ExtRegs()[0] = 0x3f800000;
    env.jit->ExtRegs()[1] = 0x40400000;
    regs[3] = 0;
    env.Run();
    REQUIRE((regs[2] & 0x9f) == ixc);
    REQUIRE((regs[4] & 0x9f) == 0);
    REQUIRE((env.jit->Fpscr() & 0x9f) == 0);

    // What is written to FPSCR is what is read back, not what the host last raised.
    env.jit->ExtRegs()[1] = 0;
    regs[3] = ixc;
    env.Run();
    REQUIRE((regs[2] & 0x9f) == dzc);
    REQUIRE((regs[4] & 0x9f) == ixc);
    REQUIRE((env.jit->Fpscr() & 0x9f) == ixc);

    // Flags raised after the last instruction that reads them are there for the host, and for the
    // guest when it runs again. 1.1 * 1.1 is inexact.
    env.jit->ExtRegs()[0] = 0x3f8ccccd;
    env.jit->ExtRegs()[1] = 0x3f8ccccd;
    regs[3] = 0;
    env.Run();
    REQUIRE((env.jit->Fpscr() & 0x9f) == ixc);
    env.jit->ExtRegs()[0] = 0x3f800000;
    env.jit->ExtRegs()[1] = 0x3f800000;
    env.Run();
    REQUIRE((regs[2] & 0x9f) == ixc);

    env.jit->SetFpscr(0);
    env.Run();
    REQUIRE((regs[2] & 0x9f) == 0);
}
#endif

TEST_CASE("A32: only saturating vector instructions set FPSCR.QC", "[a32][flags]") {
    constexpr u32 qc = 1 << 27;
    SvcTestEnv env{{
        0xe6602f91,  // uqadd8 r2, r0, r1
        0xeef13a10,  // vmrs r3, fpscr
        0xf3002011,  // vqadd.u8 d2, d0, d1
        0xe6605f91,  // uqadd8 r5, r0, r1
        0xeef14a10,  // vmrs r4, fpscr
        0xef000000,  // svc #0
    }};
    auto& regs = env.jit->Regs();
    env.jit->ExtRegs()[0] = env.jit->ExtRegs()[1] = 0xffffffff;
    env.jit->ExtRegs()[2] = env.jit->ExtRegs()[3] = 0x01010101;
    regs[0] = 0xff00ff80;
    regs[1] = 0x80010280;
    env.Run();
    REQUIRE(regs[2] == 0xff01ffff);
    REQUIRE((regs[3] & qc) == 0);
    REQUIRE(regs[5] == 0xff01ffff);
    REQUIRE((regs[4] & qc) == qc);
}

TEST_CASE("A32: a write to FPSCR changes the mode at once", "[a32][flags]") {
    SvcTestEnv env{{
        0xee301a20,  // vadd.f32 s2, s0, s1
        0xeee10a10,  // vmsr fpscr, r0
        0xee701a20,  // vadd.f32 s3, s0, s1
        0xeee11a10,  // vmsr fpscr, r1
        0xee302a20,  // vadd.f32 s4, s0, s1
        0xef000000,  // svc #0
    }};

    // Flush to zero.
    env.jit->ExtRegs()[0] = 0x00000001;
    env.jit->ExtRegs()[1] = 0x00000002;
    env.jit->Regs()[0] = 1 << 24;
    env.jit->Regs()[1] = 0;
    env.Run();
    REQUIRE(env.jit->ExtRegs()[2] == 3);
    REQUIRE(env.jit->ExtRegs()[3] == 0);
    REQUIRE(env.jit->ExtRegs()[4] == 3);

    // Round towards plus infinity: 1 + 2^-30.
    env.jit->ExtRegs()[0] = 0x3f800000;
    env.jit->ExtRegs()[1] = 0x30800000;
    env.jit->Regs()[0] = 1 << 22;
    env.Run();
    REQUIRE(env.jit->ExtRegs()[2] == 0x3f800000);
    REQUIRE(env.jit->ExtRegs()[3] == 0x3f800001);
    REQUIRE(env.jit->ExtRegs()[4] == 0x3f800000);
}
