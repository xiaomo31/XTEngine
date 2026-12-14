#include "engine/script/xtscript_vm.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sstream>

#include "engine/assets/prefab.h"
#include "engine/audio/audio_engine.h"
#include "engine/core/math.h"
#include "engine/core/reflect.h"
#include "engine/ecs/components.h"
#include "engine/gameplay/dialogue_system.h"
#include "engine/gameplay/quest_system.h"
#include "engine/renderer/ui/debug_ui.h"
#include "engine/vfx/particle_system.h"

namespace engine::script {

// ============================================================================
// 1. XtValue Semantics
// ============================================================================

bool XtValue::Equals(const XtValue& o) const noexcept {
    if (type != o.type) return false;
    switch (type) {
        case XtValueType::Nil: return true;
        case XtValueType::Bool: return boolVal == o.boolVal;
        case XtValueType::Number: return numVal == o.numVal;
        case XtValueType::String: return strVal == o.strVal;
        case XtValueType::Array: return arrayVal == o.arrayVal;
        case XtValueType::Map: return mapVal == o.mapVal;
        case XtValueType::Closure: return closureVal == o.closureVal;
        case XtValueType::NativeFn: return false;
    }
    return false;
}

std::string XtValue::ToString() const {
    switch (type) {
        case XtValueType::Nil: return "nil";
        case XtValueType::Bool: return boolVal ? "true" : "false";
        case XtValueType::Number: {
            if (std::isfinite(numVal) && std::fabs(numVal - std::round(numVal)) < 1e-9 &&
                std::fabs(numVal) < 9e15) {
                char buf[48];
                std::snprintf(buf, sizeof(buf), "%lld",
                              static_cast<long long>(std::llround(numVal)));
                return buf;
            }
            char buf[48];
            std::snprintf(buf, sizeof(buf), "%.6g", numVal);
            return buf;
        }
        case XtValueType::String: return strVal;
        case XtValueType::Array: {
            std::string s = "[";
            if (arrayVal) {
                for (size_t i = 0u; i < arrayVal->size(); ++i) {
                    if (i > 0u) s += ", ";
                    s += (*arrayVal)[i].ToString();
                }
            }
            s += "]";
            return s;
        }
        case XtValueType::Map: {
            std::string s = "{";
            if (mapVal) {
                bool first = true;
                for (const auto& [k, v] : *mapVal) {
                    if (!first) s += ", ";
                    first = false;
                    s += k + ": " + v.ToString();
                }
            }
            s += "}";
            return s;
        }
        case XtValueType::Closure: return "<fn>";
        case XtValueType::NativeFn: return "<native_fn>";
    }
    return "nil";
}

// ============================================================================
// 2. Bytecode & Closure Representation
// ============================================================================

namespace {

constexpr uint32_t kMaxCallDepth = 64u;
constexpr size_t kMaxStackSlots = 4096u;
constexpr size_t kMaxContainerSize = 65536u;

enum class Op : uint8_t {
    Const = 0,       // u16 constIdx
    Nil,
    True,
    False,
    Pop,
    Dup,
    Dup2,            // duplicates top 2 stack values [a, b] -> [a, b, a, b]
    GetLocal,        // u16 slot
    SetLocal,        // u16 slot
    GetUpvalue,      // u16 uvIdx
    SetUpvalue,      // u16 uvIdx
    CloseUpvalue,    // closes top stack slot's upvalue and pops it
    GetGlobal,       // u16 nameConstIdx
    SetGlobal,       // u16 nameConstIdx
    DefineGlobal,    // u16 nameConstIdx
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Neg,
    Not,
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
    Jump,            // u16 forward offset
    JumpIfFalse,     // u16 forward offset (peeks top; does NOT pop)
    JumpIfTrue,      // u16 forward offset (peeks top; does NOT pop)
    PopJumpIfFalse,  // u16 forward offset (pops top, jumps if falsy)
    Loop,            // u16 backward offset
    Call,            // u8 argCount
    Closure,         // u16 protoIdx
    Return,
    MakeArray,       // u16 count
    MakeMap,         // u16 pairCount
    GetIndex,        // [container, key] -> [val]
    SetIndex,        // [container, key, val] -> [val]
    GetField,        // u16 fieldConstIdx : [obj] -> [val]
    SetField,        // u16 fieldConstIdx : [obj, val] -> [val]
};

struct UpvalueDesc {
    uint8_t isLocal = 0u;
    uint16_t index = 0u;
};

struct FunctionProto {
    std::string name;
    std::string moduleName;
    uint8_t arity = 0u;
    std::vector<uint8_t> code;
    std::vector<uint32_t> lines;  // 1:1 with code bytes for deterministic stack traces
    std::vector<XtValue> constants;
    std::vector<UpvalueDesc> upvalues;
    std::vector<std::shared_ptr<FunctionProto>> subProtos;
};

struct UpvalueCell {
    bool isOpen = true;
    size_t stackSlot = 0u;
    XtValue closed{};
};

}  // namespace

struct XtClosure {
    std::shared_ptr<FunctionProto> proto;
    std::vector<std::shared_ptr<UpvalueCell>> upvalues;
};

struct XtScriptVm::CompiledModule {
    std::string name;
    std::string vfsPath;
    std::shared_ptr<FunctionProto> rootProto;
    std::unordered_map<std::string, XtValue> globals;
};

// ============================================================================
// 3. Lexer
// ============================================================================

namespace {

enum class Tok : uint8_t {
    Eof = 0,
    Error,
    Ident,
    Number,
    String,
    // Keywords
    KwLet,
    KwFn,
    KwIf,
    KwElse,
    KwWhile,
    KwFor,
    KwReturn,
    KwBreak,
    KwContinue,
    KwTrue,
    KwFalse,
    KwNil,
    // Punctuation & Operators
    LParen,
    RParen,
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    Comma,
    Dot,
    Colon,
    Semicolon,
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Bang,
    Assign,
    PlusAssign,
    MinusAssign,
    StarAssign,
    SlashAssign,
    Eq,
    NotEq,
    Lt,
    LtEq,
    Gt,
    GtEq,
    AndAnd,
    OrOr,
};

struct Token {
    Tok kind = Tok::Eof;
    std::string text;
    double numVal = 0.0;
    uint32_t line = 1u;
};

class Lexer {
public:
    explicit Lexer(std::string_view src) : src_(src) {}

    std::vector<Token> Tokenize(std::string& outErr) {
        std::vector<Token> tokens;
        while (true) {
            SkipWhitespaceAndComments(outErr);
            if (!outErr.empty()) return {};
            if (pos_ >= src_.size()) {
                tokens.push_back({Tok::Eof, "", 0.0, line_});
                break;
            }
            const uint32_t startLine = line_;
            const char c = src_[pos_];

            // Identifier / keyword
            if (IsIdentStart(c)) {
                const size_t start = pos_;
                while (pos_ < src_.size() && IsIdentCont(src_[pos_])) ++pos_;
                std::string word(src_.substr(start, pos_ - start));
                Tok k = Tok::Ident;
                if (word == "let" || word == "var") k = Tok::KwLet;
                else if (word == "fn" || word == "function") k = Tok::KwFn;
                else if (word == "if") k = Tok::KwIf;
                else if (word == "else") k = Tok::KwElse;
                else if (word == "while") k = Tok::KwWhile;
                else if (word == "for") k = Tok::KwFor;
                else if (word == "return") k = Tok::KwReturn;
                else if (word == "break") k = Tok::KwBreak;
                else if (word == "continue") k = Tok::KwContinue;
                else if (word == "true") k = Tok::KwTrue;
                else if (word == "false") k = Tok::KwFalse;
                else if (word == "nil" || word == "null") k = Tok::KwNil;
                tokens.push_back({k, std::move(word), 0.0, startLine});
                continue;
            }

            // Number literal
            if (c >= '0' && c <= '9') {
                const size_t start = pos_;
                while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
                if (pos_ + 1u < src_.size() && src_[pos_] == '.' && src_[pos_ + 1u] >= '0' &&
                    src_[pos_ + 1u] <= '9') {
                    ++pos_;
                    while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
                }
                if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
                    ++pos_;
                    if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
                    while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
                }
                std::string numStr(src_.substr(start, pos_ - start));
                const double val = std::strtod(numStr.c_str(), nullptr);
                tokens.push_back({Tok::Number, std::move(numStr), val, startLine});
                continue;
            }

            // String literal (double or single quotes, supports UTF-8 + escapes)
            if (c == '"' || c == '\'') {
                const char quote = src_[pos_++];
                std::string val;
                bool closed = false;
                while (pos_ < src_.size()) {
                    const char ch = src_[pos_++];
                    if (ch == quote) {
                        closed = true;
                        break;
                    }
                    if (ch == '\n') ++line_;
                    if (ch == '\\' && pos_ < src_.size()) {
                        const char esc = src_[pos_++];
                        switch (esc) {
                            case 'n': val.push_back('\n'); break;
                            case 'r': val.push_back('\r'); break;
                            case 't': val.push_back('\t'); break;
                            case '"': val.push_back('"'); break;
                            case '\'': val.push_back('\''); break;
                            case '\\': val.push_back('\\'); break;
                            default: val.push_back(esc); break;
                        }
                    } else {
                        val.push_back(ch);
                    }
                }
                if (!closed) {
                    outErr = "Line " + std::to_string(startLine) + ": Unterminated string literal";
                    return {};
                }
                tokens.push_back({Tok::String, std::move(val), 0.0, startLine});
                continue;
            }

            // Operators & delimiters
            ++pos_;
            auto match = [&](char expected) -> bool {
                if (pos_ < src_.size() && src_[pos_] == expected) {
                    ++pos_;
                    return true;
                }
                return false;
            };
            switch (c) {
                case '(': tokens.push_back({Tok::LParen, "(", 0.0, startLine}); break;
                case ')': tokens.push_back({Tok::RParen, ")", 0.0, startLine}); break;
                case '{': tokens.push_back({Tok::LBrace, "{", 0.0, startLine}); break;
                case '}': tokens.push_back({Tok::RBrace, "}", 0.0, startLine}); break;
                case '[': tokens.push_back({Tok::LBracket, "[", 0.0, startLine}); break;
                case ']': tokens.push_back({Tok::RBracket, "]", 0.0, startLine}); break;
                case ',': tokens.push_back({Tok::Comma, ",", 0.0, startLine}); break;
                case '.': tokens.push_back({Tok::Dot, ".", 0.0, startLine}); break;
                case ':': tokens.push_back({Tok::Colon, ":", 0.0, startLine}); break;
                case ';': tokens.push_back({Tok::Semicolon, ";", 0.0, startLine}); break;
                case '%': tokens.push_back({Tok::Percent, "%", 0.0, startLine}); break;
                case '+':
                    tokens.push_back(
                        {match('=') ? Tok::PlusAssign : Tok::Plus, "+", 0.0, startLine});
                    break;
                case '-':
                    tokens.push_back(
                        {match('=') ? Tok::MinusAssign : Tok::Minus, "-", 0.0, startLine});
                    break;
                case '*':
                    tokens.push_back(
                        {match('=') ? Tok::StarAssign : Tok::Star, "*", 0.0, startLine});
                    break;
                case '/':
                    tokens.push_back(
                        {match('=') ? Tok::SlashAssign : Tok::Slash, "/", 0.0, startLine});
                    break;
                case '!':
                    tokens.push_back({match('=') ? Tok::NotEq : Tok::Bang, "!", 0.0, startLine});
                    break;
                case '=':
                    tokens.push_back({match('=') ? Tok::Eq : Tok::Assign, "=", 0.0, startLine});
                    break;
                case '<':
                    tokens.push_back({match('=') ? Tok::LtEq : Tok::Lt, "<", 0.0, startLine});
                    break;
                case '>':
                    tokens.push_back({match('=') ? Tok::GtEq : Tok::Gt, ">", 0.0, startLine});
                    break;
                case '&':
                    if (match('&')) {
                        tokens.push_back({Tok::AndAnd, "&&", 0.0, startLine});
                    } else {
                        outErr = "Line " + std::to_string(startLine) + ": Unexpected '&' (use '&&')";
                        return {};
                    }
                    break;
                case '|':
                    if (match('|')) {
                        tokens.push_back({Tok::OrOr, "||", 0.0, startLine});
                    } else {
                        outErr = "Line " + std::to_string(startLine) + ": Unexpected '|' (use '||')";
                        return {};
                    }
                    break;
                default:
                    outErr = "Line " + std::to_string(startLine) + ": Unexpected character '" +
                             std::string(1, c) + "'";
                    return {};
            }
        }
        return tokens;
    }

private:
    static bool IsIdentStart(char c) noexcept {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    }
    static bool IsIdentCont(char c) noexcept {
        return IsIdentStart(c) || (c >= '0' && c <= '9');
    }

    void SkipWhitespaceAndComments(std::string& outErr) {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r') {
                ++pos_;
            } else if (c == '\n') {
                ++line_;
                ++pos_;
            } else if (c == '/' && pos_ + 1u < src_.size() && src_[pos_ + 1u] == '/') {
                pos_ += 2u;
                while (pos_ < src_.size() && src_[pos_] != '\n') ++pos_;
            } else if (c == '/' && pos_ + 1u < src_.size() && src_[pos_ + 1u] == '*') {
                const uint32_t startL = line_;
                pos_ += 2u;
                bool closed = false;
                while (pos_ + 1u < src_.size()) {
                    if (src_[pos_] == '\n') ++line_;
                    if (src_[pos_] == '*' && src_[pos_ + 1u] == '/') {
                        pos_ += 2u;
                        closed = true;
                        break;
                    }
                    ++pos_;
                }
                if (!closed) {
                    outErr = "Line " + std::to_string(startL) + ": Unterminated block comment";
                    return;
                }
            } else {
                break;
            }
        }
    }

    std::string_view src_;
    size_t pos_ = 0u;
    uint32_t line_ = 1u;
};

// ============================================================================
// 4. Recursive-Descent Parser + Single-Pass Bytecode Compiler
// ============================================================================

struct LocalVar {
    std::string name;
    int32_t depth = 0;
    bool isCaptured = false;
};

struct LoopScope {
    size_t loopStart = 0u;
    int32_t scopeDepth = 0;
    bool hasForContinueTarget = false;
    std::vector<size_t> breakPatches;
    std::vector<size_t> continuePatches;
};

struct FnCompilerState {
    FnCompilerState* enclosing = nullptr;
    std::shared_ptr<FunctionProto> proto;
    std::vector<LocalVar> locals;
    std::vector<LoopScope> loops;
    int32_t scopeDepth = 0;
    bool isTopLevel = false;
};

class ParserCompiler {
public:
    ParserCompiler(std::string moduleName, const std::vector<Token>& tokens)
        : moduleName_(std::move(moduleName)), tokens_(tokens) {}

    std::shared_ptr<FunctionProto> Compile(std::string& outErr) {
        FnCompilerState root{};
        root.proto = std::make_shared<FunctionProto>();
        root.proto->name = "<module>";
        root.proto->moduleName = moduleName_;
        root.isTopLevel = true;
        // Slot 0 reserved for closure itself
        root.locals.push_back({"", 0, false});
        cur_ = &root;

        while (!Check(Tok::Eof) && err_.empty()) {
            ParseDeclaration();
        }
        if (!err_.empty()) {
            outErr = err_;
            return nullptr;
        }
        EmitOp(Op::Nil, Peek().line);
        EmitOp(Op::Return, Peek().line);
        return root.proto;
    }

private:
    const Token& Peek(size_t ahead = 0u) const noexcept {
        const size_t idx = std::min(idx_ + ahead, tokens_.size() - 1u);
        return tokens_[idx];
    }
    const Token& Prev() const noexcept {
        return tokens_[idx_ > 0u ? idx_ - 1u : 0u];
    }
    bool Check(Tok k) const noexcept { return Peek().kind == k; }
    bool Match(Tok k) {
        if (!Check(k)) return false;
        ++idx_;
        return true;
    }
    bool Consume(Tok k, const char* msg) {
        if (Match(k)) return true;
        ErrorAt(Peek(), msg);
        return false;
    }
    void ErrorAt(const Token& tok, const std::string& msg) {
        if (!err_.empty()) return;
        err_ = moduleName_ + ":" + std::to_string(tok.line) + ": " + msg + " (near '" + tok.text +
               "')";
    }

    void EmitByte(uint8_t b, uint32_t line) {
        cur_->proto->code.push_back(b);
        cur_->proto->lines.push_back(line);
    }
    void EmitOp(Op op, uint32_t line) { EmitByte(static_cast<uint8_t>(op), line); }
    void EmitU16(uint16_t v, uint32_t line) {
        EmitByte(static_cast<uint8_t>(v & 0xFFu), line);
        EmitByte(static_cast<uint8_t>((v >> 8u) & 0xFFu), line);
    }
    void EmitOpU16(Op op, uint16_t v, uint32_t line) {
        EmitOp(op, line);
        EmitU16(v, line);
    }

    uint16_t AddConstant(XtValue val) {
        auto& cs = cur_->proto->constants;
        // Deduplicate common strings & numbers for compact bytecode
        for (size_t i = 0u; i < cs.size(); ++i) {
            if (cs[i].type == val.type &&
                ((val.type == XtValueType::String && cs[i].strVal == val.strVal) ||
                 (val.type == XtValueType::Number && cs[i].numVal == val.numVal))) {
                return static_cast<uint16_t>(i);
            }
        }
        if (cs.size() >= 65535u) {
            ErrorAt(Prev(), "Too many constants in single function");
            return 0u;
        }
        cs.push_back(std::move(val));
        return static_cast<uint16_t>(cs.size() - 1u);
    }

    size_t EmitJump(Op jumpOp, uint32_t line) {
        EmitOp(jumpOp, line);
        const size_t patchPos = cur_->proto->code.size();
        EmitU16(0xFFFFu, line);
        return patchPos;
    }

    void PatchJump(size_t patchPos) {
        const size_t jumpDist = cur_->proto->code.size() - (patchPos + 2u);
        if (jumpDist > 65535u) {
            ErrorAt(Prev(), "Jump offset exceeds 65535 bytes");
            return;
        }
        cur_->proto->code[patchPos] = static_cast<uint8_t>(jumpDist & 0xFFu);
        cur_->proto->code[patchPos + 1u] = static_cast<uint8_t>((jumpDist >> 8u) & 0xFFu);
    }

    void EmitLoop(size_t loopStart, uint32_t line) {
        EmitOp(Op::Loop, line);
        const size_t backDist = cur_->proto->code.size() + 2u - loopStart;
        if (backDist > 65535u) {
            ErrorAt(Prev(), "Loop body too large");
            return;
        }
        EmitU16(static_cast<uint16_t>(backDist), line);
    }

    void BeginScope() { ++cur_->scopeDepth; }

    void EndScope(uint32_t line) {
        --cur_->scopeDepth;
        while (!cur_->locals.empty() && cur_->locals.back().depth > cur_->scopeDepth) {
            EmitOp(cur_->locals.back().isCaptured ? Op::CloseUpvalue : Op::Pop, line);
            cur_->locals.pop_back();
        }
    }

    void PopLocalsToDepth(int32_t targetDepth, uint32_t line) {
        for (size_t i = cur_->locals.size(); i > 0u; --i) {
            const auto& lv = cur_->locals[i - 1u];
            if (lv.depth <= targetDepth) break;
            EmitOp(lv.isCaptured ? Op::CloseUpvalue : Op::Pop, line);
        }
    }

    int32_t ResolveLocal(FnCompilerState* st, const std::string& name) {
        for (int32_t i = static_cast<int32_t>(st->locals.size()) - 1; i >= 0; --i) {
            if (st->locals[static_cast<size_t>(i)].name == name) return i;
        }
        return -1;
    }

    int32_t AddUpvalue(FnCompilerState* st, uint16_t index, bool isLocal) {
        auto& uvs = st->proto->upvalues;
        for (size_t i = 0u; i < uvs.size(); ++i) {
            if (uvs[i].index == index && uvs[i].isLocal == (isLocal ? 1u : 0u)) {
                return static_cast<int32_t>(i);
            }
        }
        if (uvs.size() >= 65535u) {
            ErrorAt(Prev(), "Too many captured upvalues");
            return -1;
        }
        uvs.push_back({static_cast<uint8_t>(isLocal ? 1u : 0u), index});
        return static_cast<int32_t>(uvs.size() - 1u);
    }

    int32_t ResolveUpvalue(FnCompilerState* st, const std::string& name) {
        if (!st->enclosing || st->enclosing->isTopLevel) return -1;
        const int32_t local = ResolveLocal(st->enclosing, name);
        if (local != -1) {
            st->enclosing->locals[static_cast<size_t>(local)].isCaptured = true;
            return AddUpvalue(st, static_cast<uint16_t>(local), true);
        }
        const int32_t uv = ResolveUpvalue(st->enclosing, name);
        if (uv != -1) {
            return AddUpvalue(st, static_cast<uint16_t>(uv), false);
        }
        return -1;
    }

    void AddLocal(const std::string& name) {
        cur_->locals.push_back({name, cur_->scopeDepth, false});
    }

    // ---- Declarations & Statements ----
    void ParseDeclaration() {
        if (Match(Tok::KwFn)) {
            if (Check(Tok::Ident)) {
                ParseFnDeclaration();
                return;
            }
            // Anonymous fn at statement level? Back up and parse as expression stmt
            --idx_;
        }
        if (Match(Tok::KwLet)) {
            ParseLetDeclaration();
            return;
        }
        ParseStatement();
    }

    void ParseLetDeclaration() {
        const uint32_t line = Prev().line;
        if (!Consume(Tok::Ident, "Expected variable name after 'let'")) return;
        const std::string name = Prev().text;
        if (Match(Tok::Assign)) {
            ParseExpression();
        } else {
            EmitOp(Op::Nil, line);
        }
        Match(Tok::Semicolon);

        if (cur_->scopeDepth == 0 && cur_->isTopLevel) {
            const uint16_t nameIdx = AddConstant(XtValue::String(name));
            EmitOpU16(Op::DefineGlobal, nameIdx, line);
        } else {
            AddLocal(name);
        }
    }

    void ParseFnDeclaration() {
        const uint32_t line = Prev().line;
        if (!Consume(Tok::Ident, "Expected function name")) return;
        const std::string name = Prev().text;

        const bool isLocalFn = !(cur_->scopeDepth == 0 && cur_->isTopLevel);
        if (isLocalFn) {
            AddLocal(name);  // Allows recursion inside local function
        }
        CompileFunctionBody(name, line);
        if (!isLocalFn) {
            const uint16_t nameIdx = AddConstant(XtValue::String(name));
            EmitOpU16(Op::DefineGlobal, nameIdx, line);
        }
    }

    void CompileFunctionBody(const std::string& fnName, uint32_t fnLine) {
        if (!Consume(Tok::LParen, "Expected '(' after function name")) return;

        FnCompilerState fnState{};
        fnState.enclosing = cur_;
        fnState.proto = std::make_shared<FunctionProto>();
        fnState.proto->name = fnName;
        fnState.proto->moduleName = moduleName_;
        fnState.scopeDepth = 1;
        fnState.locals.push_back({"", 1, false});  // slot 0 = closure
        cur_ = &fnState;

        if (!Check(Tok::RParen)) {
            do {
                if (!Consume(Tok::Ident, "Expected parameter name")) break;
                if (fnState.proto->arity == 255u) {
                    ErrorAt(Prev(), "Too many parameters (max 255)");
                    break;
                }
                ++fnState.proto->arity;
                AddLocal(Prev().text);
            } while (Match(Tok::Comma));
        }
        Consume(Tok::RParen, "Expected ')' after parameters");
        Consume(Tok::LBrace, "Expected '{' before function body");

        while (!Check(Tok::RBrace) && !Check(Tok::Eof) && err_.empty()) {
            ParseDeclaration();
        }
        const uint32_t endLine = Peek().line;
        Consume(Tok::RBrace, "Expected '}' after function body");

        EmitOp(Op::Nil, endLine);
        EmitOp(Op::Return, endLine);

        cur_ = fnState.enclosing;
        const uint16_t protoIdx = static_cast<uint16_t>(cur_->proto->subProtos.size());
        cur_->proto->subProtos.push_back(std::move(fnState.proto));
        EmitOpU16(Op::Closure, protoIdx, fnLine);
    }

    void ParseStatement() {
        if (Match(Tok::LBrace)) {
            BeginScope();
            while (!Check(Tok::RBrace) && !Check(Tok::Eof) && err_.empty()) {
                ParseDeclaration();
            }
            const uint32_t endLine = Peek().line;
            Consume(Tok::RBrace, "Expected '}' after block");
            EndScope(endLine);
            return;
        }
        if (Match(Tok::KwIf)) {
            ParseIfStatement();
            return;
        }
        if (Match(Tok::KwWhile)) {
            ParseWhileStatement();
            return;
        }
        if (Match(Tok::KwFor)) {
            ParseForStatement();
            return;
        }
        if (Match(Tok::KwReturn)) {
            const uint32_t line = Prev().line;
            if (Check(Tok::Semicolon) || Check(Tok::RBrace) || Check(Tok::Eof)) {
                Match(Tok::Semicolon);
                EmitOp(Op::Nil, line);
            } else {
                ParseExpression();
                Match(Tok::Semicolon);
            }
            EmitOp(Op::Return, line);
            return;
        }
        if (Match(Tok::KwBreak)) {
            const uint32_t line = Prev().line;
            Match(Tok::Semicolon);
            if (cur_->loops.empty()) {
                ErrorAt(Prev(), "'break' outside loop");
                return;
            }
            PopLocalsToDepth(cur_->loops.back().scopeDepth, line);
            cur_->loops.back().breakPatches.push_back(EmitJump(Op::Jump, line));
            return;
        }
        if (Match(Tok::KwContinue)) {
            const uint32_t line = Prev().line;
            Match(Tok::Semicolon);
            if (cur_->loops.empty()) {
                ErrorAt(Prev(), "'continue' outside loop");
                return;
            }
            PopLocalsToDepth(cur_->loops.back().scopeDepth, line);
            if (cur_->loops.back().hasForContinueTarget) {
                cur_->loops.back().continuePatches.push_back(EmitJump(Op::Jump, line));
            } else {
                EmitLoop(cur_->loops.back().loopStart, line);
            }
            return;
        }
        if (Match(Tok::Semicolon)) {
            return;
        }

        // Expression statement
        const uint32_t line = Peek().line;
        ParseExpression();
        Match(Tok::Semicolon);
        EmitOp(Op::Pop, line);
    }

    void ParseIfStatement() {
        const uint32_t line = Prev().line;
        const bool hasParen = Match(Tok::LParen);
        ParseExpression();
        if (hasParen) Consume(Tok::RParen, "Expected ')' after if condition");

        const size_t elseJump = EmitJump(Op::PopJumpIfFalse, line);
        ParseStatement();
        if (Match(Tok::KwElse)) {
            const size_t endJump = EmitJump(Op::Jump, Prev().line);
            PatchJump(elseJump);
            ParseStatement();
            PatchJump(endJump);
        } else {
            PatchJump(elseJump);
        }
    }

    void ParseWhileStatement() {
        const uint32_t line = Prev().line;
        const size_t loopStart = cur_->proto->code.size();
        cur_->loops.push_back({loopStart, cur_->scopeDepth, false, {}, {}});

        const bool hasParen = Match(Tok::LParen);
        ParseExpression();
        if (hasParen) Consume(Tok::RParen, "Expected ')' after while condition");

        const size_t exitJump = EmitJump(Op::PopJumpIfFalse, line);
        ParseStatement();
        EmitLoop(loopStart, Peek().line);
        PatchJump(exitJump);

        const auto breaks = cur_->loops.back().breakPatches;
        cur_->loops.pop_back();
        for (size_t bp : breaks) PatchJump(bp);
    }

    void ParseForStatement() {
        const uint32_t line = Prev().line;
        BeginScope();
        Consume(Tok::LParen, "Expected '(' after 'for'");

        // Initializer
        if (Match(Tok::Semicolon)) {
            // empty
        } else if (Match(Tok::KwLet)) {
            ParseLetDeclaration();
        } else {
            ParseExpression();
            Consume(Tok::Semicolon, "Expected ';' after for initializer");
            EmitOp(Op::Pop, line);
        }

        const size_t condStart = cur_->proto->code.size();
        size_t exitJump = SIZE_MAX;
        if (!Check(Tok::Semicolon)) {
            ParseExpression();
            exitJump = EmitJump(Op::PopJumpIfFalse, Peek().line);
        }
        Consume(Tok::Semicolon, "Expected ';' after for condition");

        // Optional increment clause (jumped over on first entry, jumped to on continue)
        size_t bodyJump = SIZE_MAX;
        size_t incrStart = condStart;
        bool hasIncr = false;
        if (!Check(Tok::RParen)) {
            hasIncr = true;
            bodyJump = EmitJump(Op::Jump, Peek().line);
            incrStart = cur_->proto->code.size();
            ParseExpression();
            EmitOp(Op::Pop, Peek().line);
            EmitLoop(condStart, Peek().line);
            PatchJump(bodyJump);
        }
        Consume(Tok::RParen, "Expected ')' after for clauses");

        cur_->loops.push_back({incrStart, cur_->scopeDepth, hasIncr, {}, {}});
        ParseStatement();

        const auto conts = cur_->loops.back().continuePatches;
        const auto breaks = cur_->loops.back().breakPatches;
        cur_->loops.pop_back();

        for (size_t cp : conts) PatchJump(cp);
        EmitLoop(incrStart, Peek().line);
        if (exitJump != SIZE_MAX) PatchJump(exitJump);
        for (size_t bp : breaks) PatchJump(bp);
        EndScope(Peek().line);
    }

    // ---- Expressions ----
    static bool IsAssignOp(Tok k) noexcept {
        return k == Tok::Assign || k == Tok::PlusAssign || k == Tok::MinusAssign ||
               k == Tok::StarAssign || k == Tok::SlashAssign;
    }

    static Op CompoundArithOp(Tok k) noexcept {
        switch (k) {
            case Tok::PlusAssign: return Op::Add;
            case Tok::MinusAssign: return Op::Sub;
            case Tok::StarAssign: return Op::Mul;
            case Tok::SlashAssign: return Op::Div;
            default: return Op::Add;
        }
    }

    void ParseExpression() { ParseOr(); }

    void ParseOr() {
        ParseAnd();
        while (Match(Tok::OrOr)) {
            const uint32_t line = Prev().line;
            const size_t endJump = EmitJump(Op::JumpIfTrue, line);
            EmitOp(Op::Pop, line);
            ParseAnd();
            PatchJump(endJump);
        }
    }

    void ParseAnd() {
        ParseEquality();
        while (Match(Tok::AndAnd)) {
            const uint32_t line = Prev().line;
            const size_t endJump = EmitJump(Op::JumpIfFalse, line);
            EmitOp(Op::Pop, line);
            ParseEquality();
            PatchJump(endJump);
        }
    }

    void ParseEquality() {
        ParseComparison();
        while (Match(Tok::Eq) || Match(Tok::NotEq)) {
            const Tok op = Prev().kind;
            const uint32_t line = Prev().line;
            ParseComparison();
            EmitOp(op == Tok::Eq ? Op::Equal : Op::NotEqual, line);
        }
    }

    void ParseComparison() {
        ParseTerm();
        while (Match(Tok::Lt) || Match(Tok::LtEq) || Match(Tok::Gt) || Match(Tok::GtEq)) {
            const Tok op = Prev().kind;
            const uint32_t line = Prev().line;
            ParseTerm();
            switch (op) {
                case Tok::Lt: EmitOp(Op::Less, line); break;
                case Tok::LtEq: EmitOp(Op::LessEqual, line); break;
                case Tok::Gt: EmitOp(Op::Greater, line); break;
                case Tok::GtEq: EmitOp(Op::GreaterEqual, line); break;
                default: break;
            }
        }
    }

    void ParseTerm() {
        ParseFactor();
        while (Match(Tok::Plus) || Match(Tok::Minus)) {
            const Tok op = Prev().kind;
            const uint32_t line = Prev().line;
            ParseFactor();
            EmitOp(op == Tok::Plus ? Op::Add : Op::Sub, line);
        }
    }

    void ParseFactor() {
        ParseUnary();
        while (Match(Tok::Star) || Match(Tok::Slash) || Match(Tok::Percent)) {
            const Tok op = Prev().kind;
            const uint32_t line = Prev().line;
            ParseUnary();
            if (op == Tok::Star) EmitOp(Op::Mul, line);
            else if (op == Tok::Slash) EmitOp(Op::Div, line);
            else EmitOp(Op::Mod, line);
        }
    }

    void ParseUnary() {
        if (Match(Tok::Bang)) {
            const uint32_t line = Prev().line;
            ParseUnary();
            EmitOp(Op::Not, line);
            return;
        }
        if (Match(Tok::Minus)) {
            const uint32_t line = Prev().line;
            ParseUnary();
            EmitOp(Op::Neg, line);
            return;
        }
        ParsePostfix();
    }

    void EmitGetVar(const std::string& name, uint32_t line) {
        const int32_t local = ResolveLocal(cur_, name);
        if (local != -1) {
            EmitOpU16(Op::GetLocal, static_cast<uint16_t>(local), line);
            return;
        }
        const int32_t uv = ResolveUpvalue(cur_, name);
        if (uv != -1) {
            EmitOpU16(Op::GetUpvalue, static_cast<uint16_t>(uv), line);
            return;
        }
        const uint16_t idx = AddConstant(XtValue::String(name));
        EmitOpU16(Op::GetGlobal, idx, line);
    }

    void EmitSetVar(const std::string& name, uint32_t line) {
        const int32_t local = ResolveLocal(cur_, name);
        if (local != -1) {
            EmitOpU16(Op::SetLocal, static_cast<uint16_t>(local), line);
            return;
        }
        const int32_t uv = ResolveUpvalue(cur_, name);
        if (uv != -1) {
            EmitOpU16(Op::SetUpvalue, static_cast<uint16_t>(uv), line);
            return;
        }
        const uint16_t idx = AddConstant(XtValue::String(name));
        EmitOpU16(Op::SetGlobal, idx, line);
    }

    void ParsePostfix() {
        // Direct identifier assignment fast-path (x = rhs, x += rhs)
        if (Check(Tok::Ident) && IsAssignOp(Peek(1u).kind)) {
            const Token idTok = Peek();
            ++idx_;
            const Token opTok = Peek();
            ++idx_;
            if (opTok.kind == Tok::Assign) {
                ParseExpression();
                EmitSetVar(idTok.text, opTok.line);
            } else {
                EmitGetVar(idTok.text, opTok.line);
                ParseExpression();
                EmitOp(CompoundArithOp(opTok.kind), opTok.line);
                EmitSetVar(idTok.text, opTok.line);
            }
            return;
        }

        ParsePrimary();

        while (true) {
            if (Match(Tok::LParen)) {
                const uint32_t line = Prev().line;
                uint8_t argc = 0u;
                if (!Check(Tok::RParen)) {
                    do {
                        if (argc == 255u) {
                            ErrorAt(Peek(), "Too many arguments (max 255)");
                            break;
                        }
                        ParseExpression();
                        ++argc;
                    } while (Match(Tok::Comma));
                }
                Consume(Tok::RParen, "Expected ')' after arguments");
                EmitOp(Op::Call, line);
                EmitByte(argc, line);
            } else if (Match(Tok::Dot)) {
                const uint32_t line = Prev().line;
                if (!Consume(Tok::Ident, "Expected field name after '.'")) return;
                const uint16_t fieldIdx = AddConstant(XtValue::String(Prev().text));
                if (IsAssignOp(Peek().kind)) {
                    const Tok op = Peek().kind;
                    const uint32_t opLine = Peek().line;
                    ++idx_;
                    if (op == Tok::Assign) {
                        ParseExpression();
                        EmitOpU16(Op::SetField, fieldIdx, opLine);
                    } else {
                        EmitOp(Op::Dup, opLine);
                        EmitOpU16(Op::GetField, fieldIdx, opLine);
                        ParseExpression();
                        EmitOp(CompoundArithOp(op), opLine);
                        EmitOpU16(Op::SetField, fieldIdx, opLine);
                    }
                    return;
                }
                EmitOpU16(Op::GetField, fieldIdx, line);
            } else if (Match(Tok::LBracket)) {
                const uint32_t line = Prev().line;
                ParseExpression();
                Consume(Tok::RBracket, "Expected ']' after index");
                if (IsAssignOp(Peek().kind)) {
                    const Tok op = Peek().kind;
                    const uint32_t opLine = Peek().line;
                    ++idx_;
                    if (op == Tok::Assign) {
                        ParseExpression();
                        EmitOp(Op::SetIndex, opLine);
                    } else {
                        EmitOp(Op::Dup2, opLine);
                        EmitOp(Op::GetIndex, opLine);
                        ParseExpression();
                        EmitOp(CompoundArithOp(op), opLine);
                        EmitOp(Op::SetIndex, opLine);
                    }
                    return;
                }
                EmitOp(Op::GetIndex, line);
            } else {
                break;
            }
        }
    }

    void ParsePrimary() {
        const Token tok = Peek();
        if (Match(Tok::Number)) {
            EmitOpU16(Op::Const, AddConstant(XtValue::Number(tok.numVal)), tok.line);
            return;
        }
        if (Match(Tok::String)) {
            EmitOpU16(Op::Const, AddConstant(XtValue::String(tok.text)), tok.line);
            return;
        }
        if (Match(Tok::KwTrue)) {
            EmitOp(Op::True, tok.line);
            return;
        }
        if (Match(Tok::KwFalse)) {
            EmitOp(Op::False, tok.line);
            return;
        }
        if (Match(Tok::KwNil)) {
            EmitOp(Op::Nil, tok.line);
            return;
        }
        if (Match(Tok::Ident)) {
            EmitGetVar(tok.text, tok.line);
            return;
        }
        if (Match(Tok::LParen)) {
            ParseExpression();
            Consume(Tok::RParen, "Expected ')' after grouped expression");
            return;
        }
        if (Match(Tok::KwFn)) {
            CompileFunctionBody("<anon>", tok.line);
            return;
        }
        if (Match(Tok::LBracket)) {
            uint16_t count = 0u;
            if (!Check(Tok::RBracket)) {
                do {
                    if (Check(Tok::RBracket)) break;  // allow trailing comma
                    ParseExpression();
                    ++count;
                } while (Match(Tok::Comma));
            }
            Consume(Tok::RBracket, "Expected ']' after array literal");
            EmitOpU16(Op::MakeArray, count, tok.line);
            return;
        }
        if (Match(Tok::LBrace)) {
            uint16_t pairs = 0u;
            if (!Check(Tok::RBrace)) {
                do {
                    if (Check(Tok::RBrace)) break;  // allow trailing comma
                    if (Match(Tok::Ident) || Match(Tok::String)) {
                        EmitOpU16(Op::Const, AddConstant(XtValue::String(Prev().text)), Prev().line);
                    } else {
                        ErrorAt(Peek(), "Expected map key (identifier or string)");
                        return;
                    }
                    Consume(Tok::Colon, "Expected ':' after map key");
                    ParseExpression();
                    ++pairs;
                } while (Match(Tok::Comma));
            }
            Consume(Tok::RBrace, "Expected '}' after map literal");
            EmitOpU16(Op::MakeMap, pairs, tok.line);
            return;
        }
        ErrorAt(tok, "Expected expression");
    }

    std::string moduleName_;
    const std::vector<Token>& tokens_;
    size_t idx_ = 0u;
    FnCompilerState* cur_ = nullptr;
    std::string err_;
};

// ============================================================================
// 5. Sandboxed Stack VM Execution
// ============================================================================

struct CallFrame {
    std::shared_ptr<XtClosure> closure;
    size_t ip = 0u;
    size_t baseSlot = 0u;
};

}  // namespace

struct XtScriptVm::VmScratch {
    std::vector<XtValue> stack;
    std::vector<CallFrame> frames;
    std::vector<std::shared_ptr<UpvalueCell>> openUpvalues;
    std::vector<XtValue> nativeArgs;
    bool inUse = false;

    VmScratch() {
        stack.reserve(256u);
        frames.reserve(32u);
        openUpvalues.reserve(16u);
        nativeArgs.reserve(16u);
    }
};

namespace {

ecs::EntityId UnpackEntityFromValue(const XtValue& v) noexcept {
    if (v.type != XtValueType::Number || !std::isfinite(v.numVal) || v.numVal <= 0.0) {
        return ecs::kInvalidEntity;
    }
    const uint64_t packed = static_cast<uint64_t>(v.numVal);
    return ecs::EntityId{static_cast<uint32_t>(packed & 0xFFFFFFFFull),
                         static_cast<uint32_t>((packed >> 32u) & 0xFFFFFFFFull)};
}

XtValue PackEntityToValue(ecs::EntityId e) noexcept {
    if (!e.IsValid()) return XtValue::Number(0.0);
    return XtValue::Number(static_cast<double>(e.Pack()));
}

std::string ModuleStemFromVfsPath(std::string_view vfsPath) {
    const std::filesystem::path p(vfsPath);
    std::string stem = p.stem().string();
    return stem.empty() ? std::string(vfsPath) : stem;
}

}  // namespace

XtScriptVm::XtScriptVm() : scratch_(std::make_unique<VmScratch>()) { RegisterStandardBindings(); }

XtScriptVm::~XtScriptVm() = default;

void XtScriptVm::SetBuiltinGlobal(std::string name, XtValue value) {
    builtins_[std::move(name)] = std::move(value);
}

void XtScriptVm::AppendPrintLog(std::string line) {
    if (printLog_.size() >= 256u) {
        printLog_.erase(printLog_.begin());
    }
    printLog_.push_back(std::move(line));
}

bool XtScriptVm::CompileSourceToModule(std::string_view moduleName, std::string_view source,
                                       std::shared_ptr<CompiledModule>& outMod,
                                       std::string& outErr) {
    Lexer lex(source);
    const std::vector<Token> tokens = lex.Tokenize(outErr);
    if (!outErr.empty()) return false;

    ParserCompiler compiler(std::string(moduleName), tokens);
    auto rootProto = compiler.Compile(outErr);
    if (!rootProto) return false;

    auto mod = std::make_shared<CompiledModule>();
    mod->name = std::string(moduleName);
    mod->rootProto = std::move(rootProto);
    outMod = std::move(mod);
    return true;
}

bool XtScriptVm::ExecuteClosure(CompiledModule& mod, const std::shared_ptr<XtClosure>& entryClosure,
                                const std::vector<XtValue>& args, XtValue& outReturn,
                                uint32_t maxInstructions, XtScriptCallStats& callStats) {
    const auto tStart = std::chrono::steady_clock::now();
    callStats = {};
    outReturn = XtValue::Nil();

    if (!entryClosure || !entryClosure->proto) {
        callStats.errorMessage = "Null script closure";
        lastError_ = callStats.errorMessage;
        return false;
    }

    // Reuse pre-allocated scratch buffers on non-reentrant calls (ZERO heap allocs per tick!)
    const bool useMemberScratch = (scratch_ && !scratch_->inUse);
    std::unique_ptr<VmScratch> fallbackScratch;
    if (!useMemberScratch) {
        fallbackScratch = std::make_unique<VmScratch>();
    }
    VmScratch& sc = useMemberScratch ? *scratch_ : *fallbackScratch;
    struct ScratchGuard {
        VmScratch& s;
        bool owned;
        ~ScratchGuard() {
            s.stack.clear();
            s.frames.clear();
            s.openUpvalues.clear();
            s.nativeArgs.clear();
            if (owned) s.inUse = false;
        }
    };
    if (useMemberScratch) sc.inUse = true;
    ScratchGuard guard{sc, useMemberScratch};

    auto& stack = sc.stack;
    auto& frames = sc.frames;
    auto& openUpvalues = sc.openUpvalues;
    auto& nativeArgs = sc.nativeArgs;
    stack.clear();
    frames.clear();
    openUpvalues.clear();
    nativeArgs.clear();

    auto captureUpvalue = [&](size_t slot) -> std::shared_ptr<UpvalueCell> {
        for (const auto& uv : openUpvalues) {
            if (uv->isOpen && uv->stackSlot == slot) return uv;
        }
        auto cell = std::make_shared<UpvalueCell>();
        cell->isOpen = true;
        cell->stackSlot = slot;
        openUpvalues.push_back(cell);
        return cell;
    };

    auto closeUpvaluesFrom = [&](size_t minSlot) {
        for (auto it = openUpvalues.begin(); it != openUpvalues.end();) {
            auto& uv = *it;
            if (uv->isOpen && uv->stackSlot >= minSlot) {
                if (uv->stackSlot < stack.size()) {
                    uv->closed = stack[uv->stackSlot];
                }
                uv->isOpen = false;
                it = openUpvalues.erase(it);
            } else {
                ++it;
            }
        }
    };

    auto failRuntime = [&](const std::string& msg, bool quotaHit = false) -> bool {
        callStats.hitInstructionQuota = quotaHit;
        callStats.errorMessage = msg;
        callStats.stackTrace.clear();
        for (size_t i = frames.size(); i > 0u; --i) {
            const auto& f = frames[i - 1u];
            const auto& p = f.closure->proto;
            const size_t lineIdx = (f.ip > 0u && f.ip - 1u < p->lines.size()) ? (f.ip - 1u) : 0u;
            const uint32_t ln = p->lines.empty() ? 0u : p->lines[lineIdx];
            callStats.stackTrace.push_back(p->moduleName + ":" + std::to_string(ln) + " in " +
                                           p->name);
        }
        lastError_ = msg;
        if (!callStats.stackTrace.empty()) {
            lastError_ += " [at " + callStats.stackTrace.front() + "]";
        }
        lastStackTrace_ = callStats.stackTrace;
        if (quotaHit) ++stats_.totalQuotaTrips;
        stats_.lastCallMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tStart)
                .count();
        return false;
    };

    // Push entry closure + padded/truncated arguments matching proto->arity
    stack.push_back(XtValue{XtValueType::Closure, false, 0.0, {}, {}, {}, entryClosure, {}});
    const uint8_t arity = entryClosure->proto->arity;
    for (uint8_t i = 0u; i < arity; ++i) {
        stack.push_back(i < args.size() ? args[i] : XtValue::Nil());
    }
    frames.push_back({entryClosure, 0u, 0u});

    const uint32_t quota = (maxInstructions == 0u) ? kDefaultMaxInstructions : maxInstructions;
    uint32_t instrExecuted = 0u;

    auto readU16 = [](const FunctionProto& p, size_t& ip) -> uint16_t {
        const uint16_t lo = p.code[ip++];
        const uint16_t hi = p.code[ip++];
        return static_cast<uint16_t>(lo | (hi << 8u));
    };

    while (!frames.empty()) {
        if (++instrExecuted > quota) {
            callStats.instructionsExecuted = instrExecuted - 1u;
            stats_.totalInstructions += callStats.instructionsExecuted;
            return failRuntime("Sandbox instruction quota exceeded (" + std::to_string(quota) +
                                   " ops)",
                               true);
        }
        if (stack.size() > kMaxStackSlots) {
            callStats.instructionsExecuted = instrExecuted;
            return failRuntime("Sandbox operand stack overflow");
        }

        CallFrame& frame = frames.back();
        const FunctionProto& proto = *frame.closure->proto;
        if (frame.ip >= proto.code.size()) {
            callStats.instructionsExecuted = instrExecuted;
            return failRuntime("Bytecode IP out of bounds");
        }

        const Op op = static_cast<Op>(proto.code[frame.ip++]);
        switch (op) {
            case Op::Const: {
                const uint16_t cidx = readU16(proto, frame.ip);
                stack.push_back(proto.constants[cidx]);
                break;
            }
            case Op::Nil: stack.push_back(XtValue::Nil()); break;
            case Op::True: stack.push_back(XtValue::Bool(true)); break;
            case Op::False: stack.push_back(XtValue::Bool(false)); break;
            case Op::Pop:
                if (!stack.empty()) stack.pop_back();
                break;
            case Op::Dup:
                if (!stack.empty()) stack.push_back(stack.back());
                break;
            case Op::Dup2: {
                if (stack.size() < 2u) return failRuntime("Stack underflow on Dup2");
                const XtValue a = stack[stack.size() - 2u];
                const XtValue b = stack[stack.size() - 1u];
                stack.push_back(a);
                stack.push_back(b);
                break;
            }
            case Op::GetLocal: {
                const uint16_t slot = readU16(proto, frame.ip);
                stack.push_back(stack[frame.baseSlot + slot]);
                break;
            }
            case Op::SetLocal: {
                const uint16_t slot = readU16(proto, frame.ip);
                stack[frame.baseSlot + slot] = stack.back();
                break;
            }
            case Op::GetUpvalue: {
                const uint16_t uvIdx = readU16(proto, frame.ip);
                const auto& uv = frame.closure->upvalues[uvIdx];
                stack.push_back(uv->isOpen ? stack[uv->stackSlot] : uv->closed);
                break;
            }
            case Op::SetUpvalue: {
                const uint16_t uvIdx = readU16(proto, frame.ip);
                auto& uv = frame.closure->upvalues[uvIdx];
                if (uv->isOpen) stack[uv->stackSlot] = stack.back();
                else uv->closed = stack.back();
                break;
            }
            case Op::CloseUpvalue: {
                if (!stack.empty()) {
                    closeUpvaluesFrom(stack.size() - 1u);
                    stack.pop_back();
                }
                break;
            }
            case Op::GetGlobal: {
                const uint16_t nameIdx = readU16(proto, frame.ip);
                const std::string& name = proto.constants[nameIdx].strVal;
                auto it = mod.globals.find(name);
                if (it != mod.globals.end()) {
                    stack.push_back(it->second);
                } else {
                    auto bit = builtins_.find(name);
                    if (bit != builtins_.end()) {
                        stack.push_back(bit->second);
                    } else {
                        return failRuntime("Undefined identifier '" + name + "'");
                    }
                }
                break;
            }
            case Op::DefineGlobal: {
                const uint16_t nameIdx = readU16(proto, frame.ip);
                const std::string& name = proto.constants[nameIdx].strVal;
                mod.globals[name] = std::move(stack.back());
                stack.pop_back();
                break;
            }
            case Op::SetGlobal: {
                const uint16_t nameIdx = readU16(proto, frame.ip);
                const std::string& name = proto.constants[nameIdx].strVal;
                mod.globals[name] = stack.back();
                break;
            }
            case Op::Add: {
                XtValue& a = stack[stack.size() - 2u];
                const XtValue& b = stack.back();
                if (a.type == XtValueType::Number && b.type == XtValueType::Number) {
                    a.numVal += b.numVal;
                    stack.pop_back();
                } else if (a.type == XtValueType::String || b.type == XtValueType::String) {
                    std::string cat = a.ToString() + b.ToString();
                    stack.pop_back();
                    a = XtValue::String(std::move(cat));
                } else {
                    return failRuntime("Operator '+' requires numbers or strings");
                }
                break;
            }
            case Op::Sub: {
                XtValue& a = stack[stack.size() - 2u];
                const XtValue& b = stack.back();
                if (a.type != XtValueType::Number || b.type != XtValueType::Number) {
                    return failRuntime("Operator '-' requires numbers");
                }
                a.numVal -= b.numVal;
                stack.pop_back();
                break;
            }
            case Op::Mul: {
                XtValue& a = stack[stack.size() - 2u];
                const XtValue& b = stack.back();
                if (a.type != XtValueType::Number || b.type != XtValueType::Number) {
                    return failRuntime("Operator '*' requires numbers");
                }
                a.numVal *= b.numVal;
                stack.pop_back();
                break;
            }
            case Op::Div: {
                XtValue& a = stack[stack.size() - 2u];
                const XtValue& b = stack.back();
                if (a.type != XtValueType::Number || b.type != XtValueType::Number) {
                    return failRuntime("Operator '/' requires numbers");
                }
                if (b.numVal == 0.0) return failRuntime("Division by zero");
                a.numVal /= b.numVal;
                stack.pop_back();
                break;
            }
            case Op::Mod: {
                XtValue& a = stack[stack.size() - 2u];
                const XtValue& b = stack.back();
                if (a.type != XtValueType::Number || b.type != XtValueType::Number) {
                    return failRuntime("Operator '%' requires numbers");
                }
                if (b.numVal == 0.0) return failRuntime("Modulo by zero");
                a.numVal = std::fmod(a.numVal, b.numVal);
                stack.pop_back();
                break;
            }
            case Op::Neg: {
                XtValue& a = stack.back();
                if (a.type != XtValueType::Number) return failRuntime("Unary '-' requires number");
                a.numVal = -a.numVal;
                break;
            }
            case Op::Not: {
                const bool t = stack.back().IsTruthy();
                stack.back() = XtValue::Bool(!t);
                break;
            }
            case Op::Equal:
            case Op::NotEqual: {
                XtValue b = std::move(stack.back());
                stack.pop_back();
                XtValue a = std::move(stack.back());
                stack.pop_back();
                const bool eq = a.Equals(b);
                stack.push_back(XtValue::Bool(op == Op::Equal ? eq : !eq));
                break;
            }
            case Op::Less:
            case Op::LessEqual:
            case Op::Greater:
            case Op::GreaterEqual: {
                XtValue b = std::move(stack.back());
                stack.pop_back();
                XtValue a = std::move(stack.back());
                stack.pop_back();
                bool res = false;
                if (a.type == XtValueType::Number && b.type == XtValueType::Number) {
                    if (op == Op::Less) res = a.numVal < b.numVal;
                    else if (op == Op::LessEqual) res = a.numVal <= b.numVal;
                    else if (op == Op::Greater) res = a.numVal > b.numVal;
                    else res = a.numVal >= b.numVal;
                } else if (a.type == XtValueType::String && b.type == XtValueType::String) {
                    if (op == Op::Less) res = a.strVal < b.strVal;
                    else if (op == Op::LessEqual) res = a.strVal <= b.strVal;
                    else if (op == Op::Greater) res = a.strVal > b.strVal;
                    else res = a.strVal >= b.strVal;
                } else {
                    return failRuntime("Comparison operator requires matching numbers or strings");
                }
                stack.push_back(XtValue::Bool(res));
                break;
            }
            case Op::Jump: {
                const uint16_t off = readU16(proto, frame.ip);
                frame.ip += off;
                break;
            }
            case Op::JumpIfFalse: {
                const uint16_t off = readU16(proto, frame.ip);
                if (!stack.back().IsTruthy()) frame.ip += off;
                break;
            }
            case Op::JumpIfTrue: {
                const uint16_t off = readU16(proto, frame.ip);
                if (stack.back().IsTruthy()) frame.ip += off;
                break;
            }
            case Op::PopJumpIfFalse: {
                const uint16_t off = readU16(proto, frame.ip);
                const bool t = stack.back().IsTruthy();
                stack.pop_back();
                if (!t) frame.ip += off;
                break;
            }
            case Op::Loop: {
                const uint16_t off = readU16(proto, frame.ip);
                frame.ip -= off;
                break;
            }
            case Op::Closure: {
                const uint16_t protoIdx = readU16(proto, frame.ip);
                const auto& sub = proto.subProtos[protoIdx];
                auto cl = std::make_shared<XtClosure>();
                cl->proto = sub;
                cl->upvalues.reserve(sub->upvalues.size());
                for (const auto& ud : sub->upvalues) {
                    if (ud.isLocal != 0u) {
                        cl->upvalues.push_back(captureUpvalue(frame.baseSlot + ud.index));
                    } else {
                        cl->upvalues.push_back(frame.closure->upvalues[ud.index]);
                    }
                }
                stack.push_back(XtValue{XtValueType::Closure, false, 0.0, {}, {}, {}, cl, {}});
                break;
            }
            case Op::Call: {
                const uint8_t argc = proto.code[frame.ip++];
                const size_t calleeSlot = stack.size() - 1u - argc;
                const XtValue& calleeRef = stack[calleeSlot];
                if (calleeRef.type == XtValueType::Closure && calleeRef.closureVal) {
                    if (frames.size() >= kMaxCallDepth) {
                        return failRuntime("Sandbox call stack overflow (max depth 64)");
                    }
                    auto cl = calleeRef.closureVal;
                    const uint8_t expected = cl->proto->arity;
                    if (argc < expected) {
                        for (uint8_t p = argc; p < expected; ++p) {
                            stack.push_back(XtValue::Nil());
                        }
                    } else if (argc > expected) {
                        stack.resize(calleeSlot + 1u + expected);
                    }
                    frames.push_back({std::move(cl), 0u, calleeSlot});
                } else if (calleeRef.type == XtValueType::NativeFn && calleeRef.nativeFn) {
                    nativeArgs.clear();
                    for (uint8_t i = 0u; i < argc; ++i) {
                        nativeArgs.push_back(std::move(stack[calleeSlot + 1u + i]));
                    }
                    XtValue nativeRes = XtValue::Nil();
                    std::string nativeErr;
                    if (!calleeRef.nativeFn(*this, nativeArgs, nativeRes, nativeErr)) {
                        return failRuntime(nativeErr.empty() ? "Native call failed" : nativeErr);
                    }
                    stack.resize(calleeSlot);
                    stack.push_back(std::move(nativeRes));
                } else {
                    return failRuntime("Attempted to call non-callable value of type '" +
                                       calleeRef.ToString() + "'");
                }
                break;
            }
            case Op::Return: {
                XtValue retVal = std::move(stack.back());
                stack.pop_back();
                const size_t base = frame.baseSlot;
                closeUpvaluesFrom(base);
                frames.pop_back();
                if (frames.empty()) {
                    outReturn = std::move(retVal);
                    callStats.instructionsExecuted = instrExecuted;
                    stats_.totalCalls += 1u;
                    stats_.totalInstructions += instrExecuted;
                    stats_.lastCallMs = std::chrono::duration<double, std::milli>(
                                            std::chrono::steady_clock::now() - tStart)
                                            .count();
                    return true;
                }
                stack.resize(base);
                stack.push_back(std::move(retVal));
                break;
            }
            case Op::MakeArray: {
                const uint16_t count = readU16(proto, frame.ip);
                XtArray arr;
                arr.reserve(count);
                const size_t start = stack.size() - count;
                for (uint16_t i = 0u; i < count; ++i) {
                    arr.push_back(std::move(stack[start + i]));
                }
                stack.resize(start);
                stack.push_back(XtValue::Array(std::move(arr)));
                break;
            }
            case Op::MakeMap: {
                const uint16_t pairs = readU16(proto, frame.ip);
                XtMap mp;
                const size_t start = stack.size() - static_cast<size_t>(pairs) * 2u;
                for (uint16_t i = 0u; i < pairs; ++i) {
                    const std::string key = stack[start + i * 2u].ToString();
                    mp[key] = std::move(stack[start + i * 2u + 1u]);
                }
                stack.resize(start);
                stack.push_back(XtValue::Map(std::move(mp)));
                break;
            }
            case Op::GetField: {
                const uint16_t fidx = readU16(proto, frame.ip);
                const std::string& field = proto.constants[fidx].strVal;
                XtValue obj = std::move(stack.back());
                stack.pop_back();
                if (obj.type == XtValueType::Map && obj.mapVal) {
                    auto it = obj.mapVal->find(field);
                    stack.push_back(it != obj.mapVal->end() ? it->second : XtValue::Nil());
                } else if (obj.type == XtValueType::Array && obj.arrayVal && field == "length") {
                    stack.push_back(XtValue::Number(static_cast<double>(obj.arrayVal->size())));
                } else if (obj.type == XtValueType::String && field == "length") {
                    stack.push_back(XtValue::Number(static_cast<double>(obj.strVal.size())));
                } else {
                    return failRuntime("Illegal property access '." + field + "' on non-map value");
                }
                break;
            }
            case Op::SetField: {
                const uint16_t fidx = readU16(proto, frame.ip);
                const std::string& field = proto.constants[fidx].strVal;
                XtValue val = std::move(stack.back());
                stack.pop_back();
                XtValue obj = std::move(stack.back());
                stack.pop_back();
                if (obj.type != XtValueType::Map || !obj.mapVal) {
                    return failRuntime("Illegal property write '." + field + "' on non-map value");
                }
                if (obj.mapVal->size() >= kMaxContainerSize &&
                    obj.mapVal->find(field) == obj.mapVal->end()) {
                    return failRuntime("Sandbox map entry limit exceeded");
                }
                (*obj.mapVal)[field] = val;
                stack.push_back(std::move(val));
                break;
            }
            case Op::GetIndex: {
                XtValue key = std::move(stack.back());
                stack.pop_back();
                XtValue container = std::move(stack.back());
                stack.pop_back();
                if (container.type == XtValueType::Array && container.arrayVal) {
                    if (key.type != XtValueType::Number || !std::isfinite(key.numVal)) {
                        return failRuntime("Array index must be a number");
                    }
                    const int64_t idx = static_cast<int64_t>(key.numVal);
                    if (idx < 0 || static_cast<size_t>(idx) >= container.arrayVal->size()) {
                        return failRuntime("Array index out of bounds: " + std::to_string(idx));
                    }
                    stack.push_back((*container.arrayVal)[static_cast<size_t>(idx)]);
                } else if (container.type == XtValueType::Map && container.mapVal) {
                    const std::string k = key.ToString();
                    auto it = container.mapVal->find(k);
                    stack.push_back(it != container.mapVal->end() ? it->second : XtValue::Nil());
                } else {
                    return failRuntime("Illegal index access on non-container value");
                }
                break;
            }
            case Op::SetIndex: {
                XtValue val = std::move(stack.back());
                stack.pop_back();
                XtValue key = std::move(stack.back());
                stack.pop_back();
                XtValue container = std::move(stack.back());
                stack.pop_back();
                if (container.type == XtValueType::Array && container.arrayVal) {
                    if (key.type != XtValueType::Number || !std::isfinite(key.numVal)) {
                        return failRuntime("Array index must be a number");
                    }
                    const int64_t idx = static_cast<int64_t>(key.numVal);
                    if (idx < 0 || static_cast<size_t>(idx) >= container.arrayVal->size()) {
                        return failRuntime("Array index out of bounds: " + std::to_string(idx));
                    }
                    (*container.arrayVal)[static_cast<size_t>(idx)] = val;
                    stack.push_back(std::move(val));
                } else if (container.type == XtValueType::Map && container.mapVal) {
                    const std::string k = key.ToString();
                    if (container.mapVal->size() >= kMaxContainerSize &&
                        container.mapVal->find(k) == container.mapVal->end()) {
                        return failRuntime("Sandbox map entry limit exceeded");
                    }
                    (*container.mapVal)[k] = val;
                    stack.push_back(std::move(val));
                } else {
                    return failRuntime("Illegal index assignment on non-container value");
                }
                break;
            }
        }
    }

    return true;
}

// ============================================================================
// 6. Module Compilation, Calls & Transactional VFS Hot-Reload
// ============================================================================

bool XtScriptVm::CompileAndLoad(std::string_view moduleName, std::string_view source,
                                std::string* outErr, uint32_t initMaxInstructions) {
    std::shared_ptr<CompiledModule> staged;
    std::string err;
    if (!CompileSourceToModule(moduleName, source, staged, err)) {
        lastError_ = err;
        if (outErr) *outErr = err;
        return false;
    }

    auto rootClosure = std::make_shared<XtClosure>();
    rootClosure->proto = staged->rootProto;
    XtValue initRet{};
    XtScriptCallStats st{};
    if (!ExecuteClosure(*staged, rootClosure, {}, initRet, initMaxInstructions, st)) {
        if (outErr) *outErr = lastError_;
        return false;
    }

    modules_[std::string(moduleName)] = std::move(staged);
    stats_.loadedModules = static_cast<uint32_t>(modules_.size());
    return true;
}

bool XtScriptVm::LoadFromVfs(const Vfs& vfs, std::string_view moduleName, std::string_view vfsPath,
                             std::string* outErr, bool watchForHotReload) {
    std::string src;
    if (!vfs.ReadText(vfsPath, src)) {
        lastError_ = "Failed to read script from VFS: " + std::string(vfsPath);
        if (outErr) *outErr = lastError_;
        return false;
    }
    if (!CompileAndLoad(moduleName, src, outErr)) {
        return false;
    }
    const std::string modStr(moduleName);
    const std::string pathStr(vfsPath);
    modules_[modStr]->vfsPath = pathStr;

    if (watchForHotReload) {
        const std::string resolved = vfs.ResolvePath(vfsPath);
        if (!resolved.empty()) {
            watchedModuleVfsPaths_[modStr] = pathStr;
            fileWatcher_.Watch(modStr, resolved,
                               [this](const std::string& key, const std::string&) {
                                   pendingHotReloadModules_.push_back(key);
                               });
        }
    }
    return true;
}

bool XtScriptVm::HotReloadFromVfs(const Vfs& vfs, std::string_view moduleName,
                                  std::string_view vfsPath, std::string* outErr,
                                  bool preserveGlobals) {
    std::string src;
    if (!vfs.ReadText(vfsPath, src)) {
        lastError_ = "HotReload read failed: " + std::string(vfsPath);
        if (outErr) *outErr = lastError_;
        return false;
    }

    std::shared_ptr<CompiledModule> staged;
    std::string err;
    if (!CompileSourceToModule(moduleName, src, staged, err)) {
        lastError_ = err;
        if (outErr) *outErr = err;
        return false;  // Live module 100% untouched on syntax error!
    }
    staged->vfsPath = std::string(vfsPath);

    auto rootClosure = std::make_shared<XtClosure>();
    rootClosure->proto = staged->rootProto;
    XtValue initRet{};
    XtScriptCallStats st{};
    if (!ExecuteClosure(*staged, rootClosure, {}, initRet, kDefaultMaxInstructions, st)) {
        if (outErr) *outErr = lastError_;
        return false;  // Live module 100% untouched on top-level runtime/quota error!
    }

    const std::string modStr(moduleName);
    if (preserveGlobals) {
        auto oldIt = modules_.find(modStr);
        if (oldIt != modules_.end() && oldIt->second) {
            for (const auto& [k, oldVal] : oldIt->second->globals) {
                if (oldVal.type != XtValueType::Closure && oldVal.type != XtValueType::NativeFn) {
                    auto newIt = staged->globals.find(k);
                    if (newIt == staged->globals.end() ||
                        (newIt->second.type != XtValueType::Closure &&
                         newIt->second.type != XtValueType::NativeFn)) {
                        staged->globals[k] = oldVal;
                    }
                }
            }
        }
    }

    modules_[modStr] = staged;
    stats_.loadedModules = static_cast<uint32_t>(modules_.size());
    ++stats_.totalHotReloads;

    if (HasFunction(modStr, "onReload")) {
        (void)CallFunction(modStr, "onReload", {});
    }
    return true;
}

bool XtScriptVm::HotReloadFromVfs(const Vfs& vfs, std::string_view vfsPath, std::string* outErr) {
    return HotReloadFromVfs(vfs, ModuleStemFromVfsPath(vfsPath), vfsPath, outErr, true);
}

uint32_t XtScriptVm::PollHotReloads(float dtSeconds, const Vfs& vfs, bool forcePoll) {
    if (watchedModuleVfsPaths_.empty()) return 0u;
    (void)fileWatcher_.Poll(dtSeconds, forcePoll);
    if (pendingHotReloadModules_.empty()) return 0u;

    std::vector<std::string> dirty;
    dirty.swap(pendingHotReloadModules_);
    uint32_t reloaded = 0u;
    for (const auto& modName : dirty) {
        auto it = watchedModuleVfsPaths_.find(modName);
        if (it == watchedModuleVfsPaths_.end()) continue;
        if (HotReloadFromVfs(vfs, modName, it->second, nullptr, true)) {
            ++reloaded;
        }
    }
    return reloaded;
}

bool XtScriptVm::CallFunction(std::string_view moduleName, std::string_view fnName,
                              const std::vector<XtValue>& args, XtValue* outReturn,
                              uint32_t maxInstructions, XtScriptCallStats* outStats) {
    auto it = modules_.find(std::string(moduleName));
    if (it == modules_.end() || !it->second) {
        lastError_ = "Script module not loaded: " + std::string(moduleName);
        if (outStats) outStats->errorMessage = lastError_;
        return false;
    }
    auto fnIt = it->second->globals.find(std::string(fnName));
    if (fnIt == it->second->globals.end() || fnIt->second.type != XtValueType::Closure ||
        !fnIt->second.closureVal) {
        lastError_ = "Function '" + std::string(fnName) + "' not found in module '" +
                     std::string(moduleName) + "'";
        if (outStats) outStats->errorMessage = lastError_;
        return false;
    }

    XtValue ret{};
    XtScriptCallStats st{};
    const bool ok = ExecuteClosure(*it->second, fnIt->second.closureVal, args, ret, maxInstructions,
                                   st);
    if (outReturn) *outReturn = std::move(ret);
    if (outStats) *outStats = std::move(st);
    return ok;
}

bool XtScriptVm::CallHook(std::string_view moduleName, std::string_view fnName, ecs::World& world,
                          ecs::EntityId self, float dt, uint32_t maxInstructions,
                          XtScriptCallStats* outStats) {
    ecs::World* prevWorld = hostCtx_.world;
    hostCtx_.world = &world;
    const std::vector<XtValue> args = {PackEntityToValue(self),
                                       XtValue::Number(static_cast<double>(dt))};
    const bool ok = CallFunction(moduleName, fnName, args, nullptr, maxInstructions, outStats);
    hostCtx_.world = prevWorld;
    return ok;
}

bool XtScriptVm::HasModule(std::string_view moduleName) const {
    return modules_.find(std::string(moduleName)) != modules_.end();
}

bool XtScriptVm::HasFunction(std::string_view moduleName, std::string_view fnName) const {
    auto it = modules_.find(std::string(moduleName));
    if (it == modules_.end() || !it->second) return false;
    auto fit = it->second->globals.find(std::string(fnName));
    return fit != it->second->globals.end() && fit->second.type == XtValueType::Closure;
}

bool XtScriptVm::GetModuleGlobal(std::string_view moduleName, std::string_view name,
                                 XtValue& outValue) const {
    auto it = modules_.find(std::string(moduleName));
    if (it == modules_.end() || !it->second) return false;
    auto git = it->second->globals.find(std::string(name));
    if (git == it->second->globals.end()) return false;
    outValue = git->second;
    return true;
}

bool XtScriptVm::SetModuleGlobal(std::string_view moduleName, std::string_view name,
                                 XtValue value) {
    auto it = modules_.find(std::string(moduleName));
    if (it == modules_.end() || !it->second) return false;
    it->second->globals[std::string(name)] = std::move(value);
    return true;
}

bool XtScriptVm::UnloadModule(std::string_view moduleName) {
    const std::string key(moduleName);
    watchedModuleVfsPaths_.erase(key);
    fileWatcher_.Unwatch(key);
    const bool removed = modules_.erase(key) > 0u;
    stats_.loadedModules = static_cast<uint32_t>(modules_.size());
    return removed;
}

void XtScriptVm::ClearModules() {
    modules_.clear();
    watchedModuleVfsPaths_.clear();
    pendingHotReloadModules_.clear();
    fileWatcher_.Clear();
    stats_.loadedModules = 0u;
}

// ============================================================================
// 7. Standard Host Libraries (math, ecs via ReflectionRegistry, audio, vfx, quest, ui)
// ============================================================================

void XtScriptVm::RegisterStandardBindings() {
    // ---- Global helpers ----
    SetBuiltinGlobal(
        "print",
        XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& args, XtValue& out,
                           std::string&) {
            std::string line;
            for (size_t i = 0u; i < args.size(); ++i) {
                if (i > 0u) line.push_back(' ');
                line += args[i].ToString();
            }
            vm.AppendPrintLog(std::move(line));
            out = XtValue::Nil();
            return true;
        }));
    SetBuiltinGlobal(
        "len",
        XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& args, XtValue& out,
                           std::string& err) {
            if (args.empty()) {
                err = "len() expects 1 argument";
                return false;
            }
            const auto& a = args[0];
            if (a.type == XtValueType::String) out = XtValue::Number(static_cast<double>(a.strVal.size()));
            else if (a.type == XtValueType::Array && a.arrayVal)
                out = XtValue::Number(static_cast<double>(a.arrayVal->size()));
            else if (a.type == XtValueType::Map && a.mapVal)
                out = XtValue::Number(static_cast<double>(a.mapVal->size()));
            else out = XtValue::Number(0.0);
            return true;
        }));
    SetBuiltinGlobal(
        "push",
        XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& args, XtValue& out,
                           std::string& err) {
            if (args.size() < 2u || args[0].type != XtValueType::Array || !args[0].arrayVal) {
                err = "push(array, val) requires an array";
                return false;
            }
            if (args[0].arrayVal->size() >= kMaxContainerSize) {
                err = "Sandbox array limit exceeded";
                return false;
            }
            args[0].arrayVal->push_back(args[1]);
            out = XtValue::Number(static_cast<double>(args[0].arrayVal->size()));
            return true;
        }));
    SetBuiltinGlobal(
        "pop",
        XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& args, XtValue& out,
                           std::string& err) {
            if (args.empty() || args[0].type != XtValueType::Array || !args[0].arrayVal) {
                err = "pop(array) requires an array";
                return false;
            }
            if (args[0].arrayVal->empty()) {
                out = XtValue::Nil();
                return true;
            }
            out = std::move(args[0].arrayVal->back());
            args[0].arrayVal->pop_back();
            return true;
        }));
    SetBuiltinGlobal(
        "str",
        XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& args, XtValue& out,
                           std::string&) {
            out = XtValue::String(args.empty() ? "" : args[0].ToString());
            return true;
        }));
    SetBuiltinGlobal(
        "num",
        XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& args, XtValue& out,
                           std::string&) {
            if (args.empty()) {
                out = XtValue::Number(0.0);
            } else if (args[0].type == XtValueType::Number) {
                out = args[0];
            } else if (args[0].type == XtValueType::Bool) {
                out = XtValue::Number(args[0].boolVal ? 1.0 : 0.0);
            } else if (args[0].type == XtValueType::String) {
                out = XtValue::Number(std::strtod(args[0].strVal.c_str(), nullptr));
            } else {
                out = XtValue::Number(0.0);
            }
            return true;
        }));

    // ---- math namespace ----
    XtMap mathNs;
    mathNs["pi"] = XtValue::Number(3.14159265358979323846);
    auto num1 = [](double (*fn)(double)) {
        return XtValue::Native([fn](XtScriptVm&, const std::vector<XtValue>& a, XtValue& out,
                                    std::string&) {
            const double x = (!a.empty() && a[0].type == XtValueType::Number) ? a[0].numVal : 0.0;
            out = XtValue::Number(fn(x));
            return true;
        });
    };
    mathNs["sin"] = num1(std::sin);
    mathNs["cos"] = num1(std::cos);
    mathNs["abs"] = num1(std::fabs);
    mathNs["sqrt"] = XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& a, XtValue& out,
                                        std::string&) {
        const double x = (!a.empty() && a[0].type == XtValueType::Number) ? a[0].numVal : 0.0;
        out = XtValue::Number(x > 0.0 ? std::sqrt(x) : 0.0);
        return true;
    });
    mathNs["floor"] = num1(std::floor);
    mathNs["ceil"] = num1(std::ceil);
    mathNs["min"] = XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& a, XtValue& out,
                                       std::string&) {
        const double x = (a.size() > 0u && a[0].type == XtValueType::Number) ? a[0].numVal : 0.0;
        const double y = (a.size() > 1u && a[1].type == XtValueType::Number) ? a[1].numVal : 0.0;
        out = XtValue::Number(std::min(x, y));
        return true;
    });
    mathNs["max"] = XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& a, XtValue& out,
                                       std::string&) {
        const double x = (a.size() > 0u && a[0].type == XtValueType::Number) ? a[0].numVal : 0.0;
        const double y = (a.size() > 1u && a[1].type == XtValueType::Number) ? a[1].numVal : 0.0;
        out = XtValue::Number(std::max(x, y));
        return true;
    });
    mathNs["clamp"] = XtValue::Native([](XtScriptVm&, const std::vector<XtValue>& a, XtValue& out,
                                         std::string&) {
        const double x = (a.size() > 0u && a[0].type == XtValueType::Number) ? a[0].numVal : 0.0;
        const double lo = (a.size() > 1u && a[1].type == XtValueType::Number) ? a[1].numVal : 0.0;
        const double hi = (a.size() > 2u && a[2].type == XtValueType::Number) ? a[2].numVal : 1.0;
        out = XtValue::Number(std::clamp(x, lo, hi));
        return true;
    });
    SetBuiltinGlobal("math", XtValue::Map(std::move(mathNs)));

    // ---- ecs namespace (100% ReflectionRegistry zero-glue automatic binding!) ----
    XtMap ecsNs;
    ecsNs["find"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a, XtValue& out,
                                       std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.empty() || a[0].type != XtValueType::String) {
            out = XtValue::Number(0.0);
            return true;
        }
        const std::string& target = a[0].strVal;
        ecs::EntityId found = ecs::kInvalidEntity;
        world->ForEach<ecs::TagComponent>([&](ecs::EntityId e, const ecs::TagComponent& tag) {
            if (!found.IsValid() && tag.name == target) found = e;
        });
        out = PackEntityToValue(found);
        return true;
    });
    ecsNs["isAlive"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                          XtValue& out, std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.empty()) {
            out = XtValue::Bool(false);
            return true;
        }
        out = XtValue::Bool(world->IsAlive(UnpackEntityFromValue(a[0])));
        return true;
    });
    ecsNs["has"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a, XtValue& out,
                                      std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.size() < 2u || a[1].type != XtValueType::String) {
            out = XtValue::Bool(false);
            return true;
        }
        const ecs::EntityId e = UnpackEntityFromValue(a[0]);
        auto& reg = reflect::ReflectionRegistry::Instance();
        reg.RegisterBuiltinComponents();
        const auto* ci = reg.FindComponent(a[1].strVal);
        out = XtValue::Bool(ci && ci->hasOnEntity && world->IsAlive(e) && ci->hasOnEntity(*world, e));
        return true;
    });
    ecsNs["get"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a, XtValue& out,
                                      std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.size() < 3u || a[1].type != XtValueType::String ||
            a[2].type != XtValueType::String) {
            out = XtValue::Nil();
            return true;
        }
        const ecs::EntityId e = UnpackEntityFromValue(a[0]);
        if (!world->IsAlive(e)) {
            out = XtValue::Nil();
            return true;
        }
        auto& reg = reflect::ReflectionRegistry::Instance();
        reg.RegisterBuiltinComponents();
        const auto* ci = reg.FindComponent(a[1].strVal);
        if (!ci || !ci->tryGetConstOnEntity) {
            out = XtValue::Nil();
            return true;
        }
        const void* ptr = ci->tryGetConstOnEntity(*world, e);
        const auto* fi = reflect::ReflectionRegistry::FindField(*ci, a[2].strVal);
        if (!ptr || !fi) {
            out = XtValue::Nil();
            return true;
        }
        const auto* base = static_cast<const uint8_t*>(ptr) + fi->offset;
        switch (fi->type) {
            case reflect::FieldType::Bool: {
                bool v = false;
                reflect::ReflectionRegistry::GetFieldBool(ptr, *fi, v);
                out = XtValue::Bool(v);
                break;
            }
            case reflect::FieldType::Int32:
            case reflect::FieldType::UInt32:
            case reflect::FieldType::UInt8:
            case reflect::FieldType::EnumU8:
            case reflect::FieldType::EnumU32: {
                int32_t v = 0;
                reflect::ReflectionRegistry::GetFieldInt(ptr, *fi, v);
                out = XtValue::Number(static_cast<double>(v));
                break;
            }
            case reflect::FieldType::Float: {
                float v = 0.0f;
                reflect::ReflectionRegistry::GetFieldFloat(ptr, *fi, v);
                out = XtValue::Number(static_cast<double>(v));
                break;
            }
            case reflect::FieldType::Vec3:
            case reflect::FieldType::Color3: {
                Vec3 v{};
                reflect::ReflectionRegistry::GetFieldVec3(ptr, *fi, v);
                out = XtValue::Array({XtValue::Number(v.x), XtValue::Number(v.y),
                                      XtValue::Number(v.z)});
                break;
            }
            case reflect::FieldType::Quat:
            case reflect::FieldType::Color4: {
                float q[4]{};
                std::memcpy(q, base, sizeof(q));
                out = XtValue::Array({XtValue::Number(q[0]), XtValue::Number(q[1]),
                                      XtValue::Number(q[2]), XtValue::Number(q[3])});
                break;
            }
            case reflect::FieldType::String: {
                std::string s;
                reflect::ReflectionRegistry::GetFieldString(ptr, *fi, s);
                out = XtValue::String(std::move(s));
                break;
            }
        }
        return true;
    });
    ecsNs["set"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a, XtValue& out,
                                      std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.size() < 4u || a[1].type != XtValueType::String ||
            a[2].type != XtValueType::String) {
            out = XtValue::Bool(false);
            return true;
        }
        const ecs::EntityId e = UnpackEntityFromValue(a[0]);
        if (!world->IsAlive(e)) {
            out = XtValue::Bool(false);
            return true;
        }
        auto& reg = reflect::ReflectionRegistry::Instance();
        reg.RegisterBuiltinComponents();
        const auto* ci = reg.FindComponent(a[1].strVal);
        if (!ci || !ci->tryGetOnEntity) {
            out = XtValue::Bool(false);
            return true;
        }
        void* ptr = ci->tryGetOnEntity(*world, e);
        const auto* fi = reflect::ReflectionRegistry::FindField(*ci, a[2].strVal);
        if (!ptr || !fi) {
            out = XtValue::Bool(false);
            return true;
        }
        bool ok = false;
        const XtValue& val = a[3];
        switch (fi->type) {
            case reflect::FieldType::Bool:
                ok = reflect::ReflectionRegistry::SetFieldBool(ptr, *fi, val.IsTruthy());
                break;
            case reflect::FieldType::Int32:
            case reflect::FieldType::UInt32:
            case reflect::FieldType::UInt8:
            case reflect::FieldType::EnumU8:
            case reflect::FieldType::EnumU32:
                if (val.type == XtValueType::Number) {
                    ok = reflect::ReflectionRegistry::SetFieldInt(
                        ptr, *fi, static_cast<int32_t>(std::llround(val.numVal)));
                }
                break;
            case reflect::FieldType::Float:
                if (val.type == XtValueType::Number) {
                    ok = reflect::ReflectionRegistry::SetFieldFloat(
                        ptr, *fi, static_cast<float>(val.numVal));
                }
                break;
            case reflect::FieldType::Vec3:
            case reflect::FieldType::Color3:
                if (val.type == XtValueType::Array && val.arrayVal && val.arrayVal->size() >= 3u) {
                    const Vec3 v{static_cast<float>((*val.arrayVal)[0].numVal),
                                 static_cast<float>((*val.arrayVal)[1].numVal),
                                 static_cast<float>((*val.arrayVal)[2].numVal)};
                    ok = reflect::ReflectionRegistry::SetFieldVec3(ptr, *fi, v);
                }
                break;
            case reflect::FieldType::Quat:
            case reflect::FieldType::Color4:
                if (val.type == XtValueType::Array && val.arrayVal && val.arrayVal->size() >= 4u) {
                    float q[4] = {static_cast<float>((*val.arrayVal)[0].numVal),
                                  static_cast<float>((*val.arrayVal)[1].numVal),
                                  static_cast<float>((*val.arrayVal)[2].numVal),
                                  static_cast<float>((*val.arrayVal)[3].numVal)};
                    std::memcpy(static_cast<uint8_t*>(ptr) + fi->offset, q, sizeof(q));
                    ok = true;
                }
                break;
            case reflect::FieldType::String:
                ok = reflect::ReflectionRegistry::SetFieldString(ptr, *fi, val.ToString());
                break;
        }
        if (ok && fi->TriggersPostEdit() && ci->onPostEdit) {
            ci->onPostEdit(ptr);
        }
        out = XtValue::Bool(ok);
        return true;
    });
    ecsNs["getPos"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                         XtValue& out, std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.empty()) {
            out = XtValue::Array({XtValue::Number(0), XtValue::Number(0), XtValue::Number(0)});
            return true;
        }
        const ecs::EntityId e = UnpackEntityFromValue(a[0]);
        if (const auto* tr = world->TryGet<ecs::TransformComponent>(e)) {
            const Vec3 wp = tr->dirty ? tr->position : tr->worldMatrix.ExtractTranslation();
            out = XtValue::Array({XtValue::Number(wp.x), XtValue::Number(wp.y),
                                  XtValue::Number(wp.z)});
            return true;
        }
        out = XtValue::Array({XtValue::Number(0), XtValue::Number(0), XtValue::Number(0)});
        return true;
    });
    ecsNs["setPos"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                         XtValue& out, std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.size() < 4u) {
            out = XtValue::Bool(false);
            return true;
        }
        const ecs::EntityId e = UnpackEntityFromValue(a[0]);
        if (auto* tr = world->TryGet<ecs::TransformComponent>(e)) {
            tr->SetPosition({static_cast<float>(a[1].numVal), static_cast<float>(a[2].numVal),
                             static_cast<float>(a[3].numVal)});
            out = XtValue::Bool(true);
            return true;
        }
        out = XtValue::Bool(false);
        return true;
    });
    ecsNs["distance"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                           XtValue& out, std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.size() < 2u) {
            out = XtValue::Number(1e9);
            return true;
        }
        const auto* t1 = world->TryGet<ecs::TransformComponent>(UnpackEntityFromValue(a[0]));
        const auto* t2 = world->TryGet<ecs::TransformComponent>(UnpackEntityFromValue(a[1]));
        if (!t1 || !t2) {
            out = XtValue::Number(1e9);
            return true;
        }
        const Vec3 p1 = t1->dirty ? t1->position : t1->worldMatrix.ExtractTranslation();
        const Vec3 p2 = t2->dirty ? t2->position : t2->worldMatrix.ExtractTranslation();
        const float dx = p1.x - p2.x, dy = p1.y - p2.y, dz = p1.z - p2.z;
        out = XtValue::Number(std::sqrt(dx * dx + dy * dy + dz * dz));
        return true;
    });
    ecsNs["spawnPrefab"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                              XtValue& out, std::string&) {
        const auto& ctx = vm.GetHostContext();
        if (!ctx.world || !ctx.vfs || a.empty() || a[0].type != XtValueType::String) {
            out = XtValue::Number(0.0);
            return true;
        }
        assets::PrefabAsset prefab{};
        if (!assets::LoadPrefabFromVfs(*ctx.vfs, a[0].strVal, prefab)) {
            out = XtValue::Number(0.0);
            return true;
        }
        const Vec3 pos{
            (a.size() > 1u && a[1].type == XtValueType::Number) ? static_cast<float>(a[1].numVal)
                                                                : 0.0f,
            (a.size() > 2u && a[2].type == XtValueType::Number) ? static_cast<float>(a[2].numVal)
                                                                : 0.0f,
            (a.size() > 3u && a[3].type == XtValueType::Number) ? static_cast<float>(a[3].numVal)
                                                                : 0.0f};
        const ecs::EntityId root = assets::InstantiatePrefab(*ctx.world, prefab, a[0].strVal, pos);
        out = PackEntityToValue(root);
        return true;
    });
    ecsNs["destroy"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                          XtValue& out, std::string&) {
        auto* world = vm.GetHostContext().world;
        if (!world || a.empty()) {
            out = XtValue::Bool(false);
            return true;
        }
        const ecs::EntityId e = UnpackEntityFromValue(a[0]);
        if (!world->IsAlive(e)) {
            out = XtValue::Bool(false);
            return true;
        }
        world->DestroyEntity(e);
        out = XtValue::Bool(true);
        return true;
    });
    SetBuiltinGlobal("ecs", XtValue::Map(std::move(ecsNs)));

    // ---- audio namespace ----
    XtMap audioNs;
    audioNs["play3d"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                           XtValue& out, std::string&) {
        auto* aud = vm.GetHostContext().audio;
        if (!aud || !aud->IsInitialized() || a.size() < 4u || a[0].type != XtValueType::String) {
            out = XtValue::Bool(false);
            return true;
        }
        const Vec3 pos{static_cast<float>(a[1].numVal), static_cast<float>(a[2].numVal),
                       static_cast<float>(a[3].numVal)};
        const float vol = (a.size() > 4u && a[4].type == XtValueType::Number)
                              ? static_cast<float>(a[4].numVal)
                              : 0.85f;
        const float pitch = (a.size() > 5u && a[5].type == XtValueType::Number)
                                ? static_cast<float>(a[5].numVal)
                                : 1.0f;
        out = XtValue::Bool(aud->PlayOneShot3D(a[0].strVal, pos, vol, pitch, audio::AudioBus::Sfx));
        return true;
    });
    SetBuiltinGlobal("audio", XtValue::Map(std::move(audioNs)));

    // ---- vfx namespace ----
    XtMap vfxNs;
    vfxNs["burst"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a, XtValue& out,
                                        std::string&) {
        auto* pfx = vm.GetHostContext().particles;
        if (!pfx || a.size() < 3u) {
            out = XtValue::Bool(false);
            return true;
        }
        const Vec3 pos{static_cast<float>(a[0].numVal), static_cast<float>(a[1].numVal),
                       static_cast<float>(a[2].numVal)};
        const uint32_t count =
            (a.size() > 3u && a[3].type == XtValueType::Number)
                ? static_cast<uint32_t>(std::clamp(a[3].numVal, 1.0, 512.0))
                : 64u;
        const float rgb[3] = {
            (a.size() > 4u && a[4].type == XtValueType::Number) ? static_cast<float>(a[4].numVal)
                                                                : 1.0f,
            (a.size() > 5u && a[5].type == XtValueType::Number) ? static_cast<float>(a[5].numVal)
                                                                : 0.86f,
            (a.size() > 6u && a[6].type == XtValueType::Number) ? static_cast<float>(a[6].numVal)
                                                                : 0.42f,
        };
        const float speed = (a.size() > 7u && a[7].type == XtValueType::Number)
                                ? static_cast<float>(a[7].numVal)
                                : 3.2f;
        pfx->SpawnBurst(pos, count, rgb, speed, 0.14f, true, 0.8f, 1.4f, false);
        out = XtValue::Bool(true);
        return true;
    });
    SetBuiltinGlobal("vfx", XtValue::Map(std::move(vfxNs)));

    // ---- quest namespace ----
    XtMap questNs;
    questNs["start"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                          XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        out = XtValue::Bool(q && !a.empty() && a[0].type == XtValueType::String &&
                            q->StartQuest(a[0].strVal));
        return true;
    });
    questNs["getState"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                             XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        if (!q || a.empty() || a[0].type != XtValueType::String) {
            out = XtValue::String("NotStarted");
            return true;
        }
        out = XtValue::String(gameplay::QuestStateName(q->GetState(a[0].strVal)));
        return true;
    });
    questNs["isActive"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                             XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        out = XtValue::Bool(q && !a.empty() && a[0].type == XtValueType::String &&
                            q->GetState(a[0].strVal) == gameplay::QuestState::Active);
        return true;
    });
    questNs["isCompleted"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                                XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        out = XtValue::Bool(q && !a.empty() && a[0].type == XtValueType::String &&
                            q->GetState(a[0].strVal) == gameplay::QuestState::Completed);
        return true;
    });
    questNs["getStage"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                             XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        out = XtValue::Number(
            (q && !a.empty() && a[0].type == XtValueType::String)
                ? static_cast<double>(q->GetStageIndex(a[0].strVal))
                : 0.0);
        return true;
    });
    questNs["setObjective"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                                 XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        if (!q || a.size() < 3u || a[0].type != XtValueType::String ||
            a[1].type != XtValueType::String || a[2].type != XtValueType::Number) {
            out = XtValue::Bool(false);
            return true;
        }
        out = XtValue::Bool(q->SetObjectiveProgress(a[0].strVal, a[1].strVal,
                                                    static_cast<int32_t>(a[2].numVal)));
        return true;
    });
    questNs["addObjective"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                                 XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        if (!q || a.size() < 3u || a[0].type != XtValueType::String ||
            a[1].type != XtValueType::String || a[2].type != XtValueType::Number) {
            out = XtValue::Bool(false);
            return true;
        }
        out = XtValue::Bool(q->AddObjectiveProgress(a[0].strVal, a[1].strVal,
                                                    static_cast<int32_t>(a[2].numVal)));
        return true;
    });
    questNs["getObjective"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                                 XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        if (!q || a.size() < 2u || a[0].type != XtValueType::String ||
            a[1].type != XtValueType::String) {
            out = XtValue::Number(0.0);
            return true;
        }
        out = XtValue::Number(static_cast<double>(q->GetObjectiveProgress(a[0].strVal, a[1].strVal)));
        return true;
    });
    questNs["advanceStage"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                                 XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        out = XtValue::Bool(q && !a.empty() && a[0].type == XtValueType::String &&
                            q->AdvanceStage(a[0].strVal));
        return true;
    });
    questNs["complete"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                             XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        out = XtValue::Bool(q && !a.empty() && a[0].type == XtValueType::String &&
                            q->CompleteQuest(a[0].strVal));
        return true;
    });
    questNs["setFlag"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                            XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        if (q && a.size() >= 2u && a[0].type == XtValueType::String) {
            q->SetFlag(a[0].strVal, a[1].ToString());
            out = XtValue::Bool(true);
        } else {
            out = XtValue::Bool(false);
        }
        return true;
    });
    questNs["getFlag"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                            XtValue& out, std::string&) {
        auto* q = vm.GetHostContext().quests;
        out = XtValue::String((q && !a.empty() && a[0].type == XtValueType::String)
                                  ? q->GetFlag(a[0].strVal)
                                  : std::string{});
        return true;
    });
    SetBuiltinGlobal("quest", XtValue::Map(std::move(questNs)));

    // ---- ui namespace ----
    XtMap uiNs;
    uiNs["showDialogue"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                              XtValue& out, std::string&) {
        const auto& ctx = vm.GetHostContext();
        if (!ctx.dialogue || a.empty() || a[0].type != XtValueType::String) {
            out = XtValue::Bool(false);
            return true;
        }
        const std::string nodeId =
            (a.size() > 1u && a[1].type == XtValueType::String) ? a[1].strVal : std::string{};
        out = XtValue::Bool(ctx.dialogue->StartDialogue(a[0].strVal, nodeId, ctx.quests));
        return true;
    });
    uiNs["showDynamicDialogue"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a,
                                                     XtValue& out, std::string&) {
        auto* dlg = vm.GetHostContext().dialogue;
        if (!dlg || a.size() < 4u) {
            out = XtValue::Bool(false);
            return true;
        }
        gameplay::DialogueNode node{};
        node.id = "dynamic";
        node.speakerZh = a[0].ToString();
        node.speakerEn = a[1].ToString();
        node.textZh = a[2].ToString();
        node.textEn = a[3].ToString();
        if (a.size() > 4u && a[4].type == XtValueType::Array && a[4].arrayVal) {
            for (const auto& item : *a[4].arrayVal) {
                gameplay::DialogueChoice ch{};
                if (item.type == XtValueType::Map && item.mapVal) {
                    const auto& mp = *item.mapVal;
                    if (auto it = mp.find("textZh"); it != mp.end()) ch.textZh = it->second.ToString();
                    if (auto it = mp.find("textEn"); it != mp.end()) ch.textEn = it->second.ToString();
                    if (auto it = mp.find("actionModule"); it != mp.end())
                        ch.actionScriptModule = it->second.ToString();
                    if (auto it = mp.find("actionFn"); it != mp.end())
                        ch.actionScriptFn = it->second.ToString();
                    if (auto it = mp.find("actionArg"); it != mp.end())
                        ch.actionArg = it->second.ToString();
                } else {
                    ch.textZh = item.ToString();
                    ch.textEn = ch.textZh;
                }
                node.choices.push_back(std::move(ch));
            }
        }
        dlg->StartDynamicDialogue(std::move(node));
        out = XtValue::Bool(true);
        return true;
    });
    uiNs["closeDialogue"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>&,
                                               XtValue& out, std::string&) {
        if (auto* dlg = vm.GetHostContext().dialogue) dlg->Close();
        out = XtValue::Bool(true);
        return true;
    });
    uiNs["toast"] = XtValue::Native([](XtScriptVm& vm, const std::vector<XtValue>& a, XtValue& out,
                                       std::string&) {
        auto* dui = vm.GetHostContext().debugUi;
        if (!dui || a.empty()) {
            out = XtValue::Bool(false);
            return true;
        }
        const float dur = (a.size() > 1u && a[1].type == XtValueType::Number)
                              ? static_cast<float>(a[1].numVal)
                              : 2.4f;
        dui->ShowToast(a[0].ToString(), dur, false);
        out = XtValue::Bool(true);
        return true;
    });
    SetBuiltinGlobal("ui", XtValue::Map(std::move(uiNs)));
}

}  // namespace engine::script
