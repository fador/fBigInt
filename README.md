# Fador's BigInt Library

The fBigInt library is a single header C++ library for arbitrary-precision integer arithmetic. It provides a `BigInt` class that can represent integers of any size, limited only by the amount of memory available.

## Features

The BigInt library provides the following features:

- Support for integers of any size, limited only by the amount of memory available.
- Fast primality testing using the Miller-Rabin algorithm.
- Support for basic arithmetic operations, including addition, subtraction, multiplication, and division.
- Support for comparison operations, including equality, inequality, less than, and greater than.
- Support for conversion to and from decimal and binary strings.
- Support for random number generation.
- Support for modular arithmetic operations, including modular addition, subtraction, multiplication, and exponentiation.
- Support for computing the greatest common divisor and the modular inverse of two integers.
- Fast prime generation with a windowed small-prime sieve, 64-bit-limb Montgomery arithmetic, and Baillie-PSW (`generatePrimeFast` / `generatePrime` / `generatePrimePair`).

**Note:** The bitwise operators `&`, `|`, `^` operate on magnitudes and ignore the sign; they are intended for non-negative values.

## Usage

To use the BigInt library, simply include the `fbigint.hpp` header file in your C++ code:

```cpp
#include "fbigint.hpp"
```

You can then create `BigInt` objects and perform arithmetic and comparison operations on them:

```cpp
BigInt a("12345678901234567890");
BigInt b("98765432109876543210");

BigInt c = a + b;
BigInt d = a * b;

if (c < d) {
    std::cout << "c is less than d" << std::endl;
} else {
    std::cout << "c is greater than or equal to d" << std::endl;
}
```

### Prime generation

Generate a random 512-bit probable prime (BPSW + 2 MR rounds by default):

```cpp
BigInt p = BigInt::generatePrime(512);
```

`generatePrime` uses a windowed sieve: a random odd start is chosen and a whole
window of candidates is sieved with every prime below 200000 before the
primality test. This removes most candidates without a per-candidate
`smallMod()` pass. Large candidates use 64-bit-limb Montgomery arithmetic and
the Baillie-PSW test (Miller-Rabin base 2 plus a strong Lucas test), followed by
`mrRounds` random Miller-Rabin rounds (default 2). The same implementation is
available directly as `generatePrimeFast`:

```cpp
BigInt p = BigInt::generatePrimeFast(512);
```

For sizes up to 81 bits the generators use Miller-Rabin with the first 13 prime
bases, which is a proven deterministic test there and is faster than the sieve.

Generate RSA-style two distinct primes totaling 1024 bits:

```cpp
auto pq = BigInt::generatePrimePair(1024);   // BPSW + 2 MR rounds each
BigInt p = pq.first;
BigInt q = pq.second;
BigInt n = p * q;
```

The `mrRounds` argument means additional random Miller-Rabin rounds after BPSW.
Increase it for more confidence at the cost of time:

```cpp
BigInt p = BigInt::generatePrime(512, 8);    // BPSW + 8 MR rounds
```

`isPrime(k)` is unchanged: it performs `k` random Miller-Rabin rounds directly
(40 by default) and is a separate API from the generator's BPSW path.
`isPrimeBPSW(extraRounds)` exposes the BPSW test directly.

### Parallel prime search (optional)

Compile with `-DFBIGINT_ENABLE_THREADS` (and `-pthread` when linking on POSIX)
to enable parallel candidate search:

```cpp
// bitLength, extra MR rounds, thread count (0 = hardware_concurrency)
BigInt p = BigInt::generatePrimeParallel(2048, 2, 4);
```

The regular `generatePrime` / `generatePrimeFast` paths stay single-threaded.

## Installation

To install the fBigInt library, simply clone the repository and build the library using CMake:

```bash
git clone https://github.com/fador/fBigInt.git
cd fBigInt
mkdir build
cd build
cmake ..
make
sudo make install
```

Optionally you can also run `make test` for the tests.

This will build the library and install the header file to the appropriate system directories.

## License

The fBigInt library is licensed under the permissive BSD 2-Clause License. See the `LICENSE` file for details.

## Contributing

Contributions to the fBigInt library are welcome. To contribute, simply fork the repository, make your changes, and submit a pull request.