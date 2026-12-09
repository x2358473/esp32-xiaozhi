// Decompile multiple functions
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import java.util.*;

public class Dec2 extends GhidraScript {
    DecompInterface di;
    public void run() throws Exception {
        di = new DecompInterface();
        di.openProgram(currentProgram);
        FunctionManager fm = currentProgram.getFunctionManager();
        for (String a : getScriptArgs()) {
            Address addr = toAddr(a.replace("0x",""));
            Function f = fm.getFunctionContaining(addr);
            if (f == null) { println("### ARG " + a + " NOT-IN-FUNCTION"); continue; }
            println("### ARG " + a + " -> " + f.getName() + " @ " + f.getEntryPoint());
            DecompileResults r = di.decompileFunction(f, 60, monitor);
            if (r != null && r.decompileCompleted()) println(r.getDecompiledFunction().getC());
            else println("// decompile failed");
        }
    }
}
