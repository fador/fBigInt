#pragma once
/*
  Permissive BSD 2-Clause License - see LICENSE file for details
  by Marko 'Fador' Viitanen 2023

  Modified for improved prime generation performance.
*/

#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
#include <cassert>
#include <random>
#include <chrono>
#include <stdexcept>
#include <functional>
#include <type_traits>

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

#if defined(FBIGINT_ENABLE_THREADS)
#include <atomic>
#include <mutex>
#include <thread>
#endif


#define VERSION "0.1.1"

class BigInt
{
private:
  bool sign = false;      // false = positive, true = negative
  std::vector<bool> bits; // bits are stored in reverse order, LSB first

  // Helper for fast modulo with a small integer primitive.
  // Returns `this % p`. This is much faster than a full divmod for small divisors.
  uint32_t smallMod(uint32_t p) const {
    if (p == 0) throw std::invalid_argument("Division by zero in smallMod");
    if (p == 1) return 0;

    // This implementation uses the property that (a*2 + b) mod p = (((a mod p) * 2) + b) mod p
    // We process the BigInt from Most Significant Bit to Least Significant Bit.
    uint64_t rem = 0;
    for (int i = (int)bits.size() - 1; i >= 0; --i) {
        // Shift remainder left and add the current bit.
        rem = (rem << 1) | (bits[i] ? 1u : 0u);
        // Keep the remainder small to prevent overflow and improve speed.
        if (rem >= p) {
            rem %= p;
        }
    }
    return static_cast<uint32_t>(rem);
  }

  // Build the magnitude from any integral type without narrowing.
  template <typename T>
  typename std::enable_if<std::is_signed<T>::value>::type
  initFromIntegral(T num) {
    typedef typename std::make_unsigned<T>::type U;
    if (num < 0) {
      sign = true;
      storeMagnitude(static_cast<U>(0) - static_cast<U>(num));
    } else {
      storeMagnitude(static_cast<U>(num));
    }
  }

  template <typename T>
  typename std::enable_if<!std::is_signed<T>::value>::type
  initFromIntegral(T num) {
    typedef typename std::make_unsigned<T>::type U;
    storeMagnitude(static_cast<U>(num));
  }

  template <typename U>
  void storeMagnitude(U mag) {
    if (mag == 0) {
      bits.push_back(false);
      return;
    }
    while (mag > 0) {
      bits.push_back((mag & 1) != 0);
      mag >>= 1;
    }
  }

  // Accept every integral type except bool without narrowing to int.
  template <typename T>
  using EnableIfIntegral = typename std::enable_if<
      std::is_integral<T>::value && !std::is_same<T, bool>::value, int>::type;

  std::vector<uint64_t> toLimbs() const
  {
    const int nLimbs = static_cast<int>((bits.size() + 63) / 64);
    std::vector<uint64_t> limbs(nLimbs, 0);
    for (size_t i = 0; i < bits.size(); ++i) {
      if (bits[i]) limbs[i >> 6] |= 1ULL << (i & 63);
    }
    return limbs;
  }

  // Modulo a small prime (< 2^32) by consuming two 32-bit chunks per limb.
  // This is far fewer inner iterations than the bit-by-bit smallMod().
  static uint32_t smallModLimbs(const std::vector<uint64_t> &a, uint32_t p)
  {
    uint64_t rem = 0;
    for (int i = static_cast<int>(a.size()) - 1; i >= 0; --i) {
      uint64_t limb = a[i];
      for (int shift = 32; shift >= 0; shift -= 32) {
        uint32_t chunk = static_cast<uint32_t>((limb >> shift) & 0xffffffffu);
        rem = ((rem << 32) | chunk) % p;
      }
    }
    return static_cast<uint32_t>(rem);
  }

  // Jacobi symbol (a/b), with b odd and positive.
  static int jacobiU64(uint64_t a, uint64_t b)
  {
    int result = 1;
    a %= b;
    while (a != 0) {
      while ((a & 1) == 0) {
        a >>= 1;
        uint32_t b8 = static_cast<uint32_t>(b & 7);
        if (b8 == 3 || b8 == 5) result = -result;
      }
      uint64_t t = a;
      a = b;
      b = t;
      if ((a & 3) == 3 && (b & 3) == 3) result = -result;
      a %= b;
    }
    return (b == 1) ? result : 0;
  }

  // Jacobi symbol for a small (possibly negative) D and a large odd n.
  static int jacobiSmallD(int64_t D, const std::vector<uint64_t> &n)
  {
    int result = 1;
    uint64_t a;
    if (D < 0) {
      a = static_cast<uint64_t>(-D);
      if ((n[0] & 3) == 3) result = -result;
    } else {
      a = static_cast<uint64_t>(D);
    }

    while ((a & 1) == 0) {
      a >>= 1;
      uint32_t n8 = static_cast<uint32_t>(n[0] & 7);
      if (n8 == 3 || n8 == 5) result = -result;
    }

    if ((a & 3) == 3 && (n[0] & 3) == 3) result = -result;
    uint32_t b = smallModLimbs(n, static_cast<uint32_t>(a));
    return result * jacobiU64(b, a);
  }

  static BigInt fromLimbs(const std::vector<uint64_t> &limbs)
  {
    int top = static_cast<int>(limbs.size()) - 1;
    while (top > 0 && limbs[top] == 0) --top;

    int nbits = 0;
    if (top >= 0) {
      uint64_t v = limbs[top];
      while (v) {
        ++nbits;
        v >>= 1;
      }
      nbits += 64 * top;
    }

    BigInt result;
    result.bits.assign(nbits > 0 ? nbits : 1, false);
    for (int i = 0; i <= top; ++i) {
      uint64_t v = limbs[i];
      for (int b = 0; b < 64; ++b) {
        if ((v >> b) & 1) result.bits[64 * i + b] = true;
      }
    }
    result.trim();
    return result;
  }

  // ---- Limb-based Montgomery arithmetic (fast path for large moduli) ----
  //
  // The public BigInt representation is a vector<bool>; that is convenient but
  // very slow for repeated modular multiplication. Prime generation spends
  // almost all its time in Miller-Rabin, so use 64-bit limbs and Montgomery
  // reduction for large candidates instead.
  class Montgomery
  {
  public:
    std::vector<uint64_t> mod;    // modulus, LSB first, n limbs
    std::vector<uint64_t> oneM;   // R mod m      (Montgomery representation of 1)
    std::vector<uint64_t> negOneM;// -R mod m     (Montgomery representation of -1)
    std::vector<uint64_t> r2;     // R^2 mod m
    std::vector<uint64_t> unit;   // 1
    uint64_t m0inv;               // -m[0]^{-1} mod 2^64
    int n;

    explicit Montgomery(const std::vector<uint64_t> &m)
        : mod(m), m0inv(0), n(static_cast<int>(m.size()))
    {
      // Newton iteration doubles the number of correct bits each step.
      uint64_t inv = 1;
      for (int i = 0; i < 6; ++i) inv *= 2 - mod[0] * inv;
      m0inv = 0 - inv;

      // R mod m, by doubling 1 exactly 64*n times.
      oneM.assign(n, 0);
      oneM[0] = 1;
      for (int k = 0; k < 64 * n; ++k) doubleMod(oneM);

      // R^2 mod m, by continuing to double.
      r2 = oneM;
      for (int k = 0; k < 64 * n; ++k) doubleMod(r2);

      negOneM = mod;
      subN(negOneM.data(), oneM.data(), n);

      unit.assign(n, 0);
      unit[0] = 1;
      scratch.assign(2 * n + 2, 0);
    }

    static uint64_t mul128(uint64_t a, uint64_t b, uint64_t *hi)
    {
#if defined(__SIZEOF_INT128__)
      unsigned __int128 p = (unsigned __int128)a * b;
      *hi = static_cast<uint64_t>(p >> 64);
      return static_cast<uint64_t>(p);
#elif defined(_MSC_VER) && defined(_M_X64)
      return _umul128(a, b, hi);
#else
      uint64_t a0 = a & 0xffffffffu, a1 = a >> 32;
      uint64_t b0 = b & 0xffffffffu, b1 = b >> 32;
      uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
      uint64_t mid = (p00 >> 32) + (p01 & 0xffffffffu) + (p10 & 0xffffffffu);
      *hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
      return (p00 & 0xffffffffu) | (mid << 32);
#endif
    }

    static int cmpN(const uint64_t *a, const uint64_t *b, int n)
    {
      for (int i = n - 1; i >= 0; --i) {
        if (a[i] < b[i]) return -1;
        if (a[i] > b[i]) return 1;
      }
      return 0;
    }

    // a -= b; returns the final borrow.
    static uint64_t subN(uint64_t *a, const uint64_t *b, int n)
    {
      uint64_t borrow = 0;
      for (int i = 0; i < n; ++i) {
        uint64_t bi = b[i];
        uint64_t sub = bi + borrow;
        uint64_t newBorrow = (sub < bi) ? 1 : 0;
        uint64_t ai = a[i];
        a[i] = ai - sub;
        if (ai < sub) newBorrow = 1;
        borrow = newBorrow;
      }
      return borrow;
    }

    static void subOne(std::vector<uint64_t> &a)
    {
      for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] != 0) {
          --a[i];
          return;
        }
        a[i] = ~0ULL;
      }
    }

    static void shr1(std::vector<uint64_t> &a)
    {
      for (size_t i = 0; i + 1 < a.size(); ++i) {
        a[i] = (a[i] >> 1) | (a[i + 1] << 63);
      }
      a.back() >>= 1;
    }

    static int clz64(uint64_t x)
    {
      if (x == 0) return 64;
      int n = 0;
      while ((x & (1ULL << 63)) == 0) {
        x <<= 1;
        ++n;
      }
      return n;
    }

    static int bitLength(const std::vector<uint64_t> &a)
    {
      int i = static_cast<int>(a.size()) - 1;
      while (i > 0 && a[i] == 0) --i;
      if (a[i] == 0) return 0;
      return 64 * i + (64 - clz64(a[i]));
    }

    void doubleMod(std::vector<uint64_t> &r) const
    {
      uint64_t carry = 0;
      for (int i = 0; i < n; ++i) {
        uint64_t next = r[i] >> 63;
        r[i] = (r[i] << 1) | carry;
        carry = next;
      }
      if (carry || cmpN(r.data(), mod.data(), n) >= 0) {
        subN(r.data(), mod.data(), n);
      }
    }

    // out = a * b * R^{-1} mod m, with a, b, out all n limbs.
    void mul(const uint64_t *a, const uint64_t *b, uint64_t *out) const
    {
      std::fill(scratch.begin(), scratch.end(), 0);

      // Full product: scratch[0 .. 2n-1].
      for (int i = 0; i < n; ++i) {
        uint64_t carry = 0;
        for (int j = 0; j < n; ++j) {
          uint64_t hi;
          uint64_t lo = mul128(a[i], b[j], &hi);
          uint64_t s = scratch[i + j] + lo;
          uint64_t c = (s < lo) ? 1 : 0;
          s += carry;
          c += (s < carry) ? 1 : 0;
          scratch[i + j] = s;
          carry = hi + c;
        }
        int k = i + n;
        while (carry) {
          uint64_t s = scratch[k] + carry;
          carry = (s < carry) ? 1 : 0;
          scratch[k] = s;
          ++k;
        }
      }

      // Montgomery reduction.
      for (int i = 0; i < n; ++i) {
        uint64_t q = scratch[i] * m0inv;
        uint64_t carry = 0;
        for (int j = 0; j < n; ++j) {
          uint64_t hi;
          uint64_t lo = mul128(q, mod[j], &hi);
          uint64_t s = scratch[i + j] + lo;
          uint64_t c = (s < lo) ? 1 : 0;
          s += carry;
          c += (s < carry) ? 1 : 0;
          scratch[i + j] = s;
          carry = hi + c;
        }
        int k = i + n;
        while (carry) {
          uint64_t s = scratch[k] + carry;
          carry = (s < carry) ? 1 : 0;
          scratch[k] = s;
          ++k;
        }
      }

      for (int i = 0; i < n; ++i) out[i] = scratch[n + i];
      if (scratch[2 * n] != 0 || cmpN(out, mod.data(), n) >= 0) {
        subN(out, mod.data(), n);
      }
    }

    bool isZeroPtr(const uint64_t *a) const
    {
      for (int i = 0; i < n; ++i) if (a[i] != 0) return false;
      return true;
    }

    // out = (a + b) mod m, with a, b < m.
    void addMod(const uint64_t *a, const uint64_t *b, uint64_t *out) const
    {
      uint64_t carry = 0;
      for (int i = 0; i < n; ++i) {
        uint64_t s = a[i] + b[i];
        uint64_t c = (s < a[i]) ? 1 : 0;
        s += carry;
        c += (s < carry) ? 1 : 0;
        out[i] = s;
        carry = c;
      }
      if (carry || cmpN(out, mod.data(), n) >= 0) {
        subN(out, mod.data(), n);
      }
    }

    // out = (a - b) mod m, with a, b < m.
    void subMod(const uint64_t *a, const uint64_t *b, uint64_t *out) const
    {
      uint64_t borrow = 0;
      for (int i = 0; i < n; ++i) {
        uint64_t bi = b[i];
        uint64_t sub = bi + borrow;
        uint64_t nb = (sub < bi) ? 1 : 0;
        uint64_t ai = a[i];
        out[i] = ai - sub;
        if (ai < sub) nb = 1;
        borrow = nb;
      }
      if (borrow) {
        uint64_t carry = 0;
        for (int i = 0; i < n; ++i) {
          uint64_t s = out[i] + mod[i];
          uint64_t c = (s < out[i]) ? 1 : 0;
          s += carry;
          c += (s < carry) ? 1 : 0;
          out[i] = s;
          carry = c;
        }
      }
    }

    // out = (-a) mod m.
    void negMod(const uint64_t *a, uint64_t *out) const
    {
      if (isZeroPtr(a)) {
        std::fill(out, out + n, 0);
        return;
      }
      uint64_t borrow = 0;
      for (int i = 0; i < n; ++i) {
        uint64_t ai = a[i];
        uint64_t sub = ai + borrow;
        uint64_t nb = (sub < ai) ? 1 : 0;
        uint64_t mi = mod[i];
        out[i] = mi - sub;
        if (mi < sub) nb = 1;
        borrow = nb;
      }
    }

    // out = a / 2 mod m (m is odd).
    void halfMod(const uint64_t *a, uint64_t *out) const
    {
      uint64_t carry = 0;
      if ((a[0] & 1) != 0) {
        for (int i = 0; i < n; ++i) {
          uint64_t s = a[i] + mod[i];
          uint64_t c = (s < a[i]) ? 1 : 0;
          s += carry;
          c += (s < carry) ? 1 : 0;
          out[i] = s;
          carry = c;
        }
      } else {
        for (int i = 0; i < n; ++i) out[i] = a[i];
      }
      for (int i = 0; i + 1 < n; ++i) {
        out[i] = (out[i] >> 1) | (out[i + 1] << 63);
      }
      out[n - 1] = (out[n - 1] >> 1) | (carry << 63);
    }

    // out = a * k mod m for a small signed k.
    void mulSmallMod(const uint64_t *a, int64_t k, uint64_t *out) const
    {
      if (k == 0) {
        std::fill(out, out + n, 0);
        return;
      }
      bool neg = (k < 0);
      uint64_t mult = static_cast<uint64_t>(neg ? -k : k);

      std::vector<uint64_t> copy;
      const uint64_t *base = a;
      if (out == a) {
        copy.assign(a, a + n);
        base = copy.data();
      }
      for (int i = 0; i < n; ++i) out[i] = base[i];
      for (uint64_t t = 1; t < mult; ++t) addMod(out, base, out);
      if (neg) negMod(out, out);
    }

    std::vector<uint64_t> smallToMont(int64_t v) const
    {
      std::vector<uint64_t> a(n, 0);
      if (v >= 0) {
        a[0] = static_cast<uint64_t>(v);
      } else {
        a[0] = static_cast<uint64_t>(-v);
        negMod(a.data(), a.data());
      }
      return toMont(a);
    }

    std::vector<uint64_t> toMont(const std::vector<uint64_t> &a) const
    {
      std::vector<uint64_t> aa(n, 0);
      for (int i = 0; i < n && i < static_cast<int>(a.size()); ++i) aa[i] = a[i];
      std::vector<uint64_t> out(n);
      mul(aa.data(), r2.data(), out.data());
      return out;
    }

    std::vector<uint64_t> fromMont(const std::vector<uint64_t> &a) const
    {
      std::vector<uint64_t> out(n);
      mul(a.data(), unit.data(), out.data());
      return out;
    }

    std::vector<uint64_t> pow(const std::vector<uint64_t> &baseM,
                              const std::vector<uint64_t> &exp) const
    {
      std::vector<uint64_t> result = oneM;
      std::vector<uint64_t> temp(n);

      int top = static_cast<int>(exp.size()) - 1;
      if (top < 0) return result;
      while (top > 0 && exp[top] == 0) --top;
      if (top == 0 && exp[0] == 0) return result;

      int topBit = 63;
      while (((exp[top] >> topBit) & 1) == 0) --topBit;

      for (int limb = top; limb >= 0; --limb) {
        int startBit = (limb == top) ? topBit : 63;
        for (int b = startBit; b >= 0; --b) {
          mul(result.data(), result.data(), temp.data());
          result.swap(temp);
          if ((exp[limb] >> b) & 1) {
            mul(result.data(), baseM.data(), temp.data());
            result.swap(temp);
          }
        }
      }
      return result;
    }

    // Strong Lucas probable-prime test with Selfridge parameters (P=1).
    // dExp is n+1 with all factors of two removed; s is the count of them.
    bool strongLucas(int64_t D, int64_t Q,
                     const std::vector<uint64_t> &dExp, int s) const
    {
      std::vector<uint64_t> U = oneM; // U_1
      std::vector<uint64_t> V = oneM; // V_1 = P
      std::vector<uint64_t> Qk = smallToMont(Q);
      std::vector<uint64_t> Qm = Qk;

      std::vector<uint64_t> U2(n), V2(n), Qk2(n), t1(n), t2(n);

      int top = static_cast<int>(dExp.size()) - 1;
      while (top > 0 && dExp[top] == 0) --top;
      int topBit = 63;
      while (((dExp[top] >> topBit) & 1) == 0) --topBit;

      // Start from k=1 and consume the remaining bits of d.
      for (int limb = top; limb >= 0; --limb) {
        int startBit = (limb == top) ? topBit - 1 : 63;
        for (int b = startBit; b >= 0; --b) {
          bool bit = ((dExp[limb] >> b) & 1) != 0;

          mul(U.data(), V.data(), U2.data());       // U_2k
          mul(V.data(), V.data(), V2.data());       // V_k^2
          mul(Qk.data(), Qk.data(), Qk2.data());    // Q^2k
          mulSmallMod(Qk.data(), 2, t1.data());
          subMod(V2.data(), t1.data(), V2.data());  // V_2k

          if (bit) {
            addMod(U2.data(), V2.data(), t1.data());
            halfMod(t1.data(), U.data());            // U_2k+1
            mulSmallMod(U2.data(), D, t2.data());
            addMod(t2.data(), V2.data(), t2.data());
            halfMod(t2.data(), V.data());            // V_2k+1
            mul(Qk2.data(), Qm.data(), Qk.data());   // Q^2k+1
          } else {
            U.swap(U2);
            V.swap(V2);
            Qk.swap(Qk2);
          }
        }
      }

      if (isZeroPtr(U.data()) || isZeroPtr(V.data())) return true;

      for (int r = 1; r < s; ++r) {
        mul(V.data(), V.data(), V2.data());
        mulSmallMod(Qk.data(), 2, t1.data());
        subMod(V2.data(), t1.data(), V.data());
        mul(Qk.data(), Qk.data(), Qk2.data());
        Qk.swap(Qk2);
        if (isZeroPtr(V.data())) return true;
      }
      return false;
    }

    // Uniform-ish witness in [2, m-2].
    std::vector<uint64_t> randomWitness(std::mt19937 &gen) const
    {
      std::vector<uint64_t> a(n, 0);
      for (int i = 0; i < n; ++i) {
        uint64_t hi = static_cast<uint64_t>(gen());
        uint64_t lo = static_cast<uint64_t>(gen());
        a[i] = (hi << 32) | lo;
      }

      int bits = bitLength(mod);
      int topBits = bits - 64 * (n - 1);
      if (topBits < 64) a[n - 1] &= ((1ULL << topBits) - 1);

      // a < 2^bits < 2*m, so one subtraction is enough.
      if (cmpN(a.data(), mod.data(), n) >= 0) subN(a.data(), mod.data(), n);

      std::vector<uint64_t> nm1 = mod;
      subOne(nm1);
      if (cmpN(a.data(), nm1.data(), n) == 0) {
        a.assign(n, 0);
        a[0] = 2;
      }

      bool small = (a[0] < 2);
      for (int i = 1; small && i < n; ++i) if (a[i] != 0) small = false;
      if (small) {
        a.assign(n, 0);
        a[0] = 2;
      }
      return a;
    }

  private:
    mutable std::vector<uint64_t> scratch;
  };

public:
  
  std::string getVersion() {
    return VERSION;
  }

  BigInt() : bits(1, false) {}

  BigInt(const std::string &str)
  {
    bits.assign(1, false); // Initialize to 0
    if (str.empty() || str == "0" || str == "-0") {
        return;
    }

    std::string s = str;
    bool is_neg = false;
    if (s[0] == '-') {
        is_neg = true;
        s = s.substr(1);
    }

    if (s.length() < 9) { // Use stoll for small strings, it's faster
        long long num = std::stoll(s);
        *this = BigInt(num);
    } else { // Divide and conquer for large strings
        size_t k = s.length() / 2;
        std::string left_s = s.substr(0, s.length() - k);
        std::string right_s = s.substr(s.length() - k);

        BigInt left(left_s);
        BigInt right(right_s);

        BigInt ten_k = BigInt(10).pow(k);

        *this = left * ten_k + right;
    }

    sign = is_neg;
    trim();
  }
  BigInt(int num)
  {
    initFromIntegral(num);
  }

  BigInt(const BigInt &rhs) : sign(rhs.sign), bits(rhs.bits) {}

  BigInt &operator=(const BigInt &rhs)
  {
    if (&rhs == this)
      return *this;
    bits = rhs.bits;
    sign = rhs.sign;
    return *this;
  }

  template <typename T,
            typename std::enable_if<std::is_integral<T>::value &&
                                    !std::is_same<T, bool>::value, int>::type = 0>
  BigInt &operator=(T rhs)
  {
    *this = BigInt(rhs);
    return *this;
  }

  template <typename T,
            typename std::enable_if<std::is_integral<T>::value &&
                                    !std::is_same<T, bool>::value, int>::type = 0>
  BigInt(T num)
  {
    initFromIntegral(num);
  }

  BigInt(long long int num)
  {
    initFromIntegral(num);
  }

  BigInt operator+(const BigInt &rhs) const
  {
    BigInt result = *this;
    result += rhs;
    return result;
  }

  template <typename T, EnableIfIntegral<T> = 0>
  BigInt operator+(T rhs) const
  {
    return *this + BigInt(rhs);
  }

  BigInt operator*(const BigInt &rhs) const
  {
    if (!(*this) || !rhs) {
        return BigInt(0);
    }

    BigInt result = this->abs().karatsubaMultiply(rhs.abs());
    result.sign = (sign != rhs.sign);
    result.trim();
    return result;
  }

  BigInt operator^(const BigInt &rhs) const
  {
    BigInt result;
    size_t size = std::max(bits.size(), rhs.bits.size());
    result.bits.resize(size);
    for (size_t i = 0; i < size; ++i) {
        bool this_bit = (i < bits.size()) ? bits[i] : false;
        bool rhs_bit = (i < rhs.bits.size()) ? rhs.bits[i] : false;
        result.bits[i] = this_bit ^ rhs_bit;
    }
    result.trim();
    return result;
  }

  template <typename T, EnableIfIntegral<T> = 0>
  BigInt operator^(T rhs) const
  {
    return *this ^ BigInt(rhs);
  }

  BigInt &operator/=(const BigInt &rhs)
  {
    *this = *this / rhs;
    return *this;
  }

  BigInt karatsubaMultiply(const BigInt &rhs) const
  {
    size_t n = std::max(bits.size(), rhs.bits.size());

    if (n < 32) { // Base case for small numbers
        BigInt result;
        if (!(*this) || !rhs) return result;

        for (size_t i = 0; i < rhs.bits.size(); ++i) {
            if (rhs.bits[i]) {
                result += (*this << (int)i);
            }
        }
        return result;
    }

    size_t k = n / 2;

    BigInt high1, low1, high2, low2;

    if (bits.size() > k) {
        low1.bits.assign(bits.begin(), bits.begin() + k);
        high1.bits.assign(bits.begin() + k, bits.end());
    } else {
        low1 = *this;
    }

    if (rhs.bits.size() > k) {
        low2.bits.assign(rhs.bits.begin(), rhs.bits.begin() + k);
        high2.bits.assign(rhs.bits.begin() + k, rhs.bits.end());
    } else {
        low2 = rhs;
    }

    high1.trim(); low1.trim(); high2.trim(); low2.trim();

    BigInt z0 = low1.karatsubaMultiply(low2);
    BigInt z2 = high1.karatsubaMultiply(high2);
    BigInt z1 = (low1 + high1).karatsubaMultiply(low2 + high2);

    BigInt temp = z1 - z2 - z0;

    return (z2 << (2 * (int)k)) + (temp << (int)k) + z0;
  }

  BigInt &operator*=(const BigInt &rhs)
  {
    *this = *this * rhs;
    return *this;
  }

  bool operator==(const BigInt &rhs) const
  {
    if (sign != rhs.sign) return false;
    if (bits.size() != rhs.bits.size()) return false;
    return bits == rhs.bits;
  }

  BigInt &operator+=(const BigInt &rhs)
  {
    if (sign == rhs.sign) {
        // Same sign addition: a + b
        bool carry = false;
        size_t n = std::max(bits.size(), rhs.bits.size());
        bits.resize(n, false);
        for (size_t i = 0; i < n; ++i) {
            bool rhs_bit = (i < rhs.bits.size()) ? rhs.bits[i] : false;
            bool sum = bits[i] ^ rhs_bit ^ carry;
            carry = (bits[i] && rhs_bit) || (bits[i] && carry) || (rhs_bit && carry);
            bits[i] = sum;
        }
        if (carry) {
            bits.push_back(true);
        }
    } else {
        // Different signs: a - b or b - a
        if (this->abs() >= rhs.abs()) {
            // |a| >= |b|, result sign is sign of a.
            // Perform |a| - |b|.
            BigInt rhs_abs = rhs.abs();
            bool borrow = false;
            for (size_t i = 0; i < bits.size(); ++i) {
                bool rhs_bit = (i < rhs_abs.bits.size()) ? rhs_abs.bits[i] : false;
                bool diff = bits[i] ^ rhs_bit ^ borrow;
                borrow = (!bits[i] && borrow) || (!bits[i] && rhs_bit) || (borrow && rhs_bit);
                bits[i] = diff;
            }
        } else {
            // |a| < |b|, result sign is sign of b.
            // Perform |b| - |a|.
            BigInt this_abs = this->abs();
            bits = rhs.bits; // start with |b|
            sign = rhs.sign;

            bool borrow = false;
            for (size_t i = 0; i < bits.size(); ++i) {
                bool lhs_bit = (i < this_abs.bits.size()) ? this_abs.bits[i] : false;
                bool diff = bits[i] ^ lhs_bit ^ borrow;
                borrow = (!bits[i] && borrow) || (!bits[i] && lhs_bit) || (borrow && lhs_bit);
                bits[i] = diff;
            }
        }
    }
    trim();
    return *this;
  }

  template <typename T, EnableIfIntegral<T> = 0>
  bool operator==(T rhs) const
  {
    return *this == BigInt(rhs);
  }

  std::pair<BigInt, BigInt> divmod(const BigInt &divisor) const
  {
    if (divisor == 0) {
        throw std::invalid_argument("Division by zero");
    }
    if (*this == 0) {
        return {BigInt(0), BigInt(0)};
    }

    BigInt dividend_abs = this->abs();
    BigInt divisor_abs = divisor.abs();

    if (dividend_abs < divisor_abs) {
        return {BigInt(0), *this};
    }

    BigInt quotient;
    BigInt remainder;

    quotient.bits.assign(dividend_abs.bits.size(), false);

    for (int i = dividend_abs.bits.size() - 1; i >= 0; i--) {
        remainder <<= 1;
        remainder.bits[0] = dividend_abs.bits[i];
        if (remainder >= divisor_abs) {
            remainder -= divisor_abs;
            quotient.bits[i] = true;
        }
    }

    quotient.sign = (this->sign != divisor.sign);
    quotient.trim();

    remainder.sign = this->sign;
    remainder.trim();

    return {quotient, remainder};
  }

  BigInt operator%(const BigInt &divisor) const
  {
    return divmod(divisor).second;
  }

  template <typename T, EnableIfIntegral<T> = 0>
  BigInt operator%(T rhs) const
  {
    return *this % BigInt(rhs);
  }

  BigInt &operator%=(const BigInt &rhs)
  {
    *this = *this % rhs;
    return *this;
  }

  operator bool() const
  {
    return bits.size() > 1 || (bits.size() == 1 && bits[0]);
  }

  BigInt operator/(const BigInt &rhs) const
  {
    return divmod(rhs).first;
  }

  // Helper function to trim leading zeros
  void trim()
  {
    while (bits.size() > 1 && bits.back() == false)
    {
      bits.pop_back();
    }
    if (bits.size() == 1 && bits[0] == false) {
        sign = false; // Canonical representation for 0
    }
  }

  bool operator<=(const BigInt &rhs) const
  {
    return (*this < rhs) || (*this == rhs);
  }

  template <typename T, EnableIfIntegral<T> = 0>
  bool operator<=(T rhs) const
  {
    return *this <= BigInt(rhs);
  }

  template <typename T, EnableIfIntegral<T> = 0>
  BigInt operator/(T rhs) const
  {
    return *this / BigInt(rhs);
  }

  BigInt &operator++()
  {
    *this += 1;
    return *this;
  }

  BigInt operator++(int)
  {
    BigInt temp = *this;
    *this += 1;
    return temp;
  }

  bool operator>=(const BigInt &rhs) const
  {
    return !(*this < rhs);
  }

  template <typename T, EnableIfIntegral<T> = 0>
  bool operator>=(T rhs) const
  {
    return *this >= BigInt(rhs);
  }

  BigInt abs() const
  {
    BigInt result = *this;
    result.sign = false;
    return result;
  }

  bool operator!=(const BigInt &rhs) const
  {
    return !(*this == rhs);
  }

  template <typename T, EnableIfIntegral<T> = 0>
  bool operator!=(T rhs) const
  {
    return !(*this == BigInt(rhs));
  }

  bool operator>(const BigInt &rhs) const
  {
    return !(*this <= rhs);
  }

  template <typename T, EnableIfIntegral<T> = 0>
  bool operator>(T rhs) const
  {
    return *this > BigInt(rhs);
  }

  BigInt operator&(const BigInt &rhs) const
  {
    BigInt result;
    size_t size = std::max(bits.size(), rhs.bits.size());
    result.bits.resize(size);
    for (size_t i = 0; i < size; ++i) {
        bool this_bit = (i < bits.size()) ? bits[i] : false;
        bool rhs_bit = (i < rhs.bits.size()) ? rhs.bits[i] : false;
        result.bits[i] = this_bit & rhs_bit;
    }
    result.trim();
    return result;
  }

  template <typename T, EnableIfIntegral<T> = 0>
  BigInt operator&(T rhs) const
  {
    return (*this & BigInt(rhs));
  }

  template <typename T, EnableIfIntegral<T> = 0>
  BigInt operator*(T rhs) const
  {
    return *this * BigInt(rhs);
  }

  BigInt &operator>>=(int shift)
  {
    if (shift < 0) {
        return (*this) <<= (-shift);
    }
    if (shift == 0 || !(*this)) {
        return *this;
    }
    if (shift >= (int)bits.size()) {
        bits.assign(1, false);
        sign = false;
        return *this;
    }
    bits.erase(bits.begin(), bits.begin() + shift);
    return *this;
  }

  bool operator<(const BigInt &rhs) const
  {
    if (sign != rhs.sign) {
        return sign; // If this is negative (sign==true), it's smaller.
    }

    // Signs are the same
    if (sign) { // Both negative
        // For negative numbers, bigger magnitude means smaller value.
        if (bits.size() != rhs.bits.size()) {
            return bits.size() > rhs.bits.size();
        }
        for (int i = bits.size() - 1; i >= 0; --i) {
            if (bits[i] != rhs.bits[i]) {
                return bits[i];
            }
        }
        return false; // equal
    } else { // Both positive
        if (bits.size() != rhs.bits.size()) {
            return bits.size() < rhs.bits.size();
        }
        for (int i = bits.size() - 1; i >= 0; --i) {
            if (bits[i] != rhs.bits[i]) {
                return !bits[i];
            }
        }
        return false; // equal
    }
  }

  template <typename T, EnableIfIntegral<T> = 0>
  bool operator<(T rhs) const
  {
    return *this < BigInt(rhs);
  }

  BigInt operator>>(int shift) const
  {
    BigInt result = *this;
    result >>= shift;
    return result;
  }

  BigInt &operator<<=(int shift)
  {
    if (shift < 0) {
        return (*this) >>= (-shift);
    }
    if (shift == 0 || !(*this)) {
        return *this;
    }
    bits.insert(bits.begin(), shift, false);
    return *this;
  }

  BigInt operator<<(int shift) const
  {
    BigInt result = *this;
    result <<= shift;
    return result;
  }

  BigInt pow(int exponent) const
  {
    if (exponent < 0)
    {
      throw std::invalid_argument("Negative exponent is not allowed for BigInt::pow");
    }

    BigInt base = *this;
    BigInt result = 1;

    while (exponent > 0)
    {
      if (exponent & 1)
      {
        result *= base;
      }
      base *= base;
      exponent >>= 1;
    }

    return result;
  }

  BigInt &operator--()
  {
    *this -= 1;
    return *this;
  }

  BigInt operator--(int)
  {
    BigInt result = *this;
    *this -= 1;
    return result;
  }

  BigInt operator|(const BigInt &rhs) const
  {
    BigInt result;
    size_t size = std::max(bits.size(), rhs.bits.size());
    result.bits.resize(size);
    for (size_t i = 0; i < size; ++i) {
        bool this_bit = (i < bits.size()) ? bits[i] : false;
        bool rhs_bit = (i < rhs.bits.size()) ? rhs.bits[i] : false;
        result.bits[i] = this_bit | rhs_bit;
    }
    result.trim();
    return result;
  }

  template <typename T, EnableIfIntegral<T> = 0>
  BigInt operator|(T rhs) const
  {
    return *this | BigInt(rhs);
  }

  bool operator||(const BigInt &rhs) const
  {
    return (bool)*this || (bool)rhs;
  }

  BigInt operator-() const
  {
    BigInt result = *this;
    if (*this != 0) result.sign = !sign;
    return result;
  }

  BigInt &operator-=(const BigInt &rhs)
  {
    BigInt temp = rhs;
    if (temp != 0) {
      temp.sign = !temp.sign;
    }
    *this += temp;
    return *this;
  }

  BigInt operator-(const BigInt &rhs) const
  {
    BigInt result = *this;
    result -= rhs;
    return result;
  }

  template <typename T, EnableIfIntegral<T> = 0>
  BigInt operator-(T rhs) const
  {
    return *this - BigInt(rhs);
  }

  // Overload to use a provided random number generator, avoiding re-seeding.
  static BigInt generateRandom(int bitLength, std::mt19937& generator)
  {
      if (bitLength <= 0) return BigInt(0);
      std::uniform_int_distribution<int> distribution(0, 1);

      BigInt result;
      result.bits.resize(bitLength);
      for (int i = 0; i < bitLength; ++i) {
          result.bits[i] = distribution(generator);
      }
      result.trim();
      return result;
  }

  // Original function, now seeds its own generator for convenience.
  static BigInt generateRandom(int bitLength)
  {
    if (bitLength <= 0) return BigInt(0);
    // Seed a new generator. For one-off calls this is fine.
    std::mt19937 generator(std::chrono::steady_clock::now().time_since_epoch().count());
    
    BigInt result = generateRandom(bitLength, generator);
    
    // Ensure the most significant bit is 1 to have the desired bit length
    if(bitLength > 0) {
        result.bits.resize(bitLength, false);
        result.bits[bitLength-1] = true;
    }
    result.trim();
    return result;
  }

  // Miller-Rabin round for a fixed witness.
  bool millerRabinTestBase(BigInt d, const BigInt &a) const {
    BigInt x = modPow(a, d, *this);

    if (x == 1 || x == *this - 1) {
        return true;
    }

    while (d != *this - 1) {
        x = (x * x) % *this;
        d <<= 1;
        if (x == 1) return false;
        if (x == *this - 1) return true;
    }

    return false;
  }

  // Miller-Rabin test with a random witness, avoiding re-seeding in a loop.
  bool millerRabinTest(BigInt d, std::mt19937& generator) const {
    // Generate a random witness 'a' in the range [2, n-2].
    BigInt upper_bound = *this - 2;
    BigInt a;
    do {
        // Generate a random number with the same bit length as `this` to get good distribution.
        a = BigInt::generateRandom(this->bits.size(), generator);
    } while (a < 2 || a > upper_bound);

    return millerRabinTestBase(d, a);
  }

private:
  bool mrRoundMontgomery(const Montgomery &mont,
                         const std::vector<uint64_t> &d, int s,
                         const std::vector<uint64_t> &a) const
  {
    std::vector<uint64_t> x = mont.pow(mont.toMont(a), d);

    if (Montgomery::cmpN(x.data(), mont.oneM.data(), mont.n) == 0) return true;
    if (Montgomery::cmpN(x.data(), mont.negOneM.data(), mont.n) == 0) return true;

    std::vector<uint64_t> sq(mont.n);
    for (int r = 1; r < s; ++r) {
      mont.mul(x.data(), x.data(), sq.data());
      x.swap(sq);
      if (Montgomery::cmpN(x.data(), mont.oneM.data(), mont.n) == 0) return false;
      if (Montgomery::cmpN(x.data(), mont.negOneM.data(), mont.n) == 0) return true;
    }
    return false;
  }

  // Miller-Rabin in limb/Montgomery arithmetic. Used for candidates above the
  // deterministic small-number range, where the vector<bool> arithmetic is far
  // too slow for 1024/2048-bit prime generation.
  bool isPrimeMontgomery(int k) const {
    std::vector<uint64_t> mod = toLimbs();
    Montgomery mont(mod);

    // n - 1 = d * 2^s, with d odd.
    std::vector<uint64_t> d = mod;
    d[0] -= 1; // modulus is odd
    int s = 0;
    while ((d[0] & 1) == 0) {
      Montgomery::shr1(d);
      ++s;
    }

    std::mt19937 generator(std::chrono::steady_clock::now().time_since_epoch().count());
    for (int round = 0; round < k; ++round) {
      if (!mrRoundMontgomery(mont, d, s, mont.randomWitness(generator))) return false;
    }
    return true;
  }

public:
  // isPrime test, updated to use the new millerRabinTest.
  // Increased default rounds to 40 for better security with large primes.
  bool isPrime(int k = 40) const {
    if (*this <= 1) return false;
    if (*this == 2 || *this == 3) return true;
    if (this->isEven() || *this == 4) return false;

    BigInt d = *this - 1;
    while (d.isEven()) {
        d >>= 1;
    }

    // For n < 2^81 the first 13 prime bases are a proven deterministic test
    // (Jaeschke/Sorenson-Webster bounds). With k >= 13 this avoids random
    // rounds entirely; smaller k honours the requested number of rounds.
    if (bits.size() <= 81) {
        static const int bases[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41};
        const int rounds = std::min(k, 13);
        for (int i = 0; i < rounds; ++i) {
            int a = bases[i];
            if (*this == a) return true;
            if (*this < a) continue;
            if (!millerRabinTestBase(d, BigInt(a))) return false;
        }
        return true;
    }

    // Large candidates use the limb-based Montgomery path.
    return isPrimeMontgomery(k);
  }

  // Baillie-PSW probable-prime test (Miller-Rabin base 2 + strong Lucas),
  // followed by `extraRounds` random Miller-Rabin rounds.
  bool isPrimeBPSW(int extraRounds = 0) const {
    if (*this <= 1) return false;
    if (*this == 2 || *this == 3) return true;
    if (isEven()) return false;
    if (bits.size() <= 81) return isPrime(13);

    std::vector<uint64_t> mod = toLimbs();
    Montgomery mont(mod);

    // n - 1 = d * 2^s
    std::vector<uint64_t> d = mod;
    d[0] -= 1;
    int s = 0;
    while ((d[0] & 1) == 0) {
      Montgomery::shr1(d);
      ++s;
    }

    // Miller-Rabin, base 2.
    std::vector<uint64_t> two(1, 2);
    if (!mrRoundMontgomery(mont, d, s, two)) return false;

    // n + 1 = dL * 2^sL. Allow n+1 to need one extra limb (n = 2^(64k)-1).
    std::vector<uint64_t> np1 = mod;
    np1.push_back(0);
    for (size_t i = 0; i < np1.size(); ++i) {
      if (++np1[i] != 0) break;
    }
    std::vector<uint64_t> dL = np1;
    int sL = 0;
    while ((dL[0] & 1) == 0) {
      Montgomery::shr1(dL);
      ++sL;
    }

    // Selfridge parameter D: 5, -7, 9, -11, ...
    int64_t absD = 5;
    int sgn = 1;
    int64_t D = 0;
    while (true) {
      D = sgn * absD;
      int j = jacobiSmallD(D, mod);
      if (j == -1) break;
      if (j == 0) return false;
      if (sgn == 1) {
        sgn = -1;
        absD += 2;
      } else {
        sgn = 1;
        absD += 2;
      }
      if (absD > 1000) return false; // perfect square or pathological input
    }

    int64_t Q = (1 - D) / 4;
    if (!mont.strongLucas(D, Q, dL, sL)) return false;

    if (extraRounds > 0) {
      std::mt19937 generator(std::chrono::steady_clock::now().time_since_epoch().count());
      for (int i = 0; i < extraRounds; ++i) {
        if (!mrRoundMontgomery(mont, d, s, mont.randomWitness(generator))) return false;
      }
    }
    return true;
  }

  static BigInt generatePrime(int bitLength)
  {
    // BPSW plus two random Miller-Rabin rounds is the fast default.
    return generatePrime(bitLength, 2);
  }

  // Randomized trial-division + BPSW/Miller-Rabin generator. Used for sizes
  // up to 81 bits (where isPrime() is deterministic and cheap) and as a fallback.
  static BigInt generatePrimeSimple(int bitLength, int mrRounds)
  {
    if (bitLength < 2) return BigInt(2);

    // Precomputed small primes for quick trial division (all primes < 1000)
    static const int smallPrimes[] = {
        3,5,7,11,13,17,19,23,29,31,37,41,43,47,53,59,61,67,71,73,79,83,89,97,
        101,103,107,109,113,127,131,137,139,149,151,157,163,167,173,179,181,191,193,197,199,
        211,223,227,229,233,239,241,251,257,263,269,271,277,281,283,293,307,311,313,317,331,
        337,347,349,353,359,367,373,379,383,389,397,401,409,419,421,431,433,439,443,449,457,
        461,463,467,479,487,491,499,503,509,521,523,541,547,557,563,569,571,577,587,593,599,
        601,607,613,617,619,631,641,643,647,653,659,661,673,677,683,691,701,709,719,727,733,
        739,743,751,757,761,769,773,787,797,809,811,821,823,827,829,839,853,857,859,863,877,
        881,883,887,907,911,919,929,937,941,947,953,967,971,977,983,991,997};

    std::mt19937 generator(std::chrono::steady_clock::now().time_since_epoch().count());

    while (true) {
      BigInt candidate = BigInt::generateRandom(bitLength, generator);

      // MSB = 1 gives the requested bit length, LSB = 1 keeps it odd.
      candidate.bits.resize(bitLength, false);
      candidate.bits[bitLength - 1] = true;
      candidate.bits[0] = true;
      candidate.trim();

      // Trial division. For bitLength <= 10 the candidate may itself be one of
      // the small primes, in which case it must not be rejected.
      const bool checkEqual = (bitLength <= 10);
      std::vector<uint64_t> limbs = candidate.toLimbs();
      bool composite = false;
      for (int p : smallPrimes) {
        if (checkEqual && candidate == p) continue;
        if (smallModLimbs(limbs, p) == 0) {
            composite = true;
            break;
        }
      }

      if (!composite) {
        bool isP = (bitLength <= 81) ? candidate.isPrime(13)
                                     : candidate.isPrimeBPSW(mrRounds);
        if (isP) return candidate;
      }
    }
  }

  // Odd primes below the sieving limit, built once on first use.
  // The bound and the window size can be tuned at compile time with
  // -DFBIGINT_SIEVE_LIMIT=... and -DFBIGINT_SIEVE_WINDOW=...
  static const std::vector<uint32_t>& sievePrimes()
  {
#ifdef FBIGINT_SIEVE_LIMIT
    static const uint32_t kLimit = FBIGINT_SIEVE_LIMIT;
#else
    static const uint32_t kLimit = 200000;
#endif
    static const std::vector<uint32_t> primes = []() {
      std::vector<bool> composite(kLimit + 1, false);
      std::vector<uint32_t> result;
      for (uint32_t i = 3; i <= kLimit; i += 2) {
        if (!composite[i]) {
          result.push_back(i);
          if ((uint64_t)i * i <= kLimit) {
            for (uint64_t j = (uint64_t)i * i; j <= kLimit; j += 2 * (uint64_t)i) {
              composite[(size_t)j] = true;
            }
          }
        }
      }
      return result;
    }();
    return primes;
  }

  // Sieve one random window and return a probable prime, or zero.
  static BigInt primeFromSieveWindow(int bitLength, int mrRounds,
                                     std::mt19937 &generator)
  {
#ifdef FBIGINT_SIEVE_WINDOW
    static const int kWindow = FBIGINT_SIEVE_WINDOW;
#else
    static const int kWindow = 4096;
#endif
    static const BigInt kTwo(2);
    std::vector<bool> composite(kWindow);

    BigInt start = BigInt::generateRandom(bitLength, generator);
    start.bits.resize(bitLength, false);
    start.bits[bitLength - 1] = true;
    start.bits[0] = true;
    start.trim();

    std::fill(composite.begin(), composite.end(), false);
    std::vector<uint64_t> startLimbs = start.toLimbs();

    // For each odd prime p, the first offset j with (start + 2*j) % p == 0
    // is j = (-start mod p) * inverse(2) mod p.
    for (uint32_t p : sievePrimes()) {
      uint32_t r = smallModLimbs(startLimbs, p);
      uint32_t rhs = (r == 0) ? 0 : p - r;
      uint32_t inv2 = (p + 1) / 2;
      uint32_t j = static_cast<uint32_t>((static_cast<uint64_t>(rhs) * inv2) % p);
      for (; j < static_cast<uint32_t>(kWindow); j += p) {
        composite[j] = true;
      }
    }

    BigInt candidate = start;
    for (int j = 0; j < kWindow; ++j) {
      if (!composite[j] && static_cast<int>(candidate.bits.size()) == bitLength) {
        bool isP = (bitLength <= 81) ? candidate.isPrime(13)
                                     : candidate.isPrimeBPSW(mrRounds);
        if (isP) return candidate;
      }
      candidate += kTwo;
    }
    return BigInt(0);
  }

  // Fast generator: pick random windows and sieve them before BPSW/MR.
  static BigInt generatePrimeFast(int bitLength, int mrRounds)
  {
    // Up to 81 bits the deterministic Miller-Rabin path in isPrime() is cheap
    // enough that the sieve costs more than it saves. It also keeps the window
    // from overflowing the requested bit range for small sizes.
    if (bitLength < 82) {
      return generatePrimeSimple(bitLength, mrRounds);
    }

    std::mt19937 generator(std::chrono::steady_clock::now().time_since_epoch().count());
    while (true) {
      BigInt p = primeFromSieveWindow(bitLength, mrRounds, generator);
      if (p) return p;
    }
  }

  static BigInt generatePrimeFast(int bitLength)
  {
    return generatePrimeFast(bitLength, 2);
  }

#ifdef FBIGINT_ENABLE_THREADS
  // Optional parallel candidate search. Requires -DFBIGINT_ENABLE_THREADS
  // (and -pthread when linking on POSIX systems).
  static BigInt generatePrimeParallel(int bitLength, int mrRounds = 2,
                                      int threadCount = 0)
  {
    if (bitLength < 82) {
      return generatePrimeSimple(bitLength, mrRounds);
    }
    if (threadCount <= 0) {
      threadCount = static_cast<int>(std::thread::hardware_concurrency());
    }
    if (threadCount < 1) threadCount = 1;
    if (threadCount > 64) threadCount = 64;
    if (threadCount == 1) return generatePrimeFast(bitLength, mrRounds);

    std::atomic<bool> found(false);
    std::mutex mtx;
    BigInt result(0);
    const uint64_t seedBase =
        static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());

    std::vector<std::thread> workers;
    workers.reserve(threadCount);
    try {
      for (int t = 0; t < threadCount; ++t) {
        workers.emplace_back([&, t]() {
          try {
            std::mt19937 gen(static_cast<uint32_t>(
                seedBase + 0x9e3779b97f4a7c15ULL * (t + 1)));
            while (!found.load(std::memory_order_relaxed)) {
              BigInt p = primeFromSieveWindow(bitLength, mrRounds, gen);
              if (p) {
                std::lock_guard<std::mutex> lock(mtx);
                if (!found.exchange(true)) result = p;
                return;
              }
            }
          } catch (...) {
            // Let the remaining workers continue; the caller falls back to
            // the single-threaded path if no result is produced.
          }
        });
      }
    } catch (...) {
      // If a thread cannot be created, let the existing workers finish.
    }

    for (auto &worker : workers) worker.join();
    if (!result) return generatePrimeFast(bitLength, mrRounds);
    return result;
  }
#endif

  static BigInt generatePrime(int bitLength, int mrRounds)
  {
    if (bitLength < 2) return BigInt(2);
    if (bitLength < 82) return generatePrimeSimple(bitLength, mrRounds);
    return generatePrimeFast(bitLength, mrRounds);
  }

  // Generate two distinct primes of roughly half totalBits each (useful for RSA keygen)
  static std::pair<BigInt, BigInt> generatePrimePair(int totalBits, int mrRounds=2) {
    // There is no pair of distinct primes with 1+1 or 2+2 bits.
    if (totalBits < 3 || totalBits == 4) {
      throw std::invalid_argument("generatePrimePair requires totalBits >= 3 and != 4");
    }
    int pBits = totalBits / 2;
    int qBits = totalBits - pBits; // ensure total
    BigInt p = generatePrime(pBits, mrRounds);
    BigInt q;
    do { q = generatePrime(qBits, mrRounds); } while (q == p);
    return {p, q};
  }

  bool isEven() const
  {
    // A number is even if its LSB is 0.
    // Since we can't be 0 here (checked by `if(!*this)`), we check the first bit.
    return bits.size() > 0 && !bits[0];
  }

  static BigInt gcd(BigInt a, BigInt b)
  {
    a = a.abs();
    b = b.abs();

    if (a == 0) return b;
    if (b == 0) return a;

    int shift = 0;
    while (a.isEven() && b.isEven()) {
      a >>= 1;
      b >>= 1;
      shift++;
    }
    while (a.isEven()) {
      a >>= 1;
    }
    do {
      while (b.isEven()) {
        b >>= 1;
      }
      if (a > b) {
        std::swap(a, b);
      }
      b -= a;
    } while (b != 0);

    return a << shift;
  }

private:
  static BigInt modPowMontgomery(const BigInt &base, const BigInt &exp, const BigInt &modulus)
  {
    std::vector<uint64_t> m = modulus.toLimbs();
    Montgomery mont(m);
    std::vector<uint64_t> b = base.toLimbs();
    std::vector<uint64_t> e = exp.toLimbs();
    std::vector<uint64_t> bm = mont.toMont(b);
    std::vector<uint64_t> rm = mont.pow(bm, e);
    return fromLimbs(mont.fromMont(rm));
  }

public:
  static BigInt modPow(BigInt base, BigInt exp, BigInt modulus)
  {
    if (modulus == 0) {
      throw std::invalid_argument("Division by zero in modPow");
    }
    if (modulus < 0) modulus = -modulus;
    if (modulus == 1) return 0;

    if (exp < 0) {
      BigInt inverse = modInverse(base, modulus);
      if (inverse == 0) {
        // modulus > 1, so 0 can only mean "not invertible".
        throw std::domain_error("modPow: negative exponent requires an invertible base");
      }
      return modPow(inverse, -exp, modulus);
    }

    base %= modulus;
    if (base < 0) base += modulus; // canonical residue in [0, modulus)

    // Large odd moduli are much faster in limb/Montgomery form.
    if (!modulus.isEven() && modulus.bits.size() >= 128) {
      return modPowMontgomery(base, exp, modulus);
    }

    // Sliding-window exponentiation. It saves roughly one multiplication per
    // few exponent bits compared with the plain square-and-multiply loop.
    const int expBits = static_cast<int>(exp.bits.size());
    int w = 1;
    if (expBits > 8)   w = 2;
    if (expBits > 24)  w = 3;
    if (expBits > 64)  w = 4;
    if (expBits > 160) w = 5;
    if (expBits > 384) w = 6;

    // Odd powers of base: powers[1], powers[3], ..., powers[2^w - 1].
    const int tableSize = 1 << w;
    std::vector<BigInt> powers(tableSize);
    powers[1] = base;
    if (w > 1) {
      BigInt base2 = (base * base) % modulus;
      for (int v = 3; v < tableSize; v += 2) {
        powers[v] = (powers[v - 2] * base2) % modulus;
      }
    }

    BigInt result = 1;
    int i = expBits - 1;
    while (i >= 0) {
      if (!exp.bits[i]) {
        result = (result * result) % modulus;
        --i;
        continue;
      }

      // Take the longest window ending at i whose low bit is set.
      int low = std::max(0, i - w + 1);
      while (!exp.bits[low]) ++low;

      int value = 0;
      for (int b = i; b >= low; --b) {
        value = (value << 1) | (exp.bits[b] ? 1 : 0);
      }
      for (int b = low; b <= i; ++b) {
        result = (result * result) % modulus;
      }
      result = (result * powers[value]) % modulus;
      i = low - 1;
    }
    return result;
  }

  static BigInt modInverse(BigInt a, BigInt p)
  {
    if (p == 0) {
      throw std::invalid_argument("Division by zero in modInverse");
    }
    p = p.abs();
    if (p == 1) return BigInt(0); // canonical residue modulo 1

    // Use a canonical residue so negative inputs get the right inverse.
    BigInt nr = a % p;
    if (nr < 0) nr += p;

    BigInt val(0);
    BigInt nt(1);
    BigInt r(p);

    while (nr != 0)
    {
      auto dm = r.divmod(nr);
      BigInt q = dm.first;

      BigInt tmp = nt;
      nt = val - q * nt;
      val = tmp;

      tmp = nr;
      nr = dm.second;
      r = tmp;
    }

    if (r != 1) {
        return BigInt(0); // No modular inverse exists
    }

    val %= p;
    if (val < 0)
      val += p;

    return val;
  }

  friend std::ostream &operator<<(std::ostream &os, const BigInt &bi);

};

inline std::ostream &operator<<(std::ostream &os, const BigInt &bi)
{
    if (!bi) {
        os << "0";
        return os;
    }
    if (bi.sign) {
        os << "-";
    }

    std::function<std::string(const BigInt&)> to_string_rec =
        [&](const BigInt& n) -> std::string {
        if (n.bits.size() < 60) {
            unsigned long long val = 0;
            for(size_t i = 0; i < n.bits.size(); ++i) {
                if (n.bits[i]) {
                    val |= (1ULL << i);
                }
            }
            return std::to_string(val);
        }

        size_t num_digits_approx = (n.bits.size() * 1000) / 3322 + 1;
        size_t k = num_digits_approx / 2;
        if (k == 0) k = 1;

        BigInt ten_k = BigInt(10).pow(k);
        auto dm = n.divmod(ten_k);

        std::string r_str = to_string_rec(dm.second);

        if (dm.first == 0) {
            return r_str;
        }

        std::string q_str = to_string_rec(dm.first);

        // Prepend zeros to the remainder string if necessary
        while (r_str.length() < k) {
            r_str.insert(0, 1, '0');
        }

        return q_str + r_str;
    };

    os << to_string_rec(bi.abs());
    return os;
}
