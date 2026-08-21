#pragma once
// ─── onedice-cpp-lib ─────────────────────────────────────────
// A C++17 implementation of the OneDice V1 unified dice-string
// standard (https://github.com/OlivOS-Team/lib-onedice), joining
// the Python / Kotlin / Rust / TypeScript reference libraries.
//
// Supported (V1 core):
//   + - * / ^  ( )            arithmetic & precedence
//   AdB                       dice (with kh/kl/dh/dl, p/b, a-conversion)
//   ApB / AbB                 COC penalty / bonus dice
//   AaBkCqDmE                 infinite adding pool
//   AcBmC                     double-cross adding pool
//   Af / AdfB / f             FATE / Fudge pool
//   kh/kl/dh/dl, max/min      keep-highest/lowest, clamp
//   < >  & |                  comparison, bitwise
//   [a,b,c]                   tuples
//
// Not yet implemented (see README): ?: ternary, $t temp vars,
//   lp loop, sp slice, tp eject, factorial, xo explode, env vars.

#include <string>
#include <vector>
#include <functional>
#include <cstdint>

namespace onedice {

/// Returns a uniform random integer in [1, faces].
using RandomFn = std::function<long long(long long faces)>;

enum class ErrorKind {
    None,
    UnsupportedSyntax,
    Evaluation,
};

struct Result {
    bool        ok    = false;
    long long   value = 0;     // final scalar result
    std::string detail;        // human-readable breakdown
    std::string error;         // non-empty on failure
    ErrorKind   errorKind = ErrorKind::None;
};

/// One-shot evaluation. If @p rng is null a default PRNG is used.
Result eval(const std::string& expr, int defaultFace = 100, RandomFn rng = nullptr);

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
