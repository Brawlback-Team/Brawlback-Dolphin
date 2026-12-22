// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstddef>
#include <initializer_list>
#include <string>

namespace Common::Log
{
namespace Detail
{
constexpr bool IsDigit(char c)
{
  return c >= '0' && c <= '9';
}

constexpr bool IsHexDigit(char c)
{
  return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

constexpr bool IsWordCharacter(char c)
{
  return IsDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

// Where the IPv4 address that starts at `at` ends, or 0 if there isn't one.
constexpr std::size_t EndOfIPv4(const char* text, std::size_t length, std::size_t at)
{
  for (int part = 0; part < 4; ++part)
  {
    if (part != 0 && (at >= length || text[at++] != '.'))
      return 0;
    int value = 0;
    std::size_t digits = 0;
    for (; at < length && IsDigit(text[at]) && digits < 4; ++at, ++digits)
      value = value * 10 + (text[at] - '0');
    if (digits == 0 || digits > 3 || value > 255)
      return 0;
  }
  // More numbers after the fourth make it something else, but a sentence can end in a period.
  if (at + 1 < length && text[at] == '.' && IsDigit(text[at + 1]))
    return 0;
  return at;
}

// Where the IPv6 address that starts at `at` ends, or 0 if there isn't one.
constexpr std::size_t EndOfIPv6(const char* text, std::size_t length, std::size_t at)
{
  const std::size_t start = at;
  int groups = 0;
  bool shortened = false;
  bool after_single_colon = false;
  const auto is = [&](std::size_t index, char c) { return index < length && text[index] == c; };

  if (is(at, ':'))
  {
    if (!is(at + 1, ':'))
      return 0;
    shortened = true;
    at += 2;
  }
  while (true)
  {
    std::size_t end = at;
    while (end < length && IsHexDigit(text[end]))
      ++end;
    if (end - at > 4 || (end < length && IsWordCharacter(text[end])))
    {
      // This isn't part of an address. After one colon it can be a port, or the rest of the
      // sentence, and the address before it still counts. Otherwise it's a name like std::fill.
      if (!after_single_colon)
        return 0;
      --at;
      break;
    }
    if (end == at)
      break;
    if (is(end, '.') && (shortened || groups == 6))
    {
      // The last part can be written as an IPv4 address.
      if (const std::size_t ipv4_end = EndOfIPv4(text, length, at))
        return ipv4_end;
    }
    ++groups;
    at = end;
    if (is(at, ':') && is(at + 1, ':'))
    {
      shortened = true;
      after_single_colon = false;
      at += 2;
    }
    else if (is(at, ':') && at + 1 < length && IsHexDigit(text[at + 1]))
    {
      after_single_colon = true;
      ++at;
    }
    else
    {
      break;
    }
  }
  // Clock times and MAC addresses have fewer groups. Under four characters there's only ::1 and the
  // like, which don't say anything about anyone.
  return (groups >= 8 || (shortened && groups > 0)) && at - start >= 4 ? at : 0;
}
}  // namespace Detail

// Logs get shared in Discord, so they must never have a player's IP address in them, or their
// opponent's. This swaps every address for [ip], whatever the line was about. It works in place and
// doesn't allocate, so the crash handler can use it too. Returns the new length.
constexpr std::size_t HideIpAddresses(char* text, std::size_t length)
{
  std::size_t read = 0;
  std::size_t write = 0;
  // The two characters before `read`, as they were before anything got replaced.
  char previous = ' ';
  char before_previous = ' ';
  while (read < length)
  {
    std::size_t end = 0;
    if (!Detail::IsWordCharacter(previous))
      end = Detail::EndOfIPv6(text, length, read);
    if (end == 0 && !Detail::IsDigit(previous) &&
        !(previous == '.' && Detail::IsDigit(before_previous)))
    {
      end = Detail::EndOfIPv4(text, length, read);
    }
    if (end == 0)
    {
      before_previous = previous;
      previous = text[read];
      text[write++] = text[read++];
      continue;
    }
    before_previous = text[end - 2];
    previous = text[end - 1];
    // Every address is at least as long as this, so it never overwrites what's still to be read.
    for (const char c : {'[', 'i', 'p', ']'})
      text[write++] = c;
    read = end;
  }
  return write;
}

inline void HideIpAddresses(std::string* text)
{
  text->resize(HideIpAddresses(text->data(), text->size()));
}
}  // namespace Common::Log
