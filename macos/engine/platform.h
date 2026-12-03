// The engine's system layer on macOS, force-included into every engine file (-include, see the Makefile).
//
// The engine files come from upstream through macos/sync/sync_upstream.py, which renames the C runtime
// functions they called on Windows to these (CRT_RENAMES there) and leaves json.cpp's read_file,
// write_file_atomic and file_mtime to files.cpp. Paths stay std::wstring as in the engine (wchar_t is
// UTF-32 here); they are UTF-8 for the system.
#pragma once
#include <cstdio>
#include <string>

namespace sz {
// a path of the engine as the system takes it: UTF-8 (UTF-16 surrogate pairs in it are joined, as
// tools/trace.cpp's widen() makes them)
std::string native_path(const std::wstring& path);
}  // namespace sz

std::FILE* sz_fopen(const wchar_t* path, const wchar_t* mode);
int sz_wremove(const wchar_t* path);
int sz_wrename(const wchar_t* from, const wchar_t* to);
int sz_wcsicmp(const wchar_t* a, const wchar_t* b);
// sz_trace --time: the memory the process uses
void sz_print_memory(const char* when);
