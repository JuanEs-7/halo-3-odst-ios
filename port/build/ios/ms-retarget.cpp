// port/build/ios/ms-retarget.cpp: turns one MS-ABI game object (LLVM bitcode built for aarch64-pc-windows-msvc-elf)
// into bitcode for Apple's arm64 targets, which clang then lowers to a Mach-O object.
//
//   ms-retarget IN.bc OUT.bc --triple arm64-apple-ios16.0 --libc-map ms_libc_linux64.map [--weaken LIST]
//
// The C++ ABI (mangling, vftables, record layout, argument passing by reference) is fixed by the front end, so it
// survives the change of triple. What the back end would decide differently is made explicit here:
//   - calling convention: every C-convention function and call becomes win64cc, which is what port_abi.h's PORT_MS_ABI
//     means on the host side. Apple's default convention packs stack arguments and passes variadic ones on the stack;
//   - libc names are redirected to the port's __ms_* wrappers, as elf-names.sh does for ELF objects;
//   - COMDATs do not exist in Mach-O: their members become weak definitions, which the linker coalesces by name;
//   - PE section names have no Mach-O form and are dropped (nothing walks them by address);
//   - file-scope asm carries ELF symbol names: Mach-O's leading underscore is added (.globl and .set only);
//   - per-function CPU attributes are dropped, so that every object is built for the CPU chosen here;
//   - --weaken names definitions that lose to one in another object (the ELF link uses --allow-multiple-definition).
//
//   ms-retarget --host IN.bc OUT.bc
//
// Host units are Apple code already and need one thing. Apple's ABI has the caller extend bool, char and short arguments
// to 32 bits (and the callee its result) and compiles the other side to rely on it, on win64cc functions as well.
// The game's side extends nothing, as Windows' ABI has it, so that promise is dropped wherever the two may meet.
#include "llvm/Bitcode/BitcodeWriter.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/IRReader/IRReader.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Triple.h"

#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace llvm;

static int fail(const Twine &message)
{
    errs() << "ms-retarget: " << message << "\n";
    return 1;
}

// `_name` for a symbol written bare or quoted; a number (the N of "symbol + N") is left alone.
static std::string macho_symbol(const std::string &token)
{
    if (token[0] == '"')
        return "\"_" + token.substr(1);
    return isalpha((unsigned char)token[0]) || token[0] == '_' ? "_" + token : token;
}

// Rewrites .globl NAME and .set NAME, EXPRESSION. Returns false for any other directive.
static bool macho_module_asm(const std::string &text, std::string &out)
{
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string directive, token;
        if (!(fields >> directive))
            continue;
        if (directive != ".globl" && directive != ".set")
            return false;
        out += directive;
        while (fields >> token)
            out += " " + macho_symbol(token);
        out += "\n";
    }
    return true;
}

template <typename callable> static void drop_extension(callable &f)
{
    for (Attribute::AttrKind kind : {Attribute::ZExt, Attribute::SExt}) {
        f.removeRetAttr(kind);
        for (unsigned i = 0; i < f.arg_size(); i++)
            f.removeParamAttr(i, kind);
    }
}

static int write_module(const Module &module, const std::string &input, const std::string &output)
{
    if (verifyModule(module, &errs()))
        return fail("invalid module after retargeting " + input);
    std::error_code code;
    raw_fd_ostream stream(output, code, sys::fs::OF_None);
    if (code)
        return fail("cannot write " + output + ": " + code.message());
    WriteBitcodeToFile(module, stream);
    return 0;
}

int main(int argc, char **argv)
{
    bool host = false;
    std::string input, output, triple_name = "arm64-apple-ios16.0", weaken_path;
    std::vector<std::string> map_paths;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const bool value = i + 1 < argc;
        if (a == "--triple" && value) triple_name = argv[++i];
        else if (a == "--host") host = true;
        else if (a == "--libc-map" && value) map_paths.push_back(argv[++i]);
        else if (a == "--weaken" && value) weaken_path = argv[++i];
        else if (input.empty()) input = a;
        else if (output.empty()) output = a;
        else return fail("unexpected argument " + a);
    }
    if (output.empty())
        return fail("usage: ms-retarget IN.bc OUT.bc [--triple T] [--libc-map FILE]... [--weaken FILE]\n"
                    "       ms-retarget --host IN.bc OUT.bc");

    LLVMContext context;
    SMDiagnostic diagnostic;
    std::unique_ptr<Module> module = parseIRFile(input, diagnostic, context);
    if (!module) {
        diagnostic.print("ms-retarget", errs());
        return 1;
    }

    if (host) {
        for (Function &function : *module) {
            if (function.getCallingConv() == CallingConv::Win64)
                drop_extension(function);
            for (BasicBlock &block : function)
                for (Instruction &instruction : block)
                    if (auto *call = dyn_cast<CallBase>(&instruction); call && call->getCallingConv() == CallingConv::Win64)
                        drop_extension(*call);
        }
        return write_module(*module, input, output);
    }

    LLVMInitializeAArch64TargetInfo();
    LLVMInitializeAArch64Target();
    LLVMInitializeAArch64TargetMC();
    const Triple triple(triple_name);
    std::string error;
    const Target *target = TargetRegistry::lookupTarget(triple, error);
    if (!target)
        return fail(error);
    std::unique_ptr<TargetMachine> machine(target->createTargetMachine(triple, "apple-a12", "", TargetOptions(), Reloc::PIC_));
    module->setTargetTriple(triple);
    module->setDataLayout(machine->createDataLayout());

    std::string module_asm;
    if (!macho_module_asm(module->getModuleInlineAsm(), module_asm))
        return fail("file-scope asm with an unknown directive in " + input);
    module->setModuleInlineAsm(module_asm);

    // Calling convention.
    for (Function &function : *module) {
        for (const char *attribute : {"target-cpu", "target-features", "tune-cpu"})
            function.removeFnAttr(attribute);
        if (!function.isIntrinsic() && function.getCallingConv() == CallingConv::C)
            function.setCallingConv(CallingConv::Win64);
        for (BasicBlock &block : function) {
            for (Instruction &instruction : block) {
                auto *call = dyn_cast<CallBase>(&instruction);
                if (!call || call->isInlineAsm() || call->getCallingConv() != CallingConv::C)
                    continue;
                const Function *callee = call->getCalledFunction();
                if (callee && callee->isIntrinsic())
                    continue;
                call->setCallingConv(CallingConv::Win64);
            }
        }
    }

    // libc names. A name the unit defines itself (libc functions compiled from src/) is renamed with its uses, as
    // llvm-objcopy --redefine-syms does.
    for (const std::string &map_path : map_paths) {
        std::ifstream map(map_path);
        if (!map)
            return fail("cannot read " + map_path);
        std::string line, from, to;
        while (std::getline(map, line)) {
            std::istringstream fields(line);
            if (!(fields >> from >> to) || from[0] == '#')
                continue;
            GlobalValue *value = module->getNamedValue(from);
            if (!value)
                continue;
            if (GlobalValue *existing = module->getNamedValue(to)) {
                value->replaceAllUsesWith(existing);
                if (value->isDeclaration())
                    value->eraseFromParent();
            } else {
                value->setName(to);
            }
        }
    }

    std::set<std::string> weaken;
    if (!weaken_path.empty()) {
        std::ifstream list(weaken_path);
        std::string line;
        while (std::getline(list, line))
            weaken.insert(line);
    }

    for (GlobalObject &object : module->global_objects()) {
        if (object.hasComdat()) {
            object.setComdat(nullptr);
            // Members with no linkage name of their own to coalesce by stay as they are.
            if (object.hasExternalLinkage() && !object.isDeclaration())
                object.setLinkage(GlobalValue::WeakODRLinkage);
        }
        if (object.hasSection() && !object.getName().starts_with("llvm.") && object.getSection().find(',') == StringRef::npos)
            object.setSection("");
        if (object.hasDLLImportStorageClass() || object.hasDLLExportStorageClass())
            object.setDLLStorageClass(GlobalValue::DefaultStorageClass);
        if (object.hasExternalLinkage() && !object.isDeclaration() && weaken.count(object.getName().str()))
            object.setLinkage(GlobalValue::WeakAnyLinkage);
    }

    return write_module(*module, input, output);
}
