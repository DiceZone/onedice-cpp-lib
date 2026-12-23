#include "onedice/onedice.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <map>
#include <random>
#include <stdexcept>
#include <utility>

// The expression is read left to right with an operator stack, exactly as the
// OneDice reference describes it: an operand that is left out takes the default
// of the operator on its side (`d` = 1d100, `4df+2`, `2d+3`, `-1d6`), and
// operators of the same priority associate to the left. The tree is evaluated
// right operand first, which keeps dice in the reference order.

namespace onedice {
namespace {

using Int = long long;

struct ParseError : std::runtime_error { using std::runtime_error::runtime_error; };
struct EvalError : std::runtime_error { using std::runtime_error::runtime_error; };

constexpr size_t kMaxNodes = 4096;
constexpr size_t kMaxProcessBytes = 1u << 20;
constexpr Int kMaxCount = 10000;       // dice of one operator
constexpr Int kMaxDice = 100000;       // dice of one expression
constexpr int kMaxNesting = 32;        // (…) after a sub parameter, tuple items

Int defaultRng(Int faces) {
    static thread_local std::mt19937_64 gen(std::random_device{}());
    return std::uniform_int_distribution<Int>(1, faces < 1 ? 1 : faces)(gen);
}

// ─── Checked arithmetic ──────────────────────────────────────

constexpr Int kIntMax = (std::numeric_limits<Int>::max)();
constexpr Int kIntMin = (std::numeric_limits<Int>::min)();

[[noreturn]] void overflow() { throw EvalError("result is out of range"); }
Int add(Int a, Int b) {
    if ((b > 0 && a > kIntMax - b) || (b < 0 && a < kIntMin - b)) overflow();
    return a + b;
}
Int sub(Int a, Int b) {
    if ((b < 0 && a > kIntMax + b) || (b > 0 && a < kIntMin + b)) overflow();
    return a - b;
}
Int mul(Int a, Int b) {
    if (a == 0 || b == 0) return 0;
    if ((a == -1 && b == kIntMin) || (b == -1 && a == kIntMin)) overflow();
    if (a != -1 && b != -1) {
        const Int limit = (a > 0) == (b > 0) ? kIntMax : kIntMin;
        if (a > 0 ? (limit > 0 ? b > limit / a : b < limit / a)
                  : (limit > 0 ? b < limit / a : b > limit / a)) overflow();
    }
    return a * b;
}
Int divide(Int a, Int b) {
    if (b == 0) throw EvalError("division by zero");
    if (a == kIntMin && b == -1) overflow();
    return a / b;
}
Int power(Int a, Int b) {
    if (a == 0 && b <= 0) throw EvalError("0 cannot be raised to this power");
    if (a > kMaxCount || b > kMaxCount) throw EvalError("operand of ^ is too large");
    if (b < 0) return a == 1 ? 1 : a == -1 ? (b % 2 ? -1 : 1) : 0;
    Int result = 1;
    if (a == 1 || a == -1) return a == -1 && b % 2 ? -1 : 1;
    for (Int i = 0; i < b && result != 0; ++i) result = mul(result, a);
    return result;
}

// ─── Operators ───────────────────────────────────────────────

enum class Op {
    Paren, Less, Greater, And, Or, Add, Sub, Mul, Div, Pow,
    Slice, Eject, Loop, KeepLow, KeepHigh, DropLow, DropHigh, Min, Max,
    Dice, Pool, Cross, Fate, Bonus, Penalty, Ternary, Temp,
};

struct Spec {
    const char* text;
    Op op;
    int priority;
    const char* subs;       // sub parameters this operator accepts
    int left;               // default operand, -1 = none
    int right;
};

constexpr Spec kSpecs[] = {
    {"<", Op::Less, 1, "", -1, -1},       {">", Op::Greater, 1, "", -1, -1},
    {"&", Op::And, 2, "", -1, -1},        {"|", Op::Or, 2, "", -1, -1},
    {"+", Op::Add, 3, "", -1, -1},        {"-", Op::Sub, 3, "", -1, -1},
    {"*", Op::Mul, 4, "", -1, -1},        {"x", Op::Mul, 4, "", -1, -1},
    {"/", Op::Div, 4, "", -1, -1},        {"^", Op::Pow, 5, "", -1, -1},
    {"sp", Op::Slice, 6, "", -1, -1},     {"tp", Op::Eject, 6, "", -1, 0},
    {"lp", Op::Loop, 6, "", -1, -1},      {"kl", Op::KeepLow, 6, "", -1, 1},
    {"kh", Op::KeepHigh, 6, "", -1, 1},   {"dl", Op::DropLow, 6, "", -1, 1},
    {"dh", Op::DropHigh, 6, "", -1, 1},   {"min", Op::Min, 6, "", -1, -1},
    {"max", Op::Max, 6, "", -1, -1},      {"df", Op::Fate, 7, "", 4, 3},
    {"d", Op::Dice, 7, "kqpba", 1, 100},  {"a", Op::Pool, 7, "kqm", -1, -1},
    {"c", Op::Cross, 7, "m", -1, -1},     {"f", Op::Fate, 7, "", 4, 3},
    {"b", Op::Bonus, 7, "", 1, 1},        {"p", Op::Penalty, 7, "", 1, 1},
    {"?", Op::Ternary, 8, ":", -1, 0},    {"$t", Op::Temp, 9, "=", 1, -1},
};

const Spec* specAt(const std::string& text, size_t at) {
    for (size_t length = 3; length > 0; --length)
        for (const Spec& spec : kSpecs)
            if (std::strlen(spec.text) == length && text.compare(at, length, spec.text) == 0) return &spec;
    return nullptr;
}

bool isDigit(const std::string& text, size_t at) {
    return at < text.size() && text[at] >= '0' && text[at] <= '9';
}

// ─── Tree ────────────────────────────────────────────────────

struct Node {
    enum class Kind { Number, Tuple, Operator } kind = Kind::Number;
    Int number = 0;
    std::vector<std::string> items;             // Tuple: source of each item
    const Spec* spec = nullptr;                 // Operator
    std::map<char, Int> subs;
    int left = -1, right = -1;
};

struct Item {
    Int value = 0;
    std::string source;                         // tuple item as written, else empty
};

struct Value {
    Int number = 0;
    std::vector<Item> tuple;
    bool list = false;                          // shown as a list
    std::vector<std::string> pending;           // tuple of a loop, not evaluated yet
};

/// One part of the printed process.
struct Part {
    enum class Kind { Text, Number, Dice, List } kind = Kind::Text;
    std::string text;
    Int count = 0, faces = 0;                   // Dice without sub parameters
    std::string brief;                          // the bare result
};
using Parts = std::vector<Part>;

struct Outcome {
    Value value;
    Parts process;
    Parts pool;                                 // same, with rounds on their own lines
};

std::string str(Int value) { return std::to_string(value); }

template <class List, class Fn>
std::string join(const List& list, const char* separator, Fn text) {
    std::string out;
    bool first = true;
    for (const auto& item : list) {
        if (!first) out += separator;
        first = false;
        out += text(item);
    }
    return out;
}
std::string join(const std::vector<Int>& list, const char* separator) { return join(list, separator, str); }

struct Session {
    RandomFn random;
    int defaultFace = 100;
    Int dice = 0;
    size_t nodes = 0;
    int nesting = 0;
    std::map<Int, Int> temps;

    Int roll(Int faces) {
        if (++dice > kMaxDice) throw EvalError("too many dice");
        return random ? random(faces) : defaultRng(faces);
    }
};

struct Nested {
    Session& session;
    explicit Nested(Session& s) : session(s) {
        if (++session.nesting > kMaxNesting) { --session.nesting; throw ParseError("expression is nested too deeply"); }
    }
    ~Nested() { --session.nesting; }
};

class Expression {
public:
    Expression(const std::string& source, Session& session) : session_(session) { parse(source); }

    Outcome run() {
        // Sub parameters written as (…) are rolled before the expression itself.
        for (auto& pending : pendingSubs_) {
            Nested guard(session_);
            nodes_[pending.node].subs[pending.name] = Expression(pending.source, session_).run().value.number;
        }
        return evaluate(root_, 0, true, nullptr);
    }

private:
    struct PendingSub { int node; char name; std::string source; };

    Session& session_;
    std::vector<Node> nodes_;
    std::vector<PendingSub> pendingSubs_;
    int root_ = -1;

    int push(Node node) {
        if (++session_.nodes > kMaxNodes) throw ParseError("expression is too long");
        nodes_.push_back(std::move(node));
        return static_cast<int>(nodes_.size()) - 1;
    }
    int number(Int value) { Node n; n.number = value; return push(std::move(n)); }

    int rightDefault(const Spec& spec) const {
        return spec.op == Op::Dice ? session_.defaultFace : spec.right;
    }

    void parse(const std::string& source) {
        std::string text;
        for (const char c : source)
            if (!std::isspace(static_cast<unsigned char>(c)))
                text += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        std::vector<int> operands;
        std::vector<int> operators;             // node index, -1 = "("
        bool operandReady = false;
        size_t at = 0;

        const auto reduce = [&] {
            const int op = operators.back();
            operators.pop_back();
            if (operands.size() < 2) throw ParseError("unexpected token");
            nodes_[op].right = operands.back(); operands.pop_back();
            nodes_[op].left = operands.back(); operands.pop_back();
            operands.push_back(op);
        };
        const auto top = [&]() -> const Spec* {
            return operators.empty() || operators.back() < 0 ? nullptr : nodes_[operators.back()].spec;
        };
        // The operand on the right of the operator on top was left out.
        const auto closeOperand = [&] {
            const Spec* spec = top();
            if (!spec || rightDefault(*spec) < 0) throw ParseError("unexpected token");
            operands.push_back(number(rightDefault(*spec)));
            operandReady = true;
        };

        while (at < text.size()) {
            const Spec* spec = specAt(text, at);
            const Spec* current = top();
            const char ch = text[at];

            if (isDigit(text, at)) {
                if (operandReady) throw ParseError("unexpected token");
                operands.push_back(number(readNumber(text, at)));
                operandReady = true;
            } else if (ch == '[') {
                if (operandReady) throw ParseError("unexpected token");
                Node node;
                node.kind = Node::Kind::Tuple;
                node.items = readTuple(text, at);
                operands.push_back(push(std::move(node)));
                operandReady = true;
            } else if (current && std::strchr(current->subs, ch) && (!spec || !spec->text[1])) {
                if (!operandReady) closeOperand();
                readSub(text, at, operators.back());
            } else if (ch == '(') {
                if (operandReady) throw ParseError("unexpected token");
                operators.push_back(-1);
                ++at;
            } else if (ch == ')') {
                if (!operandReady) closeOperand();
                while (!operators.empty() && operators.back() >= 0) reduce();
                if (operators.empty()) throw ParseError("unexpected ')'");
                operators.pop_back();
                ++at;
            } else if (spec) {
                if (!operandReady) {
                    if (!current) {
                        if (spec->op == Op::Sub) operands.push_back(number(0));
                        else if (spec->left >= 0) operands.push_back(number(spec->left));
                        else throw ParseError("unexpected token");
                    } else if (rightDefault(*current) >= 0) {
                        operands.push_back(number(rightDefault(*current)));
                    } else if (spec->left >= 0) {
                        operands.push_back(number(spec->left));
                    } else throw ParseError("unexpected token");
                }
                while (top() && spec->priority <= top()->priority) reduce();
                Node node;
                node.kind = Node::Kind::Operator;
                node.spec = spec;
                operators.push_back(push(std::move(node)));
                operandReady = false;
                at += std::strlen(spec->text);
            } else {
                throw ParseError(std::string("unexpected character '") + ch + "'");
            }
        }
        if (!operandReady) closeOperand();
        while (!operators.empty()) {
            if (operators.back() < 0) throw ParseError("expected ')'");
            reduce();
        }
        if (operands.size() != 1) throw ParseError("unexpected token");
        root_ = operands.front();
    }

    static Int readNumber(const std::string& text, size_t& at) {
        Int value = 0;
        while (isDigit(text, at)) {
            const int digit = text[at++] - '0';
            if (value > (kIntMax - digit) / 10) throw ParseError("number is too large");
            value = value * 10 + digit;
        }
        return value;
    }

    static std::vector<std::string> readTuple(const std::string& text, size_t& at) {
        std::vector<std::string> items;
        std::string item;
        int depth = 1;
        for (++at; at < text.size(); ++at) {
            const char ch = text[at];
            if (ch == '[') ++depth;
            if (ch == ']' && --depth == 0) break;
            if (ch == ',' && depth == 1) {
                if (!item.empty()) items.push_back(std::move(item));
                item.clear();
            } else item += ch;
        }
        if (depth != 0) throw ParseError("expected ']'");
        ++at;
        if (!item.empty()) items.push_back(std::move(item));
        return items;
    }

    void readSub(const std::string& text, size_t& at, int node) {
        const char name = text[at++];
        if (isDigit(text, at)) {
            nodes_[node].subs[name] = readNumber(text, at);
        } else if (at < text.size() && text[at] == '(') {
            const size_t begin = at;
            int depth = 0;
            do {
                if (at >= text.size()) throw ParseError("expected ')'");
                if (text[at] == '(') ++depth;
                if (text[at] == ')') --depth;
                ++at;
            } while (depth > 0);
            nodes_[node].subs[name] = 0;
            std::string source = text.substr(begin, at - begin);
            { Nested guard(session_); Expression check(source, session_); }   // syntax only
            pendingSubs_.push_back({node, name, std::move(source)});
        } else if (nodes_[node].spec->op == Op::Dice && (name == 'b' || name == 'p')) {
            nodes_[node].subs[name] = 1;
        } else {
            throw ParseError(std::string("'") + name + "' needs a number");
        }
    }

    // ─── Evaluation ──────────────────────────────────────────

    static Part text(std::string value) { Part p; p.text = std::move(value); return p; }
    static Part result(std::string shown, Int value) {
        Part p;
        p.text = std::move(shown);
        p.brief = str(value);
        return p;
    }
    static Outcome single(Int value, const std::string& shown, const std::string& pool = {}) {
        Outcome out;
        out.value.number = value;
        out.value.tuple = {Item{value, {}}};
        out.process = {result(shown, value)};
        out.pool = {result(pool.empty() ? shown : pool, value)};
        return out;
    }
    static std::string flat(const Parts& parts) {
        std::string out;
        for (const Part& part : parts) out += part.text;
        return out;
    }

    Item evaluateItem(const std::string& source) {
        Nested guard(session_);
        try { return Item{Expression(source, session_).run().value.number, source}; }
        catch (const ParseError& ex) { throw EvalError(ex.what()); }   // dice may have been rolled already
    }

    /// Items of a value as numbers; the items of a loop are rolled here.
    void settle(Value& value) {
        if (value.pending.empty()) return;
        value.tuple.clear();
        for (const std::string& source : value.pending) value.tuple.push_back(evaluateItem(source));
        value.pending.clear();
    }

    Outcome evaluate(int index, int parentPriority, bool rightSide, const Spec* parent) {
        const Node& node = nodes_[index];
        if (node.kind == Node::Kind::Number) {
            Outcome out;
            out.value.number = node.number;
            out.value.tuple = {Item{node.number, {}}};
            Part part;
            part.kind = Part::Kind::Number;
            part.text = part.brief = str(node.number);
            out.process = out.pool = {part};
            return out;
        }
        if (node.kind == Node::Kind::Tuple) {
            Outcome out;
            out.value.list = true;
            if (parent && parent->op == Op::Loop && rightSide) out.value.pending = node.items;
            else for (const std::string& source : node.items) out.value.tuple.push_back(evaluateItem(source));
            if (!out.value.tuple.empty()) out.value.number = out.value.tuple.back().value;
            Part part;
            part.kind = Part::Kind::List;
            part.text = part.brief = "[" + join(node.items, ", ", [](const std::string& s) { return s; }) + "]";
            out.process = out.pool = {part};
            return out;
        }

        const Spec& spec = *node.spec;
        Outcome right = evaluate(node.right, spec.priority, true, &spec);
        Outcome left = evaluate(node.left, spec.priority, false, &spec);
        if (spec.op != Op::Loop) { settle(right.value); settle(left.value); }
        const Int a = left.value.number, b = right.value.number;

        switch (spec.op) {
        case Op::Less: case Op::Greater: case Op::Add: case Op::Sub: case Op::Mul: case Op::Div: case Op::Pow:
            return arithmetic(spec, left, right, parentPriority, rightSide, parent);
        case Op::And: case Op::Or: {
            const Int value = spec.op == Op::And ? (a & b) : (a | b);
            return single(value, "{" + flat(left.process) + spec.text + flat(right.process) + "}["
                                 + str(a) + spec.text + str(b) + "](" + str(value) + ")");
        }
        case Op::Dice: return dice(node, a, b);
        case Op::Pool: return pool(a, b, sub(node, 'k', 8), node.subs.count('q') ? node.subs.at('q') : -1,
                                   sub(node, 'm', 10));
        case Op::Cross: return cross(a, b, sub(node, 'm', 10));
        case Op::Fate: return fate(a, b);
        case Op::Bonus: case Op::Penalty: return bonusPenalty(b, spec.op == Op::Bonus);
        case Op::Ternary: return ternary(node, left, b);
        case Op::Temp: {
            if (const auto it = node.subs.find('='); it != node.subs.end()) session_.temps[b] = it->second;
            const auto found = session_.temps.find(b);
            const Int value = found == session_.temps.end() ? 0 : found->second;
            return single(value, str(value));
        }
        case Op::KeepHigh: case Op::KeepLow: case Op::DropHigh: case Op::DropLow: case Op::Min: case Op::Max:
            return select(spec.op, left.value.tuple, b);
        case Op::Slice: case Op::Eject: return slice(spec.op, left.value, right.value);
        case Op::Loop: return loop(left.value, right.value);
        case Op::Paren: break;
        }
        throw ParseError("unexpected token");
    }

    static Int sub(const Node& node, char name, Int fallback) {
        const auto it = node.subs.find(name);
        return it == node.subs.end() ? fallback : it->second;
    }

    static Int apply(Op op, Int a, Int b) {
        switch (op) {
        case Op::Less: return a < b;
        case Op::Greater: return a > b;
        case Op::Add: return add(a, b);
        case Op::Sub: return onedice::sub(a, b);
        case Op::Mul: return mul(a, b);
        case Op::Div: return divide(a, b);
        default: return power(a, b);
        }
    }

    Outcome arithmetic(const Spec& spec, Outcome& left, Outcome& right,
                       int parentPriority, bool rightSide, const Spec* parent) {
        Outcome out;
        out.value.number = apply(spec.op, left.value.number, right.value.number);
        const bool compare = spec.op == Op::Less || spec.op == Op::Greater;
        // An operation between a tuple and a number applies to every item.
        if (!compare && left.value.tuple.size() > 1 && right.value.tuple.size() <= 1) {
            for (const Item& item : left.value.tuple)
                out.value.tuple.push_back({apply(spec.op, item.value, right.value.number), {}});
        } else if (!compare && left.value.tuple.size() <= 1 && right.value.tuple.size() > 1) {
            for (const Item& item : right.value.tuple)
                out.value.tuple.push_back({apply(spec.op, left.value.number, item.value), {}});
        } else out.value.tuple = {Item{out.value.number, {}}};

        const bool additive = spec.op == Op::Add || spec.op == Op::Sub;
        const bool same = rightSide && spec.priority == parentPriority;
        const bool brackets = spec.priority < parentPriority
            || (same && !compare && (!additive || (parent && parent->op == Op::Sub)));
        const std::string sign = spec.text[0] == 'x' ? "*" : spec.text;
        const auto combine = [&](Parts& l, Parts& r) {
            Parts parts;
            if (brackets) parts.push_back(text("("));
            parts.insert(parts.end(), l.begin(), l.end());
            parts.push_back(text(sign));
            parts.insert(parts.end(), r.begin(), r.end());
            if (brackets) parts.push_back(text(")"));
            return parts;
        };
        out.process = combine(left.process, right.process);
        out.pool = combine(left.pool, right.pool);
        return out;
    }

    static void checkCount(Int count) {
        if (count < 1) throw EvalError("dice count must be >= 1");
        if (count > kMaxCount) throw EvalError("too many dice");
    }

    Outcome dice(const Node& node, Int count, Int faces) {
        if (faces < 1) throw EvalError("faces must be >= 1");
        checkCount(count);
        if (const auto line = node.subs.find('a'); line != node.subs.end())
            return pool(count, add(faces, 1), line->second, -1, faces);
        const bool high = node.subs.count('k'), low = node.subs.count('q');
        const bool bonus = node.subs.count('b'), penalty = node.subs.count('p');
        if ((high && low) || (bonus && penalty) || ((high || low) && (bonus || penalty)))
            throw EvalError("conflicting dice parameters");

        Outcome out;
        std::vector<Int> rolled, kept;
        if (bonus || penalty) {
            const Int extra = node.subs.at(bonus ? 'b' : 'p');
            if (extra < 1 || extra * count > kMaxCount) throw EvalError("too many dice");
            std::vector<std::string> shown;
            for (Int i = 0; i < count; ++i) {
                const Outcome one = bonusPenalty(extra, bonus);
                shown.push_back(flat(one.process));
                rolled.push_back(one.value.number);
            }
            Int sum = 0;
            for (const Int value : rolled) sum += value;
            out = single(sum, "{" + join(shown, ", ", [](const std::string& s) { return s; }) + "}["
                              + join(rolled, "+") + "](" + str(sum) + ")");
        } else {
            for (Int i = 0; i < count; ++i) rolled.push_back(session_.roll(faces));
            kept = rolled;
            if (high || low) {
                const Int keep = node.subs.at(high ? 'k' : 'q');
                if (keep > count) throw EvalError("cannot keep more dice than were rolled");
                std::sort(rolled.begin(), rolled.end(), [&](Int x, Int y) { return high ? x > y : x < y; });
                kept.assign(rolled.begin(), rolled.begin() + static_cast<std::ptrdiff_t>(keep));
            }
            Int sum = 0;
            for (const Int value : kept) sum = add(sum, value);
            if (high || low) {
                out = single(sum, "{" + join(rolled, ", ") + "}" + (kept.empty() ? "" : "[" + join(kept, "+") + "]")
                                  + "(" + str(sum) + ")");
            } else {
                out = single(sum, "{" + join(rolled, "+") + "}" + (count == 1 ? "" : "(" + str(sum) + ")"));
                for (Parts* parts : {&out.process, &out.pool}) {
                    parts->front().kind = Part::Kind::Dice;
                    parts->front().count = count;
                    parts->front().faces = faces;
                }
            }
            rolled = kept;
        }
        out.value.tuple.clear();
        for (const Int value : rolled) out.value.tuple.push_back({value, {}});
        return out;
    }

    Outcome bonusPenalty(Int extra, bool bonus) {
        if (extra > kMaxCount) throw EvalError("too many dice");
        const Int base = session_.roll(100), units = base % 10;
        std::vector<Int> tens;
        for (Int i = 0; i < extra; ++i) {
            const Int value = session_.roll(10) - 1;
            tens.push_back(units == 0 && value == 0 ? 10 : value);
        }
        Int value = base, best = -1;
        if (!tens.empty()) {
            best = bonus ? *std::min_element(tens.begin(), tens.end()) : *std::max_element(tens.begin(), tens.end());
            if (bonus ? best < base / 10 : best > base / 10) value = best * 10 + units;
        }
        const std::string shown = join(tens, ", ", [&](Int v) {
            return tens.size() > 1 && v == best ? "[" + str(v) + "]" : str(v);
        });
        return single(value, "{1D100=" + str(base) + (bonus ? " bonus:[" : " punish:[") + shown + "]}(" + str(value) + ")");
    }

    static void checkLine(Int value, Int lowest) {
        if (value < lowest || value >= 1000) throw EvalError("pool parameter is out of range");
    }

    // AaBkCqDmE: every die at or above B adds a die; dice at or above C, or at or
    // below D, are successes.
    Outcome pool(Int count, Int again, Int high, Int low, Int faces) {
        checkLine(again, 2);
        checkCount(count);
        checkLine(faces, 1);
        checkLine(high, 1);
        if (low != -1) checkLine(low, 1);
        std::vector<std::string> plain, lined;
        std::vector<Int> successes;
        Int total = 0;
        for (Int next = count; next > 0;) {
            const Int size = next;
            Int success = 0;
            next = 0;
            std::vector<std::string> shown;
            for (Int i = 0; i < size; ++i) {
                const Int value = session_.roll(faces);
                std::string mark = str(value);
                if (value >= high) { ++success; mark = "[" + mark + "]"; }
                if (low != -1 && value <= low) { ++success; mark = "[" + mark + "]"; }
                if (value >= again) { ++next; mark = "<" + mark + ">"; }
                shown.push_back(std::move(mark));
            }
            total += success;
            successes.push_back(success);
            plain.push_back("{" + join(shown, ", ", [](const std::string& s) { return s; }) + "}");
            lined.push_back(plain.back() + "(" + str(success) + ")");
        }
        const auto same = [](const std::string& s) { return s; };
        const std::string end = "(" + str(total) + ")";
        return withRounds(total, "{" + join(plain, ", ", same) + "}[" + join(successes, "+") + "]" + end,
                          join(lined, "+\n", same), lined.size(), end);
    }

    // AcBmC: a round with a die at or above B counts as C and those dice roll again;
    // the last round counts its highest die.
    Outcome cross(Int count, Int critical, Int faces) {
        checkLine(critical, 2);
        checkCount(count);
        checkLine(faces, 1);
        std::vector<std::string> rounds;
        Int criticals = 0, highest = 0;
        for (Int next = count; next > 0;) {
            const Int size = next;
            next = 0;
            highest = 0;
            std::vector<Int> values;
            for (Int i = 0; i < size; ++i) {
                values.push_back(session_.roll(faces));
                if (values.back() >= critical) ++next;
                highest = (std::max)(highest, values.back());
            }
            if (next > 0) ++criticals;
            rounds.push_back("{" + join(values, ", ", [&](Int v) {
                std::string mark = v >= critical ? "<" + str(v) + ">" : str(v);
                return next == 0 && v == highest ? "[" + mark + "]" : mark;
            }) + "}");
        }
        const Int total = criticals * faces + highest;
        const auto same = [](const std::string& s) { return s; };
        const std::string end = "[" + str(faces) + "*" + str(criticals) + "+" + str(highest) + "](" + str(total) + ")";
        return withRounds(total, "{" + join(rounds, ", ", same) + "}" + end, join(rounds, ",\n", same), rounds.size(), end);
    }

    static Outcome withRounds(Int total, const std::string& plain, const std::string& lines, size_t rounds,
                              const std::string& end) {
        Outcome out = single(total, plain, "{轮数: " + std::to_string(rounds) + "\n" + lines + "\n}" + end);
        out.value.tuple = {Item{total, {}}};
        return out;
    }

    Outcome fate(Int count, Int sides) {
        if (sides < 2 || sides > kMaxCount) throw EvalError("faces must be >= 2");
        checkCount(count);
        std::string signs, numbers;
        Int sum = 0;
        Outcome out;
        for (Int i = 0; i < count; ++i) {
            const Int value = session_.roll(3) - 2;
            sum += value;
            out.value.tuple.push_back({value, {}});
            if (i > 0) { signs += ' '; if (value >= 0) numbers += '+'; }
            signs += value > 0 ? '+' : value < 0 ? '-' : '0';
            numbers += str(value);
        }
        out.value.number = sum;
        out.process = out.pool = {result("{" + signs + "}[" + numbers + "](" + str(sum) + ")", sum)};
        return out;
    }

    Outcome ternary(const Node& node, const Outcome& left, Int whenTrue) {
        const Int condition = left.value.number;
        if (const auto other = node.subs.find(':'); other != node.subs.end()) {
            const Int value = condition != 0 ? whenTrue : other->second;
            return single(value, "{" + flat(left.process) + "?" + str(whenTrue) + ":" + str(other->second) + "}("
                                 + str(value) + ")");
        }
        // Without ":" it is the sum 1 + 2 + … + A.
        if (condition < 0) throw EvalError("operand of ? must be >= 0");
        const Int value = condition % 2 ? mul(add(condition, 1) / 2, condition) : mul(condition / 2, condition + 1);
        return single(value, "{" + flat(left.process) + "?}[" + str(condition) + "?](" + str(value) + ")");
    }

    static std::string shownItem(const Item& item, Int value) {
        return item.source.empty() || item.source == str(value) ? str(value) : item.source + " = " + str(value);
    }

    Outcome select(Op op, std::vector<Item> items, Int amount) {
        if (amount < 1) throw EvalError("the number after kh/kl/dh/dl/min/max must be >= 1");
        std::vector<Item> chosen;
        size_t mark = items.size();             // items before the arrow
        std::string arrow;
        if (op == Op::Min || op == Op::Max) {
            for (Item& item : items)
                if (op == Op::Max ? item.value > amount : item.value < amount) item = Item{amount, {}};
            chosen = items;
        } else {
            const bool high = op == Op::KeepHigh || op == Op::DropHigh;
            std::stable_sort(items.begin(), items.end(), [&](const Item& x, const Item& y) {
                return high ? x.value > y.value : x.value < y.value;
            });
            const bool keep = op == Op::KeepHigh || op == Op::KeepLow;
            const size_t count = static_cast<size_t>((std::min)(amount, static_cast<Int>(items.size())));
            const auto split = items.begin() + static_cast<std::ptrdiff_t>(count);
            // Dropping every die leaves the roll as it is.
            if (count == items.size()) chosen = items;
            else if (keep) chosen.assign(items.begin(), split);
            else chosen.assign(split, items.end());
            mark = count;
            arrow = keep ? " <| " : " |> ";
        }
        Outcome out;
        for (Item& item : chosen) {
            out.value.number = add(out.value.number, item.value);
            out.value.tuple.push_back({item.value, {}});
        }
        std::string shown;
        for (size_t i = 0; i < items.size(); ++i) {
            if (i > 0) shown += i == mark ? arrow : ", ";
            shown += shownItem(items[i], items[i].value);
        }
        out.process = out.pool = {result("{" + shown + "}", out.value.number)};
        return out;
    }

    static void range(const std::vector<Item>& items, Int& start, Int& step, Int& end) {
        start = step = end = 1;
        if (items.size() == 1) end = items[0].value;
        else if (items.size() == 2) { start = items[0].value; end = items[1].value; }
        else if (items.size() > 2) { start = items[0].value; step = items[1].value; end = items[2].value; }
        if (start > end || step < 1) throw EvalError("invalid range");
    }

    Outcome slice(Op op, const Value& left, const Value& right) {
        const Int size = static_cast<Int>(left.tuple.size());
        Int start = 1, step = 1, end = size;
        const bool list = op == Op::Eject || (right.list && right.tuple.size() > 1);
        if (op == Op::Slice)
            range(right.list ? right.tuple : std::vector<Item>{Item{right.number, {}}}, start, step, end);
        Outcome out;
        if (list) {
            for (Int i = start; i <= end && i <= size; i += step)
                if (i >= 1) out.value.tuple.push_back({left.tuple[static_cast<size_t>(i - 1)].value, {}});
        } else {
            if (end < 1 || end > size) throw EvalError("index is out of range");
            out.value.tuple.push_back({left.tuple[static_cast<size_t>(end - 1)].value, {}});
        }
        if (out.value.tuple.empty()) throw EvalError("index is out of range");
        out.value.list = list;
        out.value.number = out.value.tuple.back().value;
        out.process = out.pool = {result("{" + join(out.value.tuple, ", ", [](const Item& i) { return str(i.value); }) + "}",
                                         out.value.number)};
        return out;
    }

    Outcome loop(Value& left, const Value& right) {
        settle(left);
        if (right.pending.empty()) throw EvalError("lp needs a tuple on its right");
        Int start = 1, step = 1, end = 1;
        range(left.list ? left.tuple : std::vector<Item>{Item{left.number, {}}}, start, step, end);
        Outcome out;
        for (Int i = start; i <= end && out.value.pending.size() < 1000; i += step)
            for (const std::string& source : right.pending) {
                std::string item;
                for (const char c : source) item += c == 'i' ? str(i) : std::string(1, c);
                out.value.pending.push_back(std::move(item));
            }
        if (out.value.pending.size() > 1000) out.value.pending.resize(1000);
        out.value.list = true;
        Part part;
        part.text = "{" + str(start) + ":" + str(step) + ":" + str(end) + "}lp{"
            + join(right.pending, ", ", [](const std::string& s) { return s; }) + "}";
        part.brief = "[...]";
        out.process = out.pool = {part};
        return out;
    }

public:
    void finish(Outcome& outcome) { settle(outcome.value); }
};

std::string plain(const Parts& parts) {
    std::string out;
    if (parts.size() == 1 && parts.front().kind == Part::Kind::List) return out;
    for (const Part& part : parts) out += part.text;
    return out;
}

/// `1D6`, `3D6`, `2D6+3`: written out when the whole expression is that simple.
std::string canonical(const Parts& parts) {
    if ((parts.size() != 1 && parts.size() != 3) || parts.front().kind != Part::Kind::Dice) return {};
    std::string out = str(parts.front().count) + "D" + str(parts.front().faces);
    if (parts.size() == 1) return out;
    if (parts[2].kind != Part::Kind::Number || !std::strchr("+-*/", parts[1].text[0])) return {};
    return out + parts[1].text + parts[2].text;
}

}  // namespace

Result eval(const std::string& expr, int defaultFace, RandomFn rng) {
    Result r;
    try {
        Session session;
        session.random = std::move(rng);
        session.defaultFace = defaultFace < 1 ? 100 : defaultFace;
        Expression expression(expr, session);
        Outcome outcome = expression.run();
        expression.finish(outcome);

        r.value = outcome.value.number;
        if (outcome.value.list) for (const Item& item : outcome.value.tuple) r.tuple.push_back(item.value);
        r.result = r.tuple.size() > 1 ? join(r.tuple, ", ") : str(r.value);
        r.expression = canonical(outcome.process);
        const bool oneDie = !r.expression.empty() && outcome.process.size() == 1 && outcome.process.front().count == 1;
        if (r.expression.empty()) r.expression = expr;
        if (!oneDie) r.process = plain(outcome.process);
        for (const Part& part : outcome.pool) {
            r.rounds += part.text;
            r.brief += part.brief.empty() ? part.text : part.brief;
        }
        if (r.process.size() > kMaxProcessBytes) r.process.clear();
        const bool shown = !r.process.empty() && r.process.size() <= 150 && r.process != r.result;
        r.detail = r.expression + "=" + (shown ? r.process + "=" : "") + r.result;
        r.ok = true;
        r.errorKind = ErrorKind::None;
    } catch (const ParseError& ex) {
        r = Result{};
        r.error = ex.what();
        r.errorKind = ErrorKind::UnsupportedSyntax;
    } catch (const std::exception& ex) {
        r = Result{};
        r.error = ex.what();
        r.errorKind = ErrorKind::Evaluation;
    }
    return r;
}

size_t prefixLength(const std::string& text) {
    static const char kExtra[] = "mkqbp:=iMKQBP()[],";
    std::string lower;
    for (const char c : text) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    size_t at = 0;
    while (at < lower.size()) {
        const Spec* spec = specAt(lower, at);
        if (spec) at += std::strlen(spec->text);
        else if (isDigit(lower, at) || (lower[at] != '\0' && std::strchr(kExtra, lower[at]))) ++at;
        else break;
    }
    return at;
}

}  // namespace onedice
