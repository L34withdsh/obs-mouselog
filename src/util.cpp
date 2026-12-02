#pragma once

#include <util/base.h>
#include <util/platform.h>

#include <cstdint>
#include <string>

#include "util.hpp"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace ml {

uint64_t UnixTimeNs()
{
	FILETIME ft;
	GetSystemTimePreciseAsFileTime(&ft);

	ULARGE_INTEGER v;
	v.LowPart = ft.dwLowDateTime;
	v.HighPart = ft.dwHighDateTime;

	/* 100ns intervals between 1601-01-01 and 1970-01-01 */
	constexpr uint64_t kEpochDiff = 116444736000000000ULL;
	return (v.QuadPart - kEpochDiff) * 100ULL;
}

std::string IsoUtc(uint64_t unix_ns)
{
	constexpr uint64_t kEpochDiff = 116444736000000000ULL;

	ULARGE_INTEGER v;
	v.QuadPart = unix_ns / 100ULL + kEpochDiff;

	FILETIME ft;
	ft.dwLowDateTime = v.LowPart;
	ft.dwHighDateTime = v.HighPart;

	SYSTEMTIME st;
	if (!FileTimeToSystemTime(&ft, &st))
		return std::string();

	char buf[64];
	snprintf(buf, sizeof(buf), "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", (unsigned)st.wYear, (unsigned)st.wMonth,
		 (unsigned)st.wDay, (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
		 (unsigned)((unix_ns / 1000000ULL) % 1000ULL));
	return buf;
}

std::string LocalStampForPath()
{
	SYSTEMTIME st;
	GetLocalTime(&st);

	char buf[64];
	snprintf(buf, sizeof(buf), "%04u-%02u-%02u_%02u-%02u-%02u", (unsigned)st.wYear, (unsigned)st.wMonth,
		 (unsigned)st.wDay, (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond);
	return buf;
}

std::wstring Utf8ToWide(const std::string &s)
{
	if (s.empty())
		return std::wstring();

	int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
	if (len <= 0)
		return std::wstring();

	std::wstring out((size_t)len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], len);
	return out;
}

std::string WideToUtf8(const std::wstring &s)
{
	if (s.empty())
		return std::string();

	int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
	if (len <= 0)
		return std::string();

	std::string out((size_t)len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], len, nullptr, nullptr);
	return out;
}

std::string GetEnvVar(const char *name)
{
	DWORD len = GetEnvironmentVariableA(name, nullptr, 0);
	if (len == 0)
		return std::string();

	std::string out(len, '\0');
	DWORD got = GetEnvironmentVariableA(name, &out[0], len);
	if (got == 0)
		return std::string();

	out.resize(got);
	return out;
}

std::string DefaultLogDir()
{
	std::string profile = GetEnvVar("USERPROFILE");
	if (profile.empty())
		return std::string();

	return JoinPath(JoinPath(profile, "Videos"), "obs-mouselog");
}

std::string JoinPath(const std::string &a, const std::string &b)
{
	if (a.empty())
		return b;
	if (b.empty())
		return a;

	char last = a.back();
	if (last == '\\' || last == '/')
		return a + b;
	return a + "\\" + b;
}

bool EnsureDir(const std::string &dir)
{
	if (dir.empty())
		return false;

	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::path(Utf8ToWide(dir)), ec);
	return !ec;
}

bool PathExists(const std::string &path)
{
	if (path.empty())
		return false;

	std::error_code ec;
	return std::filesystem::exists(std::filesystem::path(Utf8ToWide(path)), ec);
}

std::string FileNameOf(const std::string &path)
{
	size_t pos = path.find_last_of("\\/");
	if (pos == std::string::npos)
		return path;
	return path.substr(pos + 1);
}

std::string DirectoryOf(const std::string &path)
{
	size_t pos = path.find_last_of("\\/");
	if (pos == std::string::npos)
		return std::string();
	return path.substr(0, pos);
}

std::string LowerAscii(std::string s)
{
	for (char &c : s) {
		if (c >= 'A' && c <= 'Z')
			c = (char)(c - 'A' + 'a');
	}
	return s;
}

bool EqualsNoCase(const std::string &a, const std::string &b)
{
	return a.size() == b.size() && _stricmp(a.c_str(), b.c_str()) == 0;
}

} // namespace ml
