//  
//  wren_goose.c: the C side of the Goose binding for Wren 0.4.0.
//  
//  The extern functions in wren.goose are bound to methods prefixed with "wrenx" here.
//
//  Goose can neither create nor receive function pointers, and it cannot be
//  called back from C while an extern call is still running. So this file does
//  the parts of the embedding API that need callbacks: it fills in the
//  WrenConfiguration, implements writeFn / errorFn / loadModuleFn itself, and
//  buffers what they produce until Goose asks for it.
//
//  Conventions at the boundary (see wren.goose):
//    - WrenVM* and WrenHandle* travel as uint64_t.
//    - A Goose `const u8[:]` arrives by value as { data, len }.
//    - A Goose `u8[>..]&` arrives as a gs_rref; text is appended with
//      gs_bld_append, (declared in goose.h, which the compiler puts on the
//      include path of every native part).
//

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
// #include <stdlib.h>
#include <string.h>

#include "goose.h"
#include "wren.h"

/* The C layout of a Goose slice. This is the one layout assumption in this
 * file: `data` and `len` are the member names the docs give, and `len` is
 * assumed to be 64-bit because Goose's `.len` is an i64. Confirm both with
 * `goose -o program.c program.goose` and fix the typedef here if they differ. */

typedef struct {
  const uint8_t* data;
  int64_t len;
} WrenxStr;

/* ---- Per-VM host state, reached through WrenConfiguration.userData ------- */

typedef struct {
  char* data;
  size_t len;
  size_t cap;
} Buf;

typedef struct {
  char* name;
  char* source;
} Module;

typedef struct {
  Buf out;               /* text from System.print, until take_output      */
  Buf err;               /* error reports, until take_errors               */
  char* module_root;     /* directory searched for import "name", or NULL  */
  Module* modules;       /* modules registered with add_module             */
  size_t module_count;
  size_t module_cap;
} Host;

static WrenVM* as_vm(uint64_t v) { return (WrenVM*)(uintptr_t)v; }
static WrenHandle* as_handle(uint64_t h) { return (WrenHandle*)(uintptr_t)h; }
static uint64_t as_id(const void* p) { return (uint64_t)(uintptr_t)p; }
static Host* host_of(uint64_t v) { return (Host*)wrenGetUserData(as_vm(v)); }

static void buf_append(Buf* b, const char* s, size_t n) {
  if (n == 0) return;
  if (b->len + n > b->cap) {
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + n) cap *= 2;
    char* p = (char*)realloc(b->data, cap);
    if (!p) return; /* out of memory: the text is dropped */
    b->data = p;
    b->cap = cap;
  }
  memcpy(b->data + b->len, s, n);
  b->len += n;
}

static void buf_append_str(Buf* b, const char* s) { buf_append(b, s, strlen(s)); }

/* Copies a Goose string into a fresh NUL-terminated C string. */
static char* dup_str(WrenxStr s) {
  size_t n = s.len > 0 ? (size_t)s.len : 0;
  char* p = (char*)malloc(n + 1);
  if (!p) return NULL;
  if (n > 0) memcpy(p, s.data, n);
  p[n] = '\0';
  return p;
}

static void host_free(Host* h) {
  if (!h) return;
  free(h->out.data);
  free(h->err.data);
  free(h->module_root);
  for (size_t i = 0; i < h->module_count; i++) {
    free(h->modules[i].name);
    free(h->modules[i].source);
  }
  free(h->modules);
  free(h);
}

/* ---- Callbacks installed in the WrenConfiguration ------------------------ */

static void write_fn(WrenVM* vm, const char* text) {
  Host* h = (Host*)wrenGetUserData(vm);
  buf_append_str(&h->out, text);
}

static void error_fn(WrenVM* vm, WrenErrorType type, const char* module,
                     int line, const char* message) {
  Host* h = (Host*)wrenGetUserData(vm);
  char where[256];
  where[0] = '\0';
  if (type != WREN_ERROR_RUNTIME) {
    snprintf(where, sizeof where, "[%s line %d] ", module ? module : "?", line);
  }
  if (type == WREN_ERROR_RUNTIME) buf_append_str(&h->err, "Runtime error: ");
  buf_append_str(&h->err, where);
  if (type == WREN_ERROR_STACK_TRACE) buf_append_str(&h->err, "in ");
  buf_append_str(&h->err, message);
  buf_append_str(&h->err, "\n");
}

static char* read_text_file(const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  rewind(f);
  if (size < 0) {
    fclose(f);
    return NULL;
  }
  char* buf = (char*)malloc((size_t)size + 1);
  if (!buf) {
    fclose(f);
    return NULL;
  }
  size_t got = fread(buf, 1, (size_t)size, f);
  fclose(f);
  buf[got] = '\0';
  return buf;
}

/* A script must not be able to import its way out of the module root. */

static bool safe_module_name(const char* name) {
  if (name[0] == '\0' || name[0] == '/' || name[0] == '\\') return false;
  if (strstr(name, "..") != NULL) return false;
  if (strchr(name, ':') != NULL) return false;
  return true;
}

static void free_loaded_source(WrenVM* vm, const char* name,
                               WrenLoadModuleResult result) {
  (void)vm;
  (void)name;
  free((void*)result.source);
}

static WrenLoadModuleResult load_module_fn(WrenVM* vm, const char* name) {
  Host* h = (Host*)wrenGetUserData(vm);
  WrenLoadModuleResult result = {0}; /* source NULL: module not found */

  /* Modules registered with add_module come first. The Host owns that text,
   * so there is no onComplete to free it. */
  for (size_t i = 0; i < h->module_count; i++) {
    if (strcmp(h->modules[i].name, name) == 0) {
      result.source = h->modules[i].source;
      return result;
    }
  }

  /* Then <module_root>/<name>.wren, which Wren frees through onComplete. */
  if (h->module_root && safe_module_name(name)) {
    size_t n = strlen(h->module_root) + strlen(name) + 8;
    char* path = (char*)malloc(n);
    if (!path) return result;
    snprintf(path, n, "%s/%s.wren", h->module_root, name);
    char* text = read_text_file(path);
    free(path);
    if (text) {
      result.source = text;
      result.onComplete = free_loaded_source;
    }
  }
  return result;
}

/* ---- VM lifecycle -------------------------------------------------------- */

uint64_t wrenx_new_vm(uint64_t initial_heap, uint64_t min_heap,
                      int32_t growth_percent) {
  Host* h = (Host*)calloc(1, sizeof *h);
  if (!h) return 0;

  WrenConfiguration cfg;
  wrenInitConfiguration(&cfg);
  cfg.writeFn = write_fn;
  cfg.errorFn = error_fn;
  cfg.loadModuleFn = load_module_fn;
  cfg.userData = h;
  /* bindForeignMethodFn and bindForeignClassFn stay NULL: Goose cannot supply
   * C function pointers. Wren's optional meta and random modules bind
   * themselves when those are compiled in. */
  if (initial_heap) cfg.initialHeapSize = (size_t)initial_heap;
  if (min_heap) cfg.minHeapSize = (size_t)min_heap;
  if (growth_percent > 0) cfg.heapGrowthPercent = growth_percent;

  WrenVM* vm = wrenNewVM(&cfg);
  if (!vm) {
    host_free(h);
    return 0;
  }
  return as_id(vm);
}

void wrenx_free_vm(uint64_t vm) {
  if (!vm) return;
  Host* h = host_of(vm);
  wrenFreeVM(as_vm(vm));
  host_free(h);
}

void wrenx_collect_garbage(uint64_t vm) { wrenCollectGarbage(as_vm(vm)); }

int32_t wrenx_version_number(void) { return (int32_t)wrenGetVersionNumber(); }

/* ---- Modules, output and errors ------------------------------------------ */

bool wrenx_set_module_root(uint64_t vm, WrenxStr path) {
  Host* h = host_of(vm);
  char* p = dup_str(path);
  if (!p) return false;
  free(h->module_root);
  h->module_root = p;
  return true;
}

bool wrenx_add_module(uint64_t vm, WrenxStr name, WrenxStr source) {
  Host* h = host_of(vm);
  char* n = dup_str(name);
  char* s = dup_str(source);
  if (!n || !s) {
    free(n);
    free(s);
    return false;
  }
  for (size_t i = 0; i < h->module_count; i++) {
    if (strcmp(h->modules[i].name, n) == 0) {
      free(h->modules[i].source);
      h->modules[i].source = s;
      free(n);
      return true;
    }
  }
  if (h->module_count == h->module_cap) {
    size_t cap = h->module_cap ? h->module_cap * 2 : 8;
    Module* m = (Module*)realloc(h->modules, cap * sizeof *m);
    if (!m) {
      free(n);
      free(s);
      return false;
    }
    h->modules = m;
    h->module_cap = cap;
  }
  h->modules[h->module_count].name = n;
  h->modules[h->module_count].source = s;
  h->module_count++;
  return true;
}

static void take(Buf* b, gs_rref out) {
  if (b->len > 0) gs_bld_append(out, b->data, b->len);
  b->len = 0;
}

void wrenx_take_output(uint64_t vm, gs_rref out) { take(&host_of(vm)->out, out); }
void wrenx_take_errors(uint64_t vm, gs_rref out) { take(&host_of(vm)->err, out); }

/* ---- Running code -------------------------------------------------------- */

int32_t wrenx_interpret(uint64_t vm, WrenxStr module, WrenxStr source) {
  char* m = dup_str(module);
  char* s = dup_str(source);
  /* An out-of-memory copy is reported as a compile error. */
  WrenInterpretResult r = WREN_RESULT_COMPILE_ERROR;
  if (m && s) r = wrenInterpret(as_vm(vm), m, s);
  free(m);
  free(s);
  return (int32_t)r;
}

uint64_t wrenx_make_call_handle(uint64_t vm, WrenxStr signature) {
  char* s = dup_str(signature);
  if (!s) return 0;
  WrenHandle* h = wrenMakeCallHandle(as_vm(vm), s);
  free(s);
  return as_id(h);
}

int32_t wrenx_call(uint64_t vm, uint64_t method) {
  return (int32_t)wrenCall(as_vm(vm), as_handle(method));
}

void wrenx_release_handle(uint64_t vm, uint64_t handle) {
  wrenReleaseHandle(as_vm(vm), as_handle(handle));
}

/* ---- Slots --------------------------------------------------------------- */

int32_t wrenx_get_slot_count(uint64_t vm) { return wrenGetSlotCount(as_vm(vm)); }
void wrenx_ensure_slots(uint64_t vm, int32_t n) { wrenEnsureSlots(as_vm(vm), n); }
int32_t wrenx_get_slot_type(uint64_t vm, int32_t slot) {
  return (int32_t)wrenGetSlotType(as_vm(vm), slot);
}

bool wrenx_get_slot_bool(uint64_t vm, int32_t slot) {
  return wrenGetSlotBool(as_vm(vm), slot);
}
double wrenx_get_slot_double(uint64_t vm, int32_t slot) {
  return wrenGetSlotDouble(as_vm(vm), slot);
}

void wrenx_get_slot_bytes(uint64_t vm, int32_t slot, gs_rref out) {
  int len = 0;
  const char* p = wrenGetSlotBytes(as_vm(vm), slot, &len);
  if (p && len > 0) gs_bld_append(out, p, (size_t)len);
}

uint64_t wrenx_get_slot_handle(uint64_t vm, int32_t slot) {
  return as_id(wrenGetSlotHandle(as_vm(vm), slot));
}

void wrenx_set_slot_bool(uint64_t vm, int32_t slot, bool value) {
  wrenSetSlotBool(as_vm(vm), slot, value);
}
void wrenx_set_slot_double(uint64_t vm, int32_t slot, double value) {
  wrenSetSlotDouble(as_vm(vm), slot, value);
}

void wrenx_set_slot_bytes(uint64_t vm, int32_t slot, WrenxStr value) {
  /* wrenSetSlotBytes asserts on NULL, and an empty Goose slice may have it. */
  const char* p = value.data ? (const char*)value.data : "";
  wrenSetSlotBytes(as_vm(vm), slot, p, value.len > 0 ? (size_t)value.len : 0);
}

void wrenx_set_slot_null(uint64_t vm, int32_t slot) { wrenSetSlotNull(as_vm(vm), slot); }
void wrenx_set_slot_new_list(uint64_t vm, int32_t slot) { wrenSetSlotNewList(as_vm(vm), slot); }
void wrenx_set_slot_new_map(uint64_t vm, int32_t slot) { wrenSetSlotNewMap(as_vm(vm), slot); }
void wrenx_set_slot_handle(uint64_t vm, int32_t slot, uint64_t handle) {
  wrenSetSlotHandle(as_vm(vm), slot, as_handle(handle));
}

/* ---- Lists --------------------------------------------------------------- */

int32_t wrenx_get_list_count(uint64_t vm, int32_t slot) {
  return wrenGetListCount(as_vm(vm), slot);
}
void wrenx_get_list_element(uint64_t vm, int32_t list, int32_t index, int32_t element) {
  wrenGetListElement(as_vm(vm), list, index, element);
}
void wrenx_set_list_element(uint64_t vm, int32_t list, int32_t index, int32_t element) {
  wrenSetListElement(as_vm(vm), list, index, element);
}
void wrenx_insert_in_list(uint64_t vm, int32_t list, int32_t index, int32_t element) {
  wrenInsertInList(as_vm(vm), list, index, element);
}

/* ---- Maps ---------------------------------------------------------------- */

int32_t wrenx_get_map_count(uint64_t vm, int32_t slot) {
  return wrenGetMapCount(as_vm(vm), slot);
}
bool wrenx_get_map_contains_key(uint64_t vm, int32_t map, int32_t key) {
  return wrenGetMapContainsKey(as_vm(vm), map, key);
}
void wrenx_get_map_value(uint64_t vm, int32_t map, int32_t key, int32_t value) {
  wrenGetMapValue(as_vm(vm), map, key, value);
}
void wrenx_set_map_value(uint64_t vm, int32_t map, int32_t key, int32_t value) {
  wrenSetMapValue(as_vm(vm), map, key, value);
}
void wrenx_remove_map_value(uint64_t vm, int32_t map, int32_t key, int32_t removed) {
  wrenRemoveMapValue(as_vm(vm), map, key, removed);
}

/* ---- Top-level variables ------------------------------------------------- */

bool wrenx_get_variable(uint64_t vm, WrenxStr module, WrenxStr name, int32_t slot) {
  WrenVM* v = as_vm(vm);
  char* m = dup_str(module);
  char* n = dup_str(name);
  bool ok = false;
  /* wrenGetVariable itself crashes on an unknown module or a missing slot. */
  if (m && n && slot >= 0 && slot < wrenGetSlotCount(v) &&
      wrenHasModule(v, m) && wrenHasVariable(v, m, n)) {
    wrenGetVariable(v, m, n, slot);
    ok = true;
  }
  free(m);
  free(n);
  return ok;
}

bool wrenx_has_variable(uint64_t vm, WrenxStr module, WrenxStr name) {
  WrenVM* v = as_vm(vm);
  char* m = dup_str(module);
  char* n = dup_str(name);
  bool ok = m && n && wrenHasModule(v, m) && wrenHasVariable(v, m, n);
  free(m);
  free(n);
  return ok;
}

bool wrenx_has_module(uint64_t vm, WrenxStr module) {
  char* m = dup_str(module);
  bool ok = m && wrenHasModule(as_vm(vm), m);
  free(m);
  return ok;
}
