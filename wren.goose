//  
//  wren.goose: Goose bindings for the Wren scripting language (0.4.0).
//
//  Every extern below binds to a function prefixed with "wrenx" in src/wren_goose.c, 
//  not to wren.h directly. Two reasons:
//
//      * Goose has no function pointers, so it cannot fill in WrenConfiguration
//        (writeFn, errorFn, loadModuleFn, ...). The C shim installs those
//        callbacks itself and buffers what they produce for Goose to collect.
//      * Wren's API is built on raw pointers and NUL-terminated strings. Across
//        the boundary, a VM or handle is an opaque `u64`, a Goose string is a
//        `const u8[:]` (the shim makes the NUL-terminated copy Wren wants), and
//        text coming back from Wren is appended to a `u8[>..]&` builder.
//
//  The Wren slot API is unchecked C: reading a slot as the wrong type, or
//  using a slot that does not exist, is undefined behaviour. Goose's safety
//  guarantees stop at the extern boundary, so the checked accessors at the end
//  of this file are the ones to prefer.
//  

namespace wren;

// ---- Opaque handles --------------------------------------------------------

type Vm     = u64;   // a WrenVM*;     0 means "no VM"
type Handle = u64;   // a WrenHandle*; 0 means "no handle"

// ---- Constants -------------------------------------------------------------

let VERSION_NUMBER = 4000;   // 0.4.0, as WREN_VERSION_NUMBER computes it

// WrenInterpretResult
let RESULT_SUCCESS       = 0;
let RESULT_COMPILE_ERROR = 1;
let RESULT_RUNTIME_ERROR = 2;

// WrenType, as returned by get_slot_type
let TYPE_BOOL    = 0;
let TYPE_NUM     = 1;
let TYPE_FOREIGN = 2;
let TYPE_LIST    = 3;
let TYPE_MAP     = 4;
let TYPE_NULL    = 5;
let TYPE_STRING  = 6;
let TYPE_UNKNOWN = 7;

// ---- VM lifecycle ----------------------------------------------------------

// Creates a VM with the shim's callbacks installed. Pass 0 for any of the
// three tuning values to take Wren's default (10 MB initial heap, 1 MB minimum
// heap, 50% growth). Returns 0 if the VM could not be created.

extern fn new_vm(initial_heap: u64, min_heap: u64, growth_percent: i32) -> Vm = "wrenx_new_vm";

// Frees the VM and the shim's state for it. Release every Handle first.
extern fn free_vm(vm: Vm) = "wrenx_free_vm";

extern fn collect_garbage(vm: Vm) = "wrenx_collect_garbage";

// The version of the Wren that was linked in; compare with VERSION_NUMBER.
extern fn version_number() -> i32 = "wrenx_version_number";

// ---- Modules, output and errors --------------------------------------------

// Directory searched for `import "name"` as <path>/name.wren. Names containing
// "..", a leading slash or a colon are refused. Returns false on out-of-memory.

extern fn set_module_root(vm: Vm, path: const u8[:]) -> bool = "wrenx_set_module_root";

// Registers module source under `name` (replacing any earlier one). Registered
// modules are found before the module root is searched, so a program can embed
// its scripts with embed_file(). Returns false on out-of-memory.

extern fn add_module(vm: Vm, name: const u8[:], source: const u8[:]) -> bool = "wrenx_add_module";

// Appends, and then clears, everything Wren has printed (System.print etc.).

extern fn take_output(vm: Vm, out: u8[>..]&) = "wrenx_take_output";

// Appends, and then clears, the error reports since the last call, one per
// line: "[module line N] message", "Runtime error: message", and stack frames
// as "[module line N] in method".

extern fn take_errors(vm: Vm, out: u8[>..]&) = "wrenx_take_errors";

// ---- Running code ----------------------------------------------------------

// Runs `source` in a new fiber, in `module_name`. Returns a RESULT_* value.

extern fn interpret(vm: Vm, module_name: const u8[:], source: const u8[:]) -> i32 = "wrenx_interpret";

// Prepares a call to a method with this signature, e.g. "add(_,_)", "name",
// "name=(_)". The receiver goes in slot 0, the arguments in slots 1.., and
// call() then runs it; the result is in slot 0. Release the handle when done.

extern fn make_call_handle(vm: Vm, signature: const u8[:]) -> Handle = "wrenx_make_call_handle";

// Returns a RESULT_* value. The receiver and every argument must already be in
// their slots, and their number must match the signature.

extern fn call(vm: Vm, method: Handle) -> i32 = "wrenx_call";

extern fn release_handle(vm: Vm, handle: Handle) = "wrenx_release_handle";

// ---- Slots (the register file used to pass values in and out) --------------

extern fn get_slot_count(vm: Vm) -> i32 = "wrenx_get_slot_count";

// Grows the slot array to at least `num_slots`. Call this before storing
// anything into slots from outside a foreign method, e.g. before call().

extern fn ensure_slots(vm: Vm, num_slots: i32) = "wrenx_ensure_slots";

extern fn get_slot_type(vm: Vm, slot: i32) -> i32 = "wrenx_get_slot_type";

extern fn get_slot_bool(vm: Vm, slot: i32) -> bool = "wrenx_get_slot_bool";
extern fn get_slot_double(vm: Vm, slot: i32) -> f64 = "wrenx_get_slot_double";

// Appends the bytes of the String in `slot` to `out`. Covers both
// wrenGetSlotString and wrenGetSlotBytes, and is safe for embedded NULs.

extern fn get_slot_bytes(vm: Vm, slot: i32, out: u8[>..]&) = "wrenx_get_slot_bytes";

// Keeps the object in `slot` alive until release_handle().

extern fn get_slot_handle(vm: Vm, slot: i32) -> Handle = "wrenx_get_slot_handle";

extern fn set_slot_bool(vm: Vm, slot: i32, value: bool) = "wrenx_set_slot_bool";
extern fn set_slot_double(vm: Vm, slot: i32, value: f64) = "wrenx_set_slot_double";

// Copies `value` into a new Wren String. Covers wrenSetSlotString as well.

extern fn set_slot_bytes(vm: Vm, slot: i32, value: const u8[:]) = "wrenx_set_slot_bytes";

extern fn set_slot_null(vm: Vm, slot: i32) = "wrenx_set_slot_null";
extern fn set_slot_new_list(vm: Vm, slot: i32) = "wrenx_set_slot_new_list";
extern fn set_slot_new_map(vm: Vm, slot: i32) = "wrenx_set_slot_new_map";
extern fn set_slot_handle(vm: Vm, slot: i32, handle: Handle) = "wrenx_set_slot_handle";

// ---- Lists -----------------------------------------------------------------

extern fn get_list_count(vm: Vm, slot: i32) -> i32 = "wrenx_get_list_count";
extern fn get_list_element(vm: Vm, list_slot: i32, index: i32, element_slot: i32) = "wrenx_get_list_element";
extern fn set_list_element(vm: Vm, list_slot: i32, index: i32, element_slot: i32) = "wrenx_set_list_element";

// `index` -1 appends.
extern fn insert_in_list(vm: Vm, list_slot: i32, index: i32, element_slot: i32) = "wrenx_insert_in_list";

// ---- Maps ------------------------------------------------------------------

extern fn get_map_count(vm: Vm, slot: i32) -> i32 = "wrenx_get_map_count";
extern fn get_map_contains_key(vm: Vm, map_slot: i32, key_slot: i32) -> bool = "wrenx_get_map_contains_key";
extern fn get_map_value(vm: Vm, map_slot: i32, key_slot: i32, value_slot: i32) = "wrenx_get_map_value";
extern fn set_map_value(vm: Vm, map_slot: i32, key_slot: i32, value_slot: i32) = "wrenx_set_map_value";
extern fn remove_map_value(vm: Vm, map_slot: i32, key_slot: i32, removed_slot: i32) = "wrenx_remove_map_value";

// ---- Top-level variables ---------------------------------------------------

// Stores the top-level variable into `slot` (which must already exist, see
// ensure_slots). Unlike wrenGetVariable this returns false, and writes
// nothing, when the module or variable does not exist or the slot is out of
// range, instead of crashing.

extern fn get_variable(vm: Vm, module_name: const u8[:], name: const u8[:], slot: i32) -> bool = "wrenx_get_variable";

extern fn has_variable(vm: Vm, module_name: const u8[:], name: const u8[:]) -> bool = "wrenx_has_variable";
extern fn has_module(vm: Vm, module_name: const u8[:]) -> bool = "wrenx_has_module";

// ---- Checked accessors -----------------------------------------------------
//
// These verify the slot index and the slot's type before touching it, and
// stop the program if either is wrong, rather than reading memory at the
// wrong type.

fn check_slot(vm: Vm, slot: i32, want: i32) {
    assert(slot >= 0 && slot < get_slot_count(vm));
    assert(get_slot_type(vm, slot) == want);
}

fn slot_bool(vm: Vm, slot: i32) -> bool {
    check_slot(vm, slot, TYPE_BOOL);
    get_slot_bool(vm, slot)
}

fn slot_double(vm: Vm, slot: i32) -> f64 {
    check_slot(vm, slot, TYPE_NUM);
    get_slot_double(vm, slot)
}

fn slot_string(vm: Vm, slot: i32, out: u8[>..]&) {
    check_slot(vm, slot, TYPE_STRING);
    get_slot_bytes(vm, slot, out);
}
