#include "onedice/onedice.h"

#include <random>
#include <stdexcept>
#include <sstream>
#include <algorithm>
#include <cctype>
#include <cmath>

namespace onedice {
namespace {

// ─── Default RNG ─────────────────────────────────────────────
long long defaultRng(long long faces) {
    static thread_local std::mt19937_64 gen(std::random_device{}());
    if (faces < 1) faces = 1;
    std::uniform_int_distribution<long long> d(1, faces);
    return d(gen);
}

// ─── Tokens ──────────────────────────────────────────────────
enum class Tok { Num, Op, Kw, End };
struct Token {
    Tok type = Tok::End;
    long long num = 0;
    std::string text;   // operator char or keyword
};

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct EvalError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::vector<Token> tokenize(const std::string& src) {
    std::string s;
    for (char c : src) if (!std::isspace((unsigned char)c)) s += (char)std::tolower((unsigned char)c);

    std::vector<Token> out;
    size_t i = 0;
    auto starts = [&](const char* w) { return s.compare(i, std::string(w).size(), w) == 0; };
    while (i < s.size()) {
        char c = s[i];
        if (std::isdigit((unsigned char)c)) {
            long long n = 0;
            while (i < s.size() && std::isdigit((unsigned char)s[i])) n = n * 10 + (s[i++] - '0');
            out.push_back({Tok::Num, n, ""});
            continue;
        }
        if (std::isalpha((unsigned char)c)) {
            const char* kw = nullptr;
            if (starts("max") || starts("min")) { out.push_back({Tok::Kw, 0, s.substr(i,3)}); i += 3; continue; }
            for (const char* k : {"kh","kl","dh","dl","df"}) if (starts(k)) { kw = k; break; }
            if (kw) { out.push_back({Tok::Kw, 0, kw}); i += 2; continue; }
            std::string single(1, c);
            if (std::string("dacfbpkqmx").find(c) != std::string::npos) {
                out.push_back({Tok::Kw, 0, single}); ++i; continue;
            }
            throw ParseError("unknown token '" + single + "'");
        }
        if (std::string("+-*/^()[],<>&|").find(c) != std::string::npos) {
            out.push_back({Tok::Op, 0, std::string(1, c)}); ++i; continue;
        }
        throw ParseError(std::string("unexpected character '") + c + "'");
    }
    out.push_back({Tok::End, 0, ""});
    return out;
}

// ─── Value carried through evaluation ───────────────────────
struct E {
    long long val = 0;              // scalar value (used by arithmetic)
    std::vector<long long> tuple;   // multi-value (used by kh/kl/...)
    std::string detail;             // breakdown text
};

E num(long long n, const std::string& d) { return E{n, {n}, d}; }

// ─── Parser / evaluator ─────────────────────────────────────
struct Parser {
    std::vector<Token> toks;
    size_t pos = 0;
    RandomFn rng;
    int defaultFace;

    const Token& peek() const { return toks[pos]; }
    bool isOp(const char* o) const { return peek().type == Tok::Op && peek().text == o; }
    bool isKw(const char* k) const { return peek().type == Tok::Kw && peek().text == k; }
    bool atomAhead() const {
        const Token& t = peek();
        return t.type == Tok::Num || (t.type == Tok::Op && (t.text == "(" || t.text == "[" ||
               t.text == "+" || t.text == "-"));
    }
    long long roll(long long faces) { return rng ? rng(faces) : defaultRng(faces); }

    // top → compare → bitwise → addsub → muldiv → pow → modifier → dice → atom
    E parseTop() { return parseCompare(); }

    E parseCompare() {
        E l = parseBitwise();
        while (isOp("<") || isOp(">")) {
            std::string op = peek().text; ++pos;
            E r = parseBitwise();
            long long v = (op == "<") ? (l.val < r.val) : (l.val > r.val);
            l = num(v, l.detail + op + r.detail);
        }
        return l;
    }
    E parseBitwise() {
        E l = parseAddSub();
        while (isOp("&") || isOp("|")) {
            std::string op = peek().text; ++pos;
            E r = parseAddSub();
            long long v = (op == "&") ? (l.val & r.val) : (l.val | r.val);
            l = num(v, l.detail + op + r.detail);
        }
        return l;
    }
    E parseAddSub() {
        E l = parseMulDiv();
        while (isOp("+") || isOp("-")) {
            std::string op = peek().text; ++pos;
            E r = parseMulDiv();
            l = num(op == "+" ? l.val + r.val : l.val - r.val, l.detail + op + r.detail);
        }
        return l;
    }
    E parseMulDiv() {
        E l = parsePow();
        while (isOp("*") || isOp("/") || isKw("x")) {
            std::string op = isKw("x") ? "*" : peek().text; ++pos;
            E r = parsePow();
            if (op == "/") {
                if (r.val == 0) throw EvalError("division by zero");
                l = num(l.val / r.val, l.detail + "/" + r.detail);
            } else {
                l = num(l.val * r.val, l.detail + "*" + r.detail);
            }
        }
        return l;
    }
    E parsePow() {
        E l = parseModifier();
        if (isOp("^")) {
            ++pos;
            E r = parsePow();  // right associative
            long long v = (long long)std::llround(std::pow((double)l.val, (double)r.val));
            return num(v, l.detail + "^" + r.detail);
        }
        return l;
    }
    E parseModifier() {
        E l = parseDice();
        while (peek().type == Tok::Kw &&
               (isKw("kh") || isKw("kl") || isKw("dh") || isKw("dl") ||
                peek().text == "max" || peek().text == "min")) {
            std::string kw = peek().text; ++pos;
            long long b = atomAhead() ? parseDice().val : 1;
            l = applyModifier(kw, l, b);
        }
        return l;
    }

    E applyModifier(const std::string& kw, E l, long long b) {
        if (kw == "max" || kw == "min") {
            std::vector<long long> t = l.tuple;
            for (auto& v : t) v = (kw == "max") ? std::min(v, b) : std::max(v, b);
            long long s = 0; for (auto v : t) s += v;
            return E{s, t, l.detail + kw + std::to_string(b)};
        }
        // kh/kl keep the b highest/lowest dice; dh/dl drop them and keep the rest.
        std::vector<long long> t = l.tuple;
        const bool drop = (kw == "dh" || kw == "dl");
        if (drop) {
            if (b < 1) throw EvalError(kw + " needs a positive count");
            // Dropping every die leaves the roll unchanged, as in the reference implementation.
            const long long size = static_cast<long long>(t.size());
            const long long rest = b < size ? size - b : size;
            std::sort(t.begin(), t.end(), [&](long long a, long long c){ return kw == "dl" ? a > c : a < c; });
            t.resize(static_cast<size_t>(rest));
            long long sum = 0; for (auto v : t) sum += v;
            return E{sum, t, l.detail + kw + std::to_string(b)};
        }
        bool highest = (kw == "kh");
        std::sort(t.begin(), t.end(), [&](long long a, long long c){ return highest ? a > c : a < c; });
        if (b < 1) b = 1;
        if ((size_t)b > t.size()) b = (long long)t.size();
        std::vector<long long> kept(t.begin(), t.begin() + b);
        long long s = 0; for (auto v : kept) s += v;
        std::ostringstream d; d << l.detail << kw << b;
        return E{s, kept, d.str()};
    }

    E parseDice() {
        E left;
        bool implicit = false;
        if (peek().type == Tok::Kw && isDiceKw()) { left = num(1, ""); implicit = true; }
        else left = parseAtom();
        while (peek().type == Tok::Kw && isDiceKw()) {
            std::string kw = peek().text; ++pos;
            left = applyDice(kw, left, implicit);
            implicit = false;
        }
        return left;
    }
    bool isDiceKw() const {
        const std::string& k = peek().text;
        return k == "d" || k == "a" || k == "c" || k == "f" || k == "df" || k == "b" || k == "p";
    }

    E applyDice(const std::string& kw, const E& A, bool implicit) {
        if (kw == "f" || kw == "df") {
            long long n = implicit ? 4 : A.val;
            if (atomAhead()) parseAtom();  // B is meaningless, consume if present
            if (n < 1) n = 1; if (n > 1000) throw EvalError("too many dice");
            std::vector<long long> t; long long s = 0;
            std::ostringstream d; d << n << "dF[";
            for (long long i = 0; i < n; ++i) {
                long long v = roll(3) - 2;  // -1/0/+1
                t.push_back(v); s += v;
                if (i) d << ",";
                d << (v > 0 ? "+" : v < 0 ? "-" : "0");
            }
            d << "]";
            return E{s, t, d.str()};
        }
        if (kw == "a") return applyPool(A);
        if (kw == "c") return applyCross(A);
        if (kw == "b" || kw == "p") return applyBonusPenalty(kw == "b");

        // kw == "d": AdB, plus optional k/q keep or p/b suffix
        long long faces = atomAhead() ? parseAtom().val : defaultFace;
        long long count = A.val;
        if (count < 1) count = 1; if (count > 1000) throw EvalError("too many dice");
        if (faces < 1) throw EvalError("faces must be >= 1");
        std::vector<long long> t; long long s = 0;
        for (long long i = 0; i < count; ++i) { long long v = roll(faces); t.push_back(v); s += v; }
        std::ostringstream d; d << count << "d" << faces << "[";
        for (size_t i = 0; i < t.size(); ++i) { if (i) d << ","; d << t[i]; }
        d << "]";
        E res{s, t, d.str()};
        // d-suffix keep: k (highest) / q (lowest)
        if (isKw("k") || isKw("q")) {
            std::string kk = peek().text; ++pos;
            long long c = atomAhead() ? parseAtom().val : count;
            res = applyModifier(kk == "k" ? "kh" : "kl", res, c);
        }
        return res;
    }

    // AaBkCqDmE — infinite adding pool, result = success count.
    E applyPool(const E& A) {
        long long addLine = parseAtom().val;     // B 加骰线
        long long successLine = 8, reverse = -1, faces = 10;
        while (peek().type == Tok::Kw && (isKw("k") || isKw("q") || isKw("m"))) {
            std::string s = peek().text; ++pos;
            long long n = parseAtom().val;
            if (s == "k") successLine = n; else if (s == "q") reverse = n; else faces = n;
        }
        long long pool = A.val; if (pool < 1) pool = 1;
        std::vector<std::vector<long long>> rounds;
        long long all = 0;
        for (int r = 0; r < 100 && pool > 0; ++r) {
            std::vector<long long> dice; long long next = 0;
            for (long long i = 0; i < pool && all < 100000; ++i) {
                long long v = roll(faces); dice.push_back(v); ++all;
                if (v >= addLine) ++next;
            }
            rounds.push_back(dice);
            pool = next;
        }
        long long success = 0;
        std::ostringstream d; d << "{";
        bool firstR = true;
        for (auto& dice : rounds) {
            if (!firstR) d << "|"; firstR = false;
            for (size_t i = 0; i < dice.size(); ++i) {
                if (i) d << ",";
                d << dice[i];
                if (dice[i] >= successLine && (reverse < 0 || dice[i] <= reverse)) ++success;
            }
        }
        d << "}";
        return E{success, {success}, d.str() + ">" + std::to_string(success)};
    }

    // AcBmC — double-cross adding pool.
    E applyCross(const E& A) {
        long long addLine = parseAtom().val;     // B
        long long faces = 10;
        while (peek().type == Tok::Kw && isKw("m")) { ++pos; faces = parseAtom().val; }
        long long pool = A.val; if (pool < 1) pool = 1;
        std::vector<std::vector<long long>> rounds;
        long long guard = 0;
        for (int r = 0; r < 100 && pool > 0 && guard < 100000; ++r) {
            std::vector<long long> dice; long long next = 0;
            for (long long i = 0; i < pool; ++i) { long long v = roll(faces); dice.push_back(v); ++guard; if (v >= addLine) ++next; }
            rounds.push_back(dice);
            pool = next;
        }
        long long total = 0;
        if (!rounds.empty()) {
            total = (long long)(rounds.size() - 1) * faces;
            long long mx = 0; for (long long v : rounds.back()) mx = std::max(mx, v);
            total += mx;
        }
        std::ostringstream d; d << A.val << "c" << addLine << "=" << total;
        return E{total, {total}, d.str()};
    }

    // ApB / AbB — COC penalty/bonus dice (b = bonus/lower, p = penalty/higher).
    E applyBonusPenalty(bool bonus) {
        long long n = atomAhead() ? parseAtom().val : 1;
        if (n < 1) n = 1; if (n > 100) n = 100;
        long long base = roll(100);
        long long d100 = base, units = base % 10;
        std::vector<long long> extras;
        for (long long i = 0; i < n; ++i) {
            long long r = roll(10);
            long long tens = (units == 0) ? r : r - 1;
            extras.push_back(tens);
            if (bonus) { if (tens < d100 / 10) d100 = tens * 10 + units; }
            else       { if (tens > d100 / 10) d100 = tens * 10 + units; }
        }
        std::ostringstream d; d << base << "[" << (bonus ? "b" : "p") << ":";
        for (size_t i = 0; i < extras.size(); ++i) { if (i) d << " "; d << extras[i]; }
        d << "]=" << d100;
        return E{d100, {d100}, d.str()};
    }

    E parseAtom() {
        const Token& t = peek();
        if (t.type == Tok::Op && t.text == "-") { ++pos; E e = parseAtom(); return num(-e.val, "-" + e.detail); }
        if (t.type == Tok::Op && t.text == "+") { ++pos; return parseAtom(); }
        if (t.type == Tok::Num) { ++pos; return num(t.num, std::to_string(t.num)); }
        if (t.type == Tok::Op && t.text == "(") {
            ++pos; E e = parseTop();
            if (!isOp(")")) throw ParseError("expected ')'");
            ++pos; e.detail = "(" + e.detail + ")"; return e;
        }
        if (t.type == Tok::Op && t.text == "[") {
            ++pos;
            std::vector<long long> tup; std::string d = "[";
            E last = num(0, "0");
            bool first = true;
            while (!isOp("]")) {
                if (!first) { if (!isOp(",")) throw ParseError("expected ',' in tuple"); ++pos; d += ","; }
                first = false;
                last = parseTop();
                tup.push_back(last.val);
                d += last.detail;
            }
            ++pos; d += "]";
            return E{last.val, tup, d};   // scalar of a tuple = last element
        }
        throw ParseError("unexpected token");
    }
};

}  // namespace

Result eval(const std::string& expr, int defaultFace, RandomFn rng) {
    Result r;
    try {
        Parser p;
        p.toks = tokenize(expr);
        p.rng = std::move(rng);
        p.defaultFace = defaultFace;
        E e = p.parseTop();
        if (p.peek().type != Tok::End)
            throw ParseError("unexpected trailing token");
        r.ok = true;
        r.errorKind = ErrorKind::None;
        r.value = e.val;
        std::string vs = std::to_string(e.val);
        std::string suffix = "=" + vs;
        bool endsWithVal = e.detail.size() >= suffix.size() &&
            e.detail.compare(e.detail.size() - suffix.size(), suffix.size(), suffix) == 0;
        r.detail = (e.detail == vs || endsWithVal) ? e.detail : (e.detail + suffix);
    } catch (const EvalError& ex) {
        r.ok = false;
        r.error = ex.what();
        r.errorKind = ErrorKind::Evaluation;
    } catch (const ParseError& ex) {
        r.ok = false;
        r.error = ex.what();
        r.errorKind = ErrorKind::UnsupportedSyntax;
    } catch (const std::exception& ex) {
        r.ok = false;
        r.error = ex.what();
        r.errorKind = ErrorKind::Evaluation;
    }
    return r;
}

}  // namespace onedice
