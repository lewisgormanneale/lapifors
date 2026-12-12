// The bytecode interpreter: evaluates expression trees statement by statement.

#include <cmath>
#include <cstdio>
#include <stdexcept>

#include "platform/text.h"
#include "vm/runtime.h"

namespace lapifors::vm {

using unreal::Expr;

namespace {

constexpr int kMaxCallDepth = 250;
constexpr std::size_t kMaxStatements = 10'000'000;

struct ReturnSignal {};

thread_local int call_depth = 0;

void assign(Value& dst, const Value& src) {
    if (dst.type == src.type || dst.type == ValueType::None || src.type == ValueType::None) {
        const ValueType keep = dst.type;
        dst = src;
        if (dst.type == ValueType::None) dst.type = keep;
        return;
    }
    switch (dst.type) {
        case ValueType::Byte: dst.i = src.as_int() & 0xFF; break;
        case ValueType::Int: dst.i = src.as_int(); break;
        case ValueType::Bool: dst.i = src.as_bool() ? 1 : 0; break;
        case ValueType::Float: dst.f = src.as_float(); break;
        case ValueType::Name: case ValueType::Delegate: dst.i = src.i; dst.o = src.o; break;
        case ValueType::Object: dst.o = src.o; break;
        default: {
            const ValueType keep = dst.type;
            dst = src;
            dst.type = keep;
        }
    }
}

bool equal(const Value& a, const Value& b) {
    if (a.elems.size() != b.elems.size()) return false;
    for (std::size_t i = 0; i < a.elems.size(); ++i)
        if (!equal(a.elems[i], b.elems[i])) return false;
    switch (a.type) {
        case ValueType::Float: return a.f == b.as_float();
        case ValueType::String: return a.s == b.s;
        case ValueType::Object: return a.o == b.o;
        case ValueType::Struct: case ValueType::Array: return true;
        default: return a.i == b.i;
    }
}

std::string float_text(float f) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%f", static_cast<double>(f));
    return buf;
}

}  // namespace

class Interpreter {
public:
    explicit Interpreter(Runtime& rt) : rt_(rt) {}

    Runtime& rt_;
    Value dummy_;

    void warn(Frame& f, const std::string& msg) {
        if (rt_.log) rt_.log((f.node ? f.node->path : std::string("?")) + ": " + msg);
    }

    const unreal::Package& pkg(Frame& f) { return *f.node->package; }

    Property* prop(Frame& f, const Expr& e) {
        // An expression always belongs to one function's code, so the
        // variable it names never changes: found once, kept on the node.
        if (e.resolved) return static_cast<Property*>(const_cast<void*>(e.resolved));
        Property* p = rt_.property(pkg(f), e.object);
        if (!p) throw std::runtime_error("unknown variable in " + f.node->path);
        e.resolved = p;
        return p;
    }

    // ---- L-values ----

    Value* ref(Frame& f, const Expr& e, Object* ctx) {
        switch (e.token) {
            case 0x00: {  // LocalVariable
                Property* p = prop(f, e);
                return &f.locals.at(static_cast<std::size_t>(p->slot));
            }
            case 0x01: {  // InstanceVariable
                Property* p = prop(f, e);
                if (!ctx || static_cast<std::size_t>(p->slot) >= ctx->props.size()) {
                    // Class objects carry no property slots, but scripts still read
                    // Core.Object's Name and Outer on them (PickupClass.Name, say).
                    if (ctx && ctx->as_class) {
                        static const NameId kName = intern("Name"), kOuter = intern("Outer");
                        if (p->name == kName) return &(dummy_ = Value::name(ctx->name));
                        if (p->name == kOuter) return &(dummy_ = Value::object(ctx->outer));
                    }
                    return &(dummy_ = Value());
                }
                return &ctx->props[static_cast<std::size_t>(p->slot)];
            }
            case 0x02: {  // DefaultVariable
                Property* p = prop(f, e);
                Object* d = ctx ? (ctx->as_class ? ctx->as_class->defaults : (ctx->cls ? ctx->cls->defaults : nullptr)) : nullptr;
                if (!d || static_cast<std::size_t>(p->slot) >= d->props.size()) return &(dummy_ = Value());
                return &d->props[static_cast<std::size_t>(p->slot)];
            }
            case 0x2D:  // BoolVariable
                return ref(f, e.args[0], ctx);
            case 0x1A: {  // ArrayElement: index, variable (consecutive slots)
                const std::int32_t index = eval(f, e.args[0], f.self).as_int();
                const Expr* varp = &e.args[1];
                // Another object's static array (a.Links[i]): the element of
                // that object's array, found the same way.
                while (varp->token == 0x19 || varp->token == 0x12) {
                    ctx = context_object(f, *varp, ctx);
                    if (!ctx) return &(dummy_ = Value());
                    varp = &varp->args[1];
                }
                const Expr& var = *varp;
                Value* base = ref(f, var, ctx);
                // The array may sit behind a context (Other.Array[i]) or be a struct's member
                // (S.Array[i]): its size is the member's.
                const Expr* member = &var;
                while ((member->token == 0x19 || member->token == 0x12) && member->args.size() > 1) member = &member->args[1];
                int dim = 1;
                if (member->token <= 0x02 || member->token == 0x36) dim = prop(f, *member)->array_dim;
                if (index < 0 || index >= dim) {
                    warn(f, "array index " + std::to_string(index) + " out of bounds");
                    return base;
                }
                if (base == &dummy_) return base;  // the array's owner was None
                if (var.token == 0x01 && ctx && static_cast<std::size_t>(prop(f, var)->slot + index) >= ctx->props.size())
                    return &(dummy_ = Value());
                if (var.token == 0x00 && static_cast<std::size_t>(prop(f, var)->slot + index) >= f.locals.size())
                    return &(dummy_ = Value());
                // A struct's static array member: its elements are consecutive members.
                if (var.token == 0x36 && index > 0) {
                    Value* owner = ref(f, var.args[0], ctx);
                    if (static_cast<std::size_t>(prop(f, var)->slot + index) >= owner->elems.size()) return &(dummy_ = Value());
                }
                return base + index;
            }
            case 0x10: {  // DynArrayElement: index, array
                const std::int32_t index = eval(f, e.args[0], f.self).as_int();
                Value* arr = ref(f, e.args[1], ctx);
                if (index < 0 || index > (1 << 20)) {
                    warn(f, "dynamic array index " + std::to_string(index) + " out of bounds");
                    return &(dummy_ = Value());
                }
                if (static_cast<std::size_t>(index) >= arr->elems.size()) {
                    Value proto = element_default(f, e.args[1]);
                    arr->elems.resize(static_cast<std::size_t>(index) + 1, proto);
                }
                return &arr->elems[static_cast<std::size_t>(index)];
            }
            case 0x36: {  // StructMember: member property, struct
                Property* p = prop(f, e);
                Value* s = ref(f, e.args[0], ctx);
                if (static_cast<std::size_t>(p->slot) >= s->elems.size()) return &(dummy_ = Value());
                return &s->elems[static_cast<std::size_t>(p->slot)];
            }
            case 0x19: case 0x12: {  // Context, ClassContext
                Object* target = context_object(f, e, ctx);
                if (!target) return &(dummy_ = Value());
                return ref(f, e.args[1], target);
            }
            default:
                dummy_ = eval(f, e, ctx);
                return &dummy_;
        }
    }

    Value element_default(Frame& f, const Expr& array_expr) {
        if (array_expr.token <= 0x02) {
            Property* p = prop(f, array_expr);
            if (p->inner) return p->inner->default_value();
        }
        if (array_expr.token == 0x36) {
            Property* p = prop(f, array_expr);
            if (p->inner) return p->inner->default_value();
        }
        if ((array_expr.token == 0x19 || array_expr.token == 0x12) && array_expr.args.size() > 1)
            return element_default(f, array_expr.args[1]);
        return Value();
    }

    Object* context_object(Frame& f, const Expr& e, Object* ctx) {
        Value obj = eval(f, e.args[0], ctx);
        Object* target = obj.o;
        if (e.token == 0x12 && target && target->as_class) target = target->as_class->defaults;
        if (!target) warn(f, "accessed None (" + describe_expr(f, e.args[0]) + ")");
        return target;
    }

    std::string describe_expr(Frame& f, const Expr& e) {
        switch (e.token) {
            case 0x00: case 0x01: case 0x02: case 0x36:
                if (Property* p = rt_.property(pkg(f), e.object)) {
                    std::string s = name_text(p->name);
                    if (e.token == 0x36 && !e.args.empty()) s = describe_expr(f, e.args[0]) + "." + s;
                    return s;
                }
                return "?";
            case 0x19: case 0x12:
                return describe_expr(f, e.args[0]) + "." + describe_expr(f, e.args[1]);
            case 0x1B: case 0x38: return pkg(f).name(e.name) + "()";
            case 0x1C: return pkg(f).object_name(e.object) + "()";
            case 0x10: case 0x1A: return describe_expr(f, e.args[1]) + "[]";
            default: return "expression";
        }
    }

    // ---- Calls ----

    Value call_with_exprs(Frame& f, Object* self, Function* fn, const std::vector<Expr>& arg_exprs, Object* ctx) {
        if (!fn) return Value();
        Frame callee(rt_);
        callee.self = self;
        callee.node = fn;
        callee.caller = &f;
        callee.locals.resize(static_cast<std::size_t>(fn->num_slots));
        for (const Property* p : fn->properties)
            for (int i = 0; i < p->array_dim; ++i) callee.locals[static_cast<std::size_t>(p->slot + i)] = p->default_value();
        std::vector<Value*> out_refs(fn->params.size(), nullptr);
        const bool short_circuit = fn->is(kFuncNative) && fn->is(kFuncOperator) &&
                                   (fn->native_index == 130 || fn->native_index == 132);  // && and ||
        for (std::size_t i = 0; i < fn->params.size(); ++i) {
            const Property* p = fn->params[i];
            Value& slot = callee.locals[static_cast<std::size_t>(p->slot)];
            if (i >= arg_exprs.size() || arg_exprs[i].token == 0x0B) {  // omitted optional
                if (i < 64) callee.omitted |= std::uint64_t{1} << i;
                continue;
            }
            if (short_circuit && i == 1) {
                const bool first = callee.locals[static_cast<std::size_t>(fn->params[0]->slot)].as_bool();
                if ((fn->native_index == 130 && !first) || (fn->native_index == 132 && first)) return Value::boolean(first);
            }
            // Natives took dynamic arrays by reference whether or not they
            // were declared out (LoadStringArray fills the caller's array).
            const int tok = arg_exprs[i].token;
            const bool array_ref = fn->is(kFuncNative) && p->kind == PropKind::Array &&
                                   (tok <= 0x02 || tok == 0x10 || tok == 0x1A || tok == 0x36 || tok == 0x19 || tok == 0x12);
            if ((p->flags & kOutParm) || array_ref) {
                Value* r = ref(f, arg_exprs[i], ctx);
                out_refs[i] = r;
                assign(slot, *r);
            } else {
                assign(slot, eval(f, arg_exprs[i], ctx));
            }
        }
        Value result = invoke(callee, fn);
        for (std::size_t i = 0; i < fn->params.size(); ++i)
            if (out_refs[i]) assign(*out_refs[i], callee.locals[static_cast<std::size_t>(fn->params[i]->slot)]);
        return result;
    }

    Value invoke(Frame& callee, Function* fn) {
        if (++call_depth > kMaxCallDepth) {
            --call_depth;
            warn(callee, "script recursion too deep");
            return Value();
        }
        struct Depth { ~Depth() { --call_depth; } } depth_guard;
        if (!rt_.trace.empty() && rt_.log && rt_.trace.count(fn->name)) {
            // Numbered, so the log's cap on repeated lines keeps every call.
            static std::uint64_t traced = 0;
            rt_.log("trace: " + fn->path + " on " + rt_.describe(Value::object(callee.self)) + " #" + std::to_string(++traced));
        }
        Value result = fn->return_value ? fn->return_value->default_value() : Value();
        if (fn->is(kFuncNative)) {
            const NativeFn* nf = rt_.native(*fn);
            if (!nf) {
                rt_.note_missing_native(*fn);
                return result;
            }
            std::vector<Value*> args;
            for (const Property* p : fn->params) args.push_back(&callee.locals[static_cast<std::size_t>(p->slot)]);
            (*nf)(callee, callee.self, args, result);
            return result;
        }
        if (const NativeFn* ov = rt_.script_override(*fn)) {
            std::vector<Value*> args;
            for (const Property* p : fn->params) args.push_back(&callee.locals[static_cast<std::size_t>(p->slot)]);
            (*ov)(callee, callee.self, args, result);
            return result;
        }
        const Runtime::ScriptHooks* hooks = rt_.script_hooks(*fn);
        if (hooks && hooks->before) {
            std::vector<Value*> args;
            for (const Property* p : fn->params) args.push_back(&callee.locals[static_cast<std::size_t>(p->slot)]);
            if (hooks->before(callee, callee.self, args, result)) return result;
        }
        execute(callee);
        if (fn->return_value) {
            Value r = callee.locals[static_cast<std::size_t>(fn->return_value->slot)];
            if (callee.has_result) assign(r, callee.result);
            if (hooks && hooks->after) {
                std::vector<Value*> args;
                for (const Property* p : fn->params) args.push_back(&callee.locals[static_cast<std::size_t>(p->slot)]);
                hooks->after(callee, callee.self, args, r);
            }
            return r;
        }
        if (hooks && hooks->after) {
            std::vector<Value*> args;
            for (const Property* p : fn->params) args.push_back(&callee.locals[static_cast<std::size_t>(p->slot)]);
            hooks->after(callee, callee.self, args, result);
        }
        return result;
    }

    // ---- foreach ----

    static void assign_step(Frame::Iteration& it) {
        const auto& values = it.items[it.next++];
        for (std::size_t i = 0; i < it.outs.size() && i < values.size(); ++i)
            if (it.outs[i] && values[i].type != ValueType::None) assign(*it.outs[i], values[i]);
    }

    // An iteration that runs out leaves its actor (object) outputs None, as
    // Unreal's iterators clear the variable before looking for the next one:
    // `foreach AllActors(class'KWPawn', P, Tag)` finding nothing leaves P None.
    static void clear_outs(const std::vector<Value*>& outs) {
        for (Value* out : outs)
            if (out && out->type == ValueType::Object) *out = Value::object(nullptr);
    }

    void start_iteration(Frame& f, const Expr& s) {
        const Expr& call = s.args[0];
        Object* target = f.self;
        const Expr* c = &call;
        if (c->token == 0x19) {  // iterator called through a context: obj.AllActors(...)
            target = context_object(f, *c, f.self);
            c = &c->args[1];
        }
        Function* fn = nullptr;
        if (c->native >= 0)
            fn = rt_.native_function(c->native);
        else if (c->token == 0x1C)
            fn = dynamic_cast<Function*>(rt_.field(pkg(f), c->object));
        else if (c->token == 0x1B || c->token == 0x38)
            fn = rt_.find_function(target, intern(pkg(f).name(c->name)));
        const IteratorFn* iter = fn ? rt_.iterator(*fn) : nullptr;
        if (!fn || !iter || !target) {
            if (fn) rt_.note_missing_native(*fn);
            jump(f, s.i + 1);
            return;
        }
        // Evaluate the arguments: values for inputs, references for outputs.
        Frame::Iteration it;
        std::vector<Value> inputs(fn->params.size());
        std::vector<Value*> args(fn->params.size());
        it.outs.resize(fn->params.size());
        for (std::size_t i = 0; i < fn->params.size(); ++i) {
            inputs[i] = fn->params[i]->default_value();
            if (i < c->args.size() && c->args[i].token != 0x0B) {
                if (fn->params[i]->flags & kOutParm) {
                    it.outs[i] = ref(f, c->args[i], f.self);
                    inputs[i] = *it.outs[i];
                } else {
                    assign(inputs[i], eval(f, c->args[i], f.self));
                }
            }
            args[i] = &inputs[i];
        }
        it.items = (*iter)(f, target, args);
        it.body = f.pc;
        it.end = s.i;
        if (it.items.empty()) {
            clear_outs(it.outs);
            jump(f, s.i + 1);
            return;
        }
        assign_step(it);
        f.iterations.push_back(std::move(it));
    }

    // ---- Statements ----

    void execute(Frame& f) {
        std::size_t steps = 0;
        const auto& code = f.node->code;
        while (f.pc < code.size()) {
            if (++steps > kMaxStatements) {
                warn(f, "runaway loop");
                return;
            }
            const Expr& s = code[f.pc++];
            if (!statement(f, s)) {
                if (f.state_code) f.self->state_frame.reset();
                return;
            }
            if (f.state_code && (f.self->state_frame.get() != &f || f.self->sleep_until > rt_.time || f.self->latent_action)) return;
        }
    }

    void jump(Frame& f, std::int32_t offset) {
        auto it = f.node->statement_at.find(static_cast<std::uint32_t>(offset));
        if (it == f.node->statement_at.end()) throw std::runtime_error("bad jump target in " + f.node->path);
        f.pc = it->second;
    }

    // Returns false when the code should stop (return, stop).
    bool statement(Frame& f, const Expr& s) {
        switch (s.token) {
            case 0x04:  // Return
                if (!s.args.empty() && s.args[0].token != 0x0B) {
                    f.result = eval(f, s.args[0], f.self);
                    f.has_result = true;
                }
                return false;
            case 0x08:  // Stop
                return false;
            case 0x06:
                jump(f, s.i);
                return true;
            case 0x07:
                if (!eval(f, s.args[0], f.self).as_bool()) jump(f, s.i);
                return true;
            case 0x05:
                f.switch_value = eval(f, s.args[0], f.self);
                return true;
            case 0x0A:  // Case
                if (s.i != 0xFFFF && !equal(f.switch_value, eval(f, s.args[0], f.self))) jump(f, s.i);
                return true;
            case 0x0C:  // LabelTable: nothing to run
                return true;
            case 0x2F:  // Iterator: foreach
                start_iteration(f, s);
                return true;
            case 0x31: {  // IteratorNext
                if (f.iterations.empty()) return true;
                auto& it = f.iterations.back();
                if (it.next < it.items.size()) {
                    assign_step(it);
                    f.pc = it.body;
                } else {
                    const std::int32_t end = it.end;
                    clear_outs(it.outs);
                    f.iterations.pop_back();
                    jump(f, end + 1);
                }
                return true;
            }
            case 0x30:  // IteratorPop (break out of a foreach)
                if (!f.iterations.empty()) f.iterations.pop_back();
                return true;
            case 0x09:  // Assert
                if (!eval(f, s.args[0], f.self).as_bool()) warn(f, "assertion failed on line " + std::to_string(s.i));
                return true;
            default:
                eval(f, s, f.self);
                return true;
        }
    }

    // ---- Expressions ----

    Value eval(Frame& f, const Expr& e, Object* ctx) {
        if (e.native >= 0) return call_with_exprs(f, ctx ? ctx : f.self, rt_.native_function(e.native), e.args, f.self);
        switch (e.token) {
            case 0x00: case 0x01: case 0x02: case 0x2D: case 0x36: case 0x19: case 0x12:
                return *ref(f, e, ctx);
            case 0x1A: {
                return *ref(f, e, ctx);
            }
            case 0x10: {  // DynArrayElement (read: no growing)
                const std::int32_t index = eval(f, e.args[0], f.self).as_int();
                Value arr = eval(f, e.args[1], ctx);
                if (index < 0 || static_cast<std::size_t>(index) >= arr.elems.size()) {
                    warn(f, "dynamic array index " + std::to_string(index) + " out of bounds");
                    return element_default(f, e.args[1]);
                }
                return arr.elems[static_cast<std::size_t>(index)];
            }
            case 0x0F: case 0x14: case 0x45: {  // Let, LetBool, LetDelegate
                if (e.args[0].token == 0x37) {  // Array.Length = n
                    Value* arr = ref(f, e.args[0].args[0], ctx);
                    const std::int32_t n = eval(f, e.args[1], f.self).as_int();
                    if (n >= 0 && n <= (1 << 20)) arr->elems.resize(static_cast<std::size_t>(n), element_default(f, e.args[0].args[0]));
                    return Value();
                }
                Value v = eval(f, e.args[1], f.self);
                Value* dst = ref(f, e.args[0], ctx);
                assign(*dst, v);
                return Value();
            }
            case 0x0B: case 0x16: return Value();
            case 0x17: return Value::object(f.self);
            case 0x1D: return Value::integer(e.i);
            case 0x1E: return Value::flt(e.f[0]);
            case 0x1F: case 0x34: return Value::string(e.str);
            case 0x20: return Value::object(rt_.object_for(pkg(f), e.object));
            case 0x21: return Value::name(intern(pkg(f).name(e.name)));
            case 0x22: return rotator(e.r[0], e.r[1], e.r[2]);
            case 0x23: return vector(e.f[0], e.f[1], e.f[2]);
            case 0x24: return Value::byte(static_cast<std::uint8_t>(e.i));
            case 0x2C: return Value::integer(e.i);
            case 0x25: return Value::integer(0);
            case 0x26: return Value::integer(1);
            case 0x27: return Value::boolean(true);
            case 0x28: return Value::boolean(false);
            case 0x2A: return Value::object(nullptr);
            case 0x29: return Value();  // NativeParm: only in native stubs
            case 0x1B: {  // VirtualFunction
                Object* target = ctx ? ctx : f.self;
                Function* fn = rt_.find_function(target, intern(pkg(f).name(e.name)));
                if (!fn) {
                    warn(f, "no function " + pkg(f).name(e.name) + " on " + (target && target->cls ? name_text(target->cls->name) : "None"));
                    return Value();
                }
                return call_with_exprs(f, target, fn, e.args, f.self);
            }
            case 0x1C: {  // FinalFunction
                Function* fn = dynamic_cast<Function*>(rt_.field(pkg(f), e.object));
                return call_with_exprs(f, ctx ? ctx : f.self, fn, e.args, f.self);
            }
            case 0x38: {  // GlobalFunction: ignores states
                Object* target = ctx ? ctx : f.self;
                Function* fn = rt_.find_function(target, intern(pkg(f).name(e.name)), true);
                return call_with_exprs(f, target, fn, e.args, f.self);
            }
            case 0x43: {  // DelegateFunction
                Expr var;
                var.token = 0x01;
                var.object = e.object;
                Value* d = ref(f, var, ctx);
                // A delegate set in default properties names its function but no
                // object: it runs on the object that holds the delegate.
                Object* target = d->o ? d->o : (ctx ? ctx : f.self);
                NameId fname = d->i ? d->i : intern(pkg(f).name(e.name));
                Function* fn = rt_.find_function(target, fname);
                return call_with_exprs(f, target, fn, e.args, f.self);
            }
            case 0x44: {  // DelegateProperty
                Value v;
                v.type = ValueType::Delegate;
                v.o = f.self;
                v.i = intern(pkg(f).name(e.name));
                return v;
            }
            case 0x0E:  // EatString
                eval(f, e.args[0], ctx);
                return Value();
            case 0x18:  // Skip
                return eval(f, e.args[0], ctx);
            case 0x37:  // DynArrayLength
                return Value::integer(static_cast<std::int32_t>(eval(f, e.args[0], ctx).elems.size()));
            case 0x40: {  // DynArrayInsert
                Value* arr = ref(f, e.args[0], ctx);
                const std::int32_t at = eval(f, e.args[1], f.self).as_int();
                const std::int32_t n = eval(f, e.args[2], f.self).as_int();
                if (at < 0 || n < 0 || static_cast<std::size_t>(at) > arr->elems.size()) {
                    warn(f, "bad array insert");
                    return Value();
                }
                arr->elems.insert(arr->elems.begin() + at, static_cast<std::size_t>(n), element_default(f, e.args[0]));
                return Value();
            }
            case 0x41: {  // DynArrayRemove
                Value* arr = ref(f, e.args[0], ctx);
                const std::int32_t at = eval(f, e.args[1], f.self).as_int();
                const std::int32_t n = eval(f, e.args[2], f.self).as_int();
                if (at < 0 || n < 0 || static_cast<std::size_t>(at) + n > arr->elems.size()) {
                    warn(f, "bad array remove");
                    return Value();
                }
                arr->elems.erase(arr->elems.begin() + at, arr->elems.begin() + at + n);
                return Value();
            }
            case 0x13: {  // MetaCast: class to subclass
                Class* target = dynamic_cast<Class*>(rt_.field(pkg(f), e.object));
                if (!target)  // an engine-only class such as Font
                    if (Object* co = rt_.object_for(pkg(f), e.object)) target = co->as_class;
                Value v = eval(f, e.args[0], ctx);
                if (!v.o || !v.o->as_class || !target || !v.o->as_class->is_a(target)) v.o = nullptr;
                return v;
            }
            case 0x2E: {  // DynamicCast
                Class* target = dynamic_cast<Class*>(rt_.field(pkg(f), e.object));
                if (!target)
                    if (Object* co = rt_.object_for(pkg(f), e.object)) target = co->as_class;
                Value v = eval(f, e.args[0], ctx);
                if (!v.o || !target || !v.o->is_a(target)) v.o = nullptr;
                v.type = ValueType::Object;
                return v;
            }
            case 0x32: case 0x33: {
                const bool eq = equal(eval(f, e.args[0], ctx), eval(f, e.args[1], ctx));
                return Value::boolean(e.token == 0x32 ? eq : !eq);
            }
            case 0x39:
                return cast(static_cast<std::uint8_t>(e.i), eval(f, e.args[0], ctx));
            case 0x11: {  // New: outer, name, flags, class
                Value outer = eval(f, e.args[0], ctx);
                Value name = eval(f, e.args[1], ctx);
                eval(f, e.args[2], ctx);
                Value cls = eval(f, e.args[3], ctx);
                if (!cls.o || !cls.o->as_class) {
                    warn(f, "new with no class");
                    return Value::object(nullptr);
                }
                return Value::object(rt_.new_object(cls.o->as_class, outer.o, name.type == ValueType::Name ? name.i : 0));
            }
            case 0x30: case 0x31:
                return Value();
            case 0x0D: {  // GotoLabel: restart state code at a label
                Value label = eval(f, e.args[0], ctx);
                if (f.self && f.self->state) rt_.goto_state(f.self, f.self->state->name, label.i);
                return Value();
            }
            default:
                throw std::runtime_error("cannot evaluate token " + std::to_string(e.token) + " in " + f.node->path);
        }
    }

    static Value vector(float x, float y, float z) {
        Value v;
        v.type = ValueType::Struct;
        v.elems = {Value::flt(x), Value::flt(y), Value::flt(z)};
        return v;
    }
    static Value rotator(std::int32_t p, std::int32_t y, std::int32_t r) {
        Value v;
        v.type = ValueType::Struct;
        v.elems = {Value::integer(p), Value::integer(y), Value::integer(r)};
        return v;
    }

    // A struct member as a float; 0 when the value is not a struct (None, say).
    static float elem(const Value& v, std::size_t i) { return i < v.elems.size() ? v.elems[i].as_float() : 0.0f; }

    Value cast(std::uint8_t type, const Value& v) {
        switch (type) {
            case 0x39: {  // RotatorToVector
                const float pi = 3.14159265358979f;
                const float pitch = v.elems.size() > 0 ? v.elems[0].as_float() * pi / 32768 : 0;
                const float yaw = v.elems.size() > 1 ? v.elems[1].as_float() * pi / 32768 : 0;
                return vector(std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch));
            }
            case 0x3A: case 0x41: case 0x44: case 0x4A: return Value::integer(type == 0x4A ? std::atoi(v.s.c_str()) : v.as_int());
            case 0x3B: case 0x3E: case 0x45: case 0x47: case 0x48: return Value::boolean(v.as_bool() && !(type == 0x48 && v.i == 0));
            case 0x3C: case 0x3F: case 0x42: return Value::flt(v.as_float());
            case 0x3D: case 0x40: case 0x43: return Value::byte(static_cast<std::uint8_t>(v.as_int()));
            case 0x49: return Value::byte(static_cast<std::uint8_t>(std::atoi(v.s.c_str())));
            case 0x4B: return Value::boolean(iequals(v.s, "true") || std::atoi(v.s.c_str()) != 0);
            case 0x4C: return Value::flt(static_cast<float>(std::atof(v.s.c_str())));
            case 0x4D: {
                float x = 0, y = 0, z = 0;
                std::sscanf(v.s.c_str(), "%f,%f,%f", &x, &y, &z);
                return vector(x, y, z);
            }
            case 0x4E: {
                int p = 0, y = 0, r = 0;
                std::sscanf(v.s.c_str(), "%d,%d,%d", &p, &y, &r);
                return rotator(p, y, r);
            }
            case 0x4F: case 0x51: {
                bool any = false;
                for (const auto& c : v.elems) any = any || c.as_float() != 0;
                return Value::boolean(any);
            }
            case 0x50: {  // VectorToRotator
                const float x = elem(v, 0), y = elem(v, 1), z = elem(v, 2);
                const float k = 32768.0f / 3.14159265358979f;
                return rotator(static_cast<std::int32_t>(std::atan2(z, std::sqrt(x * x + y * y)) * k),
                               static_cast<std::int32_t>(std::atan2(y, x) * k), 0);
            }
            case 0x52: case 0x53: return Value::string(std::to_string(v.as_int()));
            case 0x54: return Value::string(v.as_bool() ? "True" : "False");
            case 0x55: return Value::string(float_text(v.as_float()));
            case 0x56: return Value::string(v.o ? rt_.path_name(v.o) : "None");
            case 0x57: return Value::string(v.type == ValueType::Name ? name_text(v.i) : "None");
            case 0x58: return Value::string(float_text(elem(v, 0)) + "," + float_text(elem(v, 1)) + "," +
                                            float_text(elem(v, 2)));
            case 0x59: return Value::string(std::to_string(static_cast<std::int32_t>(elem(v, 0))) + "," + std::to_string(static_cast<std::int32_t>(elem(v, 1))) + "," +
                                            std::to_string(static_cast<std::int32_t>(elem(v, 2))));
            case 0x5A: return Value::name(intern(v.s));
            default:
                return v;
        }
    }
};

Value& Runtime::property_ref(Object* obj, const Property& p, int index) {
    static thread_local Value dummy;
    if (!obj || static_cast<std::size_t>(p.slot + index) >= obj->props.size()) return dummy = Value();
    return obj->props[static_cast<std::size_t>(p.slot + index)];
}

std::string Runtime::path_name(const Object* o) const {
    if (!o) return "None";
    if (o->as_class) return o->as_class->path;
    std::vector<std::string> parts;
    for (const Object* x = o; x; x = x->outer) {
        // Actors live in the level: their path starts with the map's name.
        if (x != o && x->cls && iequals(name_text(x->cls->name), "LevelInfo")) {
            if (!level_package.empty()) parts.push_back(level_package);
            break;
        }
        parts.push_back(name_text(x->name));
    }
    std::string out;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) out += (out.empty() ? "" : ".") + *it;
    return out;
}

Function* Runtime::find_function(Object* self, NameId name, bool global_only) const {
    if (!self) return nullptr;
    if (!global_only && self->state) {
        for (Struct* s = self->state; s; s = s->super) {
            if (auto* st = dynamic_cast<State*>(s)) {
                if (auto it = st->functions.find(name); it != st->functions.end()) return it->second;
            }
        }
    }
    Class* c = self->as_class ? self->as_class : self->cls;
    if (!c) return nullptr;
    return c->find_function(name);
}

void Runtime::goto_state(Object* self, NameId state, NameId label) {
    (void)label;
    if (!self || !self->cls) return;
    State* next = nullptr;
    if (state == find_name("Auto")) {
        // The class's auto state, if it has one.
        next = self->cls->auto_state();
        if (!next) return;
    } else if (state) {
        next = self->cls->find_state(state);
        if (!next) {
            if (log) log("no state " + name_text(state) + " in " + self->cls->path);
            return;
        }
    }
    if (next == self->state && !label) return;
    if (next != self->state) {
        // EndState runs once (not again for a GotoState it makes); if it
        // goes to another state, that one stands.
        if (self->state && !self->in_end_state) {
            const std::uint32_t serial = ++self->state_serial;
            self->in_end_state = true;
            call(self, "EndState", {});
            self->in_end_state = false;
            if (self->state_serial != serial) return;
        }
        self->state = next;
        self->disabled_probes.clear();
        const std::uint32_t serial = ++self->state_serial;
        if (next) call(self, "BeginState", {});
        if (self->state_serial != serial) return;  // BeginState went elsewhere
    } else {
        self->disabled_probes.clear();
    }
    // State code starts at the label (Begin by default), from the nearest state that has code.
    self->state_frame.reset();
    self->sleep_until = 0;
    self->latent_action = 0;  // a state change ends any latent move or turn
    if (!next) return;
    const NameId want = label ? label : intern("Begin");
    for (Struct* s = next; s; s = s->super) {
        if (s->code.empty()) continue;
        for (const auto& stmt : s->code) {
            if (stmt.token != 0x0C) continue;
            for (const auto& [n, off] : stmt.labels) {
                if (intern(s->package->name(n)) != want) continue;
                auto it = s->statement_at.find(off);
                if (it == s->statement_at.end()) continue;
                auto frame = std::make_shared<Frame>(*this);
                frame->self = self;
                frame->node = s;
                frame->pc = it->second;
                frame->state_code = true;
                self->state_frame = frame;
                return;
            }
        }
        // Not here: a state's labels include those of the states it extends
        // (TriggerOpenTimed's own code is a bare stop; its Open label is in
        // OpenTimedMover).
    }
}

// UObject::ProcessState: state code runs until it sleeps, waits on a latent
// action or stops. A goto to a label, or a GotoState from the code, carries
// on at once in the same tick (Unreal steps the state frame in a loop and
// only pauses after more than 4 changes of state node in one tick).
void Runtime::run_state_code(Object* self) {
    int node_changes = 0, restarts = 0;
    while (self && self->state_frame && self->sleep_until <= time && !self->latent_action && ++restarts <= 1000) {
        std::shared_ptr<Frame> keep = self->state_frame;  // stays alive even if the state changes
        Interpreter in(*this);
        in.execute(*keep);
        const Frame* now = self->state_frame.get();
        if (!now || now == keep.get()) return;  // stopped, or paused where it was
        if (now->node != keep->node && ++node_changes > 4) return;
    }
    if (restarts > 1000 && log) log("state code of " + describe(Value::object(self)) + " jumps without waiting");
}

Value Runtime::call(Object* self, Function* fn, std::vector<Value> args) {
    if (!fn) return Value();
    Interpreter in(*this);
    Frame callee(*this);
    callee.self = self;
    callee.node = fn;
    callee.locals.resize(static_cast<std::size_t>(fn->num_slots));
    for (const Property* p : fn->properties)
        for (int i = 0; i < p->array_dim; ++i) callee.locals[static_cast<std::size_t>(p->slot + i)] = p->default_value();
    for (std::size_t i = 0; i < fn->params.size(); ++i) {
        if (i < args.size())
            assign(callee.locals[static_cast<std::size_t>(fn->params[i]->slot)], args[i]);
        else if (i < 64)
            callee.omitted |= std::uint64_t{1} << i;
    }
    return in.invoke(callee, fn);
}

Value Runtime::call_out(Object* self, std::string_view function, std::vector<Value>& args) {
    if (self && !self->as_class && prop(self, "bDeleteMe").as_bool()) return Value();  // as call() above
    Function* fn = find_function(self, intern(function));
    if (!fn) return Value();
    Interpreter in(*this);
    Frame callee(*this);
    callee.self = self;
    callee.node = fn;
    callee.locals.resize(static_cast<std::size_t>(fn->num_slots));
    for (const Property* p : fn->properties)
        for (int i = 0; i < p->array_dim; ++i) callee.locals[static_cast<std::size_t>(p->slot + i)] = p->default_value();
    for (std::size_t i = 0; i < fn->params.size(); ++i) {
        if (i < args.size())
            assign(callee.locals[static_cast<std::size_t>(fn->params[i]->slot)], args[i]);
        else if (i < 64)
            callee.omitted |= std::uint64_t{1} << i;
    }
    Value r = in.invoke(callee, fn);
    for (std::size_t i = 0; i < fn->params.size() && i < args.size(); ++i)
        if (fn->params[i]->flags & kOutParm) args[i] = callee.locals[static_cast<std::size_t>(fn->params[i]->slot)];
    return r;
}

Value Runtime::call(Object* self, std::string_view function, std::vector<Value> args) {
    // Events the engine sends: one the object has disabled is not sent, and
    // none reaches an actor already destroyed (UObject::ProcessEvent returns
    // when IsPendingKill(), which for an actor is bDeleteMe): a GotoState a
    // destroyed actor's own script makes runs no BeginState or EndState.
    const NameId name = intern(function);
    if (self && !self->probing(name)) return Value();
    if (self && !self->as_class && prop(self, "bDeleteMe").as_bool()) return Value();
    return call(self, find_function(self, name), std::move(args));
}

void Runtime::run(Frame& frame) {
    Interpreter in(*this);
    in.execute(frame);
}

std::string Runtime::describe(const Value& v) const {
    switch (v.type) {
        case ValueType::None: return "(none)";
        case ValueType::Byte: case ValueType::Int: return std::to_string(v.i);
        case ValueType::Bool: return v.i ? "True" : "False";
        case ValueType::Float: return float_text(v.f);
        case ValueType::Name: return name_text(v.i);
        case ValueType::String: return v.s;
        case ValueType::Object:
            if (!v.o) return "None";
            if (v.o->as_class) return "Class'" + v.o->as_class->path + "'";
            return (v.o->cls ? name_text(v.o->cls->name) : std::string("Object")) + "'" + name_text(v.o->name) + "'";
        case ValueType::Delegate:
            return "delegate " + (v.o ? describe(Value::object(v.o)) + "." : std::string()) + name_text(v.i);
        case ValueType::Struct: case ValueType::Array: {
            std::string s = v.type == ValueType::Struct ? "(" : "[";
            for (std::size_t i = 0; i < v.elems.size(); ++i) s += (i ? "," : "") + describe(v.elems[i]);
            return s + (v.type == ValueType::Struct ? ")" : "]");
        }
    }
    return "?";
}

}  // namespace lapifors::vm
