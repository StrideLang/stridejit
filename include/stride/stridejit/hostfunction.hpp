/*
    Stride is licensed under the terms of the GNU Affero General Public License
   version 3.

    Copyright (C) 2022-2026 Andres Cabrera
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

    Author: Andres Cabrera
*/

#ifndef STRIDE_HOSTFUNCTION_HPP
#define STRIDE_HOSTFUNCTION_HPP

#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

namespace strd {

// A C function that JIT'd code calls through a platformModule, with the
// signature the host compiled it with. The JIT compares it with the
// signature the program declares (the platformModule's inputs and outputs),
// so a mismatch (an Int output for a function that returns bool, which
// reads the wrong bits or corrupts memory) is an error, not a crash later.
//
// Only what decides the calling convention is recorded: a type's kind and
// width. Int32 and UInt32 are the same here.
struct HostFunctionSignature {
  enum class Type { Void, Bool, I8, I16, I32, I64, Float, Double, Pointer,
                    Unchecked };
  Type result{Type::Void};
  std::vector<Type> params;

  // Like a C prototype: "int32_t(int32_t, double)"
  std::string toString() const;
  static const char *typeName(Type type);

  template <typename T> static constexpr Type typeOf() {
    if constexpr (std::is_void_v<T>) {
      return Type::Void;
    } else if constexpr (std::is_same_v<T, bool>) {
      return Type::Bool;
    } else if constexpr (std::is_pointer_v<T>) {
      return Type::Pointer;
    } else if constexpr (std::is_same_v<T, float>) {
      return Type::Float;
    } else if constexpr (std::is_same_v<T, double>) {
      return Type::Double;
    } else if constexpr (std::is_integral_v<T> || std::is_enum_v<T>) {
      constexpr auto size = sizeof(T);
      return size == 1   ? Type::I8
             : size == 2 ? Type::I16
             : size == 4 ? Type::I32
             : size == 8 ? Type::I64
                         : Type::Unchecked;
    } else {
      // A struct passed by value: its convention depends on the ABI, so it
      // is not compared
      return Type::Unchecked;
    }
  }

  template <typename R, typename... A>
  static HostFunctionSignature of(R (*)(A...)) {
    return {typeOf<R>(), {typeOf<A>()...}};
  }
};

struct HostFunction {
  void *address{nullptr};
  HostFunctionSignature signature;
};

} // namespace strd

#endif // STRIDE_HOSTFUNCTION_HPP
