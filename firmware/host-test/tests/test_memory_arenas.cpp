// test_memory_arenas.cpp — garbage in large pieces, with the engine's own small-block pages.
//
// In test_memory every small allocation reaches the allocator hooks, because the engine
// uses no pages under ASan. Here it does, as on the board, so the first hook call after a
// collection can be the one for the next large piece.

#include "host_test.h"

using namespace host_test;

namespace {

void pieces_of(const char *name, const char *make) {
  for (const int percent : {20, 35, 45}) {
    const std::string js = "const size = 8 * 1024 * 1024 * " + std::to_string(percent) + " / 100 | 0;\n" +
                           "const make = " + make + ";\n" + R"JS(
      const unit = "x".repeat(1024);
      let made = 0, why = "";
      try { for (; made < 40; made++) { const o = {}; o.o = o; o.held = make(); } } catch (e) { why = String(e); }
      console.log("got=" + made + why + ".");
    )JS";
    expect_output((std::string(name) + ", " + std::to_string(percent) + "% each").c_str(), js.c_str(), "got=40.");
  }
}

}  // namespace

int main() {
  host_lvgl_begin();

  // The array is made after the piece, so a collection that the piece brings leaves it.
  pieces_of("arenas: buffers in cycles", "() => new Uint8Array(size)");
  pieces_of("arenas: texts in cycles", "() => [unit.repeat(size >> 10)]");

  const int rc = report("test_memory_arenas");
  host_lvgl_end();
  return rc;
}
