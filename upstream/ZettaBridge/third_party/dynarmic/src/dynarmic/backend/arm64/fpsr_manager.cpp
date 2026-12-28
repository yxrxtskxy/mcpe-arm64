/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/arm64/fpsr_manager.h"

#include <oaknut/oaknut.hpp>

#include "dynarmic/backend/arm64/abi.h"

namespace Dynarmic::Backend::Arm64 {

using namespace oaknut::util;

FpsrManager::FpsrManager(oaknut::CodeGenerator& code, size_t state_fpsr_offset, bool live_in_host_register)
        : code{code}, state_fpsr_offset{state_fpsr_offset}, live_in_host_register{live_in_host_register} {}

void FpsrManager::Spill() {
    if (!fpsr_loaded)
        return;

    code.LDR(Wscratch0, Xstate, state_fpsr_offset);
    code.MRS(Xscratch1, oaknut::SystemReg::FPSR);
    code.ORR(Wscratch0, Wscratch0, Wscratch1);
    code.STR(Wscratch0, Xstate, state_fpsr_offset);

    fpsr_loaded = false;
}

void FpsrManager::Load() {
    if (live_in_host_register || fpsr_loaded)
        return;

    code.MSR(oaknut::SystemReg::FPSR, XZR);

    fpsr_loaded = true;
}

void FpsrManager::Overwrite() {
    if (live_in_host_register) {
        code.MSR(oaknut::SystemReg::FPSR, XZR);
    }

    fpsr_loaded = false;
}

void FpsrManager::GetFpsr(oaknut::WReg dest) {
    code.LDR(dest, Xstate, state_fpsr_offset);

    if (live_in_host_register || fpsr_loaded) {
        code.MRS(Xscratch1, oaknut::SystemReg::FPSR);
        code.ORR(dest, dest, Wscratch1);
    }
}

void FpsrManager::BeginDiscard() {
    if (live_in_host_register) {
        code.MRS(Xscratch0, oaknut::SystemReg::FPSR);
    } else {
        Spill();
    }
}

void FpsrManager::EndDiscard() {
    if (live_in_host_register) {
        code.MSR(oaknut::SystemReg::FPSR, Xscratch0);
    }
}

}  // namespace Dynarmic::Backend::Arm64
