#pragma once

#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <string>
#include <type_traits>
#include <utility>
#if defined(__APPLE__)
#include <xlocale.h>
#elif defined(_WIN32)
#include <clocale>
#else
#include <locale.h>
#endif

namespace adi
{
namespace detail
{
template <typename Float, typename = void>
struct HasFloatFromChars : std::false_type {};

template <typename Float>
struct HasFloatFromChars<Float, std::void_t<decltype(std::from_chars(
    std::declval<const char*>(), std::declval<const char*>(), std::declval<Float&>()))>>
    : std::true_type {};

inline const char* scanDecimalFloat(const char* first, const char* last) noexcept
{
    const char* p = first;
    if (p == last) return nullptr;
    if (*p == '-') ++p;
    bool digits = false;
    while (p != last && *p >= '0' && *p <= '9') { digits = true; ++p; }
    if (p != last && *p == '.')
    {
        ++p;
        while (p != last && *p >= '0' && *p <= '9') { digits = true; ++p; }
    }
    if (!digits) return nullptr;
    const char* end = p;
    if (p != last && (*p == 'e' || *p == 'E'))
    {
        ++p;
        if (p != last && (*p == '+' || *p == '-')) ++p;
        if (p != last && *p >= '0' && *p <= '9')
        {
            while (p != last && *p >= '0' && *p <= '9') ++p;
            end = p;
        }
    }
    return end;
}

template <typename Float>
inline std::from_chars_result parseDecimalFloatFallback(const char* first, const char* last, Float& value) noexcept
{
    static_assert(std::is_same_v<Float, float> || std::is_same_v<Float, double>);
    const char* const tokenEnd = scanDecimalFloat(first, last);
    if (tokenEnd == nullptr) return { first, std::errc::invalid_argument };

    const auto length = static_cast<std::size_t>(tokenEnd - first);
    char stackBuffer[128];
    std::string heapBuffer;
    const char* source = stackBuffer;
    if (length < sizeof(stackBuffer))
    {
        for (std::size_t i = 0; i < length; ++i) stackBuffer[i] = first[i];
        stackBuffer[length] = '\0';
    }
    else
    {
        try
        {
            heapBuffer.assign(first, length);
            source = heapBuffer.c_str();
        }
        catch (...)
        {
            return { first, std::errc::result_out_of_range };
        }
    }

    char* parsedEnd = nullptr;
    const int savedErrno = errno;
    errno = 0;
    Float parsed{};
#if defined(__APPLE__)
    if constexpr (std::is_same_v<Float, float>)
        parsed = strtof_l(source, &parsedEnd, static_cast<locale_t>(nullptr));
    else
        parsed = strtod_l(source, &parsedEnd, static_cast<locale_t>(nullptr));
#elif defined(_WIN32)
    static const _locale_t cLocale = _create_locale(LC_NUMERIC, "C");
    if constexpr (std::is_same_v<Float, float>)
        parsed = _strtof_l(source, &parsedEnd, cLocale);
    else
        parsed = _strtod_l(source, &parsedEnd, cLocale);
#else
    static const locale_t cLocale = newlocale(LC_NUMERIC_MASK, "C", static_cast<locale_t>(0));
    if constexpr (std::is_same_v<Float, float>)
        parsed = strtof_l(source, &parsedEnd, cLocale);
    else
        parsed = strtod_l(source, &parsedEnd, cLocale);
#endif
    const int parseErrno = errno;
    errno = savedErrno;

    if (parsedEnd != source + length) return { first, std::errc::invalid_argument };
    if (parseErrno == ERANGE && (!std::isfinite(parsed) || (parsed <= Float{0} && parsed >= Float{0})))
        return { tokenEnd, std::errc::result_out_of_range };
    value = parsed;
    return { tokenEnd, std::errc{} };
}
} // namespace detail

template <typename Float>
inline std::from_chars_result fromCharsFloat(const char* first, const char* last, Float& value) noexcept
{
    if constexpr (detail::HasFloatFromChars<Float>::value)
        return std::from_chars(first, last, value);
    else
        return detail::parseDecimalFloatFallback(first, last, value);
}
} // namespace adi
