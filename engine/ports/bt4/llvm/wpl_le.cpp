// WiiU-PORT-LAB: "LE memory" LLVM pass for big-endian 32-bit PowerPC (Wii U). GPL-3.0.
//
// The BT4 decomp reads little-endian PS2 data (disc files, the original program image) as native structures. On a
// big-endian CPU every multi-byte scalar would read wrong. This pass keeps the memory of the code it is run on
// in little-endian byte order, as on the PS2:
//
//   * every load/store of an integer wider than 8 bits, float, double or pointer gets a byte swap
//     (PowerPC selects lhbrx/lwbrx/sthbrx/stwbrx for these);
//   * every defined global's initializer is rewritten in little-endian order; a pointer/symbol inside an initializer
//     (written by the linker in native order) is listed and byte-swapped once by a constructor at start-up;
//   * accesses that belong to the native ABI are left alone: the va_list structure and the argument areas reached
//     through it (va_arg), which the prologue and callers fill natively, and main's argv/envp arrays.
//
// Code outside the module (C library) keeps native order: values crossing by value are unaffected, but a C library
// function that writes integers into memory (sscanf %d, time(), stat()...) writes native order. Those have to be
// wrapped by the platform layer. Atomics: bitwise atomicrmw stays one instruction (bswap commutes with it), other
// operations become a cmpxchg loop on the LE word, cmpxchg swaps its operands. Vector/aggregate loads and stores
// are reported as errors naming the function.
//
// Use:  opt -load-pass-plugin=wpl_le.so -passes=wpl-le in.bc -o out.bc
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Plugins/PassPlugin.h" // LLVM 22 (older: llvm/Passes/PassPlugin.h)
#include "llvm/IR/ReplaceConstant.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/LowerAtomic.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"

#include <map>
#include <set>
#include <vector>

using namespace llvm;

namespace
{
    bool isVaListType(Type *t)
    {
        if (auto *at = dyn_cast<ArrayType>(t))
            t = at->getElementType();
        auto *st = dyn_cast<StructType>(t);
        return st && st->hasName() && st->getName().starts_with("struct.__va_list_tag");
    }

    // C library calls that move non-byte data through the caller's memory: renamed to wpl_le_<name>, native
    // wrappers that convert between the C library's native order and LE memory (ports/bt4/platform/wpl_libc_le.c).
    // The names are the ones in the IR (musl's time64 symbols on 32-bit targets). A wrapper that does not exist
    // yet leaves an undefined symbol: the build's stub for it stops the program with its name.
    const std::set<std::string> kWrapped = {
        "__clock_gettime64", "__gettimeofday_time64", "__time64", "__stat_time64", "__fstat_time64",
        "__lstat_time64", "__nanosleep_time64", "__pthread_cond_timedwait_time64", "__select_time64", "poll",
        "getaddrinfo", "freeaddrinfo", "getsockname", "getsockopt", "setsockopt", "recvfrom", "sendto", "connect",
        "bind", "accept", "inet_pton", "inet_ntop", "strtol", "strtoul", "strtoll", "strtoull", "strtod", "strtof",
        "sscanf", "fscanf", "frexp", "pthread_create", "pthread_join", "pthread_attr_getschedparam", "pthread_attr_setschedparam",
        "wcsrtombs", "__localtime64", "__gmtime64", "__localtime64_r", "__gmtime64_r", "__mktime64",
        // newlib (devkitPPC, Wii U): the same calls under their plain names
        "clock_gettime", "gettimeofday", "time", "stat", "fstat", "lstat", "nanosleep", "pthread_cond_timedwait",
        "localtime", "gmtime", "localtime_r", "gmtime_r", "mktime"};
    // C library functions whose returned pointer is into the library's own (native) memory
    // (newlib: __errno, and __getreent, whose struct holds errno and the stdin/stdout/stderr FILE pointers)
    const std::set<std::string> kNativeResult = {"__errno_location", "localeconv", "readdir", "__errno", "__getreent"};
    // the C library's own variables
    const std::set<std::string> kNativeGlobals = {"stdin", "stdout", "stderr", "environ", "__environ", "_impure_ptr"};

    // -wpl-window: the address window (Wii U: the PS2's addresses cannot be mapped as they are). Pointers in
    // registers are host addresses; in memory and as integers they are game addresses, host = W + game (mod 2^32),
    // null stays null. W is the native variable wpl_window (uint32_t), set before any constructor of this code runs.
    // So: a pointer loaded from memory gets +W, a pointer stored gets -W, ptrtoint gives -W, inttoptr adds W,
    // global initializers holding addresses are fixed up at start-up with -W. Between the program's own functions
    // (-wpl-protos) pointer arguments and results are game addresses too, so int and pointer have the same bits
    // there; calls to native code (C library, wrappers) keep host pointers. Memory the C library fills with
    // pointers goes through wpl_libc_le.c.
    cl::opt<bool> Window("wpl-window", cl::desc("wpl-le: game addresses in memory, host = wpl_window + game"), cl::init(false));

    // -wpl-abs=NAME=ADDR: a declared global that the link makes absolute (--defsym NAME=ADDR) is the game address
    // ADDR; with the window its uses become inttoptr(ADDR), i.e. W + ADDR.
    cl::list<std::string> Abs("wpl-abs", cl::desc("NAME=ADDR: absolute symbols (game addresses)"), cl::CommaSeparated);

    // -wpl-protos=FILE: the program's own functions (ports/bt4/llvm/protos.py write): "name R:P0P1... [native]",
    // name@source_filename for a function local to its file.
    // With -wpl-window, calls between them pass and return pointers as game addresses: a callee converts its pointer
    // parameters to host on entry and its pointer result to game before returning; a caller does the reverse. A
    // pointer and an i32 then carry the same bits across any call, whatever each side declares (the decomp declares
    // `extern void *F` for `s32 F`, and passes `(void *)i` to `s32` callback parameters). Not converted: calls to
    // functions outside the table (C library, native wrappers, intrinsics), functions marked native (native code
    // calls them back: qsort, pthread_create... and main), and arguments in a variadic call's `...` part (va_arg
    // reads them as native values).
    cl::opt<std::string> Protos("wpl-protos", cl::desc("FILE: the program's functions (game-address call ABI)"), cl::init(""));

    struct Proto { std::string sig; bool native = false; };
    const std::map<std::string, Proto> &protoTable()
    {
        static std::map<std::string, Proto> t;
        static bool loaded = false;
        if (!loaded)
        {
            loaded = true;
            auto buf = MemoryBuffer::getFile(Protos);
            if (!buf)
                report_fatal_error(Twine("wpl-le: cannot read -wpl-protos file ") + Protos);
            SmallVector<StringRef, 0> lines;
            (*buf)->getBuffer().split(lines, '\n', -1, false);
            for (StringRef l : lines)
            {
                SmallVector<StringRef, 3> w;
                l.trim().split(w, ' ', -1, false);
                if (w.size() >= 2 && w[1].contains(':'))
                    t[w[0].str()] = Proto{w[1].str(), w.size() >= 3 && w[2] == "native"};
            }
        }
        return t;
    }

    static char kindOf(Type *t) { return t->isPointerTy() ? 'p' : t->isIntegerTy(32) ? 'i' : 'o'; }

    struct LePass : PassInfoMixin<LePass>
    {
        unsigned errors = 0;

        // --- instructions --------------------------------------------------------------------------------------
        // Values whose memory is native: pointers into a va_list and pointers loaded from it (argument areas).
        static void nativePointers(Function &f, std::set<Value *> &native)
        {
            std::vector<Value *> work;
            // main(argc, argv, envp): the C runtime builds argv/envp in native order
            if (f.getName() == "main")
                for (unsigned k = 1; k < f.arg_size() && k < 3; ++k)
                    if (f.getArg(k)->getType()->isPointerTy())
                        work.push_back(f.getArg(k));
            for (auto &g : f.getParent()->globals())
                if (g.isDeclaration() && kNativeGlobals.count(g.getName().str()))
                    work.push_back(&g);
            for (auto &bb : f)
                for (auto &i : bb)
                {
                    if (auto *cb = dyn_cast<CallBase>(&i))
                        if (auto *callee = cb->getCalledFunction(); callee && kNativeResult.count(callee->getName().str()))
                            work.push_back(cb);
                    if (auto *a = dyn_cast<AllocaInst>(&i); a && isVaListType(a->getAllocatedType()))
                        work.push_back(a);
                    if (auto *g = dyn_cast<GetElementPtrInst>(&i); g && isVaListType(g->getSourceElementType()))
                        work.push_back(g);
                }
            while (!work.empty())
            {
                Value *v = work.back();
                work.pop_back();
                if (!native.insert(v).second)
                    continue;
                for (User *u : v->users())
                {
                    if (isa<GetElementPtrInst>(u) || isa<PHINode>(u) || isa<SelectInst>(u) || isa<BitCastInst>(u) ||
                        isa<AddrSpaceCastInst>(u) || isa<IntToPtrInst>(u) || isa<PtrToIntInst>(u) || isa<BinaryOperator>(u))
                        work.push_back(u);
                    else if (auto *ld = dyn_cast<LoadInst>(u); ld && ld->getPointerOperand() == v && ld->getType()->isPointerTy())
                        work.push_back(ld); // overflow_arg_area / reg_save_area
                    else if (auto *ld2 = dyn_cast<LoadInst>(u); ld2 && ld2->getPointerOperand() == v && ld2->getType()->isIntegerTy())
                        work.push_back(ld2); // gpr/fpr counters feed address arithmetic
                }
            }
        }

        // Reverse the bytes of an integer of any width that is a multiple of 8.
        static Value *swapInt(IRBuilder<> &b, Value *v)
        {
            auto *it = cast<IntegerType>(v->getType());
            unsigned n = it->getBitWidth();
            if (n % 16 == 0)
                return b.CreateUnaryIntrinsic(Intrinsic::bswap, v);
            unsigned m = PowerOf2Ceil(n);
            auto *wide = b.getIntNTy(m);
            Value *x = b.CreateUnaryIntrinsic(Intrinsic::bswap, b.CreateZExt(v, wide));
            return b.CreateTrunc(b.CreateLShr(x, m - n), it);
        }
        static Value *swapIntForStore(IRBuilder<> &b, Value *v)
        {
            auto *it = cast<IntegerType>(v->getType());
            unsigned n = it->getBitWidth();
            if (n % 16 == 0)
                return b.CreateUnaryIntrinsic(Intrinsic::bswap, v);
            unsigned m = PowerOf2Ceil(n);
            auto *wide = b.getIntNTy(m);
            Value *x = b.CreateShl(b.CreateZExt(v, wide), m - n);
            return b.CreateTrunc(b.CreateUnaryIntrinsic(Intrinsic::bswap, x), it);
        }

        // The integer type that carries `t` in memory, or nullptr when no swap is needed / possible.
        static IntegerType *carrier(Type *t, const DataLayout &dl, LLVMContext &c, bool &unsupported)
        {
            unsupported = false;
            if (auto *it = dyn_cast<IntegerType>(t))
                return it->getBitWidth() > 8 && it->getBitWidth() % 8 == 0 ? it : nullptr;
            if (t->isFloatingPointTy() || t->isPointerTy())
                return IntegerType::get(c, unsigned(dl.getTypeSizeInBits(t)));
            if (t->isVectorTy() || t->isAggregateType())
                unsupported = true;
            return nullptr;
        }

        // value of type t -> its memory word (LE), and back
        static Value *toMem(IRBuilder<> &b, Value *v, IntegerType *it)
        {
            if (v->getType()->isPointerTy())
                v = b.CreatePtrToInt(v, it);
            else if (v->getType()->isFloatingPointTy())
                v = b.CreateBitCast(v, it);
            return swapIntForStore(b, v);
        }
        static Value *fromMem(IRBuilder<> &b, Value *raw, Type *t)
        {
            Value *v = swapInt(b, raw);
            if (t->isPointerTy())
                return b.CreateIntToPtr(v, t);
            if (t->isFloatingPointTy())
                return b.CreateBitCast(v, t);
            return v;
        }

        bool rewriteRMW(AtomicRMWInst *rmw, const DataLayout &dl)
        {
            Type *t = rmw->getValOperand()->getType();
            if (Window && t->isPointerTy())
                return false; // (not needed yet: reported)
            unsigned bits = unsigned(dl.getTypeSizeInBits(t));
            if (bits <= 8)
                return true; // single byte: nothing to swap
            if (bits % 16 || bits > 64)
                return false;
            auto *it = IntegerType::get(rmw->getContext(), bits);
            IRBuilder<> b(rmw);
            auto op = rmw->getOperation();
            bool bitwise = op == AtomicRMWInst::Xchg || op == AtomicRMWInst::And || op == AtomicRMWInst::Or ||
                           op == AtomicRMWInst::Xor || op == AtomicRMWInst::Nand;
            if (bitwise && t->isIntegerTy())
            {
                // bswap(a OP b) == bswap(a) OP bswap(b) for bitwise operations: one atomic instruction stays one
                auto *nw = b.CreateAtomicRMW(op, rmw->getPointerOperand(), toMem(b, rmw->getValOperand(), it),
                                             rmw->getAlign(), rmw->getOrdering(), rmw->getSyncScopeID());
                nw->setVolatile(rmw->isVolatile());
                rmw->replaceAllUsesWith(fromMem(b, nw, t));
                rmw->eraseFromParent();
                return true;
            }
            // anything else: a compare-and-swap loop on the raw (LE) word
            BasicBlock *pre = rmw->getParent();
            BasicBlock *done = pre->splitBasicBlock(rmw->getIterator(), "wplle.rmw.done");
            BasicBlock *loop = BasicBlock::Create(rmw->getContext(), "wplle.rmw.loop", pre->getParent(), done);
            pre->getTerminator()->eraseFromParent();
            b.SetInsertPoint(pre);
            auto *first = b.CreateAlignedLoad(it, rmw->getPointerOperand(), rmw->getAlign(), rmw->isVolatile());
            first->setAtomic(AtomicOrdering::Monotonic, rmw->getSyncScopeID());
            b.CreateBr(loop);
            b.SetInsertPoint(loop);
            PHINode *raw = b.CreatePHI(it, 2);
            raw->addIncoming(first, pre);
            Value *old = fromMem(b, raw, t);
            Value *nv = buildAtomicRMWValue(op, b, old, rmw->getValOperand());
            auto *cx = b.CreateAtomicCmpXchg(rmw->getPointerOperand(), raw, toMem(b, nv, it), rmw->getAlign(),
                                             rmw->getOrdering() == AtomicOrdering::Unordered ? AtomicOrdering::Monotonic : rmw->getOrdering(),
                                             AtomicOrdering::Monotonic, rmw->getSyncScopeID());
            cx->setVolatile(rmw->isVolatile());
            Value *seen = b.CreateExtractValue(cx, 0);
            raw->addIncoming(seen, loop);
            b.CreateCondBr(b.CreateExtractValue(cx, 1), done, loop);
            rmw->replaceAllUsesWith(old);
            rmw->eraseFromParent();
            return true;
        }

        bool rewriteCmpXchg(AtomicCmpXchgInst *cx, const DataLayout &dl)
        {
            Type *t = cx->getCompareOperand()->getType();
            if (Window && t->isPointerTy())
                return false;
            unsigned bits = unsigned(dl.getTypeSizeInBits(t));
            if (bits <= 8)
                return true;
            if (bits % 16 || bits > 64)
                return false;
            auto *it = IntegerType::get(cx->getContext(), bits);
            IRBuilder<> b(cx);
            auto *nw = b.CreateAtomicCmpXchg(cx->getPointerOperand(), toMem(b, cx->getCompareOperand(), it),
                                             toMem(b, cx->getNewValOperand(), it), cx->getAlign(),
                                             cx->getSuccessOrdering(), cx->getFailureOrdering(), cx->getSyncScopeID());
            nw->setVolatile(cx->isVolatile());
            nw->setWeak(cx->isWeak());
            Value *old = fromMem(b, b.CreateExtractValue(nw, 0), t);
            Value *res = b.CreateInsertValue(PoisonValue::get(cx->getType()), old, 0);
            res = b.CreateInsertValue(res, b.CreateExtractValue(nw, 1), 1);
            cx->replaceAllUsesWith(res);
            cx->eraseFromParent();
            return true;
        }

        // the window base, loaded natively (a plain load, never byte-swapped: created after the rewrite list is made)
        static Value *windowBase(IRBuilder<> &b, Module &m)
        {
            auto *i32 = b.getInt32Ty();
            auto *g = m.getOrInsertGlobal("wpl_window", i32);
            auto *w = b.CreateLoad(i32, g, "wplw");
            return w;
        }
        static Value *toGame(IRBuilder<> &b, Value *hostInt, Module &m) // host address (i32) -> game (null stays 0)
        {
            Value *zero = ConstantInt::get(hostInt->getType(), 0);
            return b.CreateSelect(b.CreateICmpEQ(hostInt, zero), zero, b.CreateSub(hostInt, windowBase(b, m)));
        }
        static Value *toHost(IRBuilder<> &b, Value *gameInt, Module &m)
        {
            Value *zero = ConstantInt::get(gameInt->getType(), 0);
            return b.CreateSelect(b.CreateICmpEQ(gameInt, zero), zero, b.CreateAdd(gameInt, windowBase(b, m)));
        }

        // -wpl-window: integer <-> pointer conversions of the code itself (those on native values stay)
        unsigned windowCasts(Function &f, const std::set<Value *> &native)
        {
            Module &m = *f.getParent();
            // constant-expression casts used by instructions become instructions first
            std::vector<Constant *> ces;
            for (auto &bb : f)
                for (auto &i : bb)
                    for (Value *op : i.operands())
                        if (auto *ce = dyn_cast<ConstantExpr>(op))
                            if (ce->getOpcode() == Instruction::IntToPtr || ce->getOpcode() == Instruction::PtrToInt)
                                ces.push_back(ce);
            if (!ces.empty())
                convertUsersOfConstantsToInstructions(ces, &f, true, /*IncludeSelf=*/true);
            std::vector<CastInst *> casts;
            for (auto &bb : f)
                for (auto &i : bb)
                    if ((isa<IntToPtrInst>(i) || isa<PtrToIntInst>(i)) && !native.count(&i) && !native.count(i.getOperand(0)))
                        casts.push_back(cast<CastInst>(&i));
            for (CastInst *c : casts)
            {
                IRBuilder<> b(c->getNextNode());
                auto *i32 = b.getInt32Ty();
                if (isa<PtrToIntInst>(c))
                {
                    // p -> (u32)p - W, widened or narrowed to the cast's type
                    IRBuilder<> b0(c);
                    Value *h = b0.CreatePtrToInt(c->getOperand(0), i32);
                    Value *g = b0.CreateZExtOrTrunc(toGame(b0, h, m), c->getType());
                    c->replaceAllUsesWith(g);
                    c->eraseFromParent();
                }
                else
                {
                    IRBuilder<> b0(c);
                    if (auto *k = dyn_cast<ConstantInt>(c->getOperand(0)); k && (k->isZero() || k->isMinusOne()))
                        continue; // null and (void *)-1 (MAP_FAILED, SIG_ERR...): the same in both worlds
                    Value *g = b0.CreateZExtOrTrunc(c->getOperand(0), i32);
                    Value *p = b0.CreateIntToPtr(toHost(b0, g, m), c->getType());
                    c->replaceAllUsesWith(p);
                    c->eraseFromParent();
                }
            }
            return unsigned(casts.size());
        }

        // -wpl-window + -wpl-protos: the game-address call ABI (see Protos). Runs after windowCasts: the casts made
        // here are the conversion and must not get it again.
        static Value *ptrToGame(IRBuilder<> &b, Value *p, Module &m)
        {
            auto *i32 = b.getInt32Ty();
            return b.CreateIntToPtr(toGame(b, b.CreatePtrToInt(p, i32), m), p->getType());
        }
        static Value *ptrToHost(IRBuilder<> &b, Value *p, Module &m)
        {
            auto *i32 = b.getInt32Ty();
            return b.CreateIntToPtr(toHost(b, b.CreatePtrToInt(p, i32), m), p->getType());
        }
        unsigned windowAbi(Function &f)
        {
            Module &m = *f.getParent();
            const auto &tab = protoTable();
            auto key = [&](Function *fn) { // (protos.py: a function local to its file is name@source_filename)
                return fn->hasLocalLinkage() ? (fn->getName() + "@" + m.getSourceFileName()).str() : fn->getName().str();
            };
            auto own = [&](Function *fn) {
                auto it = tab.find(key(fn));
                return it != tab.end() && !it->second.native;
            };
            unsigned n = 0;
            std::vector<CallInst *> calls;
            std::vector<ReturnInst *> rets;
            for (auto &bb : f)
                for (auto &i : bb)
                {
                    if (auto *cb = dyn_cast<CallInst>(&i))
                    {
                        if (cb->isInlineAsm())
                            continue;
                        auto *callee = dyn_cast<Function>(cb->getCalledOperand()->stripPointerCasts());
                        if (callee ? own(callee) : true) // (an indirect call: a function pointer of the program)
                            calls.push_back(cb);
                    }
                    else if (auto *r = dyn_cast<ReturnInst>(&i); r && r->getReturnValue())
                        rets.push_back(r);
                }
            for (CallInst *cb : calls)
            {
                FunctionType *ft = cb->getFunctionType();
                IRBuilder<> b(cb);
                // the fixed parameters: the definition's (the table's), when the call names it. The decomp calls
                // non-variadic functions through variadic declarations (snd.c `func_002967C0(s32, s32, ...)`).
                unsigned fixed = ft->getNumParams();
                if (auto *callee = dyn_cast<Function>(cb->getCalledOperand()->stripPointerCasts()))
                {
                    const std::string &sig = tab.at(key(callee)).sig;
                    fixed = unsigned(sig.size() - sig.find(':') - 1);
                }
                for (unsigned k = 0; k < fixed && k < cb->arg_size(); ++k) // (not a variadic definition's `...` part)
                    if (cb->getArgOperand(k)->getType()->isPointerTy() && !cb->paramHasAttr(k, Attribute::StructRet) &&
                        !cb->paramHasAttr(k, Attribute::ByVal)) // (the caller's own memory: as on entry, below)
                    {
                        cb->setArgOperand(k, ptrToGame(b, cb->getArgOperand(k), m));
                        ++n;
                    }
                if (ft->getReturnType()->isPointerTy())
                {
                    std::set<User *> before(cb->user_begin(), cb->user_end()); // the uses to redirect
                    IRBuilder<> a(cb->getNextNode());
                    Value *x = ptrToHost(a, cb, m);
                    cb->replaceUsesWithIf(x, [&](Use &u) { return before.count(u.getUser()); });
                    ++n;
                }
            }
            if (!own(&f))
                return n;
            for (ReturnInst *r : rets)
                if (r->getReturnValue()->getType()->isPointerTy())
                {
                    IRBuilder<> b(r);
                    r->setOperand(0, ptrToGame(b, r->getReturnValue(), m));
                    ++n;
                }
            IRBuilder<> b(&*f.getEntryBlock().getFirstInsertionPt());
            for (Argument &arg : f.args())
                if (arg.getType()->isPointerTy() && !arg.hasStructRetAttr() && !arg.hasByValAttr())
                {
                    std::set<User *> before(arg.user_begin(), arg.user_end());
                    Value *x = ptrToHost(b, &arg, m);
                    arg.replaceUsesWithIf(x, [&](Use &u) { return before.count(u.getUser()); });
                    ++n;
                }
            return n;
        }

        unsigned rewriteFunction(Function &f, const DataLayout &dl)
        {
            std::set<Value *> native;
            nativePointers(f, native);
            if (Window)
                windowCasts(f, native);
            if (Window && !Protos.empty())
                windowAbi(f);
            std::vector<Instruction *> todo;
            for (auto &bb : f)
                for (auto &i : bb)
                    if (isa<LoadInst>(i) || isa<StoreInst>(i) || isa<AtomicRMWInst>(i) || isa<AtomicCmpXchgInst>(i))
                        todo.push_back(&i);
            unsigned n = 0;
            LLVMContext &c = f.getContext();
            for (Instruction *i : todo)
            {
                if (auto *ld = dyn_cast<LoadInst>(i))
                {
                    if (native.count(ld->getPointerOperand()))
                        continue;
                    if (auto *gv = dyn_cast<GlobalVariable>(ld->getPointerOperand()); gv && gv->getName() == "wpl_window")
                        continue; // (the window base: a native variable)
                    bool bad;
                    IntegerType *it = carrier(ld->getType(), dl, c, bad);
                    if (bad)
                    {
                        errs() << "wpl-le: error: unsupported load of " << *ld->getType() << " in " << f.getName() << "\n";
                        ++errors;
                    }
                    if (!it)
                        continue;
                    IRBuilder<> b(ld);
                    auto *raw = b.CreateLoad(it, ld->getPointerOperand(), ld->isVolatile());
                    raw->setAlignment(ld->getAlign());
                    raw->setOrdering(ld->getOrdering());
                    raw->setSyncScopeID(ld->getSyncScopeID());
                    Value *v = swapInt(b, raw);
                    Type *t = ld->getType();
                    if (t->isPointerTy())
                        v = b.CreateIntToPtr(Window ? toHost(b, v, *f.getParent()) : v, t);
                    else if (t->isFloatingPointTy())
                        v = b.CreateBitCast(v, t);
                    ld->replaceAllUsesWith(v);
                    ld->eraseFromParent();
                    ++n;
                }
                else if (auto *st = dyn_cast<StoreInst>(i))
                {
                    if (native.count(st->getPointerOperand()))
                        continue;
                    Value *val = st->getValueOperand();
                    bool bad;
                    IntegerType *it = carrier(val->getType(), dl, c, bad);
                    if (bad)
                    {
                        errs() << "wpl-le: error: unsupported store of " << *val->getType() << " in " << f.getName() << "\n";
                        ++errors;
                    }
                    if (!it)
                        continue;
                    IRBuilder<> b(st);
                    Value *v = val;
                    if (v->getType()->isPointerTy())
                    {
                        v = b.CreatePtrToInt(v, it);
                        if (Window)
                            v = toGame(b, v, *f.getParent());
                    }
                    else if (v->getType()->isFloatingPointTy())
                        v = b.CreateBitCast(v, it);
                    v = swapIntForStore(b, v);
                    auto *raw = b.CreateStore(v, st->getPointerOperand(), st->isVolatile());
                    raw->setAlignment(st->getAlign());
                    raw->setOrdering(st->getOrdering());
                    raw->setSyncScopeID(st->getSyncScopeID());
                    st->eraseFromParent();
                    ++n;
                }
                else if (auto *rmw = dyn_cast<AtomicRMWInst>(i))
                {
                    if (native.count(rmw->getPointerOperand()))
                        continue;
                    if (!rewriteRMW(rmw, dl))
                    {
                        errs() << "wpl-le: error: atomicrmw " << rmw->getOperationName(rmw->getOperation()) << " of "
                               << *rmw->getType() << " in " << f.getName() << "\n";
                        ++errors;
                    }
                    else
                        ++n;
                }
                else if (auto *cx = dyn_cast<AtomicCmpXchgInst>(i))
                {
                    if (native.count(cx->getPointerOperand()))
                        continue;
                    if (!rewriteCmpXchg(cx, dl))
                    {
                        errs() << "wpl-le: error: cmpxchg of " << *cx->getCompareOperand()->getType() << " in "
                               << f.getName() << "\n";
                        ++errors;
                    }
                    else
                        ++n;
                }
            }
            return n;
        }

        // --- global initializers -------------------------------------------------------------------------------
        // Returns the little-endian version of `c` (laid out at byte `base` of its global); symbol-valued words are
        // left as they are and their byte offsets appended to `fixups`.
        Constant *toLE(Constant *c, uint64_t base, const DataLayout &dl, std::vector<uint64_t> &fixups, StringRef gname)
        {
            Type *t = c->getType();
            if (isa<ConstantAggregateZero>(c) || isa<UndefValue>(c) || isa<ConstantPointerNull>(c))
                return c;
            if (auto *ci = dyn_cast<ConstantInt>(c))
            {
                unsigned w = ci->getBitWidth();
                if (w <= 8)
                    return c;
                APInt v = ci->getValue();
                APInt r(w, 0);
                for (unsigned k = 0; k < w / 8; ++k)
                    r.insertBits(v.extractBits(8, k * 8), (w / 8 - 1 - k) * 8);
                return ConstantInt::get(t, r);
            }
            if (auto *cf = dyn_cast<ConstantFP>(c))
            {
                APInt bits = cf->getValueAPF().bitcastToAPInt();
                return ConstantFP::get(t->getContext(), APFloat(t->getFltSemantics(), bits.byteSwap()));
            }
            if (auto *ce = dyn_cast<ConstantExpr>(c); ce && ce->getOpcode() == Instruction::IntToPtr && isa<ConstantInt>(ce->getOperand(0)))
            {
                // a number written as a pointer ((void *)0x3BE730): already a game address; only the byte order
                Constant *n = ce->getOperand(0);
                return ConstantExpr::getIntToPtr(toLE(n, base, dl, fixups, gname), t);
            }
            if (isa<GlobalValue>(c) || isa<ConstantExpr>(c) || isa<BlockAddress>(c) || isa<DSOLocalEquivalent>(c) ||
                isa<NoCFIValue>(c) || isa<ConstantPtrAuth>(c))
            {
                uint64_t size = dl.getTypeStoreSize(t);
                if (size == 4)
                    fixups.push_back(base);
                else if (size > 1)
                {
                    errs() << "wpl-le: error: " << size << "-byte symbolic constant in " << gname << "\n";
                    ++errors;
                }
                return c;
            }
            if (auto *seq = dyn_cast<ConstantDataSequential>(c))
            {
                Type *et = seq->getElementType();
                if (et->isIntegerTy(8))
                    return c;
                uint64_t es = dl.getTypeAllocSize(et);
                std::vector<Constant *> el;
                for (unsigned k = 0; k < seq->getNumElements(); ++k)
                    el.push_back(toLE(seq->getElementAsConstant(k), base + k * es, dl, fixups, gname));
                if (isa<ArrayType>(t))
                    return ConstantArray::get(cast<ArrayType>(t), el);
                return ConstantVector::get(el);
            }
            if (auto *st = dyn_cast<StructType>(t))
            {
                const StructLayout *sl = dl.getStructLayout(st);
                std::vector<Constant *> el;
                for (unsigned k = 0; k < st->getNumElements(); ++k)
                    el.push_back(toLE(c->getAggregateElement(k), base + sl->getElementOffset(k), dl, fixups, gname));
                return ConstantStruct::get(st, el);
            }
            if (auto *at = dyn_cast<ArrayType>(t))
            {
                uint64_t es = dl.getTypeAllocSize(at->getElementType());
                std::vector<Constant *> el;
                for (uint64_t k = 0; k < at->getNumElements(); ++k)
                    el.push_back(toLE(c->getAggregateElement(unsigned(k)), base + k * es, dl, fixups, gname));
                return ConstantArray::get(at, el);
            }
            if (auto *vt = dyn_cast<FixedVectorType>(t))
            {
                uint64_t es = dl.getTypeAllocSize(vt->getElementType());
                std::vector<Constant *> el;
                for (unsigned k = 0; k < vt->getNumElements(); ++k)
                    el.push_back(toLE(c->getAggregateElement(k), base + k * es, dl, fixups, gname));
                return ConstantVector::get(el);
            }
            errs() << "wpl-le: error: unhandled initializer constant in " << gname << ": " << *c << "\n";
            ++errors;
            return c;
        }

        PreservedAnalyses run(Module &m, ModuleAnalysisManager &)
        {
            const DataLayout &dl = m.getDataLayout();
            if (!dl.isBigEndian())
            {
                errs() << "wpl-le: module is little-endian; nothing to do\n";
                return PreservedAnalyses::all();
            }
            unsigned accesses = 0;
            if (Window)
                for (const std::string &a : Abs)
                {
                    auto eq = a.find('=');
                    if (eq == std::string::npos)
                        continue;
                    GlobalVariable *g = m.getGlobalVariable(a.substr(0, eq));
                    if (!g || !g->isDeclaration())
                        continue;
                    uint64_t addr = std::stoull(a.substr(eq + 1), nullptr, 0);
                    auto *ce = ConstantExpr::getIntToPtr(ConstantInt::get(Type::getInt32Ty(m.getContext()), addr), g->getType());
                    g->replaceAllUsesWith(ce);
                }
            for (Function &f : m)
                if (f.isDeclaration() && kWrapped.count(f.getName().str()))
                    f.setName("wpl_le_" + f.getName());
            for (Function &f : m)
                if (!f.isDeclaration())
                    accesses += rewriteFunction(f, dl);

            LLVMContext &c = m.getContext();
            std::vector<Constant *> fixupPtrs;
            unsigned globals = 0;
            for (GlobalVariable &g : m.globals())
            {
                if (!g.hasInitializer() || g.getName().starts_with("llvm."))
                    continue;
                std::vector<uint64_t> fixups;
                Constant *init = toLE(g.getInitializer(), 0, dl, fixups, g.getName());
                if (init != g.getInitializer())
                {
                    g.setInitializer(init);
                    ++globals;
                }
                if (!fixups.empty())
                {
                    g.setConstant(false); // patched at start-up
                    for (uint64_t off : fixups)
                        fixupPtrs.push_back(ConstantExpr::getGetElementPtr(Type::getInt8Ty(c), &g,
                                                                           ConstantInt::get(Type::getInt32Ty(c), off)));
                }
            }

            if (!fixupPtrs.empty())
            {
                // static ptr table[N] = {&g+off, ...}; ctor: for each, *(u32*)p = bswap(*(u32*)p)  (native accesses)
                auto *ptrTy = PointerType::get(c, 0);
                auto *at = ArrayType::get(ptrTy, fixupPtrs.size());
                auto *table = new GlobalVariable(m, at, true, GlobalValue::InternalLinkage,
                                                 ConstantArray::get(at, fixupPtrs), "wpl_le.fixups");
                auto *fty = FunctionType::get(Type::getVoidTy(c), false);
                auto *ctor = Function::Create(fty, GlobalValue::InternalLinkage, "wpl_le.fixup_ctor", m);
                auto *entry = BasicBlock::Create(c, "entry", ctor);
                auto *loop = BasicBlock::Create(c, "loop", ctor);
                auto *done = BasicBlock::Create(c, "done", ctor);
                IRBuilder<> b(entry);
                b.CreateBr(loop);
                b.SetInsertPoint(loop);
                auto *i32 = Type::getInt32Ty(c);
                PHINode *idx = b.CreatePHI(i32, 2);
                idx->addIncoming(ConstantInt::get(i32, 0), entry);
                Value *slot = b.CreateGEP(at, table, {ConstantInt::get(i32, 0), idx});
                Value *p = b.CreateLoad(ptrTy, slot);
                Value *w = b.CreateLoad(i32, p);
                if (Window) // a host address -> game address (never null: a symbol)
                    w = b.CreateSub(w, b.CreateLoad(i32, m.getOrInsertGlobal("wpl_window", i32)));
                b.CreateStore(b.CreateUnaryIntrinsic(Intrinsic::bswap, w), p);
                Value *next = b.CreateAdd(idx, ConstantInt::get(i32, 1));
                idx->addIncoming(next, loop);
                b.CreateCondBr(b.CreateICmpULT(next, ConstantInt::get(i32, unsigned(fixupPtrs.size()))), loop, done);
                b.SetInsertPoint(done);
                b.CreateRetVoid();
                // priority 101: after the window base is set (Wii U: a native constructor of priority 100 takes the
                // game's memory and sets wpl_window), before any constructor of the program (default 65535)
                appendToGlobalCtors(m, ctor, 101);
            }
            errs() << "wpl-le: " << m.getSourceFileName() << ": " << accesses << " accesses, " << globals
                   << " initializers, " << fixupPtrs.size() << " start-up fixups, " << errors << " errors\n";
            if (errors && !getenv("WPL_LE_ALLOW_ERRORS"))
                report_fatal_error("wpl-le: unsupported constructs (set WPL_LE_ALLOW_ERRORS=1 to continue)");
            return PreservedAnalyses::none();
        }
    };
}

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo()
{
    return {LLVM_PLUGIN_API_VERSION, "wpl-le", "0.1", [](PassBuilder &pb) {
                pb.registerPipelineParsingCallback([](StringRef name, ModulePassManager &mpm,
                                                      ArrayRef<PassBuilder::PipelineElement>) {
                    if (name != "wpl-le")
                        return false;
                    mpm.addPass(LePass());
                    return true;
                });
            }};
}
