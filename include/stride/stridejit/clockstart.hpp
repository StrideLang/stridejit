/*
    Stride is licensed under the terms of the GNU Affero General Public License
   version 3.

    Copyright (C) 2026 Andres Cabrera
    All rights reserved.

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU Affero General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU Affero General Public License for more details.

    You should have received a copy of the GNU Affero General Public License
    along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#ifndef STRIDE_CLOCKSTART_HPP
#define STRIDE_CLOCKSTART_HPP

#include "stride/stridegen/clocktree.hpp"

#include <string>
#include <vector>

namespace llvm {
class Module;
class Function;
} // namespace llvm

namespace strd {

// The function a runtime's main() calls first, before the console and the
// tick start: `void __stride_clocks_start(void)`. Runtimes declare it weak,
// so a program for hardware without a clockSequence links.
constexpr const char *kClockStartSymbol = "__stride_clocks_start";

// Emits __stride_clocks_start into the module: each operation of the plan
// (planClockStart) in order, a Modify as a volatile read-modify-write
// (register = (register & ~mask) | value) and a Wait as a loop that reads the
// register until (register & mask) == value. Registers are accessed at
// registerBits (the core's `registerBits`), addresses at the module's pointer
// width. Fails, setting error, when the module already has the function, an
// address doesn't fit a pointer or a mask or value doesn't fit a register.
llvm::Function *emitClockStart(llvm::Module &module,
                               const std::vector<ClockOperation> &operations,
                               unsigned registerBits, std::string &error);

} // namespace strd

#endif // STRIDE_CLOCKSTART_HPP
