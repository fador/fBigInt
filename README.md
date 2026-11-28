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
- Fast prime generation with a windowed small-prime sieve, 64-bit-limb Montgomery arithmetic, and Miller-Rabin (`generatePrimeFast` / `generatePrime` / `generatePrimePair`).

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

Generate a random 512-bit probable prime (default 40 MR rounds):

```cpp
BigInt p = BigInt::generatePrime(512);
```

`generatePrime` uses a windowed sieve: a random odd start is chosen and a whole
window of candidates is sieved with every prime below 200000 before Miller-Rabin.
This removes most candidates without a per-candidate `smallMod()` pass. Large
candidates use 64-bit-limb Montgomery arithmetic, so 1024- and 2048-bit primes
take well under a few seconds. The same implementation is available directly as
`generatePrimeFast`:

```cpp
BigInt p = BigInt::generatePrimeFast(512);
```

For sizes up to 81 bits `generatePrimeFast` falls back to the simple path: Miller-Rabin
with the first 13 prime bases is a proven deterministic test there, and the sieve
would cost more than it saves.

Generate RSA-style two distinct primes totaling 1024 bits (40 MR rounds):

```cpp
auto pq = BigInt::generatePrimePair(1024, 40);
BigInt p = pq.first;
BigInt q = pq.second;
BigInt n = p * q;
```

Increase the Miller-Rabin rounds for higher confidence (at cost of time). 40
rounds on 512+ bit numbers gives extremely low error probability.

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