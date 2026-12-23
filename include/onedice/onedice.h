#pragma once
// ─── onedice-cpp-lib ─────────────────────────────────────────
// A C++17 implementation of the OneDice V1 unified dice-string
// standard (https://github.com/OlivOS-Team/lib-onedice), joining
// the Python / Kotlin / Rust / TypeScript reference libraries.
//
// Supported:
//   + - * x / ^  ( )          arithmetic, left to right within a priority
//   AdB                       dice, with kC / qC (keep), pC / bC, aC
//   AbB / ApB                 COC bonus / penalty dice
//   AaBkCqDmE                 infinite adding pool
//   AcBmC                     double-cross adding pool
//   AfB / Adf / f             FATE / Fudge dice
//   kh kl dh dl min max       keep, drop and clamp
//   < >  & |                  comparison, bitwise
//   A?B:C  A?                 condition, sum of 1..A
//   [a,b,c] sp tp lp          tuples, slice, eject, loop
//   $tN $tN=V                 temporary values within one expression

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace onedice {

/// Returns a uniform random integer in [1, faces].
using RandomFn = std::function<long long(long long faces)>;

enum class ErrorKind {
    None,
    UnsupportedSyntax,      // nothing was rolled; another engine may try
    Evaluation,
};

struct Result {
    bool        ok    = false;
    long long   value = 0;     // final scalar result
    std::string detail;        // "expression=process=result", ready to show
    std::string error;         // non-empty on failure
    ErrorKind   errorKind = ErrorKind::None;

    std::string expression;    // "2D6+3" for simple dice, else as written
    std::string process;       // "{5+4}(9)+3"; empty for a single die
    std::string result;        // the value, or "1, 2, 3" for a tuple
    std::string rounds;        // process with every pool round on its own line
    std::string brief;         // process with each part reduced to its result
    std::vector<long long> tuple;   // items when the result is a tuple
};

/// One-shot evaluation. If @p rng is null a default PRNG is used. Syntax is
/// checked completely before the first die is rolled.
Result eval(const std::string& expr, int defaultFace = 100, RandomFn rng = nullptr);

/// Bytes at the start of @p text made only of numbers and OneDice operators,
/// i.e. the expression in front of a reason ("3d6+2 attack"). Not a syntax check.
size_t prefixLength(const std::string& text);

/// Class API mirroring the other OneDice reference libraries.
///   onedice::RD d("(1d8+2d100)*1d10"); d.roll(); d.resInt();
class RD {
public:
    explicit RD(std::string expr, int defaultFace = 100)
        : expr_(std::move(expr)), defaultFace_(defaultFace) {}

    /// Evaluate; returns 0 on success, non-zero on error.
    int roll() {
        res_ = eval(expr_, defaultFace_, rng_);
        return res_.ok ? 0 : 1;
    }

    bool ok() const { return res_.ok; }
    long long resInt() const { return res_.value; }
    const std::string& resError() const { return res_.error; }
    const std::string& detail() const { return res_.detail; }
    void setRandom(RandomFn fn) { rng_ = std::move(fn); }

private:
    std::string expr_;
    int         defaultFace_;
    RandomFn    rng_;
    Result      res_;
};

}  // namespace onedice
