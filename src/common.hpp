// Types shared by the archive engine and the modules.
#pragma once
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

using std::string;
using std::vector;
typedef int64_t i64; typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;

[[noreturn]] inline void fail(const string &m) { throw std::runtime_error(m); }
