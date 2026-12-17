# Goose-Wren

A library for the [Goose programming language](https://github.com/aardappel/goose) to make use of the [Wren scripting language](https://wren.io/).

The library can interpret Wren scripts and call methods in classes.

A simple example:

```goose
import os;
import wren from "scott-hamp/goose-wren@v0.1";

// Call a Wren method from Goose: Calc.add(2, 3) in "examples/assets/calc.wren".
fn run_calc(vm: u64) {

    // Read the script's text

    var source: u8[>..] = [];
    guard read_file("examples/assets/calc.wren", source) else {
        abort("Cannot read 'examples/assets/calc.wren'");
    }

    // Interpret the script
    
    let result = wren::interpret(vm, "calc", source);

    // Errors are reported through the shim's buffer, not to stderr

    if result != wren::RESULT_SUCCESS {
        var errors: u8[>..] = [];
        wren::take_errors(vm, errors);
        abort(errors);
    }

    // Print the output from the script

    var out: u8[>..] = [];
    wren::take_output(vm, out);
    if out.len > 0 { print(out); }

    // Make a call handle to call Calc.add

    let add = wren::make_call_handle(vm, "add(_,_)");
    wren::ensure_slots(vm, 3);                       // receiver + two arguments
    
    // Set the params to call with

    guard wren::get_variable(vm, "calc", "Calc", 0) else { 
        abort("The class 'Calc' does not exist in the script.");
    }
    wren::set_slot_double(vm, 1, 2.0);
    wren::set_slot_double(vm, 2, 3.0);

    // Call Calc.add

    let ok = wren::call(vm, add);
    guard ok == wren::RESULT_SUCCESS else { abort("Calc.add failed."); }
    print("Calc.add(2, 3) = ", wren::slot_double(vm, 0));

    // Handles must be released before the VM is freed

    wren::release_handle(vm, add);

}

// Simply run a given script and collect what it printed.
fn run_script(vm: u64, script: const u8[:]) {

    let result = wren::interpret(vm, "main", script);

    if result != wren::RESULT_SUCCESS {
        var errors: u8[>..] = [];
        wren::take_errors(vm, errors);
        abort(errors);
    }

    var out: u8[>..] = [];
    wren::take_output(vm, out);
    if out.len > 0 { print(out); }

}

fn main() {
    
    // Create the VM

    let vm = wren::new_vm(0, 0, 0);
    guard vm != 0 else { abort("Could not create the Wren VM."); }

    // Run a simple inline script

    const script = """System.print("1 + 2 = %(1 + 2)")""";
    print("Running inline script '", script, "'...");
    run_script(vm, script);

    // Call Calc.add in "assets/calc.wren"

    print("Calling Calc.add(2, 3) in 'examples/assets/calc.wren'...");
    run_calc(vm);
    
    // Free the VM
    
    wren::free_vm(vm);

}
```
