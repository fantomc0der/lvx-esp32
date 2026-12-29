// test_reuse.cpp — a widget made where a deleted one was.
//
// Script run by a conversion can delete the widget a binding is about to use and
// make another, which the allocator may put at the same address. The handle then
// passes for live, with a widget of another kind behind it. ASan keeps freed blocks
// out of use for exactly the opposite reason, to catch a use after free, so this
// suite turns that off and is a binary of its own.

#include "host_test.h"

#include "jsvm_internal.h"

extern "C" const char *__asan_default_options() {
  return "quarantine_size_mb=0:thread_local_quarantine_size_kb=0";
}

using namespace host_test;

namespace {

const char *kSetup = R"JS(
  globalThis.swap = (call, from, to) => {
    lv.screen().clean();
    const box = lv.obj(lv.screen(), {});
    globalThis.w = lv[from](box, {});
    globalThis.go = () => {
      let done = false;
      const act = () => {
        if (done) return 1;
        done = true;
        w.delete();
        for (let i = 0; i < 40; i++) lv[to](box, {});
        return 1;
      };
      let came = "ok";
      try {
        if (call === "set") w.set({ value: 1, get pad() { return act(); } });
        else w.value({ valueOf: act, toString: act });
      } catch (e) { came = e.message; }
      console.log("came=" + came);
    };
  };
)JS";

const char *const kKinds[] = {"slider", "bar", "arc", "roller", "dropdown", "textarea"};

void a_widget_of_another_kind_at_the_address(const char *call) {
  int reused = 0;
  for (const char *from : kKinds) {
    for (const char *to : kKinds) {
      if (from == to) continue;
      jsvm_repl_line((std::string("swap('") + call + "', '" + from + "', '" + to + "')").c_str());
      lv_obj_t *box = lv_obj_get_child(lv_screen_active(), 0);
      const lv_obj_t *old = lv_obj_get_child(box, 0);
      const size_t mark = host_serial_mark();
      jsvm_repl_line("go()");
      if (lv_obj_is_valid(old)) reused++;
      check_printed((std::string("reuse: ") + from + "." + call + ", replaced by a " + to).c_str(),
                    mark, "came", "widget has been deleted");
    }
  }
  // Which kinds are of a size to change places is the allocator's business, but if
  // none did then the cases above showed nothing.
  check((std::string("reuse: an address was used again, .") + call).c_str(), reused > 0);
}

}  // namespace

int main() {
  host_lvgl_begin();
  // The parser needs more stack under ASan than a script gets on the board.
  run_script("");
  JS_SetMaxStackSize(JS_GetRuntime(jsvm_ctx), 256 * 1024);
  jsvm_repl_line(kSetup);

  a_widget_of_another_kind_at_the_address("set");
  a_widget_of_another_kind_at_the_address("value");

  jsvm_stop();
  host_settle();
  host_lvgl_end();
  return report("test_reuse");
}
