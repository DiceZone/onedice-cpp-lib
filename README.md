# onedice-cpp-lib

A dependency-free **C++17** implementation of the [OneDice V1](https://github.com/OlivOS-Team/lib-onedice) unified dice-string standard — the C++ counterpart to the official Python / Kotlin / Rust / TypeScript reference libraries.

## Usage

```cpp
#include "onedice/onedice.h"

onedice::RD dice("(1d8+2d100)*1d10");
if (dice.roll() == 0) {
    long long result = dice.resInt();   // e.g. 1296
    std::string how  = dice.detail();   // human-readable breakdown
}
```

Or the one-shot form:

```cpp
auto r = onedice::eval("4d6kh3");       // DND ability score
if (r.ok) std::cout << r.value << " " << r.detail;
```

`detail` is `expression=process=result`. The parts are also available on their own
(`expression`, `process`, `result`), together with `rounds` (dice pools, one round
per line), `brief` (each part reduced to its result) and `tuple`.

When the text also holds a reason, `prefixLength` returns where the expression ends:

```cpp
const std::string text = "3d6+2 attack";
const size_t end = onedice::prefixLength(text);     // 5
auto r = onedice::eval(text.substr(0, end));
```

Syntax is checked completely before the first die is rolled, and failures are classified so callers can build a safe parser chain:

```cpp
auto r = onedice::eval(expr);
if (!r.ok && r.errorKind == onedice::ErrorKind::UnsupportedSyntax) {
    // It is safe to let another expression engine try the input.
} else if (!r.ok) {
    // Evaluation failed (for example division by zero); do not reroll elsewhere.
}
```

You can inject your own RNG (e.g. a seeded or session-shared generator):

```cpp
onedice::RD d("3d6");
d.setRandom([](long long faces){ return /* 1..faces */; });
```

## Supported

| Feature | Syntax |
|---|---|
| Arithmetic & precedence | `+ - * / ^ ( )`, `x` as `*` |
| Multi-face dice | `AdB` (face defaults configurable) |
| Keep highest / lowest | `kh kl dh dl`, and `d`-suffix `k/q` |
| Clamp each die | `max` / `min` |
| Penalty / bonus (COC) | `ApB` / `AbB` |
| Infinite adding pool | `AaBkCqDmE` |
| Double-cross pool | `AcBmC` |
| FATE / Fudge | `Af`, `AdfB`, `f` |
| Comparison / bitwise | `< >`, `& \|` |
| Tuples | `[a,b,c]`, slice `sp`, eject `tp`, loop `lp` |
| Condition, sum of 1..A | `A?B:C`, `A?` |
| Temporary values | `$t1=3`, `$t1` (within one expression) |

## Not yet implemented (roadmap)

Factorial, `xo` explode and environment variables. Contributions welcome.

## Build

```bash
cmake -B build -S . && cmake --build build
./build/onedice-example     # runs the smoke test
```

Integrate into your project via CMake:

```cmake
add_subdirectory(onedice-cpp-lib)
target_link_libraries(your_target PRIVATE onedice::onedice)
```

## License

MIT (see LICENSE), matching the [OneDice](https://github.com/OlivOS-Team/onedice) project.
