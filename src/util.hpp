#pragma once

#include <util/base.h>
#include <util/platform.h>

#include <cstdint>
#include <string>

namespace ml {

uint64_t UnixTimeNs();
std::string IsoUtc(uint64_t unix_ns);
std::string LocalStampForPath();

std::wstring Utf8ToWide(const std::string &s);
std::string WideToUtf8(const std::wstring &s);

std::string GetEnvVar(const char *name);
std::string DefaultLogDir();

std::string JoinPath(const std::string &a, const std::string &b);
bool EnsureDir(const std::string &dir);
bool PathExists(const std::string &path);
std::string FileNameOf(const std::string &path);
std::string DirectoryOf(const std::string &path);

std::string LowerAscii(std::string s);
bool EqualsNoCase(const std::string &a, const std::string &b);

} // namespace ml
