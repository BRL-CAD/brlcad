/*                     D B _ D I F F _ N U M E R I C . C P P
 * BRL-CAD
 *
 * Copyright (c) 2026 United States Government as represented by
 * the U.S. Army Research Laboratory.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * version 2.1 as published by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this file; see the file named COPYING for more
 * information.
 */

#include "common.h"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cctype>
#include <string>
#include <string_view>

#include "vmath.h"
#include "diff_numeric.h"

namespace {
struct number {
    std::string_view token;
};

int
numbers(const char *text, number *values)
{
    int count = 0;
    while (std::isspace(static_cast<unsigned char>(*text)))
	++text;
    while (count < 3) {
	char *end;
	errno = 0;
	double value = std::strtod(text, &end);
	if (end == text || errno || !std::isfinite(value))
	    return 0;
	values[count++].token = std::string_view(text, end-text);
	if (*end && !std::isspace(static_cast<unsigned char>(*end)))
	    return 0;
	while (std::isspace(static_cast<unsigned char>(*end)))
	    ++end;
	if (!*end)
	    return count == 2 ? 0 : count;
	text = end;
    }
    return 0;
}

/* A decimal integer significand times 10^scale. Keep the source digits
 * exact until after subtraction, including decimal and exponent forms. */
struct decimal {
    std::string digits;
    int scale = 0;
    bool negative = false;

    void normalize()
    {
	auto first = digits.find_first_not_of('0');
	if (first == std::string::npos) {
	    digits = "0";
	    scale = 0;
	    negative = false;
	    return;
	}
	digits.erase(0, first);
	while (digits.size() > 1 && digits.back() == '0') {
	    digits.pop_back();
	    ++scale;
	}
    }
};

void
multiply(std::string &digits, unsigned factor, unsigned carry = 0)
{
    for (size_t i = digits.size(); i > 0; --i) {
	unsigned value = static_cast<unsigned>(digits[i-1]-'0') * factor + carry;
	digits[i-1] = static_cast<char>('0' + value%10);
	carry = value/10;
    }
    while (carry) {
	digits.insert(digits.begin(), static_cast<char>('0' + carry%10));
	carry /= 10;
    }
}

bool
exact_number(decimal &result, std::string_view token)
{
    if (token.size() > INT_MAX/4)
	return false;
    if (token.front() == '-' || token.front() == '+') {
	result.negative = token.front() == '-';
	token.remove_prefix(1);
    }
    bool hex = token.size() > 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X');
    if (hex)
	token.remove_prefix(2);
    bool invalid_exponent = false;
    auto exponent = token.find_first_of(hex ? "pP" : "eE");
    if (exponent != std::string_view::npos) {
	auto encoded = token.substr(exponent+1);
	if (!encoded.empty() && encoded.front() == '+')
	    encoded.remove_prefix(1);
	auto parsed = std::from_chars(encoded.data(), encoded.data()+encoded.size(), result.scale);
	if (parsed.ec != std::errc{} || parsed.ptr != encoded.data()+encoded.size())
	    invalid_exponent = true;
	token = token.substr(0, exponent);
    }
    bool fraction = false;
    int fractional_digits = 0;
    if (hex)
	result.digits = "0";
    for (char c : token) {
	if (c == '.') {
	    fraction = true;
	    continue;
	}
	if (hex) {
	    unsigned digit = c >= 'a' && c <= 'f' ? static_cast<unsigned>(c-'a'+10) :
		c >= 'A' && c <= 'F' ? static_cast<unsigned>(c-'A'+10) : static_cast<unsigned>(c-'0');
	    if (digit >= 16)
		return false;
	    multiply(result.digits, 16, digit);
	} else {
	    if (c < '0' || c > '9')
		return false;
	    result.digits.push_back(c);
	}
	if (fraction)
	    ++fractional_digits;
    }
    /* The strtod pass has already rejected nonfinite and underflowed
     * nonzero inputs. Zero can legally carry an arbitrarily large scale. */
    if (result.digits.find_first_not_of('0') == std::string::npos) {
	result.normalize();
	return true;
    }
    if (invalid_exponent)
	return false;
    const int radix_scale = hex ? 4 : 1;
    if (result.scale < INT_MIN + radix_scale*fractional_digits)
	return false;
    result.scale -= radix_scale*fractional_digits;
    if (hex) {
	int binary_scale = result.scale;
	result.scale = binary_scale < 0 ? binary_scale : 0;
	for (; binary_scale > 0; --binary_scale)
	    multiply(result.digits, 2);
	for (; binary_scale < 0; ++binary_scale)
	    multiply(result.digits, 5);
    }
    result.normalize();
    return true;
}

bool
equal(const number &left, const number &right, double tolerance)
{
    decimal l, r;
    if (!exact_number(l, left.token) || !exact_number(r, right.token))
	return left.token == right.token;
    int scale = std::min(l.scale, r.scale);
    /* Keep zero normalized so digit counts still order the magnitudes. */
    if (l.digits != "0")
	l.digits.append(static_cast<size_t>(l.scale-scale), '0');
    if (r.digits != "0")
	r.digits.append(static_cast<size_t>(r.scale-scale), '0');
    bool subtract = l.negative == r.negative;
    if (l.digits.size() < r.digits.size() ||
	    (l.digits.size() == r.digits.size() && l.digits < r.digits))
	std::swap(l, r);
    std::string difference(l.digits.size(), '0');
    int carry = 0;
    for (size_t k = 0; k < difference.size(); ++k) {
	int a = l.digits[l.digits.size()-1-k]-'0';
	int b = k < r.digits.size() ? r.digits[r.digits.size()-1-k]-'0' : 0;
	int digit = subtract ? a-b-carry : a+b+carry;
	carry = subtract ? (digit < 0) : digit/10;
	if (digit < 0)
	    digit += 10;
	difference[difference.size()-1-k] = static_cast<char>('0' + digit%10);
    }
    if (!subtract && carry)
	difference.insert(difference.begin(), '1');
    /* Convert only the distance, whose precision is independent of the
     * magnitudes being compared. Preserve the established strict tolerance. */
    difference += "e" + std::to_string(scale);
    double distance = std::strtod(difference.c_str(), nullptr);
    return NEAR_ZERO(distance, tolerance);
}
} // namespace

extern "C" int
diff_numeric_equal(const char *left, const char *right, const bn_tol *tol)
{
    if (!left || !right || !tol)
	return 0;
    number l[3], r[3];
    int count = numbers(left, l);
    if (!count || numbers(right, r) != count)
	return 0;
    for (int i = 0; i < count; ++i)
	if (!equal(l[i], r[i], tol->dist))
	    return 0;
    return 1;
}

/*
 * Local Variables:
 * mode: C++
 * tab-width: 8
 * indent-tabs-mode: t
 * c-file-style: "stroustrup"
 * End:
 * ex: shiftwidth=4 tabstop=8 cino=N-s
 */
