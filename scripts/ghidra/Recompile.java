// ABGO static recompiler: translate libABK.so functions from Ghidra raw P-code into portable C.
//
// Args: <function regex, ~ for |, or ALL> <output dir> [image]
// Output (in <output dir>):
//   funcs_NNN.c   recompiled functions  void f_<ghidra addr>(Ctx *c)
//   functab.c     sorted address -> function table, used for indirect calls/jumps
//   report.txt    things the runtime must care about (mid-function entries, unknown ops)
//   image.bin / imports.txt  (with "image") the relocated memory image and import slots
// All addresses are Ghidra addresses (ELF vaddr + 0x10000); guest memory uses the same layout.
//@category ABGO
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.lang.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.pcode.*;
import ghidra.program.model.reloc.*;
import ghidra.program.model.symbol.FlowType;
import java.io.*;
import java.util.*;
import java.util.regex.Pattern;

public class Recompile extends GhidraScript {
    private Language lang;
    private FunctionManager fm;
    private Listing listing;
    private final TreeSet<Long> funcStarts = new TreeSet<>();
    private final Map<String, Integer> problems = new TreeMap<>();
    private final StringBuilder notes = new StringBuilder();
    private final TreeSet<String> userOpVariants = new TreeSet<>();

    private final Set<Long> hooks = new HashSet<>();
    // C++ landing pads per function (landing_pads.txt next to the output folder, from landing_pads.py)
    private final Map<Long, List<Long>> landingPads = new HashMap<>();
    private void problem(String what) { problems.merge(what, 1, Integer::sum); }

    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        String regex = args[0];
        File outDir = new File(args[1]);
        boolean image = Arrays.asList(args).contains("image");
        outDir.mkdirs();
        // hooks.txt next to the output folder: functions whose original body is emitted as f_X_orig,
        // so host code (port/mods/*.c) can provide f_X. One hex address per line, # comments.
        File hookFile = new File(outDir.getAbsoluteFile().getParentFile(), "hooks.txt");
        if (hookFile.exists())
            for (String line : java.nio.file.Files.readAllLines(hookFile.toPath())) {
                String t = line.replaceAll("#.*", "").trim();
                if (!t.isEmpty()) hooks.add(Long.parseLong(t.replaceFirst("^0x", ""), 16));
            }
        File padFile = new File(outDir.getAbsoluteFile().getParentFile(), "landing_pads.txt");
        if (padFile.exists())
            for (String line : java.nio.file.Files.readAllLines(padFile.toPath())) {
                String[] t = line.trim().split("\\s+");
                if (t.length == 2)
                    landingPads.computeIfAbsent(Long.parseLong(t[0], 16), k -> new ArrayList<>()).add(Long.parseLong(t[1], 16));
            }
        lang = currentProgram.getLanguage();
        fm = currentProgram.getFunctionManager();
        listing = currentProgram.getListing();
        for (Function f : fm.getFunctions(true)) if (!f.isExternal()) funcStarts.add(f.getEntryPoint().getOffset());

        // "@a~b~c" selects exact names (cmd.exe mangles ^ $ =), "ALL" everything, else a regex with ~ for |
        Set<String> exact = regex.startsWith("@") ? new HashSet<>(Arrays.asList(regex.substring(1).split("~"))) : null;
        Pattern p = regex.equals("ALL") || exact != null ? null : Pattern.compile(regex.replace('~', '|'));
        List<Function> todo = new ArrayList<>();
        for (Function f : fm.getFunctions(true)) {
            if (f.isExternal()) continue;
            String n = f.getName(true);
            if (exact != null ? exact.contains(n) : (p == null || p.matcher(n).find())) todo.add(f);
        }
        if (Arrays.asList(args).contains("deep")) {          // add everything reachable through direct calls
            LinkedHashSet<Function> all = new LinkedHashSet<>(todo);
            Deque<Function> q = new ArrayDeque<>(todo);
            while (!q.isEmpty()) {
                for (Function g : q.pop().getCalledFunctions(monitor)) {
                    if (g.isExternal() || (g.isThunk() && g.getThunkedFunction(true).isExternal())) continue;
                    if (all.add(g)) q.add(g);
                }
            }
            todo = new ArrayList<>(all);
            todo.sort(Comparator.comparing(Function::getEntryPoint));
        }

        // Secondary entries: branch targets inside another function's body (not its entry point).
        TreeMap<Long, Function> extraEntries = new TreeMap<>();
        for (Function f : fm.getFunctions(true)) {
            if (f.isExternal()) continue;
            InstructionIterator ii = listing.getInstructions(f.getBody(), true);
            while (ii.hasNext()) {
                Instruction ins = ii.next();
                for (Address t : ins.getFlows()) {
                    if (f.getBody().contains(t) || funcStarts.contains(t.getOffset())) continue;
                    Function g = fm.getFunctionContaining(t);
                    if (g != null && listing.getInstructionAt(t) != null) extraEntries.put(t.getOffset(), g);
                }
            }
        }
        funcStarts.addAll(extraEntries.keySet());
        Set<Function> todoSet = new HashSet<>(todo);

        int fileNo = 0, inFile = 0;
        PrintWriter w = openChunk(outDir, fileNo);
        Set<Long> referenced = new TreeSet<>();
        Set<Long> emitted = new TreeSet<>();
        for (Function f : todo) {
            if (inFile >= 400) { closeChunk(w); w = openChunk(outDir, ++fileNo); inFile = 0; }
            emitFunction(w, f, referenced);
            emitted.add(f.getEntryPoint().getOffset());
            inFile++;
            if (monitor.isCancelled()) break;
        }
        for (Map.Entry<Long, Function> e : extraEntries.entrySet()) {
            if (!todoSet.contains(e.getValue())) continue;
            emitFunction(w, e.getValue(), e.getKey(), referenced);
            emitted.add(e.getKey());
        }
        closeChunk(w);
        notes.append(String.format("secondary entries: %d%n", extraEntries.size()));

        // Declarations for everything we call directly, plus the dispatch table of emitted functions.
        try (PrintWriter t = new PrintWriter(new File(outDir, "functab.c"), "UTF-8")) {
            t.println("#include \"rt.h\"");
            for (long a : emitted) t.printf("void f_%08x(Ctx *c);%n", a);
            t.println("const FuncEntry g_functab[] = {");
            for (long a : emitted) t.printf("  {0x%08xu, f_%08x},%n", a, a);
            t.println("};");
            t.printf("const unsigned g_functab_count = %d;%n", emitted.size());
            // Stubs for direct-call targets that were not emitted in this (partial) run.
            for (long a : referenced) if (!emitted.contains(a))
                t.printf("void f_%08x(Ctx *c) { rt_missing(c, 0x%08xu); }%n", a, a);
        }
        // Every external symbol gets an index; the runtime binds names to host implementations.
        TreeSet<String> externs = new TreeSet<>();
        ghidra.program.model.symbol.SymbolIterator es = currentProgram.getSymbolTable().getExternalSymbols();
        while (es.hasNext()) externs.add(es.next().getName());
        try (PrintWriter d = new PrintWriter(new File(outDir, "imports.h"), "UTF-8")) {
            d.println("#pragma once");
            d.println("enum {");
            for (String n : externs) d.printf("  IMP_%s,%n", cIdent(n));
            d.println("  IMP_COUNT\n};");
            d.println("#ifdef IMPORT_NAMES");
            d.println("static const char *const g_import_names[IMP_COUNT] = {");
            for (String n : externs) d.printf("  \"%s\",%n", n);
            d.println("};\n#endif");
        }
        try (PrintWriter d = new PrintWriter(new File(outDir, "decls.h"), "UTF-8")) {
            d.println("#pragma once");
            d.println("#include \"imports.h\"");
            for (long a : funcStarts) d.printf("void f_%08x(Ctx *c);%n", a);
            for (long a : hooks) d.printf("void f_%08x_orig(Ctx *c);   /* hooked: see port/mods */%n", a);
        }
        try (PrintWriter d = new PrintWriter(new File(outDir, "regs.h"), "UTF-8")) {
            d.println("#pragma once");
            long max = 0;
            for (Register r : lang.getRegisters()) {
                if (!r.getAddressSpace().isRegisterSpace()) continue;
                long end = r.getOffset() + r.getMinimumByteSize();
                if (end > max) max = end;
                String n = r.getName().replaceAll("[^A-Za-z0-9_]", "_");
                d.printf("#define REG_%s 0x%x /* size %d */%n", n, r.getOffset(), r.getMinimumByteSize());
            }
            d.printf("#define REG_SPACE_SIZE 0x%x%n", (max + 15) & ~15L);
        }
        try (PrintWriter r = new PrintWriter(new File(outDir, "report.txt"), "UTF-8")) {
            r.printf("functions emitted: %d%n", todo.size());
            problems.forEach((k, v) -> r.printf("%8d  %s%n", v, k));
            r.println("user op variants:");
            for (String u : userOpVariants) r.println("  " + u);
            r.print(notes);
        }
        if (image) writeImage(outDir);
        println("Recompiled " + todo.size() + " functions into " + outDir);
    }

    private PrintWriter openChunk(File dir, int n) throws IOException {
        PrintWriter w = new PrintWriter(new BufferedWriter(new OutputStreamWriter(
            new FileOutputStream(new File(dir, String.format("funcs_%03d.c", n))), "UTF-8")));
        w.println("#include \"rt.h\"");
        w.println("#include \"decls.h\"");
        return w;
    }

    private void closeChunk(PrintWriter w) { w.close(); }

    // ---------- varnode helpers ----------
    private static String ty(int size) {
        switch (size) {
            case 1: return "u8"; case 2: return "u16"; case 4: return "u32"; case 8: return "u64"; case 16: return "v128";
            default: return null;
        }
    }

    // One C variable per unique offset, declared with the largest size used there: Ghidra writes a
    // temporary with one size and reads its low bytes with a smaller one (e.g. sxtb), so reads truncate.
    private String uniqueName(Varnode v) { return String.format("u%x", v.getOffset()); }
    private String uniqueRead(Varnode v) { return String.format("((%s)u%x)", ty(v.getSize()), v.getOffset()); }

    private String read(Varnode v) {
        int s = v.getSize();
        if (v.isConstant()) {
            if (s > 8) return String.format("((v128)0x%xull)", v.getOffset());   // offsets are at most 64 bits
            return String.format("((%s)0x%xull)", ty(s) == null ? "u64" : ty(s), v.getOffset());
        }
        if (ty(s) == null) { problem("odd varnode size " + s); }
        if (v.isRegister()) return String.format("RD%d(c, 0x%x)", s, v.getOffset());
        if (v.isUnique()) return uniqueRead(v);
        if (v.isAddress()) return String.format("MRD%d(0x%xu)", s, v.getOffset());
        problem("unknown varnode space " + v.getAddress().getAddressSpace().getName());
        return "0";
    }

    private String write(Varnode v, String expr) {
        int s = v.getSize();
        if (v.isRegister()) return String.format("WR%d(c, 0x%x, %s);", s, v.getOffset(), expr);
        if (v.isUnique()) return String.format("%s = %s;", uniqueName(v), expr);   // zero-extends into the variable
        if (v.isAddress()) return String.format("MWR%d(0x%xu, %s);", s, v.getOffset(), expr);
        problem("write to unknown space");
        return "/* bad write */";
    }

    private void noteUnique(Map<String, Integer> uniques, Map<Long, Integer> spans, Varnode v) {
        uniques.merge(uniqueName(v), v.getSize(), Math::max);
        long off = v.getOffset();
        spans.merge(off, v.getSize(), Math::max);
        // an access that starts inside another one's bytes would need byte-level storage: report it
        for (Map.Entry<Long, Integer> e : spans.entrySet()) {
            long o = e.getKey();
            if (o != off && ((off > o && off < o + e.getValue()) || (o > off && o < off + v.getSize())))
                problem(String.format("overlapping unique u%x/%d and u%x/%d", off, v.getSize(), o, e.getValue()));
        }
    }

    // ---------- function emission ----------
    private List<Long> curPads = new ArrayList<>();
    private TreeSet<Long> sortedStarts;

    // Ghidra leaves landing pads out of function bodies (only the unwinder reaches them): disassemble
    // them and add everything they flow to, up to the next function, to this function's body.
    private AddressSetView withLandingPads(Function f, long entry, List<Long> pads) {
        if (sortedStarts == null) sortedStarts = new TreeSet<>(funcStarts);
        Long next = sortedStarts.higher(entry);
        long limit = next == null ? Long.MAX_VALUE : next;
        AddressSet set = new AddressSet(f.getBody());
        Deque<Long> q = new ArrayDeque<>(pads);
        Set<Long> seen = new HashSet<>();
        while (!q.isEmpty()) {
            long a = q.pop();
            if (a < entry || a >= limit || !seen.add(a)) continue;
            Address aa = toAddr(a);
            Instruction ins = listing.getInstructionAt(aa);
            if (ins == null) {
                if (listing.getDefinedDataAt(aa) != null || listing.getInstructionContaining(aa) != null) continue;
                disassemble(aa);
                ins = listing.getInstructionAt(aa);
                if (ins == null) continue;
            }
            boolean inBody = f.getBody().contains(aa);
            set.add(ins.getMinAddress(), ins.getMaxAddress());
            if (inBody) continue;                         // already part of the function: its flow is known
            FlowType ft = ins.getFlowType();
            if (!ft.isCall()) for (Address t : ins.getFlows()) q.add(t.getOffset());
            if (ft.hasFallthrough() && ins.getFallThrough() != null) q.add(ins.getFallThrough().getOffset());
        }
        return set;
    }
    private void emitFunction(PrintWriter w, Function f, Set<Long> referenced) { emitFunction(w, f, f.getEntryPoint().getOffset(), referenced); }

    // entry != f's entry point: a secondary entry (code that other functions jump into, e.g. shared libgcc tails)
    private void emitFunction(PrintWriter w, Function f, long entry, Set<Long> referenced) {
        AddressSetView body = f.getBody();
        StringBuilder code = new StringBuilder();
        curPads = new ArrayList<>();
        List<Long> pads = landingPads.getOrDefault(entry, Collections.emptyList());
        if (!pads.isEmpty() && entry == f.getEntryPoint().getOffset()) {
            body = withLandingPads(f, entry, pads);
            for (long pad : pads) {
                if (body.contains(toAddr(pad)) && listing.getInstructionAt(toAddr(pad)) != null) curPads.add(pad);
                else problem("landing pad that could not be disassembled");
            }
        }
        Map<String, Integer> uniques = new TreeMap<>();
        Map<Long, Integer> uniqueSpans = new TreeMap<>();
        Set<String> usedLabels = new HashSet<>();
        List<Instruction> insns = new ArrayList<>();
        InstructionIterator it = listing.getInstructions(body, true);
        while (it.hasNext()) insns.add(it.next());

        // entry may not be the first address in the body (rare): jump to it first
        if (!insns.isEmpty() && insns.get(0).getAddress().getOffset() != entry) {
            code.append(String.format("  goto L_%x;%n", entry));
            usedLabels.add(String.format("L_%x", entry));
        }
        for (int ii = 0; ii < insns.size(); ii++) {
            Instruction ins = insns.get(ii);
            long addr = ins.getAddress().getOffset();
            PcodeOp[] ops = ins.getPcode();
            code.append(String.format("L_%x: /* %s */%n", addr, ins.toString().replace("*/", "* /")));
            boolean fallsThroughOut = ii + 1 == insns.size() ||
                insns.get(ii + 1).getAddress().getOffset() != addr + ins.getLength();
            String special;
            try { special = specialNeon(ins); } catch (Exception e) { throw new RuntimeException(e); }
            if (special != null) { code.append("  ").append(special).append('\n'); ops = new PcodeOp[0]; }
            for (int i = 0; i < ops.length; i++) {
                PcodeOp op = ops[i];
                code.append(String.format("L_%x_%d: ;%n", addr, i));
                for (Varnode v : op.getInputs()) if (v.isUnique()) noteUnique(uniques, uniqueSpans, v);
                if (op.getOutput() != null && op.getOutput().isUnique()) noteUnique(uniques, uniqueSpans, op.getOutput());
                code.append("  ").append(emitOp(op, ins, i, ops.length, f, body, usedLabels, referenced)).append('\n');
            }
            // the instruction's own relative-branch label past the last op
            code.append(String.format("L_%x_%d: ;%n", addr, ops.length));
            if (fallsThroughOut && ins.getFlowType().hasFallthrough()) {
                long next = addr + ins.getLength();
                code.append("  ").append(jumpTo(next, f, body, usedLabels, referenced)).append('\n');
            }
        }
        // C++ exceptions: calls here that come back unwinding to this frame (CALLE) land in this switch
        if (!curPads.isEmpty()) {
            code.append("L_unwind:\n  switch (c->unwind_pc) {\n");
            for (long pad : curPads) {
                code.append(String.format("    case 0x%xu: c->unwind_pc = 0; goto L_%x;%n", pad, pad));
                usedLabels.add(String.format("L_%x", pad));
            }
            code.append("  }\n  return;\n");
            usedLabels.add("L_unwind");
        }
        // Huge straight-line functions (unrolled AES/SHA) take minutes to optimize and are not hot: skip optimization.
        String attr = insns.size() > 6000 ? "__attribute__((optnone, noinline)) " : "";
        w.printf("%n/* %s */%n%svoid f_%08x%s(Ctx *RT_RESTRICT c) {%n", f.getName(true).replace("*/", "* /"), attr, entry,
                 hooks.contains(entry) ? "_orig" : "");
        for (Map.Entry<String, Integer> u : uniques.entrySet()) {
            String t = ty(u.getValue());
            w.printf("  %s %s = {0};%n", t == null ? "u64" : t, u.getKey());
        }
        // Keep only labels something jumps to; unused instruction labels stay as comments.
        for (String line : code.toString().split("\n")) {
            if (line.startsWith("L_")) {
                int colon = line.indexOf(':');
                if (!usedLabels.contains(line.substring(0, colon))) {
                    int cm = line.indexOf("/*");
                    if (cm >= 0) w.println("  " + line.substring(cm));
                    continue;
                }
                if (line.endsWith(": ;")) { w.println(line); continue; }
            }
            w.println(line);
        }
        w.println("  return;\n}");
    }

    // Name of the external function if target is a PLT thunk for it (or the external itself), else null.
    private String importAt(long target) {
        Address ta = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(target);
        Function g = fm.getFunctionAt(ta);
        if (g == null) return null;
        if (g.isThunk()) {
            Function t = g.getThunkedFunction(true);
            if (t != null && t.isExternal()) return t.getName();
        }
        return null;
    }

    private static String cIdent(String n) { return n.replaceAll("[^A-Za-z0-9_]", "_"); }

    private String jumpTo(long target, Function f, AddressSetView body, Set<String> used, Set<Long> referenced) {
        Address ta = currentProgram.getAddressFactory().getDefaultAddressSpace().getAddress(target);
        if (body.contains(ta) && listing.getInstructionAt(ta) != null) {
            used.add(String.format("L_%x", target));
            return String.format("goto L_%x;", target);
        }
        String imp = importAt(target);
        if (imp != null) return String.format("{ rt_import(c, IMP_%s); return; }", cIdent(imp));
        if (funcStarts.contains(target)) {
            referenced.add(target);
            return String.format("{ f_%08x(c); return; }", target);   // tail call
        }
        problem("jump into the middle of another function");
        notes.append(String.format("mid-function jump from %s to %08x%n", f.getName(true), target));
        return String.format("{ rt_jump(c, 0x%08xu); return; }", target);
    }

    private String emitOp(PcodeOp op, Instruction ins, int idx, int nops, Function f, AddressSetView body,
                          Set<String> used, Set<Long> referenced) {
        Varnode[] in = op.getInputs();
        Varnode out = op.getOutput();
        long addr = ins.getAddress().getOffset();
        int os = out == null ? 0 : out.getSize();
        String o = out == null ? null : ty(os);
        switch (op.getOpcode()) {
            case PcodeOp.COPY: return write(out, read(in[0]));
            case PcodeOp.LOAD: return write(out, String.format("MRD%d((u32)(%s))", os, read(in[1])));
            case PcodeOp.STORE: return String.format("MWR%d((u32)(%s), %s);", in[2].getSize(), read(in[1]), read(in[2]));
            case PcodeOp.BRANCH:
            case PcodeOp.CBRANCH: {
                String target;
                if (in[0].isConstant()) {           // relative branch inside this instruction's p-code
                    long rel = in[0].getOffset();
                    if (rel > 0x7fffffffL) rel -= 0x100000000L;
                    used.add(String.format("L_%x_%d", addr, idx + rel));
                    target = String.format("goto L_%x_%d;", addr, idx + rel);
                } else {
                    target = jumpTo(in[0].getOffset(), f, body, used, referenced);
                }
                if (op.getOpcode() == PcodeOp.BRANCH) return target;
                return String.format("if (%s) %s", read(in[1]), target);
            }
            case PcodeOp.BRANCHIND: {
                List<Long> targets = new ArrayList<>();
                for (Address a : ins.getFlows()) targets.add(a.getOffset());
                if (targets.isEmpty()) return String.format("{ rt_jump(c, (u32)(%s)); return; }", read(in[0]));
                StringBuilder sb = new StringBuilder(String.format("switch ((u32)(%s)) {", read(in[0])));
                for (long t : targets) sb.append(String.format(" case 0x%xu: %s", t, jumpTo(t, f, body, used, referenced)));
                sb.append(String.format(" default: rt_jump(c, (u32)(%s)); return; }", read(in[0])));
                return sb.toString();
            }
            case PcodeOp.CALL: {
                long t = in[0].getOffset();
                String imp = importAt(t);
                if (imp != null) return String.format("rt_import(c, IMP_%s);", cIdent(imp));
                // bl into the caller's own body (libgcc soft-float: "bleq Lml_s"): the target pops the caller's
                // frame and returns to the caller's caller, so the caller returns right after it.
                if (t != f.getEntryPoint().getOffset() && body.contains(toAddr(t)) && funcStarts.contains(t)) {
                    referenced.add(t);
                    return String.format("{ f_%08x(c); return; }   /* call that returns for us */", t);
                }
                if (funcStarts.contains(t)) { referenced.add(t); return String.format("%s(c, f_%08x, 0x%08xu);", curPads.isEmpty() ? "CALL" : "CALLE", t, t); }
                problem("direct call to non-function address");
                return String.format("rt_call(c, 0x%08xu);", t);
            }
            case PcodeOp.CALLIND: return String.format("%s(c, (u32)(%s));", curPads.isEmpty() ? "CALLI" : "CALLIE", read(in[0]));
            case PcodeOp.RETURN: return "return;";
            case PcodeOp.CALLOTHER: {
                String name = lang.getUserDefinedOpName((int) in[0].getOffset());
                StringBuilder sb = new StringBuilder();
                // name carries operand sizes (output first, 0 = none) so each variant is a plain C function
                sb.append("UOP_").append(name).append('_').append(out == null ? 0 : out.getSize());
                for (int i = 1; i < in.length; i++) sb.append('_').append(in[i].getSize());
                // Ghidra's NEON ops lose the element type (and fold e.g. vqshl into VectorShiftLeft):
                // tag them with the instruction's mnemonic so the runtime implements exact ARM semantics.
                if (name.startsWith("Vector") || name.startsWith("FloatVector")) sb.append("__").append(mnemonicTag(ins));
                userOpVariants.add(sb.substring(4));
                sb.append("(c");
                if (out != null) sb.append(", ").append(out.isUnique() ? "(" + o + " *)&" + uniqueName(out) : "&_uo");
                for (int i = 1; i < in.length; i++) sb.append(", ").append(read(in[i]));
                sb.append(");");
                if (out != null && !out.isUnique()) {
                    // register outputs go through a temporary that starts with the register's old value:
                    // Ghidra drops the destination as an input for accumulating ops (vmla) and partial writes
                    return String.format("{ %s _uo = %s; %s %s }", o, read(out), sb, write(out, "_uo"));
                }
                return sb.toString();
            }
            // ---- integer ----
            case PcodeOp.INT_ADD: return write(out, cast(o, read(in[0]) + " + " + read(in[1])));
            case PcodeOp.INT_SUB: return write(out, cast(o, read(in[0]) + " - " + read(in[1])));
            case PcodeOp.INT_MULT: {
                String t = os > 8 ? "(v128)" : "(u64)";      // avoid int promotion overflow on u16 * u16
                return write(out, cast(o, t + read(in[0]) + " * " + t + read(in[1])));
            }
            case PcodeOp.INT_DIV: return write(out, cast(o, read(in[0]) + " / " + read(in[1])));
            case PcodeOp.INT_REM: return write(out, cast(o, read(in[0]) + " % " + read(in[1])));
            case PcodeOp.INT_SDIV: return write(out, cast(o, sgn(in[0]) + " / " + sgn(in[1])));
            case PcodeOp.INT_SREM: return write(out, cast(o, sgn(in[0]) + " % " + sgn(in[1])));
            case PcodeOp.INT_AND: return write(out, cast(o, read(in[0]) + " & " + read(in[1])));
            case PcodeOp.INT_OR: return write(out, cast(o, read(in[0]) + " | " + read(in[1])));
            case PcodeOp.INT_XOR: return write(out, cast(o, read(in[0]) + " ^ " + read(in[1])));
            case PcodeOp.INT_NEGATE: return write(out, cast(o, "~" + read(in[0])));
            case PcodeOp.INT_2COMP: return write(out, cast(o, "0 - " + read(in[0])));
            case PcodeOp.INT_LEFT: return write(out, shift("shl", in, os));
            case PcodeOp.INT_RIGHT: return write(out, shift("shr", in, os));
            case PcodeOp.INT_SRIGHT: return write(out, shift("sar", in, os));
            case PcodeOp.INT_EQUAL: return write(out, cast(o, read(in[0]) + " == " + read(in[1])));
            case PcodeOp.INT_NOTEQUAL: return write(out, cast(o, read(in[0]) + " != " + read(in[1])));
            case PcodeOp.INT_LESS: return write(out, cast(o, read(in[0]) + " < " + read(in[1])));
            case PcodeOp.INT_LESSEQUAL: return write(out, cast(o, read(in[0]) + " <= " + read(in[1])));
            case PcodeOp.INT_SLESS: return write(out, cast(o, sgn(in[0]) + " < " + sgn(in[1])));
            case PcodeOp.INT_SLESSEQUAL: return write(out, cast(o, sgn(in[0]) + " <= " + sgn(in[1])));
            case PcodeOp.INT_CARRY: return write(out, String.format("(u8)((%s)(%s + %s) < %s)", ty(in[0].getSize()), read(in[0]), read(in[1]), read(in[0])));
            case PcodeOp.INT_SCARRY: return write(out, String.format("h_scarry%d(%s, %s)", in[0].getSize() * 8, read(in[0]), read(in[1])));
            case PcodeOp.INT_SBORROW: return write(out, String.format("h_sborrow%d(%s, %s)", in[0].getSize() * 8, read(in[0]), read(in[1])));
            case PcodeOp.INT_ZEXT: return write(out, String.format("(%s)%s", o, read(in[0])));
            case PcodeOp.INT_SEXT: return write(out, String.format("(%s)(%s)", o, sgn(in[0])));
            case PcodeOp.SUBPIECE: {
                String t = in[0].getSize() > 8 ? "v128" : "u64";
                return write(out, String.format("(%s)((%s)%s >> %d)", o, t, read(in[0]), in[1].getOffset() * 8));
            }
            case PcodeOp.PIECE: {
                String t = os > 8 ? "v128" : "u64";
                return write(out, String.format("(%s)(((%s)%s << %d) | (%s)%s)", o, t, read(in[0]), in[1].getSize() * 8, t, read(in[1])));
            }
            case PcodeOp.LZCOUNT: return write(out, String.format("(%s)h_clz(%s, %d)", o, read(in[0]), in[0].getSize() * 8));
            case PcodeOp.POPCOUNT: return write(out, String.format("(%s)h_popcount(%s)", o, read(in[0])));
            // ---- boolean ----
            case PcodeOp.BOOL_AND: return write(out, cast(o, read(in[0]) + " & " + read(in[1])));
            case PcodeOp.BOOL_OR: return write(out, cast(o, read(in[0]) + " | " + read(in[1])));
            case PcodeOp.BOOL_XOR: return write(out, cast(o, read(in[0]) + " ^ " + read(in[1])));
            case PcodeOp.BOOL_NEGATE: return write(out, cast(o, "!" + read(in[0])));
            // ---- float (values are IEEE bit patterns) ----
            case PcodeOp.FLOAT_ADD: return write(out, fbin("add", in));
            case PcodeOp.FLOAT_SUB: return write(out, fbin("sub", in));
            case PcodeOp.FLOAT_MULT: return write(out, fbin("mul", in));
            case PcodeOp.FLOAT_DIV: return write(out, fbin("div", in));
            case PcodeOp.FLOAT_EQUAL: return write(out, fbin("eq", in));
            case PcodeOp.FLOAT_NOTEQUAL: return write(out, fbin("ne", in));
            case PcodeOp.FLOAT_LESS: return write(out, fbin("lt", in));
            case PcodeOp.FLOAT_LESSEQUAL: return write(out, fbin("le", in));
            case PcodeOp.FLOAT_NEG: return write(out, fun("neg", in[0]));
            case PcodeOp.FLOAT_ABS: return write(out, fun("abs", in[0]));
            case PcodeOp.FLOAT_SQRT: return write(out, fun("sqrt", in[0]));
            case PcodeOp.FLOAT_NAN: return write(out, fun("nan", in[0]));
            case PcodeOp.FLOAT_CEIL: return write(out, fun("ceil", in[0]));
            case PcodeOp.FLOAT_FLOOR: return write(out, fun("floor", in[0]));
            case PcodeOp.FLOAT_ROUND: return write(out, fun("round", in[0]));
            case PcodeOp.FLOAT_FLOAT2FLOAT: return write(out, String.format("h_f%dto%d(%s)", in[0].getSize() * 8, os * 8, read(in[0])));
            case PcodeOp.FLOAT_INT2FLOAT: return write(out, String.format("h_i%dtof%d(%s)", in[0].getSize() * 8, os * 8, read(in[0])));
            case PcodeOp.FLOAT_TRUNC: return write(out, String.format("(%s)h_f%dtoi(%s)", o, in[0].getSize() * 8, read(in[0])));
            default:
                problem("unhandled opcode " + op.getMnemonic());
                return "rt_unimplemented(c, \"" + op.getMnemonic() + "\");";
        }
    }

    private static String cast(String t, String e) { return "(" + t + ")(" + e + ")"; }

    private static final String[] CONDS = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "hs", "lo"};

    // "vmlaeq.F32" -> "vmla_f32" (condition removed, lower case, dots to underscores)
    private static String mnemonicTag(Instruction ins) {
        String m = ins.getMnemonicString().toLowerCase();
        int dot = m.indexOf('.');
        String base = dot < 0 ? m : m.substring(0, dot), rest = dot < 0 ? "" : m.substring(dot);
        for (String cc : CONDS)
            if (base.length() > cc.length() + 2 && base.endsWith(cc)) { base = base.substring(0, base.length() - 2); break; }
        return (base + rest).replace('.', '_');
    }

    private static long word(Instruction ins) throws Exception {
        byte[] b = ins.getBytes();
        return (b[0] & 0xffL) | (b[1] & 0xffL) << 8 | (b[2] & 0xffL) << 16 | (b[3] & 0xffL) << 24;
    }

    // Advanced SIMD (NEON) instructions bypass Ghidra's p-code, which mis-decodes some of them
    // (vshr.s32 q8,q8,#1 = F2FF0070 comes out as "vcvt.f16.s16") and drops operands of others (vmla, vzip).
    // The runtime decodes the word (rt/neon.h); with a constant word Clang folds the decoder away.
    private String specialNeon(Instruction ins) throws Exception {
        if (ins.getLength() != 4) return null;
        long w = word(ins);
        if ((w >>> 25) == 0x79) return String.format("neon_dp(c, 0x%08xu);", w);                 // 1111 001x: data processing
        if ((w >>> 24) == 0xf4 && ((w >> 20) & 1) == 0) return String.format("neon_ls(c, 0x%08xu);", w); // 1111 0100 xxx0: vld/vst
        // VFP VCVT between float and integer / fixed point (opc2 = 1000, 101x, 110x, 111x): C casts don't
        // saturate like ARM, and Ghidra's fixed-point modelling is inconsistent. Conditional: keep the cond.
        long cond = w >>> 28;
        if (cond != 0xf && ((w >> 23) & 0x1f) == 0x1d && ((w >> 20) & 3) == 3 && ((w >> 9) & 7) == 5
                && ((w >> 6) & 1) == 1 && ((w >> 4) & 1) == 0) {
            int opc2 = (int) ((w >> 16) & 0xf);
            if (opc2 == 8 || (opc2 & 0xe) == 0xa || (opc2 & 0xe) == 0xc || (opc2 & 0xe) == 0xe) {
                String call = String.format("vfp_cvt(c, 0x%08xu);", w);
                return cond == 0xe ? call : String.format("if (h_cond(c, %d)) %s", cond, call);
            }
        }
        return null;
    }

    private String shift(String kind, Varnode[] in, int os) {
        if (os > 8) return String.format("h_%s128(%s, %s)", kind, read(in[0]), read(in[1]));
        return String.format("(%s)h_%s(%s, %s, %d)", ty(os), kind, read(in[0]), read(in[1]), os * 8);
    }

    private String sgn(Varnode v) {
        String t = ty(v.getSize());
        return "(" + (t == null ? "s64" : "s" + t.substring(1)) + ")" + read(v);
    }

    private String fbin(String name, Varnode[] in) {
        return String.format("h_f%s%d(%s, %s)", name, in[0].getSize() * 8, read(in[0]), read(in[1]));
    }

    private String fun(String name, Varnode v) { return String.format("h_f%s%d(%s)", name, v.getSize() * 8, read(v)); }

    // ---------- memory image and imports ----------
    private void writeImage(File dir) throws Exception {
        Memory mem = currentProgram.getMemory();
        try (DataOutputStream d = new DataOutputStream(new BufferedOutputStream(new FileOutputStream(new File(dir, "image.bin"))));
             PrintWriter map = new PrintWriter(new File(dir, "image_map.txt"), "UTF-8")) {
            for (MemoryBlock b : mem.getBlocks()) {
                if (!b.getStart().getAddressSpace().isLoadedMemorySpace() || b.isExternalBlock()) continue;
                if (b.getName().startsWith(".symtab") || b.getName().startsWith(".strtab") || b.getName().equals("_elfHeader")
                    || b.getName().equals("_elfSectionHeaders") || b.getName().startsWith(".debug") || b.getName().startsWith(".comment")
                    || b.getName().startsWith(".ARM.attributes") || b.getName().startsWith(".shstrtab")) {
                    // keep: these are mapped in Ghidra's OTHER space normally; skip if not in ram
                }
                if (!b.getStart().getAddressSpace().getName().equals("ram")) continue;
                long start = b.getStart().getOffset();
                int size = (int) b.getSize();
                byte[] buf = new byte[size];
                if (b.isInitialized()) b.getBytes(b.getStart(), buf);
                writeLE(d, start); writeLE(d, size); d.write(buf);
                map.printf("%08x %08x %s %s%n", start, size, b.isInitialized() ? "init" : "zero", b.getName());
            }
        }
        // Import slots: relocations that reference a named symbol defined outside this library.
        SymbolLookup lookup = new SymbolLookup();
        try (PrintWriter w = new PrintWriter(new File(dir, "imports.txt"), "UTF-8")) {
            Iterator<Relocation> it = currentProgram.getRelocationTable().getRelocations();
            while (it.hasNext()) {
                Relocation r = it.next();
                String name = r.getSymbolName();
                if (name == null || name.isEmpty()) continue;
                if (!lookup.isExternal(name)) continue;
                byte[] orig = r.getBytes();
                long addend = 0;
                if (orig != null && orig.length >= 4)
                    addend = (orig[0] & 0xffL) | (orig[1] & 0xffL) << 8 | (orig[2] & 0xffL) << 16 | (orig[3] & 0xffL) << 24;
                w.printf("%08x %d %08x %s%n", r.getAddress().getOffset(), r.getType(), addend, name);
            }
        }
    }

    private class SymbolLookup {
        private final Set<String> ext = new HashSet<>();
        SymbolLookup() {
            for (Function f : fm.getExternalFunctions()) ext.add(f.getName());
            ghidra.program.model.symbol.SymbolIterator si = currentProgram.getSymbolTable().getExternalSymbols();
            while (si.hasNext()) ext.add(si.next().getName());
        }
        boolean isExternal(String n) { return ext.contains(n); }
    }

    private static void writeLE(DataOutputStream d, long v) throws IOException {
        d.write((int) (v & 0xff)); d.write((int) ((v >> 8) & 0xff)); d.write((int) ((v >> 16) & 0xff)); d.write((int) ((v >> 24) & 0xff));
    }
}
