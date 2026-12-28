/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <mcl/stdint.hpp>

namespace oaknut {
struct CodeGenerator;
struct WReg;
}  // namespace oaknut

namespace Dynarmic::Backend::Arm64 {

/// Collects the guest's cumulative floating-point exception and saturation flags.
///
/// Normally the host FPSR is cleared before a run of floating-point instructions and added to the
/// guest state after it. MRS and MSR of FPSR wait for every earlier instruction on many CPUs, and a
/// run ends at the next memory access, so floating-point code pays for both every few instructions.
///
/// With live_in_host_register the host FPSR stays part of the guest state for as long as translated
/// code runs: the guest's flags are the state's OR'd with the register's. The prelude clears the
/// register on the way in and adds it to the state on the way out, and nothing is emitted around
/// floating-point instructions. The flags are cumulative, so all this costs is that flags raised by
/// host code called in between are seen by the guest as well.
class FpsrManager {
public:
    explicit FpsrManager(oaknut::CodeGenerator& code, size_t state_fpsr_offset, bool live_in_host_register);

    void Spill();
    void Load();

    /// The guest's flags are about to be replaced by a write to the guest state.
    void Overwrite();

    void GetFpsr(oaknut::WReg);

    /// For host instructions that raise flags the guest's instruction does not.
    /// Xscratch0 must be left alone between the two.
    void BeginDiscard();
    void EndDiscard();

private:
    oaknut::CodeGenerator& code;
    size_t state_fpsr_offset;
    bool live_in_host_register;
    bool fpsr_loaded = false;
};

}  // namespace Dynarmic::Backend::Arm64
